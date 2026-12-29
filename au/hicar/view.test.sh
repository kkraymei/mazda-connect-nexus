#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# hicar-view (ARM) under qemu with the unit's rootfs. qemu has no VPU and the unit's VPU / v4l
# plugins hang looking for it, so only the core and app plugins are offered: the viewer must load
# the unit's own GStreamer, fail cleanly without vpudec (exit 2), and with identity / fakesink in
# their place push the test clip at its frame rate, stop after --seconds, and take stdin that ends
# in the middle of an access unit.
#   sh au/hicar/view.test.sh   (after build.sh arm)
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
R=${AASIM_ROOT:-$HOME/aa-sim/root}
VIEW=$HERE/out/hicar-view
CLIP=$HERE/vectors/view-test.hvf
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
PASS=0; FAIL=0
expect() { if eval "$1"; then PASS=$((PASS + 1)); echo "  ok   $2"; else FAIL=$((FAIL + 1)); echo "  FAIL $2"; fi; }
mkdir -p "$WORK/plugins"
cp "$R/usr/lib/gstreamer-0.10/libgstcoreelements.so" "$R/usr/lib/gstreamer-0.10/libgstapp.so" "$R/usr/lib/gstreamer-0.10/libgstaudioparsers.so" \
    "$R/usr/lib/gstreamer-0.10/libgstaudioconvert.so" "$R/usr/lib/gstreamer-0.10/libgstaudioresample.so" "$WORK/plugins/"
run() { timeout 60 qemu-arm -L "$R" -E GST_PLUGIN_SYSTEM_PATH="$WORK/plugins" -E GST_REGISTRY="$WORK/reg.bin" \
    -E GST_REGISTRY_FORK=no "$VIEW" "$@" > /dev/null 2>&1; }
echo "hicar-view under qemu"
run --version; expect "[ $? -eq 0 ]" "runs on the unit's libraries"
run --seconds 1 --log "$WORK/a.log" < /dev/null; rc=$?
expect "[ $rc -eq 2 ] && grep -q 'cannot create vpudec' '$WORK/a.log'" "no vpudec: exit 2, said why"
run --file "$CLIP" --seconds 2 --decoder identity --sink fakesink --log "$WORK/b.log"; rc=$?
n=$(sed -n 's/.*RESULT SHOWN: \([0-9]*\) access units.*/\1/p' "$WORK/b.log")
expect "[ $rc -eq 0 ] && [ \"\${n:-0}\" -ge 50 ] && [ \"\${n:-0}\" -le 70 ]" "test clip pushed at 30 fps for 2 s ($n access units)"
expect "grep -q 'display.sync = 0' '$WORK/b.log' && grep -q 'pipeline PAUSED -> PLAYING' '$WORK/b.log' && grep -q 'end of stream' '$WORK/b.log'" "sink without sync, pipeline played, ended with EOS"
head -c 200000 "$CLIP" > "$WORK/cut.hvf"
run --seconds 5 --decoder identity --sink fakesink --log "$WORK/c.log" < "$WORK/cut.hvf"; rc=$?
expect "[ $rc -eq 0 ] && grep -q 'input ended inside an access unit' '$WORK/c.log' && grep -q 'RESULT SHOWN: 32 access units' '$WORK/c.log'" "stdin cut in a unit: what came was shown"
run --file "$CLIP" --seconds 1 --gui-alpha 0 --decoder identity --sink fakesink --log "$WORK/e.log"; rc=$?
expect "[ $rc -eq 0 ] && grep -q 'fb0: .*(GUI alpha not changed)' '$WORK/e.log' && grep -q 'RESULT SHOWN' '$WORK/e.log'" "--gui-alpha without /dev/fb0: said so, played anyway (10.2)"
run --restore-gui --log "$WORK/f.log"; rc=$?
expect "[ $rc -eq 1 ] && grep -q 'fb0: ' '$WORK/f.log'" "--restore-gui without /dev/fb0: exit 1, said why"
# [10.2] the GUI alpha itself, with a stand-in /dev/fb0 (libfbspy.so logs each ioctl on it)
SPY=$HERE/out/libfbspy.so
spy() { log=$1; shift; timeout 60 qemu-arm -L "$R" -E GST_PLUGIN_SYSTEM_PATH="$WORK/plugins" -E GST_REGISTRY="$WORK/reg.bin" \
    -E GST_REGISTRY_FORK=no -E LD_PRELOAD="$SPY" -E FBSPY_LOG="$log" "$VIEW" "$@" > /dev/null 2>&1; }
