#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
set -eu
usb=$(cd "$(dirname "$0")" && pwd)
work=/tmp/cphud-gauge-trial
eco=/jci/gui/apps/ecoenergy
# [2026-11-15] Entry points, "md5 path". The stock framework loads an app's script only the first
# time the app is needed, and a message to the app counts: on the car ecoenergyApp.js was already
# in memory at 48 s, so replacing it changed nothing (Opera never asked for the trial page). A
# screen's template is loaded only when that screen is first shown, so the overlay is appended to
# every fuel monitor template as well; whichever file loads first after the mount starts it (the
# overlay guards itself with common.cphudTrial). Checksums: 74.00.324A, the same in ADR, EU and NA.
targets="32f3607cbbbb0532f28bb726882e990b $eco/js/ecoenergyApp.js
ed5c9aedcdbdc93e9f20a7d9b62af589 $eco/templates/FuelConsumption/js/FuelConsumptionTmplt.js
b267bc676766f14cd0f206f4a840ff28 $eco/templates/EcoStatus/js/EcoStatusTmplt.js
1f07ff335e59f3899da274f9edaa1c9d $eco/templates/EcoFlow/js/EcoFlowTmplt.js
bc8af4bfe8d0a753f2583388c858265d $eco/templates/EcoEffect/js/EcoEffectTmplt.js"
dlg=/jci/tools/jci-dialog
# The dialogs' look comes from the HUD part of the stick; without it they are the stock ones.
DLG_LIB=
DLG_SKIN=
if [ -f "$usb/../cphud-au/dlg.sh" ]; then . "$usb/../cphud-au/dlg.sh"; dlg_setup "$usb/../cphud-au"; fi
trace() {
    [ "${CPHUD_GAUGE_TRACE:-}" = 1 ] || return 0
    printf 'gauge: %s\n' "$*" >&2
    sync
}

# Never run from the HUD stick or from an unexpected mount point.
case "$usb" in /tmp/mnt/sd[a-d]1/cphud-gauge-trial|/mnt/sd[a-d]1/cphud-gauge-trial) ;; *) exit 1;; esac
# A HUD install stick is refused, unless the combined stick's gauge-after-hud.sh started this once
# the HUD check was recording (an install run never records: it restarts the unit).
[ ! -e "$usb/../cphud-au/auto_action" ] || [ "${CPHUD_COMBO_AFTER_HUD:-}" = 1 ] || exit 1
mkdir "$work" 2>/dev/null || { trace 'work directory already exists'; exit 1; }
chmod 755 "$work"
pids=
httplog=
mounted=
cleanup() {
    trap - EXIT HUP INT TERM
    failed=
    for p in $mounted; do umount "$p" || failed="$failed $p"; done
    if [ -n "$failed" ]; then
        trace "unmount failed:$failed"
        # Leave the stock+overlay copy available while mounted; it cannot show
        # again after the loopback server and its heartbeat stop.
        for pid in $pids; do kill "$pid" 2>/dev/null || :; done
        exit 1
    fi
    for pid in $pids; do kill "$pid" 2>/dev/null || :; done
    wait 2>/dev/null || :
    rm -f "$work"/smdb "$work"/smdb.new "$work"/dbus.pipe "$work"/http.pipe "$work"/inject/*.js \
        "$work"/www/index.html "$work"/www/live.json "$work"/live.new
    rmdir "$work"/inject "$work"/www "$work" 2>/dev/null || :
    trace 'cleanup complete'
}
trap cleanup EXIT
trap 'exit 0' HUP INT TERM
note() {
    [ -x "$dlg" ] || { trace "note not shown: no $dlg"; return 0; }
    CPHUD_DLG_SKIN=$DLG_SKIN LD_PRELOAD=$DLG_LIB "$dlg" --info --title="CMU Gauge" --text="$1" --no-cancel &
    dialog=$!
    # [2026-12-15] Run 047: the user did not see READY. Says whether the dialog was still up after 1 s.
    sleep 1
    if kill -0 "$dialog" 2>/dev/null; then trace 'note up after 1 s'; else
        trace 'note: jci-dialog ended within 1 s'
        rc=0; wait "$dialog" 2>/dev/null || rc=$?
        # crashed with the gauge's look: once more, plain
        case "$DLG_LIB:$rc" in :*) ;; *:132|*:134|*:135|*:136|*:139) DLG_LIB=; note "$1"; return 0 ;; esac
    fi
    sleep 4
    kill "$dialog" 2>/dev/null || :
    wait "$dialog" 2>/dev/null || :
}
abort() { trace "abort: $1"; note "Gauge did not start:\n$1"; exit 1; }
[ -r "$usb/TRIAL" ] || exit 0
trace "start (no start-up wait), uptime $(cut -d' ' -f1 /proc/uptime)"
awk '$0=="JCI_SW_VER=\"MAZ_CMU-150_74.00.324\"" {v=1}
     $0 ~ /^JCI_SW_FLAVOR="cmu150_(ADR|EU|NA)"$/ {f=1}
     $0=="JCI_SW_VER_PATCH=\"A\"" {p=1}
     END {exit !(v&&f&&p)}' /jci/version.ini || abort 'firmware mismatch'
trace 'firmware match'
mkdir "$work/inject"
n=0
use=
while read -r want file; do
    [ -n "$file" ] || continue
    name=${file##*/}
    actual=$(md5sum "$file" 2>/dev/null) || { trace "skip $name: not readable"; continue; }
    if [ "${actual%% *}" != "$want" ]; then trace "skip $name: checksum ${actual%% *}"; continue; fi
    if awk -v p="$file" '$2==p {found=1} END {exit found ? 0 : 1}' /proc/mounts; then
        trace "skip $name: already mounted"; continue
    fi
    n=$((n+1))
    { cat "$file"; printf '\n'; cat "$usb/overlay.js"; } > "$work/inject/$n.js"
    chmod 644 "$work/inject/$n.js"
    use="$use$n $file
