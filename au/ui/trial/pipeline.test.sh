#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Offline test of the gauge trial's data path: dbus.awk turns dbus-monitor output and the SMDB
# sample file into www/live.json. Run with the host awk, or with the unit's BusyBox awk:
#   sh au/ui/trial/pipeline.test.sh
#   AWK="qemu-arm -L ~/m3-toolchain/arm-cortexa9_neon-linux-gnueabi/sysroot ~/cmu-bb/bin/busybox awk" sh au/ui/trial/pipeline.test.sh
# Takes about 20 s (freshness limits are in whole seconds).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
AWK=${AWK:-awk}
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
pass=0; fail=0
expect() {  # expect <shell test> <description>
    if eval "$1"; then pass=$((pass + 1)); echo "  ok   $2"; else fail=$((fail + 1)); echo "  FAIL $2"; echo "       live.json: $(cat "$W/www/live.json" 2>/dev/null)"; fi
}
speed() { printf 'signal sender=:1.32 -> dest=(null destination) serial=1 path=/com/jci/vbs/bcm; interface=com.jci.vbs.bcm; member=CarSpeedResp\n   uint32 %s\n' "$1"; }
rpm() { printf 'signal sender=:1.16 -> dest=(null destination) serial=2 path=/com/jci/vbs/vdt; interface=com.jci.vbs.vdt; member=EngAout_N_Actl\n   uint16 %s\n' "$1"; }
bc() {  # bc <path> <iface> <member> <type> <value>: any other broadcast
    printf 'signal sender=:1.18 -> dest=(null destination) serial=9 path=%s; interface=%s; member=%s\n   %s %s\n' "$1" "$2" "$3" "$4" "$5"
}
lon() { bc /com/jci/vbs/vdt com.jci.vbs.vdt VehLong_A_Actl uint16 "$1"; }
lat() { bc /com/jci/vbs/vdt com.jci.vbs.vdt Lateral_Acceleration uint16 "$1"; }
odo() { bc /com/jci/vbs/vdt com.jci.vbs.vdt OdoCount byte "$1"; }
other() { printf 'signal sender=:1.32 -> dest=(null destination) serial=3 path=/com/jci/vbs/bcm; interface=com.jci.vbs.bcm; member=WheelSpeedNotification\n   uint32 %s\n' "$1"; }
smdb() { printf '%s SMDB vdm_vdt_current_data available EngClnt_Te_Actl=%s TransmissionGearPosition=0 TransmChangeLeverPosition=%s\n' "$1" "$2" "$3" > "$W/smdb.new"; mv -f "$W/smdb.new" "$W/smdb"; }
run() { $AWK -v dir="$W" -f "$HERE/dbus.awk"; }
reset() { rm -rf "$W/www" "$W/smdb" "$W/heading" "$W/live.new"; mkdir -p "$W/www"; }
J=$W/www/live.json
now() { date +%s; }

echo "== empty snapshot before the first broadcast"
reset
: | run
expect 'grep -qE "^\{\"ts\":[0-9]+,\"live\":false,\"parked\":false,\"values\":\{\}\}$" "$J"' "BEGIN writes an empty, not-live snapshot"
t=$(sed 's/.*"ts":\([0-9]*\).*/\1/' "$J")
expect '[ $(( $(now) - t )) -le 1 ]' "its ts is the current time"

echo "== parked: zero speed (raw 10000) and lever P (1)"
reset; smdb 1 130 1
{ speed 10000; rpm 700; sleep 1.1; speed 10000; } | run
expect 'grep -qE "^\{\"ts\":[0-9]+,\"live\":true,\"parked\":true,\"values\":\{\"com\.jci\.vbs\.bcm\.CarSpeedResp\":10000,\"com\.jci\.vbs\.vdt\.EngAout_N_Actl\":700,\"smdb\.vdm_vdt_current_data\.EngClnt_Te_Actl\":130,\"smdb\.vdm_vdt_current_data\.TransmissionGearPosition\":0,\"smdb\.vdm_vdt_current_data\.TransmChangeLeverPosition\":1\}\}$" "$J"' "all five values, same layout as the old snapshot"
expect '[ ! -e "$W/live.new" ]' "written through a rename (no temp file left)"

