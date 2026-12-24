# SPDX-License-Identifier: AGPL-3.0-or-later
# Reads dbus-monitor's matched broadcasts (start.sh lists them) and keeps the latest value of each
# in memory. It writes <dir>/www/live.json, the page's snapshot, through one rename: at the first
# broadcast of each new second, and once more half-way through the second (after 5 more speed
# broadcasts; CarSpeedResp comes about 10 times a second), so at most twice a second. Each write
# first reads the SMDB sample file (getline, no process).
#
# Freshness: speed, rpm and the two accelerations count while at most 3 s old. Brake, i-stop and
# the odometer are only broadcast on change ("sticky" in bridge/signals.json) and are kept once
# seen. OdoCount (a byte that wraps, 0.2 m a step) is summed here from every broadcast into
# "trial.OdoTotal": the page polls too slowly to follow the byte itself above about 70 km/h.
# The SMDB sample ("<seq> SMDB <table> available name=value ..." rewritten by start.sh every second)
# counts for 8 s after its sequence number last changed. Its fields are listed in smdb_name (BEGIN), in the
# order they are written; one not in the sample is left out of live.json. If the
# broadcasts stop, live.json is no longer rewritten and its "ts" ages, so the page takes the gauge
# down.
#
# [2026-11-17] "live" (a fresh speed value) is what the page shows on, in any gear and while
# driving (user decision). "parked" (zero speed and lever P) is still written, for the trace only.
# [2026-11-18] Accelerations (G-ball), OdoCount and Total_Distance (trip), brake and i-stop added;
# the trial page had none of them, so the G-ball never moved and the trip stood still.
# [2026-12-14] For the ring gauge (au/ui/design/analog.html): intake air, yaw rate, brake pressure,
# battery charge and fuel level from the same SMDB sample (the same single read, five more fields).
function smdb_load(   line, f, n, i, a) {
    line = ""
    if ((getline line < smdb_file) <= 0) line = ""
    close(smdb_file)
    n = split(line, f, " ")
    if (n < 2 || f[1] == smdb_seq) return
    smdb_seq = f[1]; smdb_at = now
    for (i = 1; i <= nsmdb; i++) sv[smdb_name[i]] = ""
    for (i = 3; i <= n; i++) {
        if (split(f[i], a, "=") != 2 || a[2] !~ /^[0-9]+$/) continue
        if (a[1] in smdb_want) sv[a[1]] = a[2]
    }
    lever = sv["TransmChangeLeverPosition"]
}
# [2026-12-24] Heading for the tachometer's heading arc: start.sh rewrites <dir>/heading ("<seq> <degrees>",
# whole degrees 0-359, from the unit's position service once a second). Like the SMDB sample it is dated by
# when <seq> changes and counts for 5 s. No position is ever passed on, only the heading.
function heading_load(   line, f) {
    line = ""
    if ((getline line < heading_file) <= 0) line = ""
    close(heading_file)
    if (split(line, f, " ") != 2 || f[1] == heading_seq || f[2] !~ /^[0-9]+$/ || f[2] + 0 > 359) return
    heading_seq = f[1]; heading_at = now; heading_val = f[2] + 0
}
function put(k, v) { if (v == "") return; printf "%s\"%s\":%d", sep, k, v > tmp; sep = "," }
function cur(name) { return (name in at && (fresh[name] == 0 || now - at[name] <= fresh[name])) ? val[name] : "" }
# Two complete one-second buckets. Discard partial windows and gaps.
function roll_fuel(   i, rev, kmh, acc, raw) {
    if (bucket == now) return
    flow = demand = ""
    if (now == bucket + 1 && seen_fuel && now - fuel_at <= 3) {
        if (ready) {
            # mL/h from two seconds of FuelPulse: 0.200 mL a pulse x 1800 (was 0.195 x 1800 = 351;
            # 2026-12-23 drive of 42 km against the car's own average, see devkit/au/docs/vehicle-signals.md).
            flow = (pulses + prev_pulses) * 360
            if (cnt["rpm"] && cnt["speed"] && cnt["lon"] && valid_prev) {
                rev = avg("rpm") * 2
                kmh = (avg("speed") - 10000) / 100
                acc = (avg("lon") - 4000) * 0.00980665
                # Relative demand from trips 045/047, not pedal travel.
                if (rev > 0 && kmh > 5) {
                    raw = -316.4452 + 1630.2043 * (pulses + prev_pulses) * 30 / rev + 0.2603305 * rev + 68.3934 * acc + 1.116262 * kmh
                    demand = int(raw / 10.3348 + 0.5)
                    if (demand < 0) demand = 0
                    if (demand > 100) demand = 100
                }
            }
        }
        ready = 1
    } else {
        ready = seen_fuel = 0
    }
    valid_prev = cnt["rpm"] && cnt["speed"] && cnt["lon"]
    for (i in cnt) {
        old_sum[i] = sums[i]; old_cnt[i] = cnt[i]
        sums[i] = cnt[i] = 0
    }
    prev_pulses = pulses; pulses = 0; bucket = now
}
function avg(k) { return (old_sum[k] + sums[k]) / (old_cnt[k] + cnt[k]) }
function write_json(   s, l, ok, i) {
    smdb_load()
    s = cur("speed")
    ok = smdb_at != "" && now - smdb_at <= 8
    l = ok ? lever : ""
    sep = ""
    printf "{\"ts\":%d,\"live\":%s,\"parked\":%s,\"values\":{", now, (s != "" ? "true" : "false"),
        ((s != "" && s == 10000 && l != "" && l == 1) ? "true" : "false") > tmp
    for (i = 1; i <= ntrack; i++) put(key[order[i]], cur(order[i]))
    put("trial.FuelMlH", flow); put("trial.DemandPct", demand)
    heading_load()
    put("trial.HeadingDeg", heading_at != "" && now - heading_at <= 5 ? heading_val : "")
    if (odo_last != "") put("trial.OdoTotal", odo_total)
    for (i = 1; i <= nsmdb; i++) put("smdb.vdm_vdt_current_data." smdb_name[i], ok ? sv[smdb_name[i]] : "")
    print "}}" > tmp
    close(tmp)
    # Package-controlled paths with fixed basenames.
    system("mv -f " tmp " " json)
    if (now != written) nsec = 0
    written = now; nsec++; nspeed = 0
}
# track <path;interface;member> <name> <dbus type> <max> <freshness s, 0 = sticky> <json key>
function track(id, name, type, max, f, k) {
    sig[id] = name; typ[name] = type; lim[name] = max; fresh[name] = f; key[name] = k; order[++ntrack] = name
}
BEGIN {
    smdb_file = dir "/smdb"; tmp = dir "/live.new"; json = dir "/www/live.json"
    heading_file = dir "/heading"; heading_seq = ""; heading_at = ""; heading_val = ""
    # Keep in step with the fields start.sh asks smdb-read for.
    nsmdb = split("EngClnt_Te_Actl TransmissionGearPosition TransmChangeLeverPosition DR_IntakeAirTemp YawRate BrakePressure Battery_StateOfCharge FuelGaugePosition", smdb_name, " ")
    for (i = 1; i <= nsmdb; i++) { smdb_want[smdb_name[i]] = 1; sv[smdb_name[i]] = "" }
    lever = ""
    smdb_seq = ""; smdb_at = ""; written = ""; odo_last = ""; odo_total = 0; nspeed = 0; nsec = 0; ntrack = 0
    track("path=/com/jci/vbs/bcm; interface=com.jci.vbs.bcm; member=CarSpeedResp", "speed", "uint32", 65535, 3, "com.jci.vbs.bcm.CarSpeedResp")
    track("path=/com/jci/vbs/vdt; interface=com.jci.vbs.vdt; member=EngAout_N_Actl", "rpm", "uint16", 65535, 3, "com.jci.vbs.vdt.EngAout_N_Actl")
    track("path=/com/jci/vbs/vdt; interface=com.jci.vbs.vdt; member=VehLong_A_Actl", "lon", "uint16", 65535, 3, "com.jci.vbs.vdt.VehLong_A_Actl")
    track("path=/com/jci/vbs/vdt; interface=com.jci.vbs.vdt; member=Lateral_Acceleration", "lat", "uint16", 65535, 3, "com.jci.vbs.vdt.Lateral_Acceleration")
    track("path=/com/jci/vbs/vdt; interface=com.jci.vbs.vdt; member=Total_Distance", "odometer", "uint32", 4294967295, 0, "com.jci.vbs.vdt.Total_Distance")
    track("path=/com/jci/vbs/bcm; interface=com.jci.vbs.bcm; member=BrakePedalDepressedStatus", "brake", "byte", 255, 0, "com.jci.vbs.bcm.BrakePedalDepressedStatus")
    track("path=/com/jci/vbs/vwm; interface=com.jci.vbs.vwm; member=EPB_RedTelltale_copy", "epb", "byte", 255, 0, "com.jci.vbs.vwm.EPB_RedTelltale_copy")
    track("path=/com/jci/vbs/eem; interface=com.jci.vbs.eem; member=iStpReady_Rq", "istop", "boolean", 1, 0, "com.jci.vbs.eem.iStpReady_Rq")
    sig["path=/com/jci/vbs/vdt; interface=com.jci.vbs.vdt; member=OdoCount"] = "odo"; typ["odo"] = "byte"; lim["odo"] = 255
    sig["path=/com/jci/vbs/vdt; interface=com.jci.vbs.vdt; member=FuelPulse"] = "fuel"; typ["fuel"] = "byte"; lim["fuel"] = 254
    now = systime(); write_json(); written = ""   # empty snapshot; the first broadcast writes at once
}
/^signal / {
    name = ""
    if (match($0, /path=[^;]*; interface=[^;]*; member=[A-Za-z0-9_]+/)) {
        id = substr($0, RSTART, RLENGTH)
        if (id in sig) name = sig[id]
    }
    next
}
name != "" {
    v = $2
    if ($1 == "boolean" && typ[name] == "boolean") v = (v == "true") ? 1 : (v == "false") ? 0 : ""
    else if ($1 != typ[name] || v !~ /^[0-9]+$/ || v + 0 > lim[name]) v = ""
    if (v != "") {
        now = systime()
        roll_fuel()
        if (name == "rpm" || name == "speed" || name == "lon") { sums[name] += v; cnt[name]++ }
        if (name == "fuel") {
            if (seen_fuel) {
                d = (v - fuel_last + 255) % 255
                if (d < 128) pulses += d
                else { ready = 0; pulses = 0; flow = demand = "" }
            }
            fuel_last = v; fuel_at = now; seen_fuel = 1
        } else if (name == "odo") {
            if (odo_last != "") { d = (v - odo_last + 256) % 256; if (d < 128) odo_total += d }
            odo_last = v
        } else { val[name] = v; at[name] = now }
        if (name == "speed") nspeed++
        if (now != written || (nspeed >= 5 && nsec < 2)) write_json()
    }
    name = ""
}