"
done <<EOF
$targets
EOF
[ "$n" -gt 0 ] || abort 'no fuel monitor file matches the stock checksums'
trace "entry files ready: $n"
mkdir "$work/www"
cp "$usb/index.html" "$work/www/index.html"
# [0.3.14] A region that sells cars in miles (the stick maker writes "mph" into cphud-gauge-trial/units)
# gets the speed in mph: the page reads CPHUD.units. No file, or kmh: the page as it is.
case $(tr -cd 'a-z' 2>/dev/null < "$usb/units") in
    mph) sed "s/var CPHUD = { parkTrial: true };/var CPHUD = { parkTrial: true, units: 'mph' };/" "$usb/index.html" > "$work/www/index.html" ;;
esac
chmod 644 "$work/www/index.html"
mkfifo "$work/dbus.pipe"
if [ "${CPHUD_GAUGE_TRACE:-}" = 1 ]; then
    # [2026-11-16] The page polls /live.json about once a second; logging every poll wrote two
    # lines a second to the stick. Keep only the other requests (page load, overlay trace pixels).
    mkfifo "$work/http.pipe"
    awk '/url:\/live\.json/ { skip = $1; next } $1 == skip && /response:200/ { next } { print; fflush() }' \
        < "$work/http.pipe" >&2 &
    httplog=$!; pids="$httplog"
    busybox httpd -f -vv -p 127.0.0.1:2951 -h "$work/www" 2> "$work/http.pipe" &
else
    busybox httpd -f -p 127.0.0.1:2951 -h "$work/www" &
