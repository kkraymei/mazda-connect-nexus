#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# End-to-end tests of hicar-probe without a car: a fake phone on 127.0.0.1
# (fake_phone.py) for the control channel, a fake sysfs tree for the USB side.
#   sh au/hicar/test_probe.sh <probe binary> [net-only]
#   bash au/tools/testpar.sh --only mic,call au/hicar/test_probe.sh au/hicar/out/hicar-probe-host
set -u
PROBE=$1
MODE=${2:-all}
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=$(mktemp -d)
[ -n "${HICAR_TEST_KEEP:-}" ] && echo "keeping $WORK" || trap 'rm -rf "$WORK"' EXIT
PASS=0; FAIL=0
ok()  { PASS=$((PASS + 1)); echo "  ok   $*"; }
bad() { FAIL=$((FAIL + 1)); echo "  FAIL $*"; }
expect() { if eval "$1"; then ok "$2"; else bad "$2"; fi; }
# A slot covers 40 cases in each of four 1000-port bands. Use a file lock
# so independent host/QEMU runs with the same base can share the pool.
port_base=${HICAR_TEST_PORT:-20000}
case $port_base in ''|*[!0-9]*|0*) echo "Invalid HICAR_TEST_PORT" >&2; exit 2 ;; esac
[ "$port_base" -ge 1024 ] && [ "$port_base" -le 61535 ] || exit 2
lockdir=${TMPDIR:-/tmp}/hicar-test-ports-$(id -u)
mkdir -p -m 700 "$lockdir" || exit 1
attempt=0
while :; do
    slot=$(( (${TESTPAR_INDEX:-0} + attempt) % 25 ))
    PORT=$((port_base + slot * 40))
    exec 9>"$lockdir/$PORT"
    flock -n 9 && break
    attempt=$((attempt + 1))
    [ "$attempt" -lt 25 ] || { echo "No free HiCar test port slot" >&2; exit 1; }
done
code() { head -1 "$1" 2>/dev/null | cut -d' ' -f1; }

# --- control channel against the fake phone --------------------------------------
net() { netn "$1" "$@"; }   # net <scenario> <expected code> [probe options...]
netn() {  # netn <log folder name> <scenario> <expected code> [probe options...]
    nm=$1; sc=$2; want=$3; shift 3
    PORT=$((PORT + 1)); d=$WORK/net-$nm; mkdir -p "$d"
    printf '%s\n' "$SAY" > "$d/say.sh"
    "$PROBE" --no-usb --port "$PORT" --auth-port $((PORT + 1000)) --dmsdp-port $((PORT + 2000)) --audio-port $((PORT + 3000)) --wait-connect 8 \
        --session 4 --auth-wait 3 --after-auth 2 --dmsdp-wait 3 --after-dmsdp 1 \
        --hisight-seconds 1 --hisight-wait 10 --video-out "$d/video.h264" $([ "$PMODE" = hisight ] || echo --no-hisight) \
        --say "$d/say.sh" --log "$d/log" --result "$d/result" "$@" &
    pid=$!
    for _ in 1 2 3 4 5 6 7 8 9 10; do grep -q "listening on 0.0.0.0:$PORT" "$d/log" 2>/dev/null && break; sleep 0.3; done
    FAKE_PHONE_AUDIO_PORT=$((PORT + 3000)) \
    FAKE_PHONE_H264="$d/expected.h264" python3 "$HERE/fake_phone.py" "$PORT" "$sc" "$WORK/phone.json" "$PMODE" > "$d/phone.out" 2>&1; ph=$?
    wait "$pid"
    sleep 0.2   # say.sh runs detached
    expect "[ $ph -eq 0 ]" "$nm: fake phone saw the expected car frames ($(tail -1 "$d/phone.out"))"
    expect "[ \"\$(code $d/result)\" = $want ]" "$nm: result $want (got $(cat "$d/result" 2>/dev/null))"
    expect "grep -q 'RESULT $want' '$d/log'" "$nm: RESULT line in the log"
}
SAY='printf "%s\n" "$1" >> "$(dirname "$0")/said"'
PMODE=display   # what the fake phone expects of business 20 (DMSDP)
cp "$HERE/fake_view.sh" "$WORK/fake-view"; chmod +x "$WORK/fake-view"
case $PROBE in *qemu*) KNOB_FMT='<iiHHi' ;; *) KNOB_FMT='@llHHi' ;; esac
cat > "$WORK/fakemic.sh" <<'EOF'
[ "$1" = good ] || { echo "no such device: $1" >&2; exit 1; }
exec python3 -c '
import sys, time, math, struct
b = b"".join(struct.pack("<h", int(8000 * math.sin(2 * math.pi * 1000 * i / 48000))) for i in range(46080))
t = time.time()
for k in range(3000):
    i = (k * 1024) % 46080
    sys.stdout.buffer.write(b[2 * i:2 * i + 2048]); sys.stdout.flush()
    t += 1024 / 48000; w = t - time.time()
    if w > 0: time.sleep(w)'
EOF
# Fake iptables: records its arguments; -D succeeds while rules for that port are left
# (file "rules.<port>"; "rules" = their sum).
fwdir=$WORK/fw; mkdir -p "$fwdir"
cat > "$fwdir/iptables" <<EOF
#!/bin/sh
echo "\$*" >> "$fwdir/calls"
port=\$(echo "\$*" | sed -n 's/.*--dport \([0-9]*\).*/\1/p')
case "\$*" in *"-p udp"*) port=udp\$port ;; esac   # UDP rules counted apart (10.1: audio port)
n=\$(cat "$fwdir/rules.\$port" 2>/dev/null || echo 0)
case "\$1" in
    -I) [ -e "$fwdir/fail" ] && { echo "iptables: Permission denied"; exit 4; }; echo \$((n + 1)) > "$fwdir/rules.\$port" ;;
    -D) [ "\$n" -gt 0 ] || { echo "iptables: Bad rule"; exit 1; }; echo \$((n - 1)) > "$fwdir/rules.\$port" ;;
    -L) echo "Chain INPUT (policy DROP)" ;;
esac
cat "$fwdir"/rules.* 2>/dev/null | awk '{ s += \$1 } END { print s + 0 }' > "$fwdir/rules"
EOF
chmod +x "$fwdir/iptables"
usbdev() {  # usbdev <sys> <name> <vid> <pid> <bus> <dev> [product]
    p=$1/bus/usb/devices/$2; mkdir -p "$p"
    echo "$3" > "$p/idVendor"; echo "$4" > "$p/idProduct"; echo 00 > "$p/bDeviceClass"
    echo "$5" > "$p/busnum"; echo "$6" > "$p/devnum"; echo "${7:-Device}" > "$p/product"; echo Maker > "$p/manufacturer"
}
usbif() {  # usbif <sys> <name:cfg.if> <class> <subclass>
    p=$1/bus/usb/devices/$2; mkdir -p "$p"
    echo "$3" > "$p/bInterfaceClass"; echo "$4" > "$p/bInterfaceSubClass"; echo 00 > "$p/bInterfaceProtocol"
}
#@section control
echo "control channel"
net plain PLAINTEXT_OK --no-pair
expect "grep -q 'socket request: channel 6 business 19 tag \"hicarAuth\" protocol 1' '$WORK/net-plain/log'" "plain: socket request logged"
expect "grep -q 'phone encryption request (tag 5) = 2; answering tag 6 = 0' '$WORK/net-plain/log'" "plain: decline logged"
expect "grep -q 'tlv 16 (' '$WORK/net-plain/log'" "plain: unknown tag 16 logged as text"
net encrypt PHONE_ENCRYPTED
net close PHONE_CLOSED
net silent NO_REQUEST

#@section pairing
echo "pairing (HiChain, probe 8)"
ST=$WORK/hichain.dat
net pair DISPLAY_PORT --state "$ST" --pin 024680
d=$WORK/net-pair
expect "grep -q 'accepting it: auth connection on TCP $((PORT + 1000))' '$d/log'" "pair: business 19 accepted on the auth port"
expect "grep -q 'first pairing, DMSDP encrypted' '$d/result' && grep -q 'HiSight on TCP 50123' '$d/result'" "pair: result names the mode and the HiSight port"
expect "grep -q 'auth: phone handshake: has_pin=1 usb_connection=1 version=\"P_1\" fields: deviceId,has_pin,usb_connection,devicename,CONNECT_ABILITY_KEY' '$d/log'" "pair: phone handshake logged (field names only)"
expect "grep -q 'HiChain rx 0x0003 (key exchange' '$d/log' && grep -q 'HiChain tx 0x8003' '$d/log'" "pair: HiChain steps logged"
expect "grep -q 'accepting it: DMSDP (business 20) on TCP $((PORT + 2000))' '$d/log'" "pair: business 20 accepted"
expect "grep -q 'business-20 negotiation answered: control connection on TCP $((PORT + 2001))' '$d/log'" "dmsdp: session negotiation answered with the control port"
expect "grep -q 'dmsdp: ENCRYPTED' '$d/log' && grep -q 'time sync answered' '$d/log'" "dmsdp: encryption chosen, time sync answered"
expect "grep -q 'dmsdp: device info 101 sent: {\"deviceId\":\"214865AD' '$d/log' && grep -q 'display service 102 sent' '$d/log'" "dmsdp: our 101 and display 102 sent"
expect "grep -q 'PHONE OFFERS HISIGHT (screen projection) on TCP 50123' '$d/log'" "dmsdp: HiSight port logged"
expect "grep -q 'first keep-alive from the phone' '$d/log' && grep -q 'keep-alive [1-9][0-9]*/[1-9]' '$d/result'" "dmsdp: keep-alive both ways"
expect "grep -q '已到投屏前一步' '$d/said'" "dmsdp: shown on the display"
expect "! grep -q 024680 '$d/log'" "pair: the PIN is not in the log"
expect "grep -q '连接码 024680' '$d/said'" "pair: the PIN is shown on the display"
expect "grep -q 'HiCar 认证成功' '$d/said'" "pair: success shown on the display"
expect "[ \$(grep -c '^seed [0-9A-F]\{64\}$' '$ST') -eq 1 ] && [ \$(grep -c '^peer ' '$ST') -eq 1 ]" "pair: unit identity and one phone saved"
expect "grep -q '^peer 46464545444443434242414139393838373736363535343433333232313130304646454544444343424241413939383837373636353534343333323231313030 ' '$ST'" "pair: the phone's auth id saved"
expect "[ ! -e '$ST.tmp' ]" "pair: no temporary file left"
cp "$ST" "$WORK/hichain.paired"
net reconnect DISPLAY_PORT --state "$ST" --input-features 3 --primary-input 2
expect "grep -q 'car info {\"CONNECT_ABILITY_KEY\":\"2\",\"CAR_MODE_ID\":\"00048000\",\"CAR_BRAND\":\"Mazda\",\"INPUT_FEATURES\":\"3\",\"PRIMARY_INPUT\":\"2\"}' '$WORK/net-reconnect/log'" "(14.15) reconnect: car info carries INPUT_FEATURES 3 and PRIMARY_INPUT 2 (the knob for projected apps)"
expect "grep -q 'car info {\"CONNECT_ABILITY_KEY\":\"2\",\"CAR_MODE_ID\":\"00048000\",\"CAR_BRAND\":\"Mazda\"}' '$WORK/net-pair/log'" "(14.15) without input_features / primary_input: car info as before"
expect "grep -q 'trusted reconnect, DMSDP encrypted' '$WORK/net-reconnect/result'" "reconnect: STS with the saved record, no PIN, then DMSDP with its key"
expect "cmp -s '$ST' '$WORK/hichain.paired'" "reconnect: pairing record unchanged"
expect "! grep -q '连接码' '$WORK/net-reconnect/said' 2>/dev/null" "reconnect: no PIN note"
net wrongpin AUTH_FAILED --state "$ST" --pin 024680
expect "grep -q 'HiChain error 17 on our side' '$WORK/net-wrongpin/result'" "wrong PIN: error 17 (proof check failed)"
expect "cmp -s '$ST' '$WORK/hichain.paired'" "wrong PIN: pairing record unchanged"
netn untrusted untrusted AUTH_FAILED --state "$WORK/none.dat"
expect "grep -q 'not paired with this unit' '$WORK/net-untrusted/result' && [ ! -e '$WORK/none.dat' ]" "unknown phone without PIN: refused, nothing saved"
printf 'garbage\n' > "$WORK/bad.dat"
netn badstate pair DISPLAY_PORT --state "$WORK/bad.dat" --pin 135790
expect "[ -e '$WORK/bad.dat.bad' ] && grep -q '^peer ' '$WORK/bad.dat'" "unreadable record moved aside, a new one saved"
net noauth AUTH_NO_CONNECT
expect "grep -q 'never connected there' '$WORK/net-noauth/result'" "accepted but never connected: AUTH_NO_CONNECT"

