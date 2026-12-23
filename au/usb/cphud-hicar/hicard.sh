#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Resident HiCar (14): started once at boot by the service manager (a "process" service the HUD
# installer adds, reset_board="no", exit_allowed), it runs for good:
#   - waits until the unit has finished starting (restarts were seen ~45 s after power-on);
#   - whenever a Huawei / Honor phone (USB vendor 12d1 / 339b) is plugged in, runs hicar-probe with
#     hicar.conf from this folder: carInfo, pairing (the record in state/), the device session, the
#     projection live on the centre display until the phone goes, sound, knob, microphone;
#   - a HiCar probe stick in the unit (cphud-hicar-probe/TRIAL) wins: the daemon stays out of its way;
#   - after a session, a phone still plugged in is tried again after a pause, not in a tight loop.
#   - 14.14 CarLife: a phone whose USB vendor is listed in carlife.conf (vids=, e.g. 04e8 Samsung) runs
#     carlife-probe instead of the stock Android Auto. At start the list becomes files carlife/vid-<id>
#     in this folder, which the usbmgr shim reads: usbmgr then leaves those phones in normal mode. For a
#     CarLife session /tmp/cphud-carlife-claim exists from before carlife-probe switches the phone to
#     accessory mode until the phone is unplugged; the aap_service shim refuses the stock AA the phone
#     meanwhile. At most CARLIFE_TRIES short sessions per plug-in. No carlife-probe here, no files.
# Logs are in RAM (/tmp/cphud-hicar): probe.log (capped by log_max_kb), the previous run's as
# probe.1.log, result.txt, and hicard.log for this script. On flash: the pairing record
# (state/hichain.dat, only when a phone pairs) and the last sessions' logs (last/, see KEEP below).
# Test hooks: HICARD_DIR (this folder), HICARD_SYSFS (USB devices), HICARD_TMP (log folder),
# HICARD_UPTIME, HICARD_MIN_UPTIME, HICARD_STICKS (glob of stick mounts), HICARD_LOOPS (stop after
# that many loop turns), HICARD_PAUSE (the pause after a session), HICARD_CLAIM, HICARD_PARKED,
# HICARD_CARLIFE_EXTRA (more carlife-probe arguments).
set -u
DIR=${HICARD_DIR:-$(cd "$(dirname "$0")" && pwd -P)}
SYSFS=${HICARD_SYSFS:-/sys/bus/usb/devices}
TMPD=${HICARD_TMP:-/tmp/cphud-hicar}
UPTIME=${HICARD_UPTIME:-/proc/uptime}
MIN_UP=${HICARD_MIN_UPTIME:-60}
STICKS=${HICARD_STICKS:-/tmp/mnt/sd[a-d]1}
PAUSE=${HICARD_PAUSE:-20}
# 14.3: the logs in RAM are lost when the car is switched off (runs 007-011: the stick check came
# before the phone was used). Every KEEP_EVERY s while hicar-probe runs, and when it ends, the logs
# that changed are copied to $KEEP on the unit's flash (at most ~1 MB each, the probe log capped by
# log_max_kb). The sessions before are kept as *.prev (the one before), *.prev2, *.prev3 ...: KEEP_N
# sessions in all, KEEP_KB together. session.txt says what each one was. Short sessions that never
# showed a picture go first: in run 070 (2026-12-21) two 1 s CarLife failures had taken both of the
# places there were then. The stick's check copies $KEEP too.
KEEP=${HICARD_KEEP:-$DIR/last}
KEEP_N=${HICARD_KEEP_N:-5}
KEEP_KB=${HICARD_KEEP_KB:-8192}
KEEP_EVERY=${HICARD_KEEP_EVERY:-60}
loops=${HICARD_LOOPS:-0}
CLAIM=${HICARD_CLAIM:-/tmp/cphud-carlife-claim}
PARKED=${HICARD_PARKED:-/tmp/cphud-carlife-parked}
CARLIFE_TRIES=3
mkdir -p "$TMPD"
L=$TMPD/hicard.log
note() { echo "$(cut -d' ' -f1 "$UPTIME" 2>/dev/null) $*" >> "$L"; }
# one daemon only
if ! mkdir "$TMPD/lock" 2>/dev/null; then note "another hicard is running"; exit 0; fi
trap 'rmdir "$TMPD/lock" 2>/dev/null; rm -f "$CLAIM"' EXIT
note "hicard start ($("$DIR/hicar-probe" --version 2>/dev/null))"