alphas() { grep '^gbl_alpha' "$1" 2>/dev/null | tr '\n' '|'; }
spy "$WORK/s1.spy" --file "$CLIP" --seconds 1 --gui-alpha 0 --decoder identity --sink fakesink --log "$WORK/s1.log"; rc=$?
a=$(alphas "$WORK/s1.spy")
expect "[ $rc -eq 0 ] && [ '$a' = 'gbl_alpha enable=1 alpha=0|gbl_alpha enable=0 alpha=255|' ] && grep -q 'fb0 global alpha on, 0 (GUI transparent): ok' '$WORK/s1.log' && grep -q 'fb0 global alpha off (per-pixel alpha again): ok' '$WORK/s1.log'" "played: GUI transparent once, per-pixel alpha again at the end ($a)"
expect "[ \$(grep -n 'first access unit' '$WORK/s1.log' | cut -d: -f1) -gt \$(grep -n 'global alpha on' '$WORK/s1.log' | cut -d: -f1) ] && [ \$(grep -n 'global alpha off' '$WORK/s1.log' | cut -d: -f1) -lt \$(grep -n 'after: \|RESULT' '$WORK/s1.log' | head -1 | cut -d: -f1) ]" "transparent before the first frame, back before the result"
spy "$WORK/s2.spy" --file "$CLIP" --seconds 1 --gui-alpha -1 --decoder identity --sink fakesink --log "$WORK/s2.log"; rc=$?
expect "[ $rc -eq 0 ] && [ -z \"\$(alphas '$WORK/s2.spy')\" ]" "--gui-alpha -1: fb0 left alone"
spy "$WORK/s3.spy" --file "$CLIP" --seconds 1 --gui-alpha 0 --sink fakesink --log "$WORK/s3.log"; rc=$?
expect "[ $rc -eq 2 ] && [ -z \"\$(alphas '$WORK/s3.spy')\" ]" "pipeline cannot be built: fb0 never touched"
spy "$WORK/s4.spy" --restore-gui --log "$WORK/s4.log"; rc=$?
expect "[ $rc -eq 0 ] && [ \"\$(alphas '$WORK/s4.spy')\" = 'gbl_alpha enable=0 alpha=255|' ]" "--restore-gui: per-pixel alpha again, nothing else"
# SIGTERM while playing (the probe hides HiCar that way): GUI put back at once, then (7, car run 030)
# the pipeline is taken down to NULL so the decoder lets its VPU instance go, without the 2 s EOS wait
qemu-arm -L "$R" -E GST_PLUGIN_SYSTEM_PATH="$WORK/plugins" -E GST_REGISTRY="$WORK/reg.bin" -E GST_REGISTRY_FORK=no \
    -E LD_PRELOAD="$SPY" -E FBSPY_LOG="$WORK/s5.spy" "$VIEW" --file "$CLIP" --seconds 30 --gui-alpha 0 \
    --decoder identity --sink fakesink --log "$WORK/s5.log" > /dev/null 2>&1 &
pid=$!
i=0; while [ $i -lt 100 ] && ! grep -q 'first access unit' "$WORK/s5.log" 2>/dev/null; do sleep 0.2; i=$((i + 1)); done
sleep 1; t=$(date +%s%N); kill -TERM $pid; wait $pid; rc=$?; ms=$(( ($(date +%s%N) - t) / 1000000 ))
a=$(alphas "$WORK/s5.spy")
expect "[ $rc -eq 0 ] && [ '$a' = 'gbl_alpha enable=1 alpha=0|gbl_alpha enable=0 alpha=255|' ] && grep -q 'asked to stop' '$WORK/s5.log' && grep -q 'RESULT SHOWN' '$WORK/s5.log' && [ $ms -lt 1500 ]" "SIGTERM while playing: GUI back once, pipeline down, a result line, ended in ${ms} ms ($a, exit $rc)"
# 7: SIGTERM while the viewer is still starting (car run 030 hid HiCar 1.8 s after a start): no decoder is opened
qemu-arm -L "$R" -E GST_PLUGIN_SYSTEM_PATH="$WORK/plugins" -E GST_REGISTRY="$WORK/reg.bin" -E GST_REGISTRY_FORK=no \
    -E LD_PRELOAD="$SPY" -E FBSPY_LOG="$WORK/s6.spy" "$VIEW" --file "$CLIP" --seconds 30 --gui-alpha 0 \
    --decoder identity --sink fakesink --log "$WORK/s6.log" > /dev/null 2>&1 &