#@section dmsdp
echo "DMSDP variants (probe 9)"
PMODE=nodisplay; netn nodisplay pair DMSDP_OK --state "$WORK/v1.dat" --pin 111111 --no-display
expect "grep -q 'devices exchanged (phone \"FakePhone\", services mask 0x0027ffff), no HiSight port' '$WORK/net-nodisplay/result'" "no display declared: DMSDP_OK, no HiSight port"
PMODE=noconnect; netn dmnoconn pair DMSDP_NO_CONNECT --state "$WORK/v2.dat" --pin 222222
expect "grep -q 'business 20 accepted on TCP' '$WORK/net-dmnoconn/result'" "business 20 accepted, no connection: DMSDP_NO_CONNECT"
PMODE=reject; netn dmoff pair AUTH_OK --state "$WORK/v3.dat" --pin 333333 --no-dmsdp
expect "grep -q 'business 20 (DMSDP) 1 time' '$WORK/net-dmoff/result' && grep -q 'rejecting it: business 20 (DMSDP) is switched off' '$WORK/net-dmoff/log'" "dmsdp=0: probe 8 behaviour"
#@section hisight
echo "HiSight screen projection (probe 10)"
PMODE=hisight; netn hisight pair VIDEO_OK --state "$WORK/v6.dat" --pin 666666
d=$WORK/net-hisight
expect "[ -s '$d/expected.h264' ] && cmp -s '$d/video.h264' '$d/expected.h264'" "video.h264 holds exactly the access units the phone sent"
expect "grep -q 'HiSight H.264 800x480@30: 12 frame(s)' '$d/result' && grep -q '1 key frame(s), SPS yes, PPS yes' '$d/result'" "VIDEO_OK names size, frames, key frame, SPS/PPS"
expect "grep -q 'HISIGHT NEGOTIATED: H.264 800x480 at 30 fps' '$d/log' && grep -q 'hisight: PLAY accepted' '$d/log' && grep -q 'ending the projection (TEARDOWN)' '$d/log'" "negotiated, PLAY, TEARDOWN after the recording time"
expect "grep -q 'HISIGHT VIDEO: first frame' '$d/log' && grep -q 'hisight: frame 1: ' '$d/log'" "first frames logged"
expect "grep -q '收到投屏画面' '$d/said'" "the display is told when video arrives"
PMODE=hisight; netn hsnovid pair VIDEO_OK --state "$WORK/v7.dat" --pin 777777 --hisight-seconds 1 --video-out /nonexistent/dir/v.h264
expect "grep -q 'hisight: video file /nonexistent/dir/v.h264' '$WORK/net-hsnovid/log' && grep -q 'bytes to v.h264' '$WORK/net-hsnovid/result'" "unwritable video file: logged, the session still runs"
PMODE=display

#@section live
echo "live view and audio (probe 10.1)"
# viewer input: BE32 length || access unit; it must start at a key frame (SPS) and be a run of the phone's frames
viewcheck() {  # viewcheck <viewer input> <expected.h264>
    python3 - "$1" "$2" <<'PYEOF'
import struct, sys
d, exp = open(sys.argv[1], "rb").read(), open(sys.argv[2], "rb").read()
aus, i = [], 0
while i + 4 <= len(d):
    n = struct.unpack(">I", d[i:i + 4])[0]; aus.append(d[i + 4:i + 4 + n]); i += 4 + n
assert i == len(d) and aus, (i, len(d))
assert aus[0][4] & 0x1f == 7, "first unit is not SPS"
assert b"".join(aus) in exp, "not a run of the phone's frames"
print(len(aus))
PYEOF
}
# 11: the knob as recorded key events (host struct input_event: timeval, type, code, value): pressed,
# turned cw and ccw, BACK with an auto-repeat, and an unknown key (H); EV_SYN in between
# (the ARM build under qemu reads the CMU's 32-bit layout, 16 bytes; the host build its own, 24)
python3 - "$WORK/knob.ev" "$KNOB_FMT" <<'PYEOF'
import struct, sys
ev = lambda t, c, v: struct.pack(sys.argv[2], 0, 0, t, c, v)
seq = [(28, 1), (28, 0), (50, 1), (50, 0), (49, 1), (49, 0), (14, 1), (14, 2), (14, 0), (35, 1), (35, 0)]
open(sys.argv[1], "wb").write(b"".join(ev(1, c, v) + ev(0, 0, 0) for c, v in seq))
PYEOF
for v in TCP UDP; do
    nm=live$v; d=$WORK/net-$nm; mkdir -p "$d"
    [ $v = UDP ] && export FAKE_PHONE_VERSION=14.2.0.400
    kdev=$WORK/knob.ev; [ $v = UDP ] && kdev=/nonexistent/knob   # UDP: no knob device
    export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=4 FAKE_PHONE_AAC="$d/expected.aac" FAKE_PHONE_KEYS_OUT="$d/keys.txt"
    # 12: TCP: more music (run 023's 12-byte header) while the projection is shown, to the player
    [ $v = TCP ] && export FAKE_PHONE_AUDIO_LATE=2.5 FAKE_PHONE_AUDIO_LATE_OUT="$d/expected-play.bin" FAKE_AUDIO_OUT="$d/play-in.bin"
    PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8$v.dat" --pin 888888 --view "$WORK/fake-view" \
        --view-log "$d/view-live.log" --view-seconds 1 --audio-out "$d/audio.aac" --keys-dev "$kdev" --audio-log "$d/audio-play.log"
    unset FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_AAC FAKE_PHONE_VERSION FAKE_PHONE_KEYS_OUT FAKE_PHONE_AUDIO_LATE FAKE_PHONE_AUDIO_LATE_OUT FAKE_AUDIO_OUT
    if [ $v = TCP ]; then
        expect "[ -s '$d/play-in.bin' ] && cmp -s '$d/play-in.bin' '$d/expected-play.bin'" "$nm: (12) the player got the music frames without their 12-byte header, whole and in order"
        expect "grep -q '^PLAY PLAYED: 30 AAC frame(s) and 0 PCM chunk(s) to 1 player(s), 0 dropped, 0 stream switch(es), 0 output switch(es) by hand; players: AAC@MLENT PLAYED 30; sessions: ' '$d/result' && grep -q 'PLAY: following stream SSRC 0x000203e9' '$d/log'" "$nm: (12) PLAY stage line, the stream followed"
        expect "[ \$(ls '$d'/audio-*.aac 2>/dev/null | wc -l) -eq 3 ] && cmp -s '$d/audio-000103f0.aac' '$d/expected.aac'" "$nm: (12.2) every stream recorded on its own, the music bus byte for byte"
        expect "grep -q 'args: --audio entertainmentMl --am-stream MLENT --seconds 6 ' '$d/audio-play.log'" "$nm: (12) player asked for entertainmentMl with the MLENT focus"
        expect "[ \"\$(tr '\n' '|' < '$d/keys.txt')\" = 'down 23|up 23|down 22|up 22|down 21|up 21|down 4|up 4|' ]" "$nm: knob press / cw / ccw / BACK reached the phone as Android keys 23 / 22 / 21 / 4, down and up ($(tr '\n' '|' < "$d/keys.txt"))"
        expect "grep -q '^KEYS SENT: 11 knob event(s), 8 key(s) sent to the phone, 2 not mapped, 0 failed' '$d/result'" "$nm: KEYS stage line (repeat not resent, unknown key not sent)"
        expect "grep -q 'KEYS: back (code 14) repeat' '$d/log' && grep -q 'KEYS: key (code 35) down -> not mapped' '$d/log' && grep -q 'KEYS: knob given back to the unit' '$d/log'" "$nm: every key event logged, the knob given back"
        expect "grep -q '之后 1 秒可用旋钮操作手机' '$d/said'" "$nm: the user is told the knob works, before the GUI goes transparent"
    else
        expect "[ ! -s '$d/keys.txt' ] && grep -q 'KEYS: /nonexistent/knob: ' '$d/log' && grep -q '^KEYS NO_KNOB: 0 knob event(s), 0 key(s) sent' '$d/result'" "$nm: no knob device: said why, nothing sent, projection unaffected"
        expect "grep -q '^PLAY NO_AUDIO: 0 AAC frame(s) and 0 PCM chunk(s) to 0 player(s)' '$d/result'" "$nm: (12) no music while shown: PLAY NO_AUDIO, no player started"
    fi
    expect "[ -s '$d/video.h264' ] && python3 -c \"import sys; v=open('$d/video.h264','rb').read(); e=open('$d/expected.h264','rb').read(); sys.exit(not e.startswith(v))\"" "$nm: the recording is the start of what the phone sent"
    expect "grep -q '^VIEW_LIVE SHOWN: fake viewer, [1-9][0-9]* bytes ([1-9][0-9]* frames to the viewer, 0 dropped)' '$d/result'" "$nm: live view stage line"
    expect "grep -q 'args: .*--gui-alpha 0 ' '$d/view-live.log' && grep -q 'view: fb0' '$d/log'" "$nm: viewer told to make the GUI transparent (10.2), the probe restores fb0 after it"
    expect "n=\$(viewcheck '$d/view-in.bin' '$d/expected.h264') && [ \"\$n\" -ge 5 ]" "$nm: the viewer got whole frames from a key frame on"
    expect "grep -q 'speaker service 102 sent' '$d/log' && grep -q 'AUDIO FOCUS message type 1: 1' '$d/log'" "$nm: speaker declared, focus message logged"
    nrtp=41; [ $v = TCP ] && nrtp=71
    expect "grep -q '^AUDIO RECEIVED: 1 trigger(s), SETUP $v 1/1 accepted' '$d/result' && grep -q 'RTP $nrtp (AB BE16 IV16 AES-CTR(RTP)), unrecognised 0' '$d/result'" "$nm: audio over $v, every packet decrypted"
    expect "grep -q 'streams: 0x000103f0 bus 8 x40, 0x000c03e8 bus 0 x1' '$d/result' && cmp -s '$d/audio.aac' '$d/expected.aac'" "$nm: two buses seen, the music bus recorded byte for byte"