# 14.14: the CarLife phones (carlife.conf vids=) -> carlife/vid-<id> for the usbmgr shim. Never
# Huawei / Honor (HiCar) or Apple; nothing without carlife-probe, so no phone is left without a driver.
CL_VIDS=
if [ -x "$DIR/carlife-probe" ] && [ -f "$DIR/carlife.conf" ]; then
    for v in $(sed -n 's/^[[:space:]]*vids[[:space:]]*=//p' "$DIR/carlife.conf" | tail -1 | tr 'A-F,' 'a-f '); do
        case "$v" in
            12d1|339b|05ac) note "carlife.conf: $v is HiCar or Apple: ignored" ;;
            [0-9a-f][0-9a-f][0-9a-f][0-9a-f]) CL_VIDS="$CL_VIDS $v" ;;
            *) note "carlife.conf: '$v' is not a USB vendor id: ignored" ;;
        esac
    done
fi
mkdir -p "$DIR/carlife" 2>/dev/null
for f in "$DIR/carlife"/vid-*; do
    [ -e "$f" ] || continue
    case " $CL_VIDS " in *" ${f##*/vid-} "*) ;; *) rm -f "$f" ;; esac
done
for v in $CL_VIDS; do [ -e "$DIR/carlife/vid-$v" ] || : > "$DIR/carlife/vid-$v"; done
if [ -n "$CL_VIDS" ]; then note "CarLife for USB vendor(s):$CL_VIDS ($("$DIR/carlife-probe" --version 2>/dev/null))"
else note "CarLife: no phone chosen"; fi
rm -f "$CLAIM"

up=$(cut -d. -f1 "$UPTIME" 2>/dev/null); up=${up:-$MIN_UP}
[ "$up" -lt "$MIN_UP" ] && sleep $((MIN_UP - up))

# Chinese notes (the PIN for a new phone) need the dialog font shim, as on the probe stick.
HICAR_DLGFONT=
if [ -f "$DIR/libdlgfont.so" ] && CPHUD_DLGFONT_SELFTEST=1 LD_PRELOAD="$DIR/libdlgfont.so" "$DIR/hicar-probe" --version > /dev/null 2>&1; then
    HICAR_DLGFONT=$DIR/libdlgfont.so
fi
export HICAR_DLGFONT

# The car's region, written into hicar.conf by the stick maker: traffic=left|right (CarLife
# U-turns and roundabouts) and units=metric|imperial|uk (CarLife / HiCar distances). Both
# probes read them from the environment (common/hud_out.cpp); absent = AU (left, metric).
CPHUD_TRAFFIC=$(sed -n 's/^traffic=//p' "$DIR/hicar.conf" 2>/dev/null | tail -1 | tr -d '\r ')
CPHUD_UNITS=$(sed -n 's/^units=//p' "$DIR/hicar.conf" 2>/dev/null | tail -1 | tr -d '\r ')
case "$CPHUD_TRAFFIC" in left|right) ;; *) CPHUD_TRAFFIC= ;; esac
case "$CPHUD_UNITS" in metric|imperial|uk) ;; *) CPHUD_UNITS= ;; esac
export CPHUD_TRAFFIC CPHUD_UNITS
[ -n "$CPHUD_TRAFFIC$CPHUD_UNITS" ] && note "region: traffic=${CPHUD_TRAFFIC:-left} units=${CPHUD_UNITS:-metric}"

