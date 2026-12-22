#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Offline test of the probe stick scripts (au/usb/hicar-probe) with the host
# build of hicar-probe in --no-usb mode and a fake jci-dialog.
#   sh au/hicar/stick.test.sh <probe binary>
set -u
PROBE=$1
SH=${SH:-sh}   # e.g. SH="qemu-arm -L ~/aa-sim/root ~/aa-sim/root/bin/busybox sh"
HERE=$(cd "$(dirname "$0")" && pwd)
# The wired probe stick is a devkit tool (devkit/au/usb/hicar-probe); skipped in a product-only checkout.
SRC=$HERE/../../../devkit/au/usb/hicar-probe
[ -f "$SRC/start.sh" ] || { echo "stick test: skipped (no devkit/au/usb/hicar-probe)"; exit 0; }
WORK=$(mktemp -d)
trap 'if [ -n "${KEEP_WORK:-}" ]; then echo "work folder kept: $WORK"; else rm -rf "$WORK"; fi' EXIT   # KEEP_WORK=1: look at it
PASS=0; FAIL=0
ok()  { PASS=$((PASS + 1)); echo "  ok   $*"; }
bad() { FAIL=$((FAIL + 1)); echo "  FAIL $*"; }
expect() { if eval "$1"; then ok "$2"; else bad "$2"; fi; }

S=$WORK/stick; P=$S/cphud-hicar-probe; mkdir -p "$P"
cp "$SRC/start.sh" "$SRC/say.sh" "$P/"; cp "$HERE/../usb/cphud-hicar/hicar-base.conf" "$P/hicar.conf"; echo 60 > "$P/start_delay"; echo test > "$P/TRIAL"
printf '#!/bin/sh\nfor a; do case "$a" in --text=*) printf "%%s\\n" "${a#--text=}" >> %s/said ;; esac; done\nexit 0\n' "$WORK" > "$WORK/dlg"
chmod +x "$WORK/dlg"
echo "30.5 10.0" > "$WORK/uptime"
PORT=$((43000 + $$ % 1000))
echo "stick scripts"
HICAR_TEST=1 HICAR_DLG=$WORK/dlg HICAR_UPTIME=$WORK/uptime HICAR_PROBE=$PROBE HICAR_LOCK=$WORK/lock \
    HICAR_PROBE_EXTRA="--no-usb --port $PORT --wait-connect 1" $SH "$P/start.sh"
rc=$?
run=$(ls -d "$P"/logs/001_* 2>/dev/null)
expect "[ $rc -eq 0 ]" "start.sh exits 0"
expect "[ -n '$run' ]" "first run folder is 001_<date>"
expect "grep -q 'CarPlay box: WIRED' '$WORK/said' && [ \$(grep -c 'WIRED' '$WORK/said') -eq 1 ]" "one note with the steps (English: no font shim)"
expect "[ \$(grep -c . '$WORK/said') -eq 2 ]" "only two notes: the steps and the result"
expect "[ \"\$(cut -d' ' -f1 '$run/result.txt')\" = NO_CONNECT ]" "result.txt written"
expect "grep -q 'USB network up, phone did not connect' '$WORK/said' && grep -q 'You can remove the stick' '$WORK/said'" "result shown on the display"
expect "grep -q 'dialog notes: English' '$run/before.txt'" "the log says which language the notes used"
expect "[ -s '$run/before.txt' ] && [ -s '$run/after.txt' ] && [ -s '$run/carinfo.bin' ]" "diagnostics and carInfo saved"
expect "[ \$(wc -c < '$run/carinfo.bin') -eq 91 ]" "carinfo.bin is 91 bytes"
expect "grep -q 'model 00048000 (handshake 0004CC06) bt 06:C4:4D:41:5A:01 ip 192.168.66.150 port $PORT' '$run/probe.log'" "hicar.conf read, command-line port wins"
expect "[ ! -d '$WORK/lock' ]" "lock released"

HICAR_TEST=1 HICAR_DLG=$WORK/dlg HICAR_UPTIME=$WORK/uptime HICAR_PROBE=$PROBE HICAR_LOCK=$WORK/lock \
    HICAR_PROBE_EXTRA="--no-usb --port $((PORT + 1)) --wait-connect 1" $SH "$P/start.sh"
expect "ls -d '$P'/logs/002_* > /dev/null 2>&1" "second run gets 002_"

mkdir "$WORK/lock"
HICAR_TEST=1 HICAR_DLG=$WORK/dlg HICAR_UPTIME=$WORK/uptime HICAR_PROBE=$PROBE HICAR_LOCK=$WORK/lock $SH "$P/start.sh"
expect "! ls -d '$P'/logs/003_* > /dev/null 2>&1" "a second trigger while one runs does nothing"
rmdir "$WORK/lock"