done

#@section prompts
echo "independent HiCar playback for media, assistant and navigation"
nm=prompts; d=$WORK/net-$nm; mkdir -p "$d"
export FAKE_PHONE_STREAM_SECONDS=6 FAKE_PHONE_AUDIO_LATE=2.5 FAKE_PHONE_AUDIO_LATE_OUT="$d/expected-play.bin"
export FAKE_PHONE_SPLIT_AUDIO=1 FAKE_AUDIO_OUT="$d/play-in.bin" FAKE_PHONE_AAC="$d/expected.aac" FAKE_PHONE_VERSION=14.2.0.400
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v9prompts.dat" --pin 888889 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 3 --no-keys --audio-log "$d/audio-play.log" --split-audio 1 --volume-popup 1 --music-gain-db -1
unset FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_AUDIO_LATE FAKE_PHONE_AUDIO_LATE_OUT FAKE_PHONE_SPLIT_AUDIO FAKE_AUDIO_OUT FAKE_PHONE_AAC FAKE_PHONE_VERSION
expect "cmp -s '$d/play-in.bin' '$d/expected-play.bin' && cmp -s '$d/play-in.bin.voice' '$d/expected-play.bin.voice' && cmp -s '$d/play-in.bin.nav' '$d/expected-play.bin.nav'" "$nm: overlapping voice and navigation packets are delivered to the correct players without replacing music"
expect "grep -q -- '--audio vrGeneric --am-stream SYSVR .*--require-focus' '$d/audio-play.log.voice' && grep -q -- '--audio informationNavi --am-stream Navi .*--require-focus' '$d/audio-play.log.nav'" "$nm: assistant and navigation require their own audio focus"
expect "grep -q 'PROMPT SYSVR: 1 queued, 0 dropped; releasing focus' '$d/log' && grep -q 'PROMPT Navi: 1 queued, 0 dropped; releasing focus' '$d/log' && grep -q -- '--volume-popup' '$d/view-live.log'" "$nm: prompt focus releases after idle and the live viewer receives its volume flag"
expect "grep -q -- '--audio entertainmentMl --am-stream MLENT .*--gain-db -1' '$d/audio-play.log' && ! grep -q -- '--gain-db' '$d/audio-play.log.voice' && ! grep -q -- '--gain-db' '$d/audio-play.log.nav'" "$nm: (14.14) music_gain_db reaches the music player only, prompts keep their level"

#@section mic
echo "the car's microphone for the phone (probe 13)"
# The phone asks for mic1 during the projection: 200 + the car's crypto offer, the crypto selected,
# the format, SETUP (its UDP port), PLAY; the car captures (here a paced 1 kHz tone at -12 dBFS from a
# fake capture command; the first device "bad" fails at once, so "good" is used), encodes and sends
# AAC in encrypted RTP from the audio port until the phone's TEARDOWN.
nm=mic; d=$WORK/net-$nm; mkdir -p "$d"
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=4 FAKE_PHONE_MIC=0.5 FAKE_PHONE_MIC_WINDOWS=2 FAKE_PHONE_MIC_OUT="$d/mic-rx.aac" FAKE_PHONE_VERSION=14.2.0.400 FAKE_PHONE_KEYS_OUT="$d/keys.txt" FAKE_PHONE_NAV=1
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8mic.dat" --pin 868686 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 1 --keys-dev /nonexistent/knob \
    --mic-cmd "exec sh $WORK/fakemic.sh {dev}" --mic-device bad,good --mic-out "$d/mic.aac" --mic-log "$d/mic.log" --nav-out "$d/navdata.jsonl"
unset FAKE_PHONE_MIC_WINDOWS FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_MIC FAKE_PHONE_MIC_OUT FAKE_PHONE_VERSION FAKE_PHONE_KEYS_OUT FAKE_PHONE_NAV
expect "grep -q 'NAV META request 1 sent (module 1 type 514): {\"RequestAAData\":4}' '$d/log' && grep -q 'NAV META answer 1: .*(navigation GRANTED)' '$d/log'" "$nm: (13.2) navigation metadata asked for on 514, the answer read"
expect "[ \$(wc -l < '$d/navdata.jsonl') -eq 3 ] && grep -q '太平洋公路' '$d/navdata.jsonl' && grep -q '\"type\": \"remove\"' '$d/navdata.jsonl'" "$nm: (13.2) every 527 record kept in navdata.jsonl, UTF-8 road names whole"
expect "grep -q '^NAV DATA: model 00048000, [12] request(s) {\"RequestAAData\":4}, 1 answer(s), 3 navigation record(s)' '$d/result'" "$nm: (13.2) NAV stage line ($(grep '^NAV' \"$d/result\" 2>/dev/null))"
expect "grep -q 'mic service 102 sent: .*\"serviceId\":\"mic1\",\"serviceType\":2,\"properties\":{\"2003\":\"48000\"' '$d/log' && grep -q 'device info 101 sent: .*\"5002\":true' '$d/log'" "$nm: microphone declared (device info 5002, service 102 mic1)"
expect "grep -q 'MIC: the phone wants the microphone (mic1, data session 9)' '$d/log' && grep -q 'MIC: crypto selected (CryptoVer 1, CryptoSwitch 222, aes128-ctr), 200 sent\$' '$d/log' && grep -q 'MIC: format SampleRate=48000;Format=16;ChannelNum=2;Codec=0, 200 sent\$' '$d/log' && grep -q 'MIC ON: mic1 data session 9, sending to ' '$d/log'" "$nm: request, crypto, format, SETUP and PLAY answered"
expect "grep -q 'MIC: capture from bad ended' '$d/log' && grep -q 'no such device: bad' '$d/mic.log' && grep -q 'MIC: first capture data from good' '$d/log'" "$nm: a capture device that fails: the next one is used"
expect "grep -q 'MIC level good: rms -15\\.[0-9] dB, peak -12\\.[0-9] dB' '$d/log'" "$nm: the level is logged every second ($(grep -m1 'MIC level good' "$d/log" | sed 's/.*MIC level //'))"
expect "grep -q '^MIC SENT: declared yes, 2 request(s), 2 SETUP, 2 PLAY, 2 session(s), 2 capture start(s), [0-9]* frame(s) sent' '$d/result' && grep -q 'MIC OFF (the phone stopped listening): good ' '$d/log'" "$nm: MIC stage line, stopped by the TEARDOWN ($(grep '^MIC' "$d/result" 2>/dev/null | cut -c1-120))"
expect "grep -q 'MIC: capture from good already running: 0.[0-9]* s sent from before the window' '$d/log' && ! grep -q 'MIC: capture 3 from' '$d/log'" "$nm: (13.2.1) the second listening window keeps the running capture and sends the last 0.3 s first ($(grep -E "already running|MIC: capture [0-9]|MIC (ON|OFF)" "$d/log" | sed "s/^.*] //" | tr "
" "|" | cut -c1-600))"
expect "[ -s '$d/mic-rx.aac' ] && cmp -s '$d/mic.aac' '$d/mic-rx.aac'" "$nm: the phone got every frame the car kept in mic.aac, decrypted, in order"
if command -v ffmpeg > /dev/null 2>&1; then   # a native one (the work folder is not visible to a Windows ffmpeg.exe)
    expect "ffmpeg -v error -i '$d/mic-rx.aac' -f s16le - 2>/dev/null | python3 -c \"import sys,struct,math; b=sys.stdin.buffer.read(); s=struct.unpack('<%dh'%(len(b)//2),b)[4096:]; r=math.sqrt(sum(x*x for x in s)/len(s)); sys.exit(not 5000<r<6400)\"" "$nm: what the phone got decodes to the tone's level (FFmpeg)"
fi

#@section lost
echo "the stick pulled during the live view (probe 13.1)"
# Runs 035 / 036: pulling the phone or the stick left the last picture frozen (the live view ran on for
# its 300 s with the GUI hidden). Here the run's log folder is deleted 1 s into a 60 s live view (what
# a pulled stick looks like to the probe): the live view, sound and microphone must end at once.
nm=lost; d=$WORK/net-$nm; mkdir -p "$d/stick/run"; PORT=$((PORT + 1))
printf '%s\n' "$SAY" > "$d/say.sh"
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=30 FAKE_PHONE_KEYS_OUT="$d/keys.txt"
"$PROBE" --no-usb --port "$PORT" --auth-port $((PORT + 1000)) --dmsdp-port $((PORT + 2000)) --audio-port $((PORT + 3000)) --wait-connect 8 \
    --session 4 --auth-wait 3 --after-auth 2 --dmsdp-wait 3 --after-dmsdp 1 --hisight-seconds 1 --hisight-wait 10 \
    --video-out "$d/video.h264" --say "$d/say.sh" --log "$d/stick/run/log" --result "$d/result" \
    --state "$WORK/v8lost.dat" --pin 878787 --view "$WORK/fake-view" --view-log "$d/view-live.log" --view-seconds 60 \
    --keys-dev /nonexistent/knob &
pid=$!
(   for _ in $(seq 1 300); do grep -q 'VIEW: live view started' "$d/stick/run/log" 2>/dev/null && break; sleep 0.1; done
    sleep 1
    exec 9< "$d/stick/run/log"
    rm -rf "$d/stick/run"; date +%s > "$d/pulled"
    while kill -0 "$pid" 2>/dev/null; do sleep 0.2; done
    date +%s > "$d/ended"; cat <&9 > "$d/log" ) &
helper=$!
for _ in 1 2 3 4 5 6 7 8 9 10; do grep -q "listening on 0.0.0.0:$PORT" "$d/stick/run/log" 2>/dev/null && break; sleep 0.3; done
FAKE_PHONE_AUDIO_PORT=$((PORT + 3000)) \
FAKE_PHONE_H264="$d/expected.h264" python3 "$HERE/fake_phone.py" "$PORT" pair "$WORK/phone.json" hisight > "$d/phone.out" 2>&1
wait "$pid"; wait "$helper"
unset FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_KEYS_OUT
expect "grep -q 'LOST: the stick is gone ($d/stick/run): the live view, the sound and the microphone end now' '$d/log' && grep -q 'VIEW: live view ended' '$d/log'" "$nm: the pulled stick is noticed, the live view ended"
expect "[ -s '$d/pulled' ] && [ \$((\$(cat '$d/ended') - \$(cat '$d/pulled'))) -le 6 ]" "$nm: the run ended within 6 s of the pull ($(( $(cat "$d/ended" 2>/dev/null || echo 99) - $(cat "$d/pulled" 2>/dev/null || echo 0) )) s), not after the 60 s live view"
expect "grep -q '^VIEW_LIVE .*; ended early: the stick is gone' '$d/result'" "$nm: VIEW_LIVE stage line says why it ended early"

#@section home
echo "held and short HOME both go to the phone, projection stays active"
nm=home; d=$WORK/net-$nm; mkdir -p "$d"
rm -f "$WORK/knob2.fifo"; mkfifo "$WORK/knob2.fifo"
python3 - "$WORK/knob2.fifo" "$KNOB_FMT" "$d/log" <<'PYEOF' &
import struct, sys, time
ev = lambda t, c, v: struct.pack(sys.argv[2], 0, 0, t, c, v)
def wait_for(text, tries=300):
    for _ in range(tries):
        try:
            if text in open(sys.argv[3], errors="replace").read(): return True
        except OSError:
            pass
        time.sleep(0.05)
    return False