echo "== moving / not in P / foreign broadcasts"
reset; smdb 1 130 1
{ speed 13968; rpm 1500; sleep 1.1; speed 13968; } | run
expect 'grep -q "\"parked\":false" "$J" && grep -q "CarSpeedResp\":13968" "$J"' "speed above zero is not parked"
expect 'grep -q "\"live\":true" "$J"' "but it is live: the gauge shows while driving"
reset; smdb 1 130 4
{ speed 10000; sleep 1.1; speed 10000; } | run
expect 'grep -q "\"parked\":false" "$J" && grep -q "\"live\":true" "$J" && grep -q "TransmChangeLeverPosition\":4" "$J"' "lever not in P: not parked, still live"
reset
{ other 10000; speed 70000; rpm abc; sleep 1.1; other 5; } | run
expect 'grep -qE "\"values\":\{\}\}$" "$J"' "other members, out-of-range and non-numeric values are ignored"

echo "== freshness"
reset; smdb 1 130 1
{ speed 10000; rpm 700; sleep 4.2; rpm 710; } | run
expect '! grep -q CarSpeedResp "$J" && grep -q "EngAout_N_Actl\":710" "$J" && grep -q "\"live\":false" "$J"' "speed older than 3 s is dropped (and the gauge is not live)"
reset; smdb 1 130 1
{ for i in 1 2 3 4 5 6 7 8 9 10; do speed 10000; sleep 1; done; } | run
expect '! grep -q "\"smdb\." "$J" && grep -q "\"parked\":false" "$J"' "an SMDB sample whose sequence stops changing ages out after 8 s"
reset; smdb 1 130 1
{ for i in 1 2 3 4 5 6 7 8 9 10; do speed 10000; [ $((i % 3)) -eq 0 ] && smdb "$i" 130 1; sleep 1; done; } | run
expect 'grep -q "\"parked\":true" "$J" && grep -q "EngClnt_Te_Actl\":130" "$J"' "an SMDB sample rewritten every 3 s with a new sequence stays fresh, even with the same values"

echo "== G-ball, trip, brake and i-stop broadcasts (2026-11-18)"
reset; smdb 1 130 4
{ speed 13000; lon 4250; lat 3700; odo 250; odo 254; odo 3; odo 40; sleep 1.1; speed 13000; } | run
expect 'grep -q "VehLong_A_Actl\":4250" "$J" && grep -q "Lateral_Acceleration\":3700" "$J"' "both accelerations reach the page"
expect 'grep -q "\"trial.OdoTotal\":46" "$J"' "OdoCount is summed across the byte wrap (250 -> 254 -> 3 -> 40 = 46 steps)"
reset; smdb 1 130 4
{ speed 10000; lon 4000; odo 10; odo 200; bc /com/jci/vbs/bcm com.jci.vbs.bcm BrakePedalDepressedStatus byte 2
  bc /com/jci/vbs/eem com.jci.vbs.eem iStpReady_Rq boolean true; bc /com/jci/vbs/vdt com.jci.vbs.vdt Total_Distance uint32 123456
  sleep 4.2; speed 10000; } | run
expect '! grep -q VehLong_A_Actl "$J"' "an acceleration older than 3 s is dropped"
expect 'grep -q "BrakePedalDepressedStatus\":2" "$J" && grep -q "iStpReady_Rq\":1" "$J" && grep -q "Total_Distance\":123456" "$J"' "brake, i-stop (boolean true = 1) and odometer are kept: broadcast on change only"
expect 'grep -q "\"trial.OdoTotal\":0" "$J"' "an OdoCount jump of 128 or more is not counted"