pid=$!
i=0; while [ $i -lt 100 ] && ! grep -q 'before: \|hicar-view 10' "$WORK/s6.log" 2>/dev/null; do sleep 0.05; i=$((i + 1)); done
kill -TERM $pid; wait $pid; rc=$?
expect "[ $rc -eq 4 ] || [ $rc -eq 0 ]" "SIGTERM while starting: ends by itself, not killed by the signal (exit $rc)"
expect "grep -q 'RESULT ' '$WORK/s6.log' && { grep -q 'stopped before playing' '$WORK/s6.log' || grep -q 'asked to stop' '$WORK/s6.log'; } && [ \"\$(alphas '$WORK/s6.spy' | sed 's/gbl_alpha enable=1 alpha=0|gbl_alpha enable=0 alpha=255|//')\" = '' ]" "SIGTERM while starting: a result line, the GUI left as it was or put back"
# [12] audio mode: ADTS frames (BE32 length framing) with identity / fakesink, and the focus taken
# from a fake audio manager on a private bus (fake_am.py: the unit's method signatures)
python3 - "$WORK/music.bin" <<'PYEOF'
import struct, sys
fr = [bytes([0xFF, 0xF1, 0x50, 0x80, 0x0D, 0x7F, 0xFC]) + bytes((i * 13 + k) & 255 for k in range(100)) for i in range(60)]
open(sys.argv[1], "wb").write(b"".join(struct.pack(">I", len(f)) + f for f in fr))
PYEOF
cat > "$WORK/bus.conf" <<EOF
<busconfig><type>custom</type><listen>unix:path=$WORK/am.sock</listen><auth>EXTERNAL</auth>
<policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>
EOF
dbus-daemon --config-file="$WORK/bus.conf" --nofork > /dev/null 2>&1 & BUSPID=$!
AM="unix:path=$WORK/am.sock"
for _ in 1 2 3 4 5 6 7 8 9 10; do [ -S "$WORK/am.sock" ] && break; sleep 0.2; done
amstart() { : > "$1"; python3 "$HERE/fake_am.py" "$AM" "$1" ${2:-} & AMPID=$!; i=0; while [ $i -lt 150 ] && ! grep -q ready "$1"; do sleep 0.2; i=$((i + 1)); done; }
amstop() { kill $AMPID 2>/dev/null; wait $AMPID 2>/dev/null; }
calls() { grep -v '^ready' "$1" | tr '\n' '|'; }
amstart "$WORK/am-volume.log" volume
spy "$WORK/volume.spy" --file "$CLIP" --seconds 5 --gui-alpha 0 --volume-popup --am-bus "$AM" \
    --decoder identity --sink fakesink --log "$WORK/volume.log"; rc=$?