f = open(sys.argv[1], "wb", buffering=0)
wait_for("KEYS: knob on")
time.sleep(0.3)
f.write(ev(1, 102, 1)); time.sleep(1.2); f.write(ev(1, 102, 2) + ev(1, 102, 0))
time.sleep(0.3)
f.write(ev(1, 28, 1) + ev(1, 28, 0))
time.sleep(0.3)
time.sleep(0.5)
f.write(ev(1, 102, 1) + ev(0, 0, 0) + ev(1, 102, 0) + ev(0, 0, 0))                            # short HOME: to the phone
time.sleep(8); f.close()
PYEOF
kw=$!
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=20 FAKE_PHONE_KEYS_OUT="$d/keys.txt" FAKE_PHONE_VERSION=14.2.0.400 FAKE_PHONE_LEAVES=1   # 20 s: room for the key script on a busy machine
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8home.dat" --pin 818282 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 0 --keys-dev "$WORK/knob2.fifo" --home-hold-ms 1000 --audio-log "$d/audio-play.log"   # 0 as resident (14.1)
unset FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_KEYS_OUT FAKE_PHONE_VERSION FAKE_PHONE_LEAVES
kill $kw 2>/dev/null; wait $kw 2>/dev/null
expect "grep -q 'KEYS: home (code 102) long release' '$d/log' && ! grep -q 'VIEW: hidden' '$d/log'" "$nm: long HOME keeps projection active"
expect "[ \$(grep -c 'VIEW: live view started' '$d/log') -eq 1 ]" "$nm: one viewer throughout"
expect "[ \"\$(tr '\n' '|' < '$d/keys.txt')\" = 'down 3|up 3|down 23|up 23|down 3|up 3|' ]" "$nm: HOME, knob, HOME reach the phone once each"
expect "! grep -q -- '--seconds 0 ' '$d/view-live.log' '$d/audio-play.log' 2>/dev/null && { [ ! -f '$d/audio-play.log' ] || grep -q -- '--seconds 100000000' '$d/audio-play.log'; } && grep -q -- 'view: args: --seconds 100000000 ' '$d/view-live.log' && ! grep -q 'ended at once' '$d/view-live.log'" "$nm: (14.1) view_seconds 0 reaches the viewer as no limit, not as --seconds 0"

#@section caricon
echo "the car icon in HiCar takes the unit's screen back (probe 14.2, resident)"
# 4 s into the projection the phone sends 103 action 202 on display1 (what the car icon in HiCar's
# launcher sends, run 025): HiCar is hidden, the session goes on; a long HOME shows
# it again and the car tells the phone (103 action 203).
nm=caricon; d=$WORK/net-$nm; mkdir -p "$d"
rm -f "$WORK/knob3.fifo"; mkfifo "$WORK/knob3.fifo"
python3 - "$WORK/knob3.fifo" "$KNOB_FMT" "$d/log" <<'PYEOF' &
import struct, sys, time
ev = lambda t, c, v: struct.pack(sys.argv[2], 0, 0, t, c, v)
def wait_for(text, tries=400):
    for _ in range(tries):
        try:
            if text in open(sys.argv[3], errors="replace").read(): return True
        except OSError:
            pass
        time.sleep(0.05)
    return False
f = open(sys.argv[1], "wb", buffering=0)
wait_for("VIEW: hidden by the car icon in HiCar")
f.close(); f = open(sys.argv[1], "wb", buffering=0)                                         # the probe reopened the knob (watch)
time.sleep(0.5)
f.write(ev(1, 102, 1) + ev(0, 0, 0)); time.sleep(1.2); f.write(ev(1, 102, 0) + ev(0, 0, 0))   # long HOME: show
wait_for("VIEW: shown again by a long HOME")
time.sleep(8); f.close()
PYEOF
kw=$!
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=20 FAKE_PHONE_KEYS_OUT="$d/keys.txt" FAKE_PHONE_VERSION=14.2.0.400 FAKE_PHONE_LEAVES=1 FAKE_PHONE_RETURN_CAR=4
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8icon.dat" --pin 838383 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 0 --keys-dev "$WORK/knob3.fifo" --home-hold-ms 1000
unset FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_KEYS_OUT FAKE_PHONE_VERSION FAKE_PHONE_LEAVES FAKE_PHONE_RETURN_CAR
kill $kw 2>/dev/null; wait $kw 2>/dev/null
expect "grep -q 'RETURN TO CAR (1): the car icon in HiCar was chosen' '$d/log' && grep -q 'VIEW: hidden by the car icon in HiCar (1)' '$d/log'" "$nm: the phone's 103 action 202 hides HiCar (the unit's screen back)"
expect "grep -q 'VIEW: shown again by a long HOME' '$d/log' && grep -q 'display status 103 sent: action 203 ' '$d/log'" "$nm: a long HOME shows it again and tells the phone (103 action 203)"
expect "! grep -q 'hisight: ending the projection (TEARDOWN)' \"\$(sed -n '/VIEW: hidden by the car icon/,/VIEW: shown again/p' '$d/log' > '$d/hidden-part'; echo '$d/hidden-part')\"" "$nm: the session went on while hidden (no TEARDOWN)"

#@section rehome
echo "hidden by the car icon, shown again by a double HOME; keys logged while hidden (probe 14.6)"
nm=rehome; d=$WORK/net-$nm; mkdir -p "$d"
rm -f "$WORK/knob5.fifo"; mkfifo "$WORK/knob5.fifo"
python3 - "$WORK/knob5.fifo" "$KNOB_FMT" "$d/log" <<'PYEOF' &
import struct, sys, time
ev = lambda t, c, v: struct.pack(sys.argv[2], 0, 0, t, c, v)
def wait_for(text, tries=400):
    for _ in range(tries):
        try:
            if text in open(sys.argv[3], errors="replace").read(): return True
        except OSError:
            pass
        time.sleep(0.05)
    return False
f = open(sys.argv[1], "wb", buffering=0)
wait_for("VIEW: hidden by the car icon in HiCar")
f.close(); f = open(sys.argv[1], "wb", buffering=0)                                         # the probe reopened the knob (watch)
time.sleep(0.5)
f.write(ev(1, 50, 1) + ev(0, 0, 0) + ev(1, 50, 0) + ev(0, 0, 0))                              # hidden: a knob turn, only logged
f.write(ev(1, 102, 1) + ev(0, 0, 0) + ev(1, 102, 0) + ev(0, 0, 0)); time.sleep(0.25)          # HOME, HOME: a double HOME
f.write(ev(1, 102, 1) + ev(0, 0, 0) + ev(1, 102, 0) + ev(0, 0, 0))
wait_for("VIEW: shown again by")
time.sleep(8); f.close()
PYEOF
kw=$!
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=20 FAKE_PHONE_KEYS_OUT="$d/keys.txt" FAKE_PHONE_VERSION=14.2.0.400 FAKE_PHONE_LEAVES=1 FAKE_PHONE_RETURN_CAR=4
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8rehome.dat" --pin 868787 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 0 --keys-dev "$WORK/knob5.fifo" --home-hold-ms 1000
unset FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_KEYS_OUT FAKE_PHONE_VERSION FAKE_PHONE_LEAVES FAKE_PHONE_RETURN_CAR
kill $kw 2>/dev/null; wait $kw 2>/dev/null
expect "grep -q 'KEYS (hidden): turn cw (code 50) down' '$d/log' && grep -q 'KEYS (hidden): home (code 102) down' '$d/log'" "$nm: every key is logged while hidden"
expect "grep -q 'KEYS: home (code 102) double release' '$d/log' && grep -q 'VIEW: shown again by a double HOME' '$d/log' && grep -q 'display status 103 sent: action 203 ' '$d/log'" "$nm: a double HOME shows HiCar again (and tells the phone)"
expect "[ ! -s '$d/keys.txt' ] || ! grep -q 'down 22' '$d/keys.txt'" "$nm: the knob turn while hidden did not reach the phone"

#@section button
echo "the home screen's HiCar button: state while a picture exists, a press shows HiCar again (probe 14.7)"
nm=button; d=$WORK/net-$nm; mkdir -p "$d"; bport=$((PORT + 1 + 4000))
python3 - "$bport" "$d/log" "$d/http.txt" <<'PYEOF' &
import sys, time, urllib.request, urllib.error
port, log, out = int(sys.argv[1]), sys.argv[2], sys.argv[3]
def wait_for(text, tries=400):
    for _ in range(tries):
        try:
            if text in open(log, errors="replace").read(): return True
        except OSError:
            pass
        time.sleep(0.05)
    return False
def get(path):
    try:
        r = urllib.request.urlopen("http://127.0.0.1:%d%s?n=1" % (port, path), timeout=3)
        return "%d %s %d" % (r.status, r.headers.get("Content-Type"), len(r.read()))
    except urllib.error.HTTPError as e:
        return "%d" % e.code
    except OSError as e:
        return "refused"
with open(out, "w") as f:
    wait_for("BUTTON: listening")
    for _ in range(100):                                   # until the live view is up
        s = get("/state.gif")
        if s.startswith("200"): break
        time.sleep(0.1)
    f.write("shown %s\n" % s)
    f.write("shownview %s\n" % get("/view.gif"))
    f.write("other %s\n" % get("/other.gif"))
    wait_for("VIEW: hidden by the car icon in HiCar")
    f.write("hidden %s\n" % get("/state.gif"))
    f.write("hiddenview %s\n" % get("/view.gif"))
    f.write("press %s\n" % get("/show.gif"))
    wait_for("VIEW: shown again by the HiCar button")
    f.write("againview %s\n" % get("/view.gif"))
    wait_for("RESULT ", 1200)
    f.write("after %s\n" % get("/state.gif"))
PYEOF
kw=$!
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=12 FAKE_PHONE_KEYS_OUT="$d/keys.txt" FAKE_PHONE_VERSION=14.2.0.400 FAKE_PHONE_LEAVES=1 FAKE_PHONE_RETURN_CAR=4
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8button.dat" --pin 868787 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 0 --home-hold-ms 1000 --button-port "$bport"
unset FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_KEYS_OUT FAKE_PHONE_VERSION FAKE_PHONE_LEAVES FAKE_PHONE_RETURN_CAR
wait $kw 2>/dev/null
expect "grep -qx 'shown 200 image/gif 43' '$d/http.txt' && grep -qx 'hidden 200 image/gif 43' '$d/http.txt'" "$nm: state answers a GIF while HiCar is shown and while hidden ($(tr '\n' '|' < "$d/http.txt" 2>/dev/null))"
expect "grep -qx 'other 404' '$d/http.txt'" "$nm: another path is 404"
expect "grep -qx 'shownview 200 image/gif 43' '$d/http.txt' && grep -qx 'hiddenview 404' '$d/http.txt' && grep -qx 'againview 200 image/gif 43' '$d/http.txt'" "$nm: /view.gif only while HiCar's picture is on screen (volume bar over it)"
expect "grep -qx 'press 200 image/gif 43' '$d/http.txt' && grep -q 'VIEW: shown again by the HiCar button' '$d/log' && grep -q 'display status 103 sent: action 203 ' '$d/log'" "$nm: a press shows HiCar again (and tells the phone)"
expect "grep -qx 'after refused' '$d/http.txt'" "$nm: no session, no listener (button off)"
expect "grep -q 'BUTTON: port $bport served, [0-9]* state request(s), 1 HiCar button press(es)' '$d/log'" "$nm: summary line"