echo "== ring gauge fields from the same SMDB sample (2026-12-14)"
reset
printf '7 SMDB vdm_vdt_current_data available FuelGaugePosition=145 YawRate=2051 TransmissionGearPosition=4 TransmChangeLeverPosition=4 EngClnt_Te_Actl=133 DR_IntakeAirTemp=83 BrakePressure=152 Battery_StateOfCharge=139 LatitudeByGPS=56185582
' > "$W/smdb"
{ speed 13264; sleep 1.1; speed 13264; } | run
expect 'grep -q "\"smdb.vdm_vdt_current_data.EngClnt_Te_Actl\":133,\"smdb.vdm_vdt_current_data.TransmissionGearPosition\":4,\"smdb.vdm_vdt_current_data.TransmChangeLeverPosition\":4,\"smdb.vdm_vdt_current_data.DR_IntakeAirTemp\":83,\"smdb.vdm_vdt_current_data.YawRate\":2051,\"smdb.vdm_vdt_current_data.BrakePressure\":152,\"smdb.vdm_vdt_current_data.Battery_StateOfCharge\":139,\"smdb.vdm_vdt_current_data.FuelGaugePosition\":145}}" "$J"' "intake, yaw, brake pressure, battery and fuel follow the first three, in a fixed order"
expect '! grep -q Latitude "$J"' "fields not asked for (the GPS position) never reach live.json"
reset; smdb 1 130 4
{ speed 10000; sleep 1.1; speed 10000; } | run
expect '! grep -q "DR_IntakeAirTemp\|YawRate\|FuelGaugePosition" "$J" && grep -q "TransmChangeLeverPosition\":4}}" "$J"' "a sample without them leaves them out"

echo "== fuel flow, relative demand and the parking-brake lamp (2026-12-22)"
fuel() { bc /com/jci/vbs/vdt com.jci.vbs.vdt FuelPulse byte "$1"; }
epb() { bc /com/jci/vbs/vwm com.jci.vbs.vwm EPB_RedTelltale_copy byte "$1"; }
tosec() { now > "$W/sec"; while [ "$(now)" = "$(cat "$W/sec")" ]; do sleep 0.05; done; }   # start of a second
drive() {  # drive <first pulse count>: four whole seconds of 5 pulses each at 40 km/h, 1500 rpm, level
    p=$1; k=0
    while [ $k -lt 4 ]; do
        tosec; speed 14000; rpm 750; lon 4000; fuel $p; p=$(((p + 5) % 255)); k=$((k + 1))
    done
}
reset; smdb 1 130 4
{ epb 1; drive 245; } | run
expect 'grep -q "\"trial.FuelMlH\":3600[,}]" "$J"' "5 pulses a second read 3600 mL/h (0.200 mL a pulse), across the count's wrap at 255"
expect 'grep -qE "\"trial.DemandPct\":(3[0-9]|4[0-9])[,}]" "$J"' "relative demand is given while moving (0.2 pulses a turn)"
expect 'grep -q "EPB_RedTelltale_copy\":1" "$J"' "the parking-brake lamp is kept: broadcast on change only"
reset; smdb 1 130 4
{ tosec; speed 10000; rpm 350; } | run
expect '! grep -q "FuelMlH\|DemandPct\|EPB_Red" "$J"' "none of the three without their broadcasts"

echo "== at most two writes a second"
reset; mkdir -p "$W/bin"
printf '#!/bin/sh
echo mv >> "%s/mv.log"
exec /bin/mv "$@"
' "$W" > "$W/bin/mv"; chmod +x "$W/bin/mv"
rm -f "$W/mv.log"
{ i=0; while [ $i -lt 50 ]; do speed 10000; rpm 700; i=$((i + 1)); done; sleep 1.1; speed 10000; } | PATH="$W/bin:$PATH" run
n=$(wc -l < "$W/mv.log")
expect '[ "$n" -ge 3 ] && [ "$n" -le 6 ]' "100 broadcasts in about 1 s cost $n renames (start-up one included; at most 2 a second)"
expect 'grep -q "EngAout_N_Actl\":700" "$J"' "the snapshot after the burst has the latest values"