amstop
expect "[ $rc -eq 0 ] && [ \$(grep -c 'VOLUME popup: zone=1 level=' '$WORK/volume.log') -eq 2 ] && [ -z \"\$(calls '$WORK/am-volume.log')\" ]" "volume: reveal for changed levels and subscribe without opening an audio session"
expect "[ \"\$(alphas '$WORK/volume.spy')\" = 'gbl_alpha enable=1 alpha=0|gbl_alpha enable=0 alpha=255|gbl_alpha enable=1 alpha=0|gbl_alpha enable=0 alpha=255|' ]" "volume: native GUI is revealed once, then video alpha resumes and exit restores the GUI"
# 8: the reveal waits 0.2 s, so the GUI has drawn its bar and cleared the rest (hicar-button.js)
vz=$(sed -n 's/^\[ *\([0-9.]*\)\] view: VOLUME popup: zone=.*/\1/p' "$WORK/volume.log" | head -1)
vs=$(sed -n 's/^\[ *\([0-9.]*\)\] view: VOLUME popup: GUI shown.*/\1/p' "$WORK/volume.log" | head -1)
expect "[ -n '$vz' ] && [ -n '$vs' ] && awk 'BEGIN { d = $vs - $vz; exit !(d >= 0.18 && d < 1.0) }'" "volume: the GUI shows 0.2 s after the level changed ($vz -> $vs)"
WANT='openSession com.jci.cphud_hicar /com/jci/cphud_hicar Cabin|registerAudioStream 7 MLENT MLENT Media 0|requestAudioFocus 7 0|audioActive 7 1|audioActive 7 0|abandonAudioFocus 7 HiCar probe done|closeSession 7|'
amstart "$WORK/am1.log"
run --audio entertainmentMl --am-bus "$AM" --file "$WORK/music.bin" --seconds 1 --decoder identity --sink fakesink --log "$WORK/p1.log"; rc=$?
amstop
expect "[ $rc -eq 0 ] && grep -q 'RESULT PLAYED: [4-6][0-9] AAC frames' '$WORK/p1.log' && grep -q 'focus MLENT (session 7, request 0, notify audioFocusChangeEvent)' '$WORK/p1.log'" "audio: ADTS frames through aacparse at the AAC frame rate, focus granted and its Notify logged (12)"
expect "[ \"\$(calls '$WORK/am1.log')\" = '$WANT' ]" "audio: the audio manager saw session, MLENT stream, request, active, and all given back in order ($(calls "$WORK/am1.log"))"
amstart "$WORK/am2.log" deny
run --audio entertainmentMl --am-bus "$AM" --file "$WORK/music.bin" --seconds 1 --decoder identity --sink fakesink --log "$WORK/p2.log"; rc=$?
amstop
expect "[ $rc -eq 0 ] && grep -q 'AM requestAudioFocus -> (3, \"Denied\"' '$WORK/p2.log' && grep -q 'RESULT PLAYED: .*request 3' '$WORK/p2.log' && grep -q 'closeSession 7' '$WORK/am2.log'" "audio: focus denied: said so, played anyway, session closed"
run --audio entertainmentMl --am-bus "unix:path=$WORK/none.sock" --file "$WORK/music.bin" --seconds 1 --decoder identity --sink fakesink --log "$WORK/p3.log"; rc=$?
expect "[ $rc -eq 0 ] && grep -q 'AM: cannot reach the bus' '$WORK/p3.log' && grep -q 'RESULT PLAYED: .*session -1' '$WORK/p3.log'" "audio: no audio manager: plays without focus"
amstart "$WORK/am4.log"
qemu-arm -L "$R" -E GST_PLUGIN_SYSTEM_PATH="$WORK/plugins" -E GST_REGISTRY="$WORK/reg.bin" -E GST_REGISTRY_FORK=no "$VIEW" --audio entertainmentMl \
    --am-bus "$AM" --file "$WORK/music.bin" --seconds 30 --decoder identity --sink fakesink --log "$WORK/p4.log" > /dev/null 2>&1 &