#@section camera
echo "the reverse camera hides HiCar, nothing shows it while reversing, its end shows it again (probe 14.12)"
nm=camera; d=$WORK/net-$nm; mkdir -p "$d"; cport=$((PORT + 2 + 4000))
python3 - "$cport" "$d/log" "$d/http.txt" <<'PYEOF' &
import sys, time, urllib.request, urllib.error
port, log, out = int(sys.argv[1]), sys.argv[2], sys.argv[3]
def wait_for(text, tries=400):
    for _ in range(tries):
        try:
            if text in open(log, errors="replace").read(): return True
        except OSError:
            pass
        time.sleep(0.05)
    return False
def get(path):
    try:
        r = urllib.request.urlopen("http://127.0.0.1:%d%s?n=1" % (port, path), timeout=3)
        return "%d" % r.status
    except urllib.error.HTTPError as e:
        return "%d" % e.code
    except OSError:
        return "refused"
with open(out, "w") as f:
    wait_for("BUTTON: listening")
    for _ in range(100):
        s = get("/state.gif")
        if s.startswith("200"): break
        time.sleep(0.1)
    f.write("shown %s\n" % s)
    f.write("on %s\n" % get("/camera-on.gif"))
    f.write("hidden %s\n" % wait_for("VIEW: hidden by the reverse camera"))
    f.write("on-again %s\n" % get("/camera-on.gif"))
    f.write("press %s\n" % get("/show.gif"))
    time.sleep(0.5)
    f.write("off %s\n" % get("/camera-off.gif"))
    f.write("back %s\n" % wait_for("VIEW: shown again by the end of the reverse camera"))
PYEOF
kw=$!
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=12 FAKE_PHONE_KEYS_OUT="$d/keys.txt" FAKE_PHONE_VERSION=14.2.0.400 FAKE_PHONE_LEAVES=1
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8camera.dat" --pin 869191 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 0 --keys-dev /nonexistent/knob --home-hold-ms 1000 --button-port "$cport"
unset FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_KEYS_OUT FAKE_PHONE_VERSION FAKE_PHONE_LEAVES
wait $kw 2>/dev/null
expect "grep -qx 'on 200' '$d/http.txt' && grep -qx 'hidden True' '$d/http.txt' && grep -q 'CAMERA: the reverse camera is on (1): hiding HiCar' '$d/log'" "$nm: /camera-on.gif hides HiCar ($(tr '\n' '|' < "$d/http.txt" 2>/dev/null))"
expect "[ \$(grep -c 'CAMERA: the reverse camera is on' '$d/log') -eq 1 ] && grep -q 'VIEW: not shown by the HiCar button: the reverse camera is on' '$d/log'" "$nm: said again it is one camera time; the HiCar button does not show HiCar over the camera"
expect "grep -qx 'back True' '$d/http.txt' && grep -q 'CAMERA: the reverse camera is off: showing HiCar again' '$d/log' && [ \$(grep -c 'VIEW: live view started' '$d/log') -eq 2 ]" "$nm: /camera-off.gif shows HiCar again (a new viewer)"
expect "! grep -q 'display status 103 sent: action 203' '$d/log' && ! grep -q 'hisight: ending the projection (TEARDOWN)' \"\$(sed -n '/hidden by the reverse camera/,/shown again by the end/p' '$d/log' > '$d/hidden-part'; echo '$d/hidden-part')\"" "$nm: the phone is not told (it did not hide HiCar), the session went on"
expect "grep -q 'BUTTON: port $cport served, [0-9]* state request(s), 1 HiCar button press(es), 1 reverse camera time(s)' '$d/log'" "$nm: summary line"

#@section camerafirst
echo "reversing when HiCar's first picture comes: it starts hidden, the camera's end shows it (probe 14.12)"
nm=camerafirst; d=$WORK/net-$nm; mkdir -p "$d"; cport=$((PORT + 2 + 4000))
python3 - "$cport" "$d/log" "$d/http.txt" <<'PYEOF' &
import sys, time, urllib.request, urllib.error
port, log, out = int(sys.argv[1]), sys.argv[2], sys.argv[3]
def wait_for(text, tries=400):
    for _ in range(tries):
        try:
            if text in open(log, errors="replace").read(): return True
        except OSError:
            pass
        time.sleep(0.05)
    return False
def get(path):
    try:
        return "%d" % urllib.request.urlopen("http://127.0.0.1:%d%s?n=1" % (port, path), timeout=3).status
    except urllib.error.HTTPError as e:
        return "%d" % e.code
    except OSError:
        return "refused"
with open(out, "w") as f:
    wait_for("BUTTON: listening")
    f.write("on %s\n" % get("/camera-on.gif"))
    f.write("waiting %s\n" % wait_for("HiCar's picture waits for the camera to go"))
    f.write("state %s\n" % get("/state.gif"))
    time.sleep(1)
    f.write("off %s\n" % get("/camera-off.gif"))
    f.write("back %s\n" % wait_for("VIEW: shown again by the end of the reverse camera"))
PYEOF
kw=$!
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=12 FAKE_PHONE_KEYS_OUT="$d/keys.txt" FAKE_PHONE_VERSION=14.2.0.400 FAKE_PHONE_LEAVES=1
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8camfirst.dat" --pin 869292 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 0 --keys-dev /nonexistent/knob --home-hold-ms 1000 --button-port "$cport"
unset FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_KEYS_OUT FAKE_PHONE_VERSION FAKE_PHONE_LEAVES
wait $kw 2>/dev/null
expect "grep -qx 'waiting True' '$d/http.txt' && grep -qx 'state 200' '$d/http.txt' && grep -qx 'back True' '$d/http.txt' && [ \$(grep -c 'VIEW: live view started' '$d/log') -eq 1 ]" "$nm: no viewer while reversing, one after it ($(tr '\n' '|' < "$d/http.txt" 2>/dev/null))"
expect "! grep -q 'hisight: ending the projection (TEARDOWN)' \"\$(sed -n '/picture waits for the camera/,/shown again by the end/p' '$d/log' > '$d/hidden-part'; echo '$d/hidden-part')\"" "$nm: the session went on while waiting"

#@section ringshow
echo "a call while HiCar is hidden shows it again (probe 14.6)"
nm=ringshow; d=$WORK/net-$nm; mkdir -p "$d"
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=20 FAKE_PHONE_KEYS_OUT="$d/keys.txt" FAKE_PHONE_VERSION=14.2.0.400 FAKE_PHONE_LEAVES=1 FAKE_PHONE_RETURN_CAR=3 FAKE_PHONE_RING=8
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8ring.dat" --pin 868989 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 0 --keys-dev /nonexistent/knob --home-hold-ms 1000
unset FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_KEYS_OUT FAKE_PHONE_VERSION FAKE_PHONE_LEAVES FAKE_PHONE_RETURN_CAR FAKE_PHONE_RING
expect "grep -q 'VIEW: hidden by the car icon in HiCar' '$d/log' && grep -q 'VIEW: the phone rings while HiCar is hidden' '$d/log' && grep -q 'VIEW: shown again by an incoming call' '$d/log'" "$nm: hidden by the car icon, shown again when the phone rings"

#@section voice
echo "the wheel voice key sends HiCar's voice command (probe 14.2)"
# APK 14.2.0.400: VoiceHotwordManager listens on data channel 2 (module 1 type 2) for
# {"intent":"startVoiceRecognize"|"stopVoiceRecognize","wakeType":"buttonPress"}. The wheel voice key
# (34): 小艺 off -> start; the phone reports voiceState 1 (505); pressed again -> stop.
nm=voice; d=$WORK/net-$nm; mkdir -p "$d"
rm -f "$WORK/knob4.fifo"; mkfifo "$WORK/knob4.fifo"
python3 - "$WORK/knob4.fifo" "$KNOB_FMT" "$d/log" <<'PYEOF' &
import struct, sys, time
ev = lambda t, c, v: struct.pack(sys.argv[2], 0, 0, t, c, v)
def wait_for(text, tries=400):
    for _ in range(tries):
        try:
            if text in open(sys.argv[3], errors="replace").read(): return True
        except OSError:
            pass
        time.sleep(0.05)
    return False
f = open(sys.argv[1], "wb", buffering=0)
wait_for("KEYS: knob on")
time.sleep(0.3)
f.write(ev(1, 34, 1) + ev(0, 0, 0) + ev(1, 34, 0) + ev(0, 0, 0))   # wheel voice: 小艺 on
wait_for('PHONE STATE {"voiceState":1}')
time.sleep(0.3)
f.write(ev(1, 34, 1) + ev(0, 0, 0) + ev(1, 34, 0) + ev(0, 0, 0))   # again: 小艺 off
time.sleep(8); f.close()
PYEOF
kw=$!
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=12 FAKE_PHONE_KEYS_OUT="$d/keys.txt" FAKE_PHONE_VERSION=14.2.0.400 FAKE_PHONE_LEAVES=1 FAKE_PHONE_VOICE_OUT="$d/voice.txt"
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8voice.dat" --pin 848484 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 0 --keys-dev "$WORK/knob4.fifo" --home-hold-ms 1000 --voice-cmd 1
unset FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_KEYS_OUT FAKE_PHONE_VERSION FAKE_PHONE_LEAVES FAKE_PHONE_VOICE_OUT
kill $kw 2>/dev/null; wait $kw 2>/dev/null
expect "[ \"\$(tr '\n' '|' < '$d/voice.txt')\" = 'startVoiceRecognize buttonPress|stopVoiceRecognize buttonPress|' ]" "$nm: the phone got start, then stop ($(tr '\n' '|' < "$d/voice.txt" 2>/dev/null))"
expect "grep -q 'KEYS: wheel voice (code 34) down: VOICE START sent' '$d/log' && grep -q 'KEYS: wheel voice (code 34) down: VOICE STOP sent' '$d/log' && [ ! -s '$d/keys.txt' ]" "$nm: logged; no Android key sent for it"

#@section hotkeys
echo "the unit's HOME / music / navigation as HiCar's car keys, BACK closes 小艺 (probe 14.8)"
# APK 14.2.0.400 HotKeyManager (fb/b): data channel 509 {"KEYCODE":"HOME"|"MEDIA"|"NAVIGATION"|...} ->
# a tap on the dock's button. Two quick HOME presses page HiCar's home (no double-HOME hide with hot
# keys); BACK while 小艺 is on stops it (voice command) and sends no Android BACK, press nor release.
nm=hotkeys; d=$WORK/net-$nm; mkdir -p "$d"
rm -f "$WORK/knob5.fifo"; mkfifo "$WORK/knob5.fifo"
python3 - "$WORK/knob5.fifo" "$KNOB_FMT" "$d/log" <<'PYEOF' &
import struct, sys, time
ev = lambda t, c, v: struct.pack(sys.argv[2], 0, 0, t, c, v)
key = lambda c: ev(1, c, 1) + ev(0, 0, 0) + ev(1, c, 0) + ev(0, 0, 0)
def wait_for(text, tries=400):
    for _ in range(tries):
        try:
            if text in open(sys.argv[3], errors="replace").read(): return True
        except OSError:
            pass
        time.sleep(0.05)
    return False