# The stick's own copy (no exec bit on FAT) is copied to the lock folder in RAM and run there.
cp "$PROBE" "$P/hicar-probe"; chmod 644 "$P/hicar-probe"
HICAR_TEST=1 HICAR_DLG=$WORK/dlg HICAR_UPTIME=$WORK/uptime HICAR_LOCK=$WORK/lock \
    HICAR_PROBE_EXTRA="--no-usb --port $((PORT + 2)) --wait-connect 1" $SH "$P/start.sh"; rc=$?
expect "[ $rc -eq 0 ] && [ \"\$(cut -d' ' -f1 \"\$(ls -d '$P'/logs/003_*)/result.txt\")\" = NO_CONNECT ]" "non-executable stick copy runs from RAM"
expect "[ ! -e '$WORK/lock' ]" "RAM copy and lock removed afterwards"
printf 'not a program\n' > "$P/hicar-probe"
HICAR_TEST=1 HICAR_DLG=$WORK/dlg HICAR_UPTIME=$WORK/uptime HICAR_LOCK=$WORK/lock $SH "$P/start.sh"; rc=$?
expect "[ $rc -eq 1 ] && grep -q 'probe program does not run' '$WORK/said' && ! ls -d '$P'/logs/004_* > /dev/null 2>&1" "broken binary: error note, no run folder"

# Chinese notes when the font shim is usable (preset here; start.sh self-tests it on the car).
: > "$WORK/said"
HICAR_TEST=1 HICAR_DLG=$WORK/dlg HICAR_UPTIME=$WORK/uptime HICAR_PROBE=$PROBE HICAR_LOCK=$WORK/lock HICAR_DLGFONT=/dev/null     HICAR_PROBE_EXTRA="--no-usb --port $((PORT + 3)) --wait-connect 1" $SH "$P/start.sh" 2>/dev/null
expect "grep -q '插入华为手机' '$WORK/said' && grep -q '测试结束，可以拔出 U 盘' '$WORK/said' && ! grep -q 'WIRED' '$WORK/said'" "Chinese steps and result with the font shim"

# Probe 8: a full pairing through start.sh against the fake phone; the record lands on the stick.
: > "$WORK/said"
cp "$HERE/vectors/view-test.hvf" "$P/view-test.hvf"; cp "$HERE/fake_view.sh" "$WORK/fake-view"; chmod +x "$WORK/fake-view"
# (11) the knob, pressed once, as recorded key events in this build's struct input_event layout
case $PROBE in *qemu*) KNOB_FMT='<iiHHi' ;; *) KNOB_FMT='@llHHi' ;; esac
python3 -c "import struct,sys; open(sys.argv[1],'wb').write(struct.pack(sys.argv[2],0,0,1,28,1)+struct.pack(sys.argv[2],0,0,1,28,0))" "$WORK/knob.ev" "$KNOB_FMT"
( sleep 1; FAKE_PHONE_H264="$WORK/expected.h264" FAKE_PHONE_STREAM_SECONDS=3 FAKE_PHONE_CAR_MODEL=0004CC06 FAKE_PHONE_AAC="$WORK/expected.aac" FAKE_PHONE_VERSION=14.2.0.400 \
    FAKE_PHONE_KEYS_OUT="$WORK/keys.txt" FAKE_PHONE_AUDIO_LATE=2.5 FAKE_PHONE_AUDIO_LATE_OUT="$WORK/expected-play.bin" \
    python3 "$HERE/fake_phone.py" $((PORT + 4)) pair "$WORK/phone.json" hisight > "$WORK/phone.out" 2>&1 ) &
HICAR_TEST=1 HICAR_DLG=$WORK/dlg HICAR_UPTIME=$WORK/uptime HICAR_PROBE=$PROBE HICAR_LOCK=$WORK/lock HICAR_VIEW=$WORK/fake-view FAKE_AUDIO_OUT=$WORK/play-in.bin \
    HICAR_PROBE_EXTRA="--no-usb --audio-port $((PORT + 8)) --view-seconds 1 --port $((PORT + 4)) --auth-port $((PORT + 5)) --dmsdp-port $((PORT + 6)) --wait-connect 8 --after-auth 1 --after-dmsdp 1 --hisight-seconds 1 --pin 024680 --keys-dev $WORK/knob.ev" \
    $SH "$P/start.sh"