pid=$!
i=0; while [ $i -lt 100 ] && ! grep -q 'first AAC frame' "$WORK/p4.log" 2>/dev/null; do sleep 0.2; i=$((i + 1)); done
sleep 0.5; kill -TERM $pid; wait $pid; rc=$?
amstop
expect "[ $rc -eq 0 ] && grep -q 'asked to stop' '$WORK/p4.log' && [ \"\$(calls '$WORK/am4.log')\" = '$WANT' ]" "audio: SIGTERM while playing: focus given back and session closed (exit $rc)"
amstart "$WORK/am5.log"
run --audio entertainmentMl --am-stream - --am-bus "$AM" --file "$WORK/music.bin" --seconds 1 --decoder identity --sink fakesink --log "$WORK/p5.log"; rc=$?
amstop
expect "[ $rc -eq 0 ] && [ -z \"\$(calls '$WORK/am5.log')\" ] && grep -q 'focus not asked' '$WORK/p5.log'" "audio: --am-stream -: the audio manager is left alone"
# [12.3] the typed openSession refused (car run 025): the error name is logged and the generic
# Request(method, JSON) does the work, as the unit's own client library uses it
amstart "$WORK/am6.log" request
run --audio entertainmentMl --am-bus "$AM" --file "$WORK/music.bin" --seconds 1 --decoder identity --sink fakesink --log "$WORK/p8.log"; rc=$?
amstop
WANTJ='openSession com.jci.cphud_hicar /com/jci/cphud_hicar Cabin|Request openSession {"busName":"com.jci.cphud_hicar","objectPath":"/com/jci/cphud_hicar","destination":"Cabin"}|Request registerAudioStream {"sessionId":7,"streamName":"MLENT","streamModeName":"MLENT","streamType":"Media","focusType":"permanent"}|Request requestAudioFocus {"sessionId":7,"requestType":"request"}|callback {}|Request audioActive {"sessionId":7,"playing":true}|Request audioActive {"sessionId":7,"playing":false}|Request abandonAudioFocus {"sessionId":7,"reason":"HiCar probe done"}|Request closeSession {"sessionId":7}|'
expect "[ $rc -eq 0 ] && grep -q 'AM openSession: no answer (com.jci.Error.Refused: openSession)' '$WORK/p8.log' && grep -q 'AM: session 7 through Request (JSON)' '$WORK/p8.log' && grep -q 'RESULT PLAYED: .*focus MLENT (session 7, request 0, notify audioFocusChangeEvent, Request:onAudioFocusChange)' '$WORK/p8.log' && grep -q 'AM calls us: com.xsembedded.ServiceProvider.Request onAudioFocusChange' '$WORK/p8.log' && ! grep -q ERR_ARG_TYPE '$WORK/p8.log'" "audio: typed openSession refused: error name logged, focus through Request (JSON) with the unit's argument types, its callback answered (12.3, 12.4)"
expect "[ \"\$(calls '$WORK/am6.log')\" = '$WANTJ' ]" "audio: Request calls in the unit's order, all given back ($(calls "$WORK/am6.log"))"
amstart "$WORK/am-prompt.log" request
run --audio vrGeneric --am-stream SYSVR --require-focus --am-bus "$AM" --file "$WORK/music.bin" --seconds 1 --decoder identity --sink fakesink --log "$WORK/vr.log"; vr_rc=$?
run --audio informationNavi --am-stream Navi --require-focus --am-bus "$AM" --file "$WORK/music.bin" --seconds 1 --decoder identity --sink fakesink --log "$WORK/nav.log"; nav_rc=$?
amstop
expect "[ $vr_rc -eq 0 ] && [ $nav_rc -eq 0 ] && grep -q 'streamName.*SYSVR.*streamType.*VR.*focusType.*transient' '$WORK/am-prompt.log' && grep -q 'streamName.*Navi.*streamType.*InfoMix.*focusType.*transient' '$WORK/am-prompt.log'" "audio: assistant and navigation request separate transient Mazda focus profiles"
expect "[ \$(grep -c '^Request closeSession' '$WORK/am-prompt.log') -eq 2 ] && grep -q 'RESULT PLAYED: .*focus SYSVR' '$WORK/vr.log' && grep -q 'RESULT PLAYED: .*focus Navi' '$WORK/nav.log'" "audio: both transient players play through their granted focus and close their sessions"
# 7 (car run 030): the music player started while a navigation prompt played. Both used one bus name;
# the second fell back to its unique name and the manager refused it: music without focus, silent.
# Now music, navigation and a second music player at the same time each get a session.
amstart "$WORK/am-both.log" request
run --audio informationNavi --am-stream Navi --require-focus --am-bus "$AM" --file "$WORK/music.bin" --seconds 4 --decoder identity --sink fakesink --log "$WORK/both-nav.log" & p1=$!
i=0; while [ $i -lt 100 ] && ! grep -q 'first AAC frame' "$WORK/both-nav.log" 2>/dev/null; do sleep 0.1; i=$((i + 1)); done
run --audio entertainmentMl --am-bus "$AM" --file "$WORK/music.bin" --seconds 2 --decoder identity --sink fakesink --log "$WORK/both-m1.log" & p2=$!
i=0; while [ $i -lt 100 ] && ! grep -q 'first AAC frame' "$WORK/both-m1.log" 2>/dev/null; do sleep 0.1; i=$((i + 1)); done
run --audio entertainmentMl --am-bus "$AM" --file "$WORK/music.bin" --seconds 1 --decoder identity --sink fakesink --log "$WORK/both-m2.log"; r3=$?
wait $p1; r1=$?; wait $p2; r2=$?
amstop
expect "[ $r1 -eq 0 ] && [ $r2 -eq 0 ] && [ $r3 -eq 0 ] && ! grep -q 'playing without focus\|ERR_BUS_NAME' '$WORK/both-nav.log' '$WORK/both-m1.log' '$WORK/both-m2.log'" "audio at the same time: navigation and two music players all get a session (exit $r1 $r2 $r3)"
expect "grep -q '\"busName\":\"com.jci.cphud_hicar_navi\"' '$WORK/am-both.log' && grep -q '\"busName\":\"com.jci.cphud_hicar\"' '$WORK/am-both.log' && grep -q '\"busName\":\"com.jci.cphud_hicar_2\"' '$WORK/am-both.log' && grep -q 'RESULT PLAYED: .*focus MLENT (session [0-9]' '$WORK/both-m1.log' && grep -q 'RESULT PLAYED: .*focus MLENT (session [0-9]' '$WORK/both-m2.log' && [ \$(grep -c '^Request closeSession' '$WORK/am-both.log') -eq 3 ]" "audio at the same time: one name a stream, a taken one numbered, every session closed"
amstart "$WORK/am-unique.log" request
python3 - "$AM" <<'PYEOF' &
import dbus, sys, time
b = dbus.bus.BusConnection(sys.argv[1])
for n in ["com.jci.cphud_hicar"] + ["com.jci.cphud_hicar_%d" % k for k in range(2, 9)]:
    b.request_name(n, dbus.bus.NAME_FLAG_DO_NOT_QUEUE)