f = open(sys.argv[1], "wb", buffering=0)
wait_for("KEYS: knob on")
time.sleep(0.3)
f.write(key(34))                      # wheel voice: 小艺 on
wait_for('PHONE STATE {"voiceState":1}')
time.sleep(0.3)
f.write(key(14))                      # BACK: 小艺 off
wait_for('PHONE STATE {"voiceState":0}')
time.sleep(0.3)
f.write(key(102)); time.sleep(0.3)    # HOME, HOME again 0.3 s later: two pages, not a hide
f.write(key(102)); time.sleep(0.3)
f.write(ev(1, 102, 1)); time.sleep(1.2); f.write(ev(1, 102, 2) + ev(1, 102, 0)); time.sleep(0.3)
f.write(key(18)); time.sleep(0.3)     # music (E)
f.write(key(19)); time.sleep(0.3)     # navigation (R)
f.write(key(14))                      # BACK with 小艺 off: Android BACK as before
time.sleep(6); f.close()
PYEOF
kw=$!
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=12 FAKE_PHONE_KEYS_OUT="$d/keys.txt" FAKE_PHONE_VERSION=14.2.0.400 FAKE_PHONE_LEAVES=1 \
    FAKE_PHONE_VOICE_OUT="$d/voice.txt" FAKE_PHONE_HOTKEY_OUT="$d/hot.txt"
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8hot.dat" --pin 868686 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 0 --keys-dev "$WORK/knob5.fifo" --home-hold-ms 1000 --voice-cmd 1 --hot-keys 1 --back-voice 1
unset FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_KEYS_OUT FAKE_PHONE_VERSION FAKE_PHONE_LEAVES FAKE_PHONE_VOICE_OUT FAKE_PHONE_HOTKEY_OUT
kill $kw 2>/dev/null; wait $kw 2>/dev/null
expect "[ \"\$(tr '\n' '|' < '$d/hot.txt')\" = 'HOME|HOME|HOME|MEDIA|NAVIGATION|' ]" "$nm: the phone got HOME, HOME, held HOME, MEDIA, NAVIGATION on 509 ($(tr '\n' '|' < "$d/hot.txt" 2>/dev/null))"
expect "[ \"\$(tr '\n' '|' < '$d/voice.txt')\" = 'startVoiceRecognize buttonPress|stopVoiceRecognize buttonPress|' ]" "$nm: BACK stopped 小艺 ($(tr '\n' '|' < "$d/voice.txt" 2>/dev/null))"
expect "grep -q 'KEYS: back (code 14) down while 小艺 is on: VOICE STOP sent' '$d/log' && ! grep -q 'VIEW: hidden' '$d/log'" "$nm: logged; two quick HOMEs hid nothing"
expect "[ \"\$(grep -c . '$d/keys.txt')\" = 2 ] && grep -q '\\b4\\b' '$d/keys.txt' && grep -q 'HOTKEYS: 5 HiCar car key(s) sent' '$d/log'" "$nm: only the last BACK went as Android 4 (down + up); summary ($(tr '\n' '|' < "$d/keys.txt" 2>/dev/null))"

#@section call
echo "a phone call over HiCar: the virtual modem (probe 14.5)"
# APK 14.2.0.400 ua/c: the phone asks {"service":"virtualModem","subService":"capability"} on module 1
# type 523; errorCode 100000 = calls go over HiCar. The car declares modemMic (256) / modemSpeaker
# (512); the call's sound comes as a modemSpeaker (ServiceType 10) session and is played, the car's
# microphone goes up as modemMic (9). The fake phone runs its music and microphone flows as the call's.
nm=call; d=$WORK/net-$nm; mkdir -p "$d"
export FAKE_PHONE_CALL=1 FAKE_PHONE_KEYS_OUT="$d/keys.txt" FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=4 FAKE_PHONE_AAC="$d/expected.aac" FAKE_PHONE_VERSION=14.2.0.400 \
    FAKE_PHONE_AUDIO_LATE=2.5 FAKE_PHONE_AUDIO_LATE_OUT="$d/expected-play.bin" FAKE_AUDIO_OUT="$d/play-in.bin" \
    FAKE_PHONE_MIC=0.5 FAKE_PHONE_MIC_WINDOWS=2 FAKE_PHONE_MIC_OUT="$d/mic-rx.aac"
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8call.dat" --pin 858585 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 1 --audio-out "$d/audio.aac" --keys-dev /nonexistent/knob --audio-log "$d/audio-play.log" \
    --mic-cmd "exec sh $WORK/fakemic.sh {dev}" --mic-device good --mic-out "$d/mic.aac" --mic-log "$d/mic.log" --modem 1
unset FAKE_PHONE_CALL FAKE_PHONE_KEYS_OUT FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_AAC FAKE_PHONE_VERSION FAKE_PHONE_AUDIO_LATE FAKE_PHONE_AUDIO_LATE_OUT FAKE_AUDIO_OUT \
    FAKE_PHONE_MIC FAKE_PHONE_MIC_WINDOWS FAKE_PHONE_MIC_OUT
expect "grep -q 'CALLS: the phone asks for the virtual modem (.*\"virtualModem\".*); answered SUPPORTED (100000)' '$d/log'" "$nm: the virtualModem query (523) answered supported"
expect "grep -q 'modemMic service 102 sent: .*\"serviceId\":\"modemMic\",\"serviceType\":256,\"properties\":{\"2003\":\"48000\",\"2004\":\"1\",\"2005\":\"12\"}' '$d/log' && grep -q 'modemSpeaker service 102 sent: .*\"serviceId\":\"modemSpeaker\",\"serviceType\":512,\"properties\":{\"2003\":\"48000,44100,16000,8000\"' '$d/log'" "$nm: modemMic (256) and modemSpeaker (512) declared"
expect "grep -q 'AUDIO (CALL, modemSpeaker): the phone wants to play' '$d/log' && [ -s '$d/play-in.bin' ] && cmp -s '$d/play-in.bin' '$d/expected-play.bin'" "$nm: the call's sound (modemSpeaker) set up and played, whole and in order"
expect "grep -q 'MIC: the phone wants the microphone (modemMic, data session 9)' '$d/log' && grep -q 'MIC ON: modemMic data session 9' '$d/log' && [ -s '$d/mic-rx.aac' ] && cmp -s '$d/mic.aac' '$d/mic-rx.aac'" "$nm: the car's microphone went up as modemMic, every frame"
expect "grep -q 'CALLS: modem on, 1 virtualModem query(s) answered, modemMic yes / modemSpeaker yes declared, 1 call sound session(s), 2 call microphone session(s)' '$d/log'" "$nm: CALLS summary line ($(grep -m1 'CALLS: modem' "$d/log" | sed 's/.*CALLS: //'))"

#@section rotate
echo "codecs in turn, output switched by hand (probe 12.2)"
# The phone's first data session brings nothing and ends after a second: the next one must ask for
# PCM (Codec 0), and its PCM (12-byte header, as run 023's AAC) is played without a decoder. The
# knob (a FIFO, so that BACK can be held): BACK held 1.7 s switches the output to the second pair
# (USB + entertainmentUsb) and is not sent; a short BACK afterwards reaches the phone.
nm=rotate; d=$WORK/net-$nm; mkdir -p "$d"
rm -f "$WORK/knob.fifo"; mkfifo "$WORK/knob.fifo"
python3 - "$WORK/knob.fifo" "$KNOB_FMT" "$d/log" "$d/expected-play.bin" <<'PYEOF' &
import struct, sys, time
ev = lambda t, c, v: struct.pack(sys.argv[2], 0, 0, t, c, v)
f = open(sys.argv[1], "wb", buffering=0)          # waits for the probe to open the knob
for _ in range(200):
    try:
        if "KEYS: knob on" in open(sys.argv[3], errors="replace").read(): break
    except OSError:
        pass
    time.sleep(0.05)
f.write(ev(1, 14, 1) + ev(0, 0, 0)); time.sleep(1.7); f.write(ev(1, 14, 0) + ev(0, 0, 0))   # long BACK
time.sleep(0.2); f.write(ev(1, 14, 1) + ev(0, 0, 0) + ev(1, 14, 0) + ev(0, 0, 0))            # short BACK
import os                                                                    # HOME (12.3) once the phone sent all its music: leave HiCar
for _ in range(300):
    if os.path.exists(sys.argv[4]): break
    time.sleep(0.05)
time.sleep(1.0); f.write(ev(1, 102, 1) + ev(0, 0, 0) + ev(1, 102, 0) + ev(0, 0, 0))
time.sleep(0.2); f.write(ev(1, 34, 1) + ev(0, 0, 0) + ev(1, 34, 0) + ev(0, 0, 0) + ev(1, 18, 1) + ev(0, 0, 0) + ev(1, 18, 0) + ev(0, 0, 0))   # wheel voice, music (12.5)
time.sleep(0.2); f.write(ev(1, 45, 1) + ev(0, 0, 0) + ev(1, 45, 0) + ev(0, 0, 0))   # hang-up with no call: not sent (12.6)
for _ in range(200):                                                         # the phone rings (FAKE_PHONE_RING)
    if '"callState":1' in open(sys.argv[3], errors="replace").read(): break
    time.sleep(0.05)
time.sleep(0.2); f.write(ev(1, 44, 1) + ev(0, 0, 0) + ev(1, 44, 0) + ev(0, 0, 0))   # answer -> 5
time.sleep(0.2); f.write(ev(1, 45, 1) + ev(0, 0, 0) + ev(1, 45, 0) + ev(0, 0, 0))   # hang-up -> 6
time.sleep(8); f.close()
PYEOF
kw=$!
export FAKE_VIEW_OUT="$d/view-in.bin" FAKE_PHONE_STREAM_SECONDS=15 FAKE_PHONE_AAC="$d/expected.aac" FAKE_PHONE_KEYS_OUT="$d/keys.txt" \
    FAKE_PHONE_RING=10 FAKE_PHONE_AUDIO_EMPTY_FIRST=1 FAKE_PHONE_AUDIO_CODEC=0 FAKE_PHONE_AUDIO_LATE=3 FAKE_PHONE_AUDIO_LATE_OUT="$d/expected-play.bin" FAKE_AUDIO_OUT="$d/play-in.bin"
PMODE=hisight; netn $nm pair VIDEO_OK --state "$WORK/v8rot.dat" --pin 818181 --view "$WORK/fake-view" \
    --view-log "$d/view-live.log" --view-seconds 12 --audio-out "$d/audio.aac" --keys-dev "$WORK/knob.fifo" --audio-log "$d/audio-play.log" \
    --voice-cmd 0 --audio-codecs aac,pcm --audio-stream MLENT,USB --audio-device entertainmentMl,entertainmentUsb
