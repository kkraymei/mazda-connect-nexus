#!/bin/sh
# CN tests under qemu-arm on the G5 root (called by build.sh test).
#   qemu.sh <G5 root> <out dir> <test dir>
# 1. g5hud loads the head unit's real libremote and its whole dependency chain
#    with the head unit's own glibc 2.15 and finds the four SVPRmtAdapter entries.
# 2. g5hud replay, with libremote replaced by fake_remote: frames match the golden.
# 3. The CarLife hook in a stand-in carlifeservice: the stock handler still gets
#    every turn unchanged, and the HUD frames (incl. the stale-route clear) match.
set -eu
root=$1 out=$2 tdir=$3
q=$out/qemu
libpath=/svp/lib:/usr/lib:/lib:$q
fail=0
run() { qemu-arm -L "$root" -E LD_LIBRARY_PATH="$libpath" "$@"; }
pass() { echo "ok    $1"; }
bad() { echo "FAIL  $1"; fail=$((fail + 1)); }

if run "$out/g5hud" libs > "$q/libs.out" 2>&1; then
    pass "g5hud libs: real libremote + deps load on glibc 2.15 ($(grep -c '^ok' "$q/libs.out") symbols)"
else
    bad "g5hud libs"; cat "$q/libs.out"
fi

rm -f "$q/replay.frames"
if run -E LD_PRELOAD="$q/libfake_remote.so" -E G5_FAKE_LOG="$q/replay.frames" \
       "$out/g5hud" replay "$tdir/vectors/replay.txt" > "$q/replay.out" 2>&1 &&
   diff -u "$tdir/vectors/replay.golden" "$q/replay.frames"; then
    pass "g5hud replay: $(grep -c '^frame' "$q/replay.frames") frames as expected"
else
    bad "g5hud replay"; cat "$q/replay.out"
fi

python3 "$tdir/carplay.py" > "$q/carplay.bin"
: > "$q/carplay.frames"
run -E LD_PRELOAD="$q/libfake_remote.so" -E G5_FAKE_LOG="$q/carplay.frames" \
    "$out/g5carplay" < "$q/carplay.bin"
diff -u "$tdir/vectors/carplay.golden" "$q/carplay.frames"
pass "CarPlay link, cursor, recalculation, invalid frames and arrival"

rm -f "$q/carlife.frames"
if run -E LD_PRELOAD="$out/libcphud-cn-carlife.so:$q/libfake_remote.so" -E G5_FAKE_LOG="$q/carlife.frames" \
       -E CPHUD_CARLIFE_STALE_S=1 "$q/carlife_harness" < "$tdir/vectors/carlife.txt" > "$q/carlife.out" 2>&1 &&
   grep -q '^handler wrapped' "$q/carlife.out" &&
   grep -q '^turns 5, stock calls 5, exceptions passed on 1' "$q/carlife.out" &&
   diff -u "$tdir/vectors/carlife.golden" "$q/carlife.frames"; then
    pass "CarLife hook: stock handler intact, $(grep -c '^frame' "$q/carlife.frames") frames as expected"
else
    bad "CarLife hook"; cat "$q/carlife.out"
fi

# 4. Calibration stick: sweep.txt sweeps arrows 0..15 (1 s each here), arrows.conf
#    overrides the table (Mazda LEFT -> 11), sweep.txt becomes sweep.done.
usb=$q/usb
rm -rf "$usb" "$q/sweep.frames"
mkdir -p "$usb"
echo 1 > "$usb/sweep.txt"
printf '# test override\n2 11\n' > "$usb/arrows.conf"
{
    echo "init id=0x18000"
    echo "frame 02 72 62 02 00 00"
    a=0
    while [ $a -le 15 ]; do
        printf 'frame 02 72 5c 02 00 %02x\n' $a
        d=$((a * 100))
        printf 'frame 02 72 5e 03 00 %02x %02x\n' $((d & 255)) $((d >> 8))
        a=$((a + 1))
    done
    echo "frame 02 72 5c 02 00 00"
    echo "frame 02 72 5e 03 00 00 00"
    echo "frame 02 72 5d 09 00 00 00 00 00 00 00 00 00"
    echo "frame 02 72 5c 02 00 0b"
    echo "frame 02 72 5e 03 00 64 00"
} > "$q/sweep.golden"
if printf 'sleep 19000\n1 7 100 x\n' |
   run -E LD_PRELOAD="$out/libcphud-cn-carlife.so:$q/libfake_remote.so" -E G5_FAKE_LOG="$q/sweep.frames" \
       -E CPHUD_HOOK_COMM=carlife_harness -E CPHUD_USB_DIR="$usb" "$q/carlife_harness" > "$q/sweep.out" 2>&1 &&
   diff -u "$q/sweep.golden" "$q/sweep.frames" && [ -f "$usb/sweep.done" ] && [ ! -f "$usb/sweep.txt" ]; then
    pass "calibration stick: sweep 0..15, arrows.conf override, sweep.txt -> sweep.done"
else
    bad "calibration stick"; cat "$q/sweep.out"; ls "$usb"
fi

# A live turn preempts the sweep, including its final clear. Leave the stick pending.
mv "$usb/sweep.done" "$usb/sweep.txt"
rm -f "$q/interrupt.frames"
if printf 'sleep 500\n1 7 524 x\nsleep 1800\n' |
   run -E LD_PRELOAD="$out/libcphud-cn-carlife.so:$q/libfake_remote.so" -E G5_FAKE_LOG="$q/interrupt.frames" \
       -E CPHUD_HOOK_COMM=carlife_harness -E CPHUD_USB_DIR="$usb" "$q/carlife_harness" > "$q/interrupt.out" 2>&1 &&
   grep -q '^turns 1, stock calls 1' "$q/interrupt.out" &&
   [ "$(tail -n 1 "$q/interrupt.frames")" = "frame 02 72 5e 03 00 f4 01" ] &&
   [ -f "$usb/sweep.txt" ]; then
    pass "navigation preempts calibration and keeps its rounded distance"
else
    bad "navigation during calibration"; cat "$q/interrupt.frames"
fi

# Without the hook the harness must see its own handler (the test is not vacuous).
if run "$q/carlife_harness" < /dev/null | grep -q '^handler stock'; then
    pass "harness without hook keeps the stock handler"
else
    bad "harness without hook"
fi

[ "$fail" -eq 0 ] && echo "qemu tests passed" || { echo "$fail qemu test(s) failed"; exit 1; }