time.sleep(8)
PYEOF
hog=$!; sleep 1.5
run --audio entertainmentMl --am-bus "$AM" --file "$WORK/music.bin" --seconds 1 --decoder identity --sink fakesink --log "$WORK/unique.log"; rc=$?
kill $hog 2>/dev/null; wait $hog 2>/dev/null
amstop
expect "[ $rc -eq 0 ] && grep -q 'AM: no well-known name free, using :' '$WORK/unique.log' && grep -q 'ERR_BUS_NAME' '$WORK/unique.log' && grep -q 'playing without focus' '$WORK/unique.log'" "audio: every name taken: the unique name is tried, the refusal logged, music plays without focus"
# [12.1] PCM: S16LE chunks (BE32 length framing) through audioconvert / audioresample, no decoder
python3 -c "import struct,sys; c=[bytes((i*5+k)&255 for k in range(3840)) for i in range(60)]; open(sys.argv[1],'wb').write(b''.join(struct.pack('>I',len(x))+x for x in c))" "$WORK/pcm.bin"
run --audio entertainmentMl --pcm --am-stream - --file "$WORK/pcm.bin" --seconds 1 --sink fakesink --log "$WORK/p6.log"; rc=$?
expect "[ $rc -eq 0 ] && grep -q 'audio, PCM S16LE 48 kHz stereo' '$WORK/p6.log' && grep -q 'RESULT PLAYED: [4-6][0-9] PCM chunks' '$WORK/p6.log'" "audio --pcm: raw chunks through audioconvert / audioresample at 20 ms each, no decoder (12.1)"
# [9] --gain-db: the music's level (HiCar 14.14: half a step under CarPlay). No volume element: plays as it is.
python3 -c "import struct,sys; c=[struct.pack('<h',16384)*1920 for i in range(30)]; open(sys.argv[1],'wb').write(b''.join(struct.pack('>I',len(x))+x for x in c))" "$WORK/level.bin"
run --audio "$WORK/novol.raw" --pcm --am-stream - --file "$WORK/level.bin" --seconds 1 --sink filesink --gain-db -6 --log "$WORK/g1.log"; rc=$?
expect "[ $rc -eq 0 ] && grep -q 'GAIN: no volume element: -6.0 dB not applied' '$WORK/g1.log' && grep -q 'RESULT PLAYED' '$WORK/g1.log'" "gain without the volume element: logged, the sound plays as it is (9)"
cp "$R/usr/lib/gstreamer-0.10/libgstvolume.so" "$WORK/plugins/"; rm -f "$WORK/reg.bin"
run --audio "$WORK/vol.raw" --pcm --am-stream - --file "$WORK/level.bin" --seconds 1 --sink filesink --gain-db -6 --log "$WORK/g2.log"; rc=$?
lv=$(python3 -c "import struct,sys; d=open(sys.argv[1],'rb').read(); s=struct.unpack('<%dh'%(len(d)//2),d[:len(d)//2*2]); s=s[len(s)//4:]; print(sum(abs(x) for x in s)//max(1,len(s)))" "$WORK/vol.raw" 2>/dev/null)
expect "[ $rc -eq 0 ] && grep -q 'GAIN: -6.0 dB (x0.5012)' '$WORK/g2.log' && [ \"\${lv:-0}\" -ge 8150 ] && [ \"\${lv:-0}\" -le 8270 ]" "gain -6 dB on the unit's volume element: 16384 in, ${lv:-?} out (9)"
run --audio "$WORK/vol.raw" --pcm --am-stream - --file "$WORK/level.bin" --seconds 1 --sink filesink --gain-db loud; rc=$?
expect "[ $rc -eq 2 ]" "a gain that is not a number: exit 2 (9)"
# [12.1] the unit's decoder missing (as in car run 024): say what the registry has
run --audio entertainmentMl --am-stream - --file "$WORK/music.bin" --seconds 1 --sink fakesink --log "$WORK/p7.log"; rc=$?
expect "[ $rc -eq 2 ] && grep -q 'decoder beepdec: no such element' '$WORK/p7.log' && grep -q 'RESULT SETUP_FAILED: no AAC decoder (tried beepdec, mfw_aacdecoder)' '$WORK/p7.log' && grep -q 'registry: plugin audioparsers' '$WORK/p7.log'" "audio without the unit's decoders: exit 2, both tried, a SETUP_FAILED result, the registry listed (12.1, 12.2)"
# [12.2] the unit's own decoders (the element names, not the plugin file name), on the phone's real AAC
# (car run 023: 12 ADTS frames, 48 kHz stereo) into a file: 1024 samples x 2 channels x 2 bytes a frame
mkdir -p "$WORK/plugins-dec"; cp "$WORK/plugins/"*.so "$WORK/plugins-dec/"
cp "$R/usr/lib/gstreamer-0.10/libmfw_gst_beep.so" "$R/usr/lib/gstreamer-0.10/libmfw_gst_aacdec.so" "$WORK/plugins-dec/"
CAP=$ROOT/../devkit/au/captures/20261202-car-hicar-probe11/023_20261202-0743/audio.aac
if [ -f "$CAP" ]; then
    python3 - "$CAP" "$WORK/real.bin" <<'PYEOF'