phone() {   # a Huawei / Honor phone on USB
    for v in "$SYSFS"/*/idVendor; do
        [ -r "$v" ] || continue
        case "$(cat "$v" 2>/dev/null)" in 12d1|339b) return 0 ;; esac
    done
    return 1
}
media_levels() {
    # Read the two ALSA input trims. They are distinct from the CMU's volume dial.
    mixer=${HICARD_AMIXER:-/usr/bin/amixer}
    [ -x "$mixer" ] || return 0
    for control in entertainmentMuxMlIn carplayMuxCarPlayIn; do
        values=$("$mixer" -c 0 cget "name=$control" 2>/dev/null | sed -n 's/^ *: values=//p')
        note "media trim $1 $control=${values:-unavailable}"
    done
}
# 14.21: sample from the supervisor so a stalled probe still leaves evidence.
# CPU percentages are shares of total machine capacity. Keep per-PID baselines
# in RAM so a newly started viewer cannot inherit another player's CPU time.
perf_start() {
    perf_state=$TMPD/.perf-ticks
    perf_csv=$TMPD/perf.csv
    perf_head=uptime_s,session_s,cores,cpu_pct,iowait_pct,probe_pct,players_pct,probe_rss_kib,players_rss_kib,players,mem_total_kib,free_kib,available_kib,buffers_kib,cached_kib,swap_free_kib,load1,probe_pid
    rm -f "$perf_state" "$TMPD/perf-prior.csv"
    echo "$perf_head" > "$perf_csv"
    perf_sample
}
perf_sample() {
    # Two half-hour files. Reuse the existing flash snapshot cadence.
    if [ "$elapsed" -gt 0 ] && [ $((elapsed % 1800)) -eq 0 ]; then
        mv -f "$perf_csv" "$TMPD/perf-prior.csv"
        echo "$perf_head" > "$perf_csv"
    fi
    views=$(pidof hicar-view 2>/dev/null) || views=
    set --
    [ -n "$views" ] || set -- /proc/[0-9]*/stat
    awk -v state="$perf_state" -v probe="$pid" -v sec="$elapsed" -v views="$views" '
    function pct(x) { if (dt<=0 || x<0) return -1; return int(1000*x/dt+0.5)/10 }
    function sample(id,group,    path,line,a,k,t,delta) {
        path="/proc/" id "/stat"
        if ((getline line < path)<=0) return
        close(path)
        sub(/^.*\) /,"",line)
        split(line,a," ")
        k=id ":" a[20]
        t=a[12]+a[13]
        printf "%s %.0f\n",k,t >> state
        if (k in old) {
            delta=t-old[k]
            if (delta>=0) { ticks[group]+=delta; known[group]++ }
        }
        count[group]++
        path="/proc/" id "/status"
        while ((getline line < path)>0) {
            if (line ~ /^VmRSS:/) { split(line,a," "); rss[group]+=a[2]; break }
        }
        close(path)
    }
    BEGIN {
        if ((getline < state)>0) {
            last=$1; lastidle=$2; lastwait=$3
            while ((getline < state)>0) old[$1]=$2
        }
        close(state)
        if ((getline < "/proc/uptime")<=0) exit 1
        up=$1
        if ((getline < "/proc/loadavg")<=0) exit 1
        load=$1
        if ((getline < "/proc/stat")<=0 || $1!="cpu") exit 1
        for (j=2;j<=9;j++) total+=$j
        idle=$5; io=$6
        while ((getline < "/proc/stat")>0 && $1 ~ /^cpu[0-9]+$/) cores++
        dt=total-last
        if (!last) dt=0
        printf "%.0f %.0f %.0f\n",total,idle,io > state
        close(state)
        sample(probe,1)
        n=split(views,ids," ")
        for (j=1;j<=n;j++) if (ids[j] ~ /^[0-9]+$/) sample(ids[j],2)
        for (j=1;j<ARGC;j++) {
            path=ARGV[j]
            if ((getline line < path)>0 && line ~ /^[0-9]+ \(hicar-view\) /) {
                split(line,fields," ")
                sample(fields[1],2)
            }
            close(path)
        }
        while ((getline < "/proc/meminfo")>0) mem[$1]=$2
        avail=("MemAvailable:" in mem) ? mem["MemAvailable:"] : -1
        OFS=","
        print up,sec,cores+0,pct(dt-idle+lastidle-io+lastwait),pct(io-lastwait), \
            (known[1] ? pct(ticks[1]) : -1),(known[2] ? pct(ticks[2]) : -1), \
            rss[1]+0,rss[2]+0,count[2]+0,mem["MemTotal:"]+0,mem["MemFree:"]+0,avail, \
            mem["Buffers:"]+0,mem["Cached:"]+0,mem["SwapFree:"]+0,load,probe
        exit
    }' "$@" >> "$perf_csv" || { [ "$elapsed" -gt 5 ] || note "performance sample unavailable"; }
}
session_note() {   # session_note <HiCar|CarLife> <seconds> [<result>]: session.txt; no result = still running
    s=ok
    [ -n "${3:-}" ] || s=running
    case "${3:-}" in *VIDEO_OK*) ;; ?*) [ "$2" -ge 180 ] || s=short ;; esac
    echo "$s $1 $2 s, $(date 2>/dev/null), uptime $(cut -d' ' -f1 "$UPTIME" 2>/dev/null) s${3:+: $3}" > "$TMPD/session.txt"
}
keep_logs() {   # changed RAM logs -> $KEEP (whole-file swap), then sync
    mkdir -p "$KEEP" 2>/dev/null || return 0
    k=0
    for f in session.txt probe.log result.txt hicard.log view.log audio-play.log audio-play.log.nav audio-play.log.voice mic.log carlife.log perf.csv perf-prior.csv; do
        [ -f "$TMPD/$f" ] || continue
        cmp -s "$TMPD/$f" "$KEEP/$f" 2>/dev/null && continue
        cp "$TMPD/$f" "$KEEP/$f.new" 2>/dev/null && mv -f "$KEEP/$f.new" "$KEEP/$f" && k=$((k + 1))
    done
    [ "$k" -gt 0 ] && sync
    return 0
}
keep_sfx() { case "$1" in 0) ;; 1) echo .prev ;; *) echo ".prev$1" ;; esac; }   # 0 = the newest kept session
keep_list() {   # keep_list <n>: the files of the session n back
    for f in "$KEEP"/*"$(keep_sfx "$1")"; do
        [ -f "$f" ] || continue
        [ "$1" -gt 0 ] || case "$f" in *.prev|*.prev[0-9]|*.new) continue ;; esac
        echo "$f"
    done
}
keep_move() {   # keep_move <n> <m>: session n becomes session m
    a=$(keep_sfx "$1"); b=$(keep_sfx "$2")
    keep_list "$1" | while read -r f; do mv -f "$f" "${f%"$a"}$b"; done
}
keep_top() {   # how many sessions back the oldest kept one is
    t=9
    while [ "$t" -gt 0 ] && [ -z "$(keep_list "$t")" ]; do t=$((t - 1)); done
    echo "$t"
}
keep_drop() {   # one session less: the oldest short one, else the oldest
    top=$(keep_top); v=$top; g=$top
    while [ "$g" -gt 0 ]; do
        case "$(cat "$KEEP/session.txt$(keep_sfx "$g")" 2>/dev/null)" in short*) v=$g; break ;; esac
        g=$((g - 1))
    done
    keep_list "$v" | while read -r f; do rm -f "$f"; done
    while [ "$v" -lt "$top" ]; do keep_move $((v + 1)) "$v"; v=$((v + 1)); done
}
keep_start() {   # a new session: every kept one moves one back
    rm -f "$TMPD/session.txt"
    [ -d "$KEEP" ] && [ -n "$(keep_list 0)" ] || return 0
    while [ "$(keep_top)" -ge $((${KEEP_N:-5} - 1)) ] && [ "$(keep_top)" -gt 0 ]; do keep_drop; done
    g=$(keep_top)
    while [ "$g" -ge 0 ]; do keep_move "$g" $((g + 1)); g=$((g - 1)); done
    while [ "$(keep_top)" -gt 1 ] && [ "$(ls -l "$KEEP" | awk '{ s += $5 } END { print int(s / 1024) }')" -gt "${KEEP_KB:-8192}" ]; do keep_drop; done
    return 0
}
probe_stick() {   # a HiCar probe stick is in: it runs its own tests
    for d in $STICKS; do [ -r "$d/cphud-hicar-probe/TRIAL" ] && return 0; done
    return 1
}
carlife_phone() {   # 14.14: the USB port of a phone chosen for CarLife (sysfs name such as 1-1.1)
    [ -n "$CL_VIDS" ] || return 1
    for v in "$SYSFS"/*/idVendor; do
        [ -r "$v" ] || continue
        d=${v%/idVendor}; d=${d##*/}
        case "$d" in *:*|usb*) continue ;; esac
        case " $CL_VIDS " in *" $(cat "$v" 2>/dev/null) "*) echo "$d"; return 0 ;; esac
    done
    return 1
}
carlife_there() { [ -r "$SYSFS/$1/idVendor" ]; }   # the same port still has a device (normal or accessory mode)
carlife_session() {   # 14.14: one carlife-probe run for the phone at port $1
    # 14.15.1: car run 040 lost the 235 s session's log to the next start (each start moved it aside):
    # sessions now follow one another in carlife.log; carlife.1.log only once it passes 512 KB
    [ "$(wc -c < "$TMPD/carlife.log" 2>/dev/null || echo 0)" -gt 524288 ] && mv -f "$TMPD/carlife.log" "$TMPD/carlife.1.log"
    echo "=== $(cut -d' ' -f1 /proc/uptime 2>/dev/null) s: session for the phone at $1" >> "$TMPD/carlife.log"
    keep_start
    note "CarLife phone at $1 ($(cat "$SYSFS/$1/idVendor" 2>/dev/null)): carlife-probe starts"
    "$DIR/carlife-probe" --usb "$1" --seconds 0 --idle-timeout 15 --button-port 2952 --hud \
        --viewer "$DIR/hicar-view" --input /dev/input/filtered-keyboard0 --volume-popup \
        --music-player "$DIR/hicar-view" --prompt-player "$DIR/hicar-view" --mic-device mic \
        ${HICARD_CARLIFE_EXTRA:-} > /dev/null 2>> "$TMPD/carlife.log" &
    pid=$!
    i=0; elapsed=0
    while kill -0 "$pid" 2>/dev/null; do
        sleep 1; i=$((i + 1)); elapsed=$((elapsed + 1))
        [ "$i" -ge "$KEEP_EVERY" ] && {
            i=0
            # the log is in RAM: start over at 1 MB (the probe appends, so truncating is safe)
            [ "$(wc -c < "$TMPD/carlife.log" 2>/dev/null || echo 0)" -gt 1048576 ] && cp -f "$TMPD/carlife.log" "$TMPD/carlife.1.log" && : > "$TMPD/carlife.log"
            session_note CarLife "$elapsed"; keep_logs
        }
    done
    wait "$pid"; rc=$?
    r=$(grep '^RESULT ' "$TMPD/carlife.log" 2>/dev/null | tail -1 | cut -c1-160)
    note "carlife-probe ended ($rc) after ${elapsed} s: $r"
    session_note CarLife "$elapsed" "${r:-exit $rc}"; keep_logs
    [ "$elapsed" -ge 60 ] && cl_tries=0   # a real session, not a failed start
    return 0
}