unset FAKE_PHONE_RING FAKE_VIEW_OUT FAKE_PHONE_STREAM_SECONDS FAKE_PHONE_AAC FAKE_PHONE_KEYS_OUT FAKE_PHONE_AUDIO_EMPTY_FIRST FAKE_PHONE_AUDIO_CODEC FAKE_PHONE_AUDIO_LATE FAKE_PHONE_AUDIO_LATE_OUT FAKE_AUDIO_OUT
kill $kw 2>/dev/null; wait $kw 2>/dev/null
expect "grep -q 'AUDIO TRY 1: the phone opened a data session; AAC asked for' '$d/log' && grep -q 'AUDIO TRY 1 ended: 0 packet(s) with AAC' '$d/log' && grep -q 'AUDIO TRY: nothing came in that session; the next data session asks for PCM' '$d/log' && grep -q 'AUDIO TRY 2: the phone opened a data session; PCM asked for' '$d/log'" "$nm: empty AAC session ended: the next one asks for PCM (12.2)"
expect "grep -q 'PLAY: switched by hand (long BACK) to entertainmentUsb (focus USB)' '$d/log' && [ \"\$(tr '\n' '|' < '$d/keys.txt')\" = 'down 4|up 4|down 3|up 3|down 85|up 85|down 5|up 5|down 6|up 6|' ]" "$nm: BACK held: output switched, not sent; short BACK sent, HOME 3, music 85, wheel voice and idle hang-up not sent, answer 5 and hang-up 6 while ringing (12.6) ($(tr '\n' '|' < "$d/keys.txt" 2>/dev/null))"
expect "grep -q 'args: --audio entertainmentUsb --am-stream USB --seconds 17 --pcm' '$d/audio-play.log' && [ -s '$d/play-in.bin' ] && cmp -s '$d/play-in.bin' '$d/expected-play.bin'" "$nm: PCM player on the second output got every chunk without its header"
expect "grep -q '^PLAY PLAYED: 0 AAC frame(s) and 30 PCM chunk(s) to 1 player(s), 0 dropped, 0 stream switch(es), 1 output switch(es) by hand; players: PCM@USB PLAYED 30; sessions: AAC 0\$' '$d/result'" "$nm: PLAY stage line ($(grep '^PLAY' "$d/result" 2>/dev/null))"
expect "[ \"\$(wc -c < '$d/audio-000203e9.pcm' 2>/dev/null | tr -cd 0-9)\" = 28800 ]" "$nm: the PCM stream recorded on its own"
expect "grep -q 'KEYS: home (code 102) down -> Android 3' '$d/log' && ! grep -q 'leaving HiCar' '$d/log' && ! grep -q 'left by a unit button' '$d/result'" "$nm: HOME goes to the phone as Android HOME (3), HiCar stays (12.4)"
expect "grep -q 'PHONE STATE {\"callState\":1} (call 1, voice 0)' '$d/log' && grep -q 'KEYS: wheel hang-up (code 45) down: no call, no assistant -> not sent 0' '$d/log' && grep -q 'KEYS: wheel answer (code 44) down: the phone rings: answer -> Android 5' '$d/log' && grep -q 'KEYS: wheel hang-up (code 45) down: the phone rings: reject -> Android 6' '$d/log' && grep -q 'KEYS: wheel voice (code 34) down: voice key not sent' '$d/log'" "$nm: steering wheel keys by the phone's state (12.6)"

#@section second
echo "second control connection after authentication (probe 9.1)"
PMODE=second; netn second pair DISPLAY_PORT --state "$WORK/v4.dat" --pin 444444
expect "grep -q 'phone opened another control connection from 127.0.0.1:[0-9]* (1 open, auth done)' '$WORK/net-second/log' && grep -q 'control connection 2:' '$WORK/net-second/log'" "second control connection accepted and answered"
expect "grep -q 'accepting it: DMSDP (business 20)' '$WORK/net-second/log' && grep -q 'offered HiSight' '$WORK/net-second/result'" "business 20 on the second connection: DISPLAY_PORT"
expect "grep -q '手机上如有提示，请点允许' '$WORK/net-second/said'" "after authentication: accept any prompt on the phone"
#@section lease group=usb9
# Root only: the phone in its own network namespace behind a veth pair (usb9 <-> ph0), the
# car on 192.168.66.150. Right after authentication the address is replaced by a "lease"
# (192.168.66.223), as the unit's udhcpc did in car runs 013 / 014; the phone asks for
# business 20 two seconds later. The probe must put .150 back (usb9:1) during the session,
# and the frame log must run through it (known connections: SYN / FIN / RST only).
if [ "$(id -u)" = 0 ] && ip netns add hcph 2>/dev/null; then
    ip link add usb9 type veth peer name ph0 && ip link set ph0 netns hcph
    ip addr add 192.168.66.150/24 dev usb9 && ip link set usb9 up
    ip netns exec hcph ip addr add 192.168.66.40/24 dev ph0
    ip netns exec hcph ip link set ph0 up; ip netns exec hcph ip link set lo up
    PORT=$((PORT + 1)); d=$WORK/net-lease; mkdir -p "$d"
    printf '%s\n' "$SAY" > "$d/say.sh"
    "$PROBE" --no-usb --iface usb9 --port "$PORT" --auth-port $((PORT + 1000)) --dmsdp-port $((PORT + 2000)) --audio-port $((PORT + 3000)) \
        --wait-connect 8 --session 6 --auth-wait 3 --after-auth 5 --dmsdp-wait 3 --after-dmsdp 1 \
        --hisight-seconds 1 --hisight-wait 10 --video-out "$d/video.h264" \
        --state "$WORK/v5.dat" --pin 555555 --say "$d/say.sh" --log "$d/log" --result "$d/result" &
    pid=$!
    for _ in 1 2 3 4 5 6 7 8 9 10; do grep -q "listening on 0.0.0.0:$PORT" "$d/log" 2>/dev/null && break; sleep 0.3; done
    ( for _ in $(seq 1 100); do grep -q AUTHENTICATED "$d/log" 2>/dev/null && break; sleep 0.05; done
      ip addr flush dev usb9; ip addr add 192.168.66.223/24 dev usb9 ) &
    FAKE_PHONE_AUDIO_PORT=$((PORT + 3000)) \
    FAKE_PHONE_HOST=192.168.66.150 FAKE_PHONE_IP=192.168.66.40 FAKE_PHONE_H264="$d/expected.h264" ip netns exec hcph \
        python3 "$HERE/fake_phone.py" "$PORT" pair "$WORK/phone.json" late > "$d/phone.out" 2>&1; ph=$?
    wait "$pid"; wait
    ip link del usb9 2>/dev/null; ip netns del hcph
    expect "[ $ph -eq 0 ]" "root lease: fake phone saw the expected car frames ($(tail -1 "$d/phone.out"))"
    expect "[ \"\$(code $d/result)\" = VIDEO_OK ] && cmp -s '$d/video.h264' '$d/expected.h264'" "root lease: address replaced after auth, HiSight from .150 still records the video (got $(cat "$d/result" 2>/dev/null))"
    expect "grep -q 'hisight: video connection to 192.168.66.40:' '$d/log'" "root lease: video connection to the phone's address"
    expect "grep -q 'usb9 primary address now 192.168.66.223' '$d/log' && grep -q 'our 192.168.66.150 was replaced (DHCP lease from the phone): added back as usb9:1' '$d/log'" "root lease: the lease seen and .150 added back during the session"
    expect "[ \$(grep -c 'usb9 rx TCP 192.168.66.40:[0-9]* -> 192.168.66.150:$((PORT + 2000)) SYN' '$d/log') -ge 1 ] && grep -q 'usb9 rx TCP 192.168.66.40:[0-9]* -> 192.168.66.150:$((PORT + 2001)) SYN' '$d/log'" "root lease: frame log in the session (DMSDP SYNs)"
    expect "grep -q 'frame log on usb9: [1-9][0-9]* frame(s) of the known TCP connections not shown' '$d/log' && ! grep -q 'usb9 [rt]x TCP .*:$PORT ACK, [1-9]' '$d/log'" "root lease: data frames of the known connections only counted"
else
    echo "  (skipped: the veth lease test needs root)"
fi
PMODE=display
#@section none
PORT=$((PORT + 1)); d=$WORK/net-none; mkdir -p "$d"
"$PROBE" --no-usb --port "$PORT" --auth-port $((PORT + 1000)) --dmsdp-port $((PORT + 2000)) --audio-port $((PORT + 3000)) --wait-connect 1 --log "$d/log" --result "$d/result"
expect "[ \"\$(code $d/result)\" = NO_CONNECT ]" "nobody connects: NO_CONNECT"
#@section frame
echo "frame log"
E="ffffffffffff0211223344550"   # broadcast dst, phone MAC, then the ethertype
desc() { "$PROBE" --describe-hex "$1"; }
ARP=${E}8060001080006040001021122334455c0a8420a000000000000c0a84296
expect "[ \"\$(desc $ARP)\" = 'ARP who-has 192.168.66.150 tell 192.168.66.10 (02:11:22:33:44:55)' ]" "ARP request: who the phone looks for"
DHCP=${E}80045000148000000004011000000000000ffffffff00440043013400000000
expect "[ \"\$(desc $DHCP)\" = 'UDP 0.0.0.0:68 -> 255.255.255.255:67 (DHCP)' ]" "DHCP discover recognised"
SYN=${E}8004500003c0000400040060000c0a82b05c0a842969c407e900000000000000000a002ffff00000000
expect "[ \"\$(desc $SYN)\" = 'TCP 192.168.43.5:40000 -> 192.168.66.150:32400 SYN' ]" "TCP SYN from an outside address"

#@section firewall
echo "firewall rule"
fw() { rm -f "$fwdir/calls"; "$PROBE" --port 32400 --iptables "$fwdir/iptables" "$@" 2> "$fwdir/log"; }
fw --fw-test usb1
expect "[ \"\$(sed -n 1p $fwdir/calls)\" = '-I INPUT -i usb1 -p tcp --dport 32400 -j ACCEPT' ]" "rule added for TCP 32400 on usb1 only"
expect "[ \"\$(sed -n 2p $fwdir/calls)\" = '-I INPUT -i usb1 -p tcp --dport 32401 -j ACCEPT' ]" "and for the auth port 32401"
expect "[ \"\$(grep -c '^-I' $fwdir/calls)\" = 6 ] && grep -q -- '--dport 32402 ' $fwdir/calls && grep -q -- '--dport 32403 ' $fwdir/calls" "and the DMSDP ports 32402 / 32403"
expect "grep -q -- '^-I INPUT -i usb1 -p tcp --dport 32404 -j ACCEPT' $fwdir/calls && grep -q -- '^-I INPUT -i usb1 -p udp --dport 32404 -j ACCEPT' $fwdir/calls && grep -q 'removed 1 rule(s) for UDP 32404' $fwdir/log" "and the audio port 32404, TCP and UDP (10.1)"
expect "grep -q '^-D INPUT -i usb1 -p tcp --dport 32400 -j ACCEPT' $fwdir/calls && grep -q '^-D INPUT -i usb1 -p tcp --dport 32401 -j ACCEPT' $fwdir/calls && [ \"\$(cat $fwdir/rules)\" = 0 ]" "both rules deleted again"
expect "grep -q 'iptables: Chain INPUT' $fwdir/log && grep -q 'removed 1 rule(s) for TCP 32400' $fwdir/log && grep -q 'removed 1 rule(s) for TCP 32401' $fwdir/log" "chain listed into the log, one rule per port removed"
echo 2 > "$fwdir/rules.32400"; fw --fw-test usb2
expect "[ \"\$(cat $fwdir/rules)\" = 0 ] && grep -q 'removed 3 rule(s) for TCP 32400' $fwdir/log" "leftover rules of a killed run removed too"
fw --no-pair --fw-test usb1
expect "[ \$(grep -c '^-I' $fwdir/calls) -eq 1 ]" "pair off: only the control port is opened"
fw --no-dmsdp --fw-test usb1
expect "[ \$(grep -c '^-I' $fwdir/calls) -eq 2 ]" "dmsdp off: control and auth ports only"
for f in usb0 wlan0 usb1:1 usb100 eth0; do
    fw --fw-test "$f"
    expect "[ ! -s $fwdir/calls ] && grep -q 'left alone' $fwdir/log" "$f: firewall not touched"