import struct, sys
d, out, i = open(sys.argv[1], "rb").read(), b"", 0
while i + 7 <= len(d):
    n = (d[i + 3] & 3) << 11 | d[i + 4] << 3 | d[i + 5] >> 5; out += struct.pack(">I", n) + d[i:i + n]; i += n
open(sys.argv[2], "wb").write(out)
PYEOF
    for dec in beepdec,mfw_aacdecoder mfw_aacdecoder; do
        rm -f "$WORK/dec.raw"
        timeout 120 qemu-arm -L "$R" -E GST_PLUGIN_SYSTEM_PATH="$WORK/plugins-dec" -E GST_REGISTRY="$WORK/reg-dec.bin" -E GST_REGISTRY_FORK=no \
            -E LD_LIBRARY_PATH=/usr/lib/imx-mm/audio-codec:/usr/lib/imx-mm/audio-codec/wrap "$VIEW" --audio "$WORK/dec.raw" --am-stream - --decoder "$dec" \
            --file "$WORK/real.bin" --seconds 5 --sink filesink --log "$WORK/d-$dec.log" > /dev/null 2>&1; rc=$?
        first=${dec%%,*}
        sz=$(wc -c < "$WORK/dec.raw" 2>/dev/null | tr -cd 0-9)
        expect "[ $rc -eq 0 ] && grep -q 'decoder $first\$' '$WORK/d-$dec.log' && grep -q 'RESULT PLAYED: 12 AAC frames' '$WORK/d-$dec.log' && [ \"\${sz:-0}\" -ge 40000 ]" "audio --decoder $dec: the phone's real AAC decoded with $first ($sz PCM bytes) (12.2)"
    done