fi
http=$!; pids="$pids $http"
# [2026-11-16] dbus.awk keeps the broadcasts in memory and itself writes www/live.json (with the
# SMDB sample), at most twice a second; the once-a-second `sh snapshot` loop is gone.
( umask 022; exec awk -v dir="$work" -f "$usb/dbus.awk" < "$work/dbus.pipe" ) &
feed=$!; pids="$pids $feed"
# [2026-11-18] Plus the accelerations (G-ball), OdoCount / Total_Distance (trip), brake and i-stop.
dbus-monitor --address unix:path=/tmp/dbus_service_socket \
    "type='signal',path='/com/jci/vbs/bcm',interface='com.jci.vbs.bcm',member='CarSpeedResp'" \
    "type='signal',path='/com/jci/vbs/vdt',interface='com.jci.vbs.vdt',member='EngAout_N_Actl'" \
    "type='signal',path='/com/jci/vbs/vdt',interface='com.jci.vbs.vdt',member='VehLong_A_Actl'" \
    "type='signal',path='/com/jci/vbs/vdt',interface='com.jci.vbs.vdt',member='Lateral_Acceleration'" \
    "type='signal',path='/com/jci/vbs/vdt',interface='com.jci.vbs.vdt',member='OdoCount'" \
    "type='signal',path='/com/jci/vbs/vdt',interface='com.jci.vbs.vdt',member='FuelPulse'" \
    "type='signal',path='/com/jci/vbs/vdt',interface='com.jci.vbs.vdt',member='Total_Distance'" \
    "type='signal',path='/com/jci/vbs/bcm',interface='com.jci.vbs.bcm',member='BrakePedalDepressedStatus'" \
    "type='signal',path='/com/jci/vbs/vwm',interface='com.jci.vbs.vwm',member='EPB_RedTelltale_copy'" \
    "type='signal',path='/com/jci/vbs/eem',interface='com.jci.vbs.eem',member='iStpReady_Rq'" \
    > "$work/dbus.pipe" &
monitor=$!; pids="$pids $monitor"
(
    # "<seq> SMDB <table> available name=value ..."; dbus.awk dates a sample by when <seq> changes,
    # so a failed read (file left as it was) ages out after 8 s. Straight pipe, no $(...) copies.
    # [2026-12-14] No timeout on smdb-read, and nothing here ever signals it: a killed smdb-read is
    # suspected of leaving SMDB's named semaphore locked, after which the unit restarts (MiatOff
    # docs/13, citing a car that restarted after 175 SIGKILLed reads in one boot). A slow read now
    # only delays the next one; the sample ages out as above. Cleanup kills this subshell only, so
    # a read in progress finishes on its own.
    seq=0
    while :; do
        seq=$((seq + 1))
        printf '%s ' "$seq" > "$work/smdb.new"
        if LD_LIBRARY_PATH="/jci/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
                /jci/smdb/smdb-read --baseName=vdm_vdt_current_data 2>/dev/null |
            awk -v table=vdm_vdt_current_data \
                -v fields='EngClnt_Te_Actl TransmissionGearPosition TransmChangeLeverPosition DR_IntakeAirTemp YawRate BrakePressure Battery_StateOfCharge FuelGaugePosition' \
                -f "$usb/normalize.awk" >> "$work/smdb.new"; then
            mv -f "$work/smdb.new" "$work/smdb"
        fi
        # [2026-11-18] Back to one read a second: with the gauge up while driving, the gear shown
        # lagged a shift by up to 5 s at 3 s (2026-11-16 to 11-17). The HUD check reads SMDB every
        # second too.
        sleep 1
    done
) &
smdbloop=$!; pids="$pids $smdbloop"
# [2026-12-24] User: the heading arc ("compass") never showed on the car, the trial had no heading. Once a
# second ask the unit's position service (com.jci.lds.data.GetPosition: read-only, the query the HUD check's
# GPS log and community speedometers send) and keep only its heading, the sixth of nine values, as
# "<seq> <whole degrees>" in $work/heading for dbus.awk. No position is kept or written. It is dead-reckoned
# (gyro and wheel speed), so it holds through stops (12-24 drive 087). dbus-send gives up after 0.9 s;
# killing it at cleanup is harmless (unlike smdb-read).
(
    seq=0
    while :; do
        seq=$((seq + 1))
        dbus-send --print-reply --reply-timeout=900 --address=unix:path=/tmp/dbus_service_socket \
                --type=method_call --dest=com.jci.lds.data /com/jci/lds/data com.jci.lds.data.GetPosition 2>/dev/null |
            awk -v seq="$seq" '$1 ~ /^(int32|uint64|double)$/ { v[++n] = $2 }
                END { if (n >= 9 && v[6] ~ /^[0-9]+(\.[0-9]*)?$/ && v[6] + 0 < 360) printf "%s %d\n", seq, int(v[6] + 0.5) % 360 }' \
                > "$work/heading.new" && [ -s "$work/heading.new" ] && mv -f "$work/heading.new" "$work/heading" || :
        sleep 1
    done
) &
headingloop=$!; pids="$pids $headingloop"
sleep 2
kill -0 "$http" "$monitor" 2>/dev/null || abort 'data service did not start'
busybox wget -q -T 2 -O /dev/null http://127.0.0.1:2951/live.json ||
    abort 'local HTTP endpoint not ready'