done
fw --no-firewall --fw-test usb1
expect "[ ! -s $fwdir/calls ]" "--no-firewall: not touched"
: > "$fwdir/fail"; fw --fw-test usb1; rm -f "$fwdir/fail"
expect "grep -q 'Permission denied' $fwdir/log && grep -q 'failed (exit 4)' $fwdir/log && ! grep -q '^-D' $fwdir/calls" "failed add logged, nothing to delete"
rm -f "$fwdir"/rules.*
d=$WORK/fw-conf; mkdir -p "$d"; printf 'firewall=0\n' > "$d/conf"
rm -f "$fwdir/calls"; "$PROBE" --conf "$d/conf" --iptables "$fwdir/iptables" --fw-test usb1 2>/dev/null
expect "[ ! -s $fwdir/calls ]" "firewall=0 in the config: not touched"

d=$WORK/bad-conf; mkdir -p "$d"; printf 'ip=192.168.66.15\n' > "$d/conf"
"$PROBE" --no-usb --conf "$d/conf" --log "$d/log" --result "$d/result"; rc=$?
expect "[ $rc -eq 1 ] && [ \"\$(code $d/result)\" = ERROR ]" "13-character IP in the config: ERROR, exit 1"


#@section ncmwait
if [ "$MODE" != net-only ]; then
echo "cdc_ncm unload wait (probe 9.3)"
N=$WORK/ncm-sys/bus/usb/drivers/cdc_ncm; mkdir -p "$N/1-1.1:1.0" "$N/module"
"$PROBE" --sysfs "$WORK/ncm-sys" --test-ncm-wait 1 --log "$WORK/ncm1.log" > "$WORK/ncm1.out" 2>&1
expect "grep -qx 'still bound: 1' '$WORK/ncm1.out' && grep -q 'cdc_ncm still bound to 1-1.1:1.0 after 1' '$WORK/ncm1.log'" "phone still bound after the wait: cdc_ncm stays loaded"
( sleep 0.6; rmdir "$N/1-1.1:1.0" ) &
"$PROBE" --sysfs "$WORK/ncm-sys" --test-ncm-wait 5 --log "$WORK/ncm2.log" > "$WORK/ncm2.out" 2>&1; wait
expect "grep -qx 'still bound: 0' '$WORK/ncm2.out' && grep -q 'waiting up to 5 s' '$WORK/ncm2.log' && grep -q 'went away after [0-9.]* s' '$WORK/ncm2.log'" "phone drops its network during the wait: then unloaded"
"$PROBE" --sysfs "$WORK/ncm-sys" --test-ncm-wait 5 --log "$WORK/ncm3.log" > "$WORK/ncm3.out" 2>&1
expect "grep -qx 'still bound: 0' '$WORK/ncm3.out' && [ ! -s '$WORK/ncm3.log' ]" "nothing bound: no wait"
fi

#@section usb group=usb9
if [ "$MODE" != net-only ]; then
echo "USB side"
d=$WORK/usb-none; S=$d/sys; mkdir -p "$S/module/cdc_ncm"
usbdev "$S" 1-1 0424 2530 1 2 Hub
"$PROBE" --sysfs "$S" --wait-phone 1 --log "$d/log" --result "$d/result"
expect "[ \"\$(code $d/result)\" = NO_PHONE ]" "no phone: NO_PHONE"
expect "grep -q 'usb present 1-1 0424:2530' '$d/log'" "no phone: present devices logged"

d=$WORK/usb-carinfo; S=$d/sys; mkdir -p "$S/module/cdc_ncm" "$d/usbfs/001"; : > "$d/usbfs/001/005"
printf '%s\n' "$SAY" > "$d/say.sh"
usbdev "$S" 1-1 0424 2530 1 2 Hub; usbdev "$S" 1-1.1 12d1 107e 1 5 "Mate"
usbif "$S" 1-1.1:1.0 06 01
PORT=$((PORT + 1))
"$PROBE" --sysfs "$S" --usbfs "$d/usbfs" --port "$PORT" --wait-phone 2 --say "$d/say.sh" --log "$d/log" --result "$d/result"
sleep 0.3
expect "[ \"\$(code $d/result)\" = CARINFO_FAILED ]" "carInfo to a plain file fails: CARINFO_FAILED"
expect "grep -q 'usb present 1-1.1 12d1:107e .* mode normal' '$d/log'" "phone found in normal mode"
expect "grep -q 'interface 1-1.1:1.0 class 06/01/00' '$d/log'" "phone interfaces logged"
expect "[ \$(grep -c 'carInfo attempt' '$d/log') -eq 3 ]" "carInfo tried 3 times"
expect "grep -q 'cdc_ncm already loaded' '$d/log'" "loaded cdc_ncm is reused"
expect "grep -q '已找到手机' '$d/said'" "the centre display was told (Chinese text first)"

d=$WORK/usb-ncm; S=$d/sys; mkdir -p "$S/module/cdc_ncm" "$S/class/net/usb9"
usbdev "$S" 1-1.1 12d1 107e 1 6 "Mate"
usbif "$S" 1-1.1:1.0 02 0d; usbif "$S" 1-1.1:1.1 0a 00
ln -s ../../../bus/usb/devices/1-1.1:1.0 "$S/class/net/usb9/device"
PORT=$((PORT + 1))
"$PROBE" --sysfs "$S" --usbfs "$d/none" --port "$PORT" --wait-phone 2 --log "$d/log" --result "$d/result"
expect "grep -q 'is a CDC NCM device; no carInfo needed' '$d/log'" "NCM phone: carInfo skipped"
expect "grep -q 'phone network interface: usb9' '$d/log'" "NCM phone: interface found through sysfs"
expect "[ \"\$(code $d/result)\" = ERROR ] && grep -q 'cannot configure usb9' '$d/result'" "fake interface cannot be configured: ERROR"

# Root only (e.g. wsl -u root): the same phone on a real dummy interface usb9, so the main
# loop configures it and adds the firewall rule, and removes it when the run ends.
if [ "$(id -u)" = 0 ] && ip link add usb9 type dummy 2>/dev/null; then
    rm -f "$fwdir/calls"; echo 0 > "$fwdir/rules"
    PORT=$((PORT + 1))
    "$PROBE" --sysfs "$S" --usbfs "$d/none" --port "$PORT" --auth-port $((PORT + 1000)) --wait-phone 2 --dmsdp-port $((PORT + 2000)) --audio-port $((PORT + 3000)) --wait-connect 1 \
        --iptables "$fwdir/iptables" --log "$d/log2" --result "$d/result2"
    ip link del usb9
    expect "[ \"\$(code $d/result2)\" = NO_CONNECT ]" "root: dummy usb9 configured, nobody connects: NO_CONNECT"
    expect "[ \"\$(sed -n 1p $fwdir/calls)\" = \"-I INPUT -i usb9 -p tcp --dport $PORT -j ACCEPT\" ]" "root: rule added for the probe's port on usb9"
    expect "[ \"\$(cat $fwdir/rules)\" = 0 ] && grep -q 'removed 1 rule(s) for TCP $PORT on usb9' '$d/log2'" "root: rule removed at the end"
    expect "[ \"\$(sed -n 2p $fwdir/calls)\" = \"-I INPUT -i usb9 -p tcp --dport $((PORT + 1000)) -j ACCEPT\" ] && grep -q 'removed 1 rule(s) for TCP $((PORT + 1000)) on usb9' '$d/log2'" "root: auth port let in and removed the same way"
else
    echo "  (skipped: the dummy-interface test needs root)"
fi

# The car's 2026-11-24 sequence: carInfo, usbmgr switches the phone to accessory mode, the
# phone comes back in normal mode (a fresh carInfo), then accessory mode again.
d=$WORK/usb-aoa; S=$d/sys; mkdir -p "$S/module/cdc_ncm"
printf '%s\n' "$SAY" > "$d/say.sh"
usbdev "$S" 1-1.1 12d1 107e 1 30 "NOP-AN00"; usbif "$S" 1-1.1:1.0 ff ff
swap() {  # swap <name> <vid> <pid> <dev>: replace the device in one rename
    t=$S/bus/usb/devices/.new; rm -rf "$t"; mkdir -p "$t"
    echo "$2" > "$t/idVendor"; echo "$3" > "$t/idProduct"; echo 00 > "$t/bDeviceClass"
    echo 1 > "$t/busnum"; echo "$4" > "$t/devnum"; echo NOP-AN00 > "$t/product"; echo HUAWEI > "$t/manufacturer"
    rm -rf "$S/bus/usb/devices/$1" "$S/bus/usb/devices/$1:1.0"; mv "$t" "$S/bus/usb/devices/$1"
}
( sleep 1; swap 1-1.1 18d1 2d00 31; sleep 1.2; swap 1-1.1 12d1 107e 32; sleep 1.2; swap 1-1.1 18d1 2d00 33 ) &
PORT=$((PORT + 1))
"$PROBE" --sysfs "$S" --fake-carinfo --port "$PORT" --wait-phone 2 --wait-ncm 4 --wait-connect 2 \
    --say "$d/say.sh" --log "$d/log" --result "$d/result"
wait; sleep 0.3
expect "[ \"\$(code $d/result)\" = AOA ]" "accessory switches: AOA (got $(cat "$d/result" 2>/dev/null))"
expect "[ \$(grep -c 'carInfo to 1-1.1: pretended' '$d/log') -eq 2 ]" "carInfo sent again when the phone came back"
expect "grep -q 'android accessory switch #2' '$d/log'" "both accessory switches counted"
expect "grep -q 'usb change 1-1.1 18d1:2d00' '$d/log'" "accessory mode logged as a change of the same port"
expect "grep -q '手机被切到了安卓模式' '$d/said'" "the display says the phone was switched to Android Auto mode"

# USB debugging on (pid 5000): no carInfo, one note, result USB_DEBUG.
d=$WORK/usb-debug; S=$d/sys; mkdir -p "$S/module/cdc_ncm"
printf '%s
' "$SAY" > "$d/say.sh"
usbdev "$S" 1-1.1 12d1 5000 1 9 "NOP-AN00"; usbif "$S" 1-1.1:1.0 ff 42
PORT=$((PORT + 1))
"$PROBE" --sysfs "$S" --fake-carinfo --port "$PORT" --wait-phone 2 --wait-ncm 2 --wait-connect 1     --say "$d/say.sh" --log "$d/log" --result "$d/result"
sleep 0.3
expect "[ \"\$(code $d/result)\" = USB_DEBUG ]" "USB debugging on: USB_DEBUG (got $(cat "$d/result" 2>/dev/null))"
expect "! grep -q 'carInfo to' '$d/log' && [ \$(grep -c 'USB 调试' '$d/said') -eq 1 ]" "no carInfo, one note about USB debugging"

d=$WORK/usb-nodriver; S=$d/sys; mkdir -p "$S"
usbdev "$S" 1-1.1 339b 107e 1 7 "Honor"
"$PROBE" --sysfs "$S" --no-modules --wait-phone 2 --log "$d/log" --result "$d/result"
expect "[ \"\$(code $d/result)\" = NO_DRIVER ]" "Honor phone, cdc_ncm missing, no loading: NO_DRIVER"

fi

#@footer
echo "hicar-probe tests: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