else
    echo "  skip real-AAC decoder test: $CAP missing"
fi
# [12.2] --plugins: the registry's plugins and elements, one line each
run --plugins --log "$WORK/pl.log"; rc=$?
expect "[ $rc -eq 0 ] && grep -q 'plugin audioparsers (' '$WORK/pl.log' && grep -q 'element aacparse: ' '$WORK/pl.log' && grep -q 'element appsrc: ' '$WORK/pl.log' && grep -q 'RESULT LISTED: [5-9] plugin(s), [0-9]* element(s)' '$WORK/pl.log'" "--plugins lists every element with its class (12.2)"
kill $BUSPID 2>/dev/null
printf '\000\000\000\000' > "$WORK/zero.hvf"
run --file "$WORK/zero.hvf" --decoder identity --sink fakesink --log "$WORK/d.log"; rc=$?
expect "[ $rc -eq 4 ] && grep -q 'bad access unit length 0' '$WORK/d.log'" "bad input: no frame, exit 4"
# [10] one viewer on the VPU at a time (HiCar and CarLife; car run 040): an flock held to the end
L=$WORK/vpu.lock
run --file "$CLIP" --seconds 1 --decoder identity --sink fakesink --vpu-lock "$L" --log "$WORK/k1.log"; rc=$?
expect "[ $rc -eq 0 ] && grep -q 'VPU lock: taken' '$WORK/k1.log' && grep -q 'RESULT SHOWN' '$WORK/k1.log'" "VPU lock free: taken, played (10)"
flock "$L" sleep 4 & HOLD=$!
sleep 0.5
run --file "$CLIP" --seconds 1 --decoder identity --sink fakesink --vpu-lock "$L" --vpu-wait 1 --log "$WORK/k2.log"; rc=$?
expect "[ $rc -eq 2 ] && grep -q 'VPU lock: held by viewer pid' '$WORK/k2.log' && grep -q 'VPU open in' '$WORK/k2.log' && grep -q 'RESULT VPU_BUSY: another viewer still had the decoder after 1 s' '$WORK/k2.log' && ! grep -q 'set PLAYING' '$WORK/k2.log'" "VPU lock held past --vpu-wait: no decoder opened, VPU_BUSY, exit 2 (10)"
run --file "$CLIP" --seconds 1 --decoder identity --sink fakesink --vpu-lock "$L" --vpu-wait 10 --log "$WORK/k3.log"; rc=$?
wait $HOLD 2>/dev/null
expect "[ $rc -eq 0 ] && grep -q 'VPU lock: free after [1-4]\.[0-9] s' '$WORK/k3.log' && grep -q 'RESULT SHOWN' '$WORK/k3.log'" "VPU lock let go while waiting: the viewer goes on (10)"
qemu-arm -L "$R" -E GST_PLUGIN_SYSTEM_PATH="$WORK/plugins" -E GST_REGISTRY="$WORK/reg.bin" -E GST_REGISTRY_FORK=no \
    "$VIEW" --file "$CLIP" --seconds 30 --decoder identity --sink fakesink --vpu-lock "$L" --log "$WORK/k4.log" > /dev/null 2>&1 &
KPID=$!
i=0; while [ $i -lt 100 ] && ! grep -q 'first access unit' "$WORK/k4.log" 2>/dev/null; do sleep 0.2; i=$((i + 1)); done
kill -9 $KPID 2>/dev/null; wait $KPID 2>/dev/null
run --file "$CLIP" --seconds 1 --decoder identity --sink fakesink --vpu-lock "$L" --vpu-wait 2 --log "$WORK/k5.log"; rc=$?
expect "[ $rc -eq 0 ] && grep -q 'VPU lock: taken' '$WORK/k5.log'" "a viewer killed with SIGKILL leaves no lock behind (10)"
run --file "$CLIP" --seconds 1 --decoder identity --sink fakesink --vpu-wait 99; rc=$?
expect "[ $rc -eq 2 ]" "--vpu-wait out of range: exit 2 (10)"
echo "hicar-view tests: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