wait
run=$(ls -d "$P"/logs/* | tail -2 | head -1); run2=$(ls -d "$P"/logs/* | tail -1)
expect "[ \"\$(head -1 '$run/result.txt' | cut -d' ' -f1)\" = VIDEO_OK ] && grep -q 'fake phone pair: ok' '$WORK/phone.out'" "pairing + DMSDP + HiSight through start.sh: VIDEO_OK"
expect "[ -s '$run/video.h264' ] && python3 -c \"import sys; sys.exit(not open('$WORK/expected.h264','rb').read().startswith(open('$run/video.h264','rb').read()))\"" "the projection video recorded to the run folder"
expect "grep -q '^VIEW_FILE SKIPPED (exit -)' '$run/result.txt' && [ ! -e '$run/view-file.log' ] && ! grep -q 'Display test' '$WORK/said'" "(12.1) view_test=0: no colour bars, no note about them"
expect "grep -q 'recording on through the live view' '$run/probe.log'" "(12.1) record_live=1: video.h264 goes on through the live view"
expect "grep -q '^VIEW_LIVE SHOWN' '$run/result.txt' && [ -s '$run/view-live.log' ]" "stage 3: live view after the recording"
expect "grep -q '^AUDIO RECEIVED: 1 trigger(s), SETUP UDP 1/1 accepted' '$run/result.txt' && cmp -s '$run/audio.aac' '$WORK/expected.aac'" "stage 4: audio over UDP, music recorded to the run folder"
expect "grep -q 'Live view played' '$WORK/said' && grep -q 'Phone audio received' '$WORK/said'" "every stage on the display"
expect "grep -q '^seed ' '$P/state/hichain.dat' && grep -q '^peer ' '$P/state/hichain.dat'" "pairing record written to the stick's state folder"
w1=$(grep -c '^== ' "$run/watch.txt" 2>/dev/null); sleep 1.5; w2=$(grep -c '^== ' "$run/watch.txt" 2>/dev/null)
expect "[ \"${w1:-0}\" -ge 2 ] && [ \"$w1\" = \"$w2\" ] && [ ! -d '$WORK/lock' ]" "watch.txt written once a second during the run, stopped at the end (${w1:-0} lines)"
expect "grep -q 'PIN 024680' '$WORK/said' && grep -q 'OK: projection video received and recorded' '$WORK/said'" "PIN and result shown on the display"
expect "grep -q '^KEYS SENT: 2 knob event(s), 2 key(s) sent' '$run/result.txt' && [ \"\$(tr '\n' '|' < '$WORK/keys.txt')\" = 'down 23|up 23|' ] && grep -q 'Knob: 2 key(s) sent to the phone' '$WORK/said'" "(11) knob press reached the phone (hicar.conf keys=1), shown in the result note"
expect "grep -q '^PLAY PLAYED: 30 AAC frame(s) and 0 PCM chunk(s) to 1 player(s)' '$run/result.txt' && cmp -s '$WORK/play-in.bin' '$WORK/expected-play.bin' && grep -q 'args: --audio entertainmentMl --am-stream MLENT --seconds 6 --log' '$run/audio-play.log' && grep -q 'Sound sent to the speakers' '$WORK/said'" "(12, 12.2) the music during the live view went to the player (hicar.conf audio_codecs=aac,pcm: AAC first; MLENT, entertainmentMl first), shown in the result note"
expect "grep -q 'played during the live view: MLENT + entertainmentMl, USB + entertainmentUsb; codecs AAC' '$run/probe.log' && [ \$(ls '$run'/audio-*.aac 2>/dev/null | wc -l) -ge 2 ]" "(12.2, 12.3) both outputs read from hicar.conf, AAC only; every stream recorded on its own"
expect "[ -s '$run/load.txt' ] && grep -q ' load ' '$run/load.txt' && [ -s '$run/plugins.txt' ]" "(12.2) load.txt every 5 s, the plugin list in the first round"
expect "grep -q '^Round 1: OK: projection video received' '$WORK/said' && grep -q '^Round 2 (reconnect): connecting again' '$WORK/said' && grep -q 'start.sh: round 1 of 2 done (VIDEO_OK), round 2 next' '$run/probe.log'" "(12.2, 12.3) round 1 note, then round 2 at once, without waiting for an unplug"
expect "[ '$run2' != '$run' ] && [ -s '$run2/result.txt' ] && grep -q 'round 2 of 2' '$run2/before.txt' && [ ! -e '$run2/plugins.txt' ] && grep -q 'Done. You can remove the stick' '$WORK/said'" "(12.2) round 2 in its own run folder ($(head -1 "$run2/result.txt" 2>/dev/null | cut -c1-40)), then done"

mkdir "$S/cphud-au"
HICAR_TEST=1 HICAR_DLG=$WORK/dlg HICAR_UPTIME=$WORK/uptime HICAR_PROBE=$PROBE HICAR_LOCK=$WORK/lock $SH "$P/start.sh"; rc=$?
expect "[ $rc -eq 1 ] && ! ls -d '$P'/logs/007_* > /dev/null 2>&1" "refuses to run on a HUD stick"

echo "stick tests: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