trace 'HTTP ready'
while read -r k file; do
    [ -n "$file" ] || continue
    mount -o bind "$work/inject/$k.js" "$file" || abort "temporary mount failed: ${file##*/}"
    mounted="$file $mounted"
    trace "mounted ${file##*/}"
done <<EOF
$use
EOF
trace 'overlay mounted; waiting for Opera to request page'
# [2026-12-15] Runs 046-047: all five mounts succeeded here, yet Opera never ran the overlay. Seen from
# each Opera process: are the mounts in its own mount table, and does it read the overlay copy?
opera_view() {
    ops=$(pidof opera 2>/dev/null) || ops=
    [ -n "$ops" ] || { echo 'no opera process'; return; }
    for op in $ops; do
        seen=0; same=0
        while read -r k file; do
            [ -n "$file" ] || continue
            awk -v p="$file" '$2 == p { f = 1 } END { exit !f }' "/proc/$op/mounts" 2>/dev/null && seen=$((seen + 1))
            [ "$(md5sum < "/proc/$op/root$file" 2>/dev/null)" = "$(md5sum < "$work/inject/$k.js")" ] && same=$((same + 1))
        done <<VIEW
$use
VIEW
        printf 'opera pid %s: %s of %s mounts in its table, %s of %s files read as the overlay copy; ' "$op" "$seen" "$n" "$same" "$n"
    done
}
trace "$(opera_view)"
# [2026-12-15] Load while the gauge runs, to decide whether any part needs a different sample rate.
# One awk every 5 s prints the counters (line 1, kept for the next call) and, from the second call
# on, the share of all cores each part used since the last call (line 2): Opera; the SMDB loop with
# the smdb-read and awk it waited for; the D-Bus feed (dbus-monitor, dbus.awk); the loopback server
# with its log filter; and this script with its own awk / sleep. Parts ended since are counted as 0.
cpu_prev=
nl='
'
cpu_sample() {
    ops=$(pidof opera 2>/dev/null) || ops=
    awk -v prev="$cpu_prev" \
        -v groups="opera:$ops|smdb:$smdbloop|feed:$feed $monitor|http:$http $httplog|log:$$" '
    function ticks(p,   f, line, a) {
        f = "/proc/" p "/stat"
        if ((getline line < f) <= 0) { close(f); return 0 }
        close(f); sub(/^.*\) /, "", line); split(line, a, " ")
        return a[12] + a[13] + a[14] + a[15]          # utime stime cutime cstime
    }
    BEGIN {
        cores = 0
        while ((getline line < "/proc/stat") > 0) {
            if (line ~ /^cpu /) { n = split(line, a, " "); tot = 0; for (i = 2; i <= n; i++) tot += a[i]; idle = a[5] + a[6] }
            else if (line ~ /^cpu[0-9]/) cores++
        }
        close("/proc/stat")
        raw = tot " " idle; ng = split(groups, g, "|")
        for (i = 1; i <= ng; i++) {
            split(g[i], kv, ":"); name[i] = kv[1]; m = split(kv[2], ps, " "); s = 0
            for (j = 1; j <= m; j++) s += ticks(ps[j])
            val[i] = s; raw = raw " " s
        }
        print raw
        if (prev == "") exit
        split(prev, p, " "); dt = tot - p[1]
        if (dt <= 0) exit
        msg = sprintf("cpu %.0f%% busy of %d cores;", 100 * (dt - (idle - p[2])) / dt, cores)
        for (i = 1; i <= ng; i++) {
            # Not "msg (...)": BusyBox awk 1.19 parses a name before "(" as a function call
            # (no cpu lines on the car, 12-16).
            d = val[i] - p[i + 2]
            part = d < 0 ? sprintf(" %s=ended", name[i]) : sprintf(" %s=%.1f%%", name[i], 100 * d / dt)
            msg = msg part
        }
        if ((getline la < "/proc/loadavg") > 0) { split(la, l, " "); msg = msg "; load " l[1] " " l[2] " " l[3] }
        while ((getline line < "/proc/meminfo") > 0) if (line ~ /^MemFree:/) { split(line, a, " "); msg = msg "; free " int(a[2] / 1024) " MB" }
        print msg
    }' 2>/dev/null
}
cpu_log() {
    out=$(cpu_sample) || out=
    [ -n "$out" ] || return 0
    cpu_prev=${out%%"$nl"*}
    case "$out" in *"$nl"*) trace "${out#*"$nl"}" ;; esac
}
note "Gauge ready.\nOpen Applications > Fuel Economy Monitor."
# [2026-12-24] User: no five-minute end any more. The trial runs until the stick is pulled, the unit
# restarts or a part stops; the mounts come undone then as before. A file "minutes" next to this
# script (whole minutes) still sets a limit; missing, empty or 0 = none. Each round is about a second.
# Written on Windows the line ends in CR; "08" would be octal (an error) in BusyBox arithmetic, so leading
# zeros go; more than 5 digits (over 69 days) counts as none rather than overflowing.
limit=0
if [ -r "$usb/minutes" ]; then read -r limit < "$usb/minutes" || :; fi
limit=${limit%"$(printf '\r')"}
while :; do case "$limit" in 0?*) limit=${limit#0} ;; *) break ;; esac; done
case "$limit" in ''|*[!0-9]*|??????*) limit=0 ;; esac
limit=$((limit * 60))
i=0
last=
last_lg=
while { [ "$limit" -eq 0 ] || [ "$i" -lt "$limit" ]; } && [ -r "$usb/TRIAL" ] && kill -0 "$http" "$monitor" 2>/dev/null; do
    if [ "${CPHUD_GAUGE_TRACE:-}" = 1 ] && [ "$((i % 5))" -eq 0 ]; then
        # What the page would get now (fresh values only), from the snapshot itself.
        state=$(awk '{
            printf " speed=%s rpm=%s smdb=%s live=%s parked=%s",
                (index($0, "CarSpeedResp") ? "seen" : "missing"), (index($0, "EngAout_N_Actl") ? "seen" : "missing"),
                (index($0, "\"smdb.") ? "seen" : "missing"), (index($0, "\"live\":true") ? "yes" : "no"),
                (index($0, "\"parked\":true") ? "yes" : "no")
        }' "$work/www/live.json" 2>/dev/null) || state=' live.json missing'
        if [ "$state" != "$last" ]; then trace "data:$state"; last=$state; fi
        cpu_log
    fi
    if [ "${CPHUD_GAUGE_TRACE:-}" = 1 ]; then
        # [2026-12-15] Lever and gear as the page gets them, on every change: in M (M4 -> M3) the page
        # kept showing D4 until the lever went back to D, and manual mode's codes were never recorded.
        lg=$(awk '{
            l = g = "-"
            if (match($0, /TransmChangeLeverPosition":[0-9]+/)) l = substr($0, RSTART + 27, RLENGTH - 27)
            if (match($0, /TransmissionGearPosition":[0-9]+/)) g = substr($0, RSTART + 26, RLENGTH - 26)
            printf "lever=%s gear=%s", l, g
        }' "$work/www/live.json" 2>/dev/null) || lg=
        if [ -n "$lg" ] && [ "$lg" != "$last_lg" ]; then
            trace "shift: $lg at $(cut -d' ' -f1 /proc/uptime) s"; last_lg=$lg
        fi
    fi
    sleep 1
    i=$((i+1))
done
