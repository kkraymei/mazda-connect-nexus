#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Full ARM probe + fake HiCar phone, isolated D-Bus and loopback. No USB.
set -eu
if [ "${1:-}" != --private ]; then
    exec dbus-run-session -- sh "$0" --private "$@"
fi
shift
here=$(cd "$(dirname "$0")" && pwd)
probe=${1:-$here/out/hicar-probe}
sim=${AASIM_ROOT:-$HOME/aa-sim/root}
export JCI_SERVICE_BUS=$DBUS_SESSION_BUS_ADDRESS
work=$(mktemp -d)
pid=
trap 'if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || true; fi; rm -rf "$work"' EXIT
export FAKE_PHONE_H264=$work/expected.h264 FAKE_PHONE_NAV=socket FAKE_PHONE_STREAM_SECONDS=12
export FAKE_PHONE_AUDIO_PORT=38204 FAKE_PHONE_CAR_MODEL=00049302 FAKE_PHONE_VERSION=14.2.0.400
export FAKE_PHONE_KEYS_OUT=$work/keys FAKE_VIEW_OUT=$work/frames
cp "$here/fake_view.sh" "$work/view"
chmod +x "$work/view"
cp "$here/nav-hud.conf" "$work/conf"
echo ip=127.123.45.123 >> "$work/conf"
set --
if [ -n "${G5_FAKE_REMOTE:-}" ]; then
    set -- -E LD_LIBRARY_PATH=/svp/lib:/lib:/usr/lib -E LD_PRELOAD="$G5_FAKE_REMOTE" -E G5_FAKE_LOG="$work/frames.g5"
fi
qemu-arm -L "$sim" "$@" "$probe" --conf "$work/conf" --no-usb --port 38200 --auth-port 38201 \
    --dmsdp-port 38202 --audio-port 38204 --wait-connect 8 --session 5 --auth-wait 4 \
    --after-auth 3 --dmsdp-wait 4 --after-dmsdp 2 --hisight-seconds 1 --hisight-wait 10 \
    --video-out "$work/video.h264" --log "$work/log" --result "$work/result" \
    --state "$work/pair.dat" --pin 868686 --view "$work/view" --view-log "$work/view.log" \
    --view-seconds 10 --keys-dev /nonexistent/knob --nav-out "$work/received" >"$work/output" 2>&1 &
pid=$!
sleep 1
python3 -B "$here/fake_phone.py" 38200 pair "$work/phone.json" hisight
wait "$pid"
pid=
grep -E '^(VIDEO_OK|VIEW_LIVE|NAV DATA)' "$work/result"
grep -q '^VIDEO_OK' "$work/result"
grep -q '^VIEW_LIVE SHOWN' "$work/result"
grep -q '^NAV DATA: model 00049302, .*10 navigation record(s)' "$work/result"
if [ -n "${G5_FAKE_REMOTE:-}" ]; then
    grep -q '^frame 02 72 5c 02 00 03$' "$work/frames.g5"
    grep -q '^frame 02 72 5e 03 00 3c 00$' "$work/frames.g5"
    test "$(grep -c '^frame 02 72 5c 02 00 00$' "$work/frames.g5")" = 2
else
    grep -q 'HUD glyph=3 dist=600 unit=1 street="To Quarry St"' "$work/log"
    test "$(grep -c 'HUD glyph=0 dist=0' "$work/log")" = 2
fi
echo 'HiCar ARM projection and HUD passed'