echo "== heading (2026-12-24): start.sh's GetPosition loop -> heading file -> live.json"
heading() { printf '%s %s\n' "$1" "$2" > "$W/heading.new"; mv -f "$W/heading.new" "$W/heading"; }
reset; smdb 1 130 4; heading 7 205
{ speed 10000; sleep 1.1; speed 10000; } | run
expect 'grep -q "\"trial.HeadingDeg\":205[,}]" "$J"' "a fresh heading is passed on as trial.HeadingDeg"
reset; smdb 1 130 4; heading 7 205
{ speed 10000; sleep 6.2; speed 10000; } | run
expect '! grep -q HeadingDeg "$J"' "a heading whose sequence number has not changed for over 5 s is dropped"
for bad in "7 360" "7 -5" "7 12.5" "7" "x"; do
    reset; smdb 1 130 4; printf '%s\n' "$bad" > "$W/heading"
    { speed 10000; sleep 1.1; speed 10000; } | run
    expect '! grep -q HeadingDeg "$J"' "heading file '$bad' is ignored"
done
reset; smdb 1 130 4
{ speed 10000; sleep 1.1; speed 10000; } | run
expect '! grep -q HeadingDeg "$J"' "no heading file: no heading (the page hides the arc)"
# The loop itself, cut out of start.sh, against a fake dbus-send that answers in dbus-send's format with a
# made-up position (12.3456, 65.4321): only the heading may reach the file.
loop=$(sed -n '/^# \[2026-12-24\] User: the heading arc/,/^headingloop=/p' "$HERE/start.sh" | sed '$d')
[ -n "$loop" ] || { echo "  FAIL heading loop not found in start.sh"; fail=$((fail + 1)); }
mkdir -p "$W/fake"
fake_head() {
    {
        printf '#!/bin/sh\n'
        printf '[ "$*" = "--print-reply --reply-timeout=900 --address=unix:path=/tmp/dbus_service_socket --type=method_call --dest=com.jci.lds.data /com/jci/lds/data com.jci.lds.data.GetPosition" ] || exit 1\n'
        printf 'echo "method return time=1.1 sender=:1.9 -> destination=:1.200 serial=77 reply_serial=2"\n'
        printf 'printf "   int32 1\\n   uint64 0\\n   double 12.3456\\n   double 65.4321\\n   double 41\\n   double %s\\n   double 12.5\\n   double 0\\n   double 0\\n"\n' "$1"
    } > "$W/fake/dbus-send"
    chmod +x "$W/fake/dbus-send"
}
for case in "205.4793843 205" "359.7 0" "0.2 0" "89.5 90"; do
    set -- $case; reply=$1; want=$2; fake_head "$reply"; rm -f "$W/heading"   # expect has its own $1 $2
    ( work=$W; PATH="$W/fake:$PATH"; eval "$loop"; sleep 1.5; kill $! 2>/dev/null ) > /dev/null 2>&1
    expect '[ "$(cut -d" " -f2 "$W/heading" 2>/dev/null)" = "$want" ] && ! grep -q "12\.3\|65\.4" "$W/heading"' "reply heading $reply is written as $want, and no position"
done
printf '#!/bin/sh\nexit 1\n' > "$W/fake/dbus-send"; rm -f "$W/heading"
( work=$W; PATH="$W/fake:$PATH"; eval "$loop"; sleep 1.5; kill $! 2>/dev/null ) > /dev/null 2>&1
expect '[ ! -e "$W/heading" ]' "no reply (service down): no heading file"

echo
echo "RESULT: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