# 14.17: the phone shows "allow navigation data" only for a model in its list, and the model it checks
# is carInfo's (model=), not the handshake's (APK 14.2.0.400: CAR_MODE_ID = discovery module + sub id).
# A new model is a new car to the phone (connect prompt, PIN). fallback_model= (+ fallback_auth_model=)
# is the identity the phone already trusts: a run with model= that does not end VIDEO_OK makes the
# rest of that plug-in use it (a copy of hicar.conf in RAM with the two keys appended; later keys win).
# Unplug and plug in again to try model= once more.
conf_val() { sed -n "s/^$1=//p" "$DIR/hicar.conf" 2>/dev/null | tail -1 | tr -d '\r '; }
MODEL=$(conf_val model); FB_MODEL=$(conf_val fallback_model); FB_AUTH=$(conf_val fallback_auth_model)
[ "$FB_MODEL" = "$MODEL" ] && FB_MODEL=
fb=
if [ -n "$FB_MODEL" ]; then
    note "identity: model $MODEL, fallback model $FB_MODEL (handshake ${FB_AUTH:-$FB_MODEL}) after a run that does not reach the projection"
    # the pairing record before the first pairing with the new model, kept once
    [ -f "$DIR/state/hichain.dat" ] && [ ! -e "$DIR/state/hichain.dat.before-$MODEL" ] && \
        cp "$DIR/state/hichain.dat" "$DIR/state/hichain.dat.before-$MODEL" 2>/dev/null && sync
fi

n=0; said_stick=; cl_port=; cl_tries=0
while :; do
    if [ "$loops" -gt 0 ]; then n=$((n + 1)); [ "$n" -gt "$loops" ] && break; fi
    if probe_stick || [ -d /tmp/cphud-hicar-probe ] || [ -d "$PARKED" ]; then
        if [ -z "$said_stick" ]; then
            if [ -d "$PARKED" ]; then note "parked CarLife present: standing by"; else note "HiCar probe stick present: standing by"; fi
        fi
        said_stick=1
        sleep 5; continue
    fi
    said_stick=
    # 14.14: the CarLife phone is gone: give the port back to the stock Android Auto
    if [ -n "$cl_port" ] && ! carlife_there "$cl_port"; then
        rm -f "$CLAIM"; note "CarLife phone at $cl_port unplugged"; cl_port=; cl_tries=0
    fi
    if ! phone; then
        [ -n "$fb" ] && { note "phone unplugged: model $MODEL again next time"; fb=; }
        [ -n "$cl_port" ] || { cl_port=$(carlife_phone) || cl_port=; }
        if [ -n "$cl_port" ] && [ "$cl_tries" -lt "$CARLIFE_TRIES" ]; then
            : > "$CLAIM"   # before the phone goes to accessory mode: the stock AA must not take it
            cl_tries=$((cl_tries + 1))
            carlife_session "$cl_port"
            [ "$cl_tries" -ge "$CARLIFE_TRIES" ] && note "CarLife: $CARLIFE_TRIES short sessions: waiting for the phone to be unplugged"
            i=0
            while [ $i -lt "$PAUSE" ] && carlife_there "$cl_port"; do sleep 1; i=$((i + 1)); done
            continue
        fi
        sleep 2; continue
    fi
    [ -f "$TMPD/probe.log" ] && mv -f "$TMPD/probe.log" "$TMPD/probe.1.log"
    rm -f "$TMPD/result.txt" "$TMPD/audio-play.log.nav" "$TMPD/audio-play.log.voice"
    keep_start
    media_levels before
    conf=$DIR/hicar.conf
    if [ -n "$fb" ]; then
        conf=$TMPD/hicar-fallback.conf
        { cat "$DIR/hicar.conf"; echo; echo "model=$FB_MODEL"; echo "auth_model=$FB_AUTH"; } > "$conf"
        note "phone present: hicar-probe starts with the fallback model $FB_MODEL"
    else
        note "phone present: hicar-probe starts"
    fi
    "$DIR/hicar-probe" --conf "$conf" --log "$TMPD/probe.log" --result "$TMPD/result.txt" \
        --say "$DIR/say.sh" --state "$DIR/state/hichain.dat" --view "$DIR/hicar-view" \
        --view-log "$TMPD/view.log" --audio-log "$TMPD/audio-play.log" --mic-log "$TMPD/mic.log" \
        ${HICARD_EXTRA:-} > /dev/null 2>&1 &
    pid=$!
    i=0; elapsed=0
    perf_start
    while kill -0 "$pid" 2>/dev/null; do   # 14.3: the logs to flash every KEEP_EVERY s
        sleep 1; i=$((i + 1))
        elapsed=$((elapsed + 1))
        case "$elapsed" in 15|45|90) media_levels "${elapsed}s" ;; esac
        [ $((elapsed % 5)) -ne 0 ] || perf_sample
        [ "$i" -ge "$KEEP_EVERY" ] && { i=0; session_note HiCar "$elapsed"; keep_logs; }
    done
    wait "$pid"; rc=$?
    r=$(head -1 "$TMPD/result.txt" 2>/dev/null | cut -c1-160)
    note "hicar-probe ended ($rc): $r"
    session_note HiCar "$elapsed" "${r:-exit $rc}"
    if [ -n "$FB_MODEL" ] && [ -z "$fb" ] && [ "$(head -1 "$TMPD/result.txt" 2>/dev/null | cut -d' ' -f1)" != VIDEO_OK ]; then
        fb=1; note "model $MODEL did not reach the projection: model $FB_MODEL until the phone is unplugged"
    fi
    keep_logs
    # a phone still there (HiCar closed on the phone, a refused session): try again after a pause
    i=0
    while [ $i -lt "$PAUSE" ] && phone; do sleep 1; i=$((i + 1)); done
done
note "hicard stop"
exit 0
