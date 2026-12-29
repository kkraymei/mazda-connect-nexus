# SPDX-License-Identifier: AGPL-3.0-or-later
import os
from pathlib import Path
import re
import shlex
import struct
import subprocess
import sys
import tempfile
import time


def packet(channel, message, payload=b""):
    layout = ">HHI" if channel in (1, 6) else ">III"
    body = struct.pack(layout, len(payload), 0, message) + payload
    return struct.pack(">II", channel, len(body)) + body


root, viewer, sysroot, probe, usb_fixture = map(Path, sys.argv[1:])
command = ["qemu-arm", "-L", str(sysroot), str(probe), "--stdio"]
version = packet(1, 0x18001, b"\x08\x01\x10\x00")
version_match = packet(1, 0x10002, b"\x08\x01")
mode = b"\x08\xa0\x06\x10\xe0\x03\x18\x1e"
encoder_done = packet(1, 0x10008, mode)
os.environ["CARLIFE_TEST_RANDOM"] = "0123456789abcdef"


def pstr(field, text):
    return bytes([field << 3 | 2, len(text)]) + text


# 0.11: STATISTIC_INFO (channel 20062100) before HU_INFO, the challenge after VIDEO_INIT
statistic = packet(1, 0x18027, pstr(1, b"cphud-mazda-cmu150") + pstr(2, b"1.0.0") + bytes([24, 1])
                   + pstr(4, b"20062100") + bytes([40, 1, 48, 1, 56, 0]) + pstr(8, b""))
challenge = packet(1, 0x18048, pstr(1, b"0123456789abcdef_1.1.0"))
expected_handshake = (
    version + statistic + packet(1, 0x18003, b"\x0a\x05Linux\x22\x09Mazda CMU\x72\x05CPHUD")
    + packet(1, 0x18007, mode) + challenge + packet(1, 0x18009)
)


def checked(label, inbound, expected_result, expected_tx=version):
    proc = subprocess.run(command, input=inbound, capture_output=True, timeout=15)
    assert proc.returncode == 1 and f"RESULT {expected_result}:".encode() in proc.stderr, proc
    assert proc.stdout == expected_tx, proc.stdout.hex()
    print(label)


def wait_for(path, marker):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if path.exists() and marker in path.read_bytes():
            return
        time.sleep(0.05)
    raise AssertionError((marker, path.read_bytes() if path.exists() else None))


checked("version rejection", packet(1, 0x10002, b"\x08\x02"), "VERSION_REJECTED")
checked("authentication request", packet(1, 0x1006A), "AUTH_REQUIRED")
checked("invalid outer length", struct.pack(">II", 2, 0x400001), "BAD_OUTER_HEADER")
checked("invalid inner channel", packet(1, 0x20001), "BAD_INNER_HEADER")
checked("truncated frame", version_match[:-1], "TRUNCATED_PACKET")
checked("video before start", packet(2, 0x20001, b"video"), "VIDEO_BEFORE_START")
checked("missing match field", packet(1, 0x10002, b"\x10\x01"), "BAD_VERSION_RESPONSE")
checked("incompatible dimensions", version_match + packet(1, 0x10008, b"\x08\x01" + mode[3:]),
        "MODE_MISMATCH", expected_handshake[:-16])
# 0.10: car run 038 (Galaxy Note9): asked for 800x480, the phone answered 848x480: kept, not an error
wide = subprocess.run(command, input=version_match + packet(1, 0x10008, b"\x08\xd0\x06\x10\xe0\x03\x18\x1e"),
                      capture_output=True, timeout=30)
assert wide.stdout == expected_handshake, wide.stdout.hex()
assert b"ENCODER asked 800x480, the phone sends 848x480: scaled to the screen" in wide.stderr, wide.stderr
assert b"MODE_MISMATCH" not in wide.stderr, wide.stderr
print("848x480 encoder kept")
# 0.11: the phone's answer to the challenge gets "true"; its verdict on the head unit is logged
auth = subprocess.run(command, input=version_match + encoder_done + packet(1, 0x10049, pstr(1, b"c2lnbmVk"))
                      + packet(1, 0x1004B, b"\x08\x01"), capture_output=True, timeout=30)
assert auth.stdout == expected_handshake + packet(1, 0x1804A, b"\x08\x01"), auth.stdout.hex()
assert b"AUTH channel 20062100 sent, challenge 0123456789abcdef_1.1.0" in auth.stderr, auth.stderr
assert b"AUTH the phone says this head unit is authorised" in auth.stderr, auth.stderr
assert b"AUTH authorised by the phone" in auth.stderr and b"AUTH_REQUIRED" not in auth.stderr, auth.stderr
print("statistic info, challenge, phone's answer and verdict")
# 0.12: car run 047: the phone asked for the head unit's features (0x10051) and got no answer: the knob
# stayed in the left bar. The answer: CarlifeFeatureConfigList {cnt 1, {"FOCUS_UI", 1}}
feat = subprocess.run(command, input=version_match + encoder_done + packet(1, 0x10051), capture_output=True, timeout=30)
focus = bytes([8, 1, 18, 12]) + pstr(1, b"FOCUS_UI") + bytes([16, 1])
assert feat.stdout == expected_handshake + packet(1, 0x18052, focus), feat.stdout.hex()
assert b"FEATURE answered: FOCUS_UI=1" in feat.stderr, feat.stderr
print("feature request answered with FOCUS_UI=1")
checked("missing encoder fields", version_match + packet(1, 0x10008, b"\x08\x01"),
        "BAD_ENCODER_RESPONSE", expected_handshake[:-16])
checked("unrecognized video framing", version_match + encoder_done + packet(2, 0x20001, b"video"),
        "VIDEO_ERROR", expected_handshake)

with tempfile.TemporaryDirectory() as temp:
    temp = Path(temp)
    capture = temp / "capture.hvf"
    wrapper = temp / "viewer"
    wrapper.write_text(
        "#!/bin/sh\n[ -z \"$CARLIFE_TEST_VIEW_DELAY\" ] || sleep \"$CARLIFE_TEST_VIEW_DELAY\"\nexec "
        + shlex.join(["qemu-arm", "-L", str(sysroot), str(viewer)])
        + ' "$@" --decoder identity --sink fakesink\n',
        encoding="utf-8",
    )
    os.chmod(wrapper, 0o700)
    fixture = (root / "au/hicar/vectors/view-test.hvf").read_bytes()
    length, = struct.unpack_from(">I", fixture)
    first = fixture[4:4 + length]
    second_length, = struct.unpack_from(">I", fixture, 4 + length)
    second = fixture[8 + length:8 + length + second_length]
    usb_video = version_match + encoder_done + packet(2, 0x20001, first)
    for scenario, status, expected, writes in (
        ("success", 0, b"RESULT VIDEO_OK", 12),   # 0.11: + STATISTIC_INFO, HU_AUTHEN_REQUEST
        ("busy", 1, b"RESULT USB_CLAIM_BUSY", 0),
        ("already", 0, b"RESULT VIDEO_OK", 12),   # 0.9: taken as it is, no AOA requests
        ("no-aoa", 1, b"RESULT USB_AOA_UNAVAILABLE", 0),
        ("partial", 1, b"RESULT TX_FAILED", 1),
    ):
        usb_command = ["qemu-arm", "-L", str(sysroot), "-E", f"LD_PRELOAD={usb_fixture}",
                       "-E", f"CARLIFE_TEST_USB={scenario}", str(probe), "--usb", "1-1.2"]
        result = subprocess.run(usb_command, input=usb_video, capture_output=True, timeout=10)
        assert result.returncode == status and expected in result.stderr, result
        ownership = b"claims=1 releases=1" if writes else b"claims=0 releases=0"
        assert ownership + f" writes={writes}".encode() in result.stderr, result
        assert result.stdout == (expected_handshake if status == 0 else b""), result
        if scenario == "already":
            assert b"USB already in accessory mode: ACCESSORY_READY" in result.stderr, result
        print(f"USB AOA {scenario}: port selection, transfer and release")
    watch = temp / "startup-media"
    watch.mkdir()
    log = temp / "usb-startup.log"
    startup = [arg.replace("=partial", "=wait-reenum") for arg in usb_command]
    with log.open("wb") as stderr, subprocess.Popen(
        startup + ["--watch-path", str(watch)], stdout=subprocess.PIPE, stderr=stderr
    ) as proc:
        try:
            wait_for(log, b"USB AOA_START_SENT")
            watch.rmdir()
            assert proc.wait(timeout=3) == 1
            assert b"RESULT MEDIA_REMOVED" in log.read_bytes()
            assert b"claims=0 releases=0 writes=0" in log.read_bytes()
        finally:
            if proc.poll() is None:
                proc.kill()
    print("media removal cancels AOA before claiming an interface")
    keys_command = ["qemu-arm", "-L", str(sysroot), "-E", f"LD_PRELOAD={usb_fixture}",
                    "-E", "CARLIFE_TEST_USB=keys", str(probe), "--usb", "1-1.2",
                    "--viewer", str(wrapper), "--input", "/dev/input/filtered-keyboard0"]
    incoming_vr = packet(1, 0x10026, bytes([8, 2, 18, 4, 8, 1, 16, 1, 18, 4, 8, 4, 16, 1]))
    for state, steering_keys in (
        (b"", [33]),
        (incoming_vr + packet(1, 0x10023), [34, 2, 3]),
        (incoming_vr + packet(1, 0x10017), [34, 3]),
        (packet(1, 0x10015), [33, 3]),
        (packet(1, 0x10014) + packet(1, 0x10016), [33]),
        (packet(1, 0x10026, bytes([8, 2, 18, 4, 8, 1, 16, 1])), [33]),
    ):
        key_frames = b"".join(packet(6, 0x68008, bytes([8, key]))
                              for key in [0x1e, 9, 11, 6, 20, *steering_keys])
        inbound = version_match + encoder_done + state + packet(2, 0x20001, first)
        result = subprocess.run(keys_command, input=inbound, capture_output=True, timeout=10)
        assert result.returncode == 0 and result.stdout == expected_handshake + key_frames, result
        assert b"MOCK input: grab=1 close=1" in result.stderr, result
    print("commander and steering wheel: idle, incoming, outgoing, connected and VR overlay")

    for scenario, expected, final_packet in (
        ("back-short", b"RESULT VIDEO_OK", packet(6, 0x68008, b"\x08\x0e")),
        ("back-long", b"RESULT USER_EXIT", packet(1, 0x1800A)),
    ):
        back_command = [arg.replace("=keys", f"={scenario}") for arg in keys_command]
        result = subprocess.run(back_command, input=usb_video, capture_output=True, timeout=5)
        assert result.returncode == 0 and expected in result.stderr, result
        assert result.stdout == expected_handshake + final_packet, result
        assert b"MOCK input: grab=1 close=1" in result.stderr, result
    print("short Back reaches the phone; held Back exits and releases the commander")

    voice = version_match + encoder_done + incoming_vr + packet(2, 0x20001, first)
    for scenario, final_packet in (("back-short", packet(6, 0x68008, bytes([8, 34]))),
                                   ("back-long", packet(1, 0x1800A))):
        cmd = [arg.replace("=keys", f"={scenario}") for arg in keys_command]
        result = subprocess.run(cmd, input=voice, capture_output=True, timeout=8)
        assert result.returncode == 0 and result.stdout == expected_handshake + final_packet, result
    print("voice overlay: Back stops voice only, held Back still exits")

    # 0.9 resident: with the home screen's button port, a held Back hides CarLife (the unit gets its
    # screen and keys back, the phone pauses its encoder) instead of ending the session.
    import random
    import socket
    bport = 29600 + random.randrange(300)
    hide_cmd = [arg.replace("=keys", "=back-long") for arg in keys_command] + [
        "--button-port", str(bport), "--seconds", "2"]
    result = subprocess.run(hide_cmd, input=usb_video, capture_output=True, timeout=10)
    assert result.returncode == 0 and b"RESULT VIDEO_OK" in result.stderr, result
    assert b"VIEW hidden by a long BACK (1)" in result.stderr, result
    assert result.stdout == expected_handshake + packet(1, 0x1800A) + packet(1, 0x1800A), result.stdout.hex()
    assert b"MOCK input: grab=1 close=1" in result.stderr and b"hide(s)" in result.stderr, result
    print("resident: held Back hides CarLife, releases the keys, pauses the phone; the session goes on")

    def get(path):   # what the home screen's image loads see
        with socket.create_connection(("127.0.0.1", bport), timeout=3) as s:
            s.sendall(f"GET {path}?n=1 HTTP/1.0\r\n\r\n".encode())
            data = b""
            while True:
                chunk = s.recv(4096)
                if not chunk:
                    break
                data += chunk
        return int(data.split()[1])

    log = temp / "button.log"
    tx = temp / "button.tx"
    with log.open("wb") as stderr, tx.open("wb") as stdout, subprocess.Popen(
            command + ["--viewer", str(wrapper), "--button-port", str(bport), "--seconds", "0"],
            stdin=subprocess.PIPE, stdout=stdout, stderr=stderr) as proc:
        try:
            wait_for(log, b"BUTTON listening")
            assert get("/state.gif") == 404 and get("/view.gif") == 404 and get("/carlife.gif") == 200
            proc.stdin.write(usb_video)
            proc.stdin.flush()
            wait_for(log, b"VIDEO_READY")
            time.sleep(0.5)
            assert get("/state.gif") == 200 and get("/view.gif") == 200
            assert get("/camera-on.gif") == 200
            wait_for(log, b"VIEW hidden by the reverse camera (1)")
            assert get("/view.gif") == 404 and get("/state.gif") == 200
            get("/show.gif")
            wait_for(log, b"VIEW not shown by the CarLife button: the reverse camera is on")
            proc.stdin.write(packet(2, 0x20001, first))   # frames in flight while hidden are dropped
            proc.stdin.flush()
            assert get("/camera-off.gif") == 200
            wait_for(log, b"VIEW shown again by the end of the reverse camera")
            wait_for(tx, expected_handshake + packet(1, 0x1800A) + packet(1, 0x18009))
            proc.stdin.write(packet(2, 0x20001, first))   # the key frame after VIDEO_START
            proc.stdin.flush()
            time.sleep(0.5)
            assert get("/view.gif") == 200
            time.sleep(1.0)   # --seconds 0: no 20 s limit, nothing ends on its own
            assert proc.poll() is None
            proc.stdin.close()
            assert proc.wait(timeout=10) == 0
        finally:
            if proc.poll() is None:
                proc.kill()
    out = log.read_bytes()
    assert b"RESULT VIDEO_OK" in out and out.count(b"VIEW exit=") == 2, out
    assert b"BUTTON port %d: " % bport in out and b"1 reverse camera time(s)" in out and b"1 hide(s)" in out, out
    print("resident: button state, volume check, reverse camera hides and brings back CarLife, no time limit")

    home_cmd = [arg.replace("=keys", "=home") for arg in keys_command]
    result = subprocess.run(home_cmd, input=usb_video, capture_output=True, timeout=8)
    assert result.returncode == 0 and result.stdout == expected_handshake + b"".join(
        packet(6, 0x68008, bytes([8, key])) for key in (0x1e, 9)), result
    assert result.stderr.count(b"commander grabbed") == 1 and b"MOCK input: grab=1 close=1" in result.stderr
    print("held HOME sends one launcher key, projection and music shortcut stay active")

    for option, expected in (("--idle-timeout", b"LINK_IDLE"), ("--watch-path", b"MEDIA_REMOVED")):
        watch = temp / "mounted"
        watch.mkdir(exist_ok=True)
        log = temp / "guard.log"
        value = "1" if option == "--idle-timeout" else str(watch)
        with log.open("wb") as stderr, subprocess.Popen(
            command + [option, value], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr
        ) as proc:
            try:
                proc.stdin.write(usb_video)
                proc.stdin.flush()
                wait_for(log, b"VIDEO_READY")
                if option == "--watch-path":
                    watch.rmdir()
                assert proc.wait(timeout=4) == 1
                assert b"RESULT " + expected in log.read_bytes(), log.read_bytes()
            finally:
                if proc.poll() is None:
                    proc.kill()
    print("silent transport and removed log volume both exit a live session")

    log = temp / "video-watch.log"
    with log.open("wb") as stderr, subprocess.Popen(
        command + ["--idle-timeout", "1"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr
    ) as proc:
        try:
            proc.stdin.write(usb_video)
            proc.stdin.flush()
            wait_for(log, b"VIDEO_READY")
            for _ in range(6):
                proc.stdin.write(packet(2, 0x20002) + packet(2, 0x20001))
                proc.stdin.flush()
                time.sleep(0.22)
            assert proc.poll() is None, log.read_bytes()
            for _ in range(12):
                if proc.poll() is not None:
                    break
                try:
                    proc.stdin.write(packet(3, 0x30006, b"\0" * 16))
                    proc.stdin.flush()
                except BrokenPipeError:
                    break
                time.sleep(0.15)
            assert proc.wait(timeout=3) == 1
            assert b"RESULT VIDEO_IDLE" in log.read_bytes(), log.read_bytes()
        finally:
            if proc.poll() is None:
                proc.kill()
    print("video heartbeats allow a static screen; continuing audio cannot mask stalled video")

    requested = packet(1, 0x10043)
    subscribe = packet(1, 0x18043, bytes([8, 1, 18, 2, 8, 0]))
    for supported in (0, 1):
        reply = bytes([8, 1, 18, 4, 8, 0, 16, supported])
        done = packet(1, 0x10044, reply)
        road = "Miller St / 中".encode() + b"\n"
        turn = bytes([8, 1, 16, 7, 26, len(road)]) + road + bytes([32, 99, 40, 35, 50, 0])
        inbound = usb_video + requested + done + done + packet(1, 0x10030, turn[:-1]) + packet(1, 0x10030, turn)
        result = subprocess.run(command, input=inbound, capture_output=True, timeout=10)
        assert result.returncode == 0, result
        ack = packet(1, 0x18044)
        assert result.stdout == expected_handshake + subscribe + ack + (packet(1, 0x18045, reply) if supported else b"") + ack
        assert b'NAV action=1 turn=7 total=99 remaining=35 icon_bytes=0 road="' + road[:-1] + b'\\x0a"' in result.stderr
        assert b"NAV malformed next-turn" in result.stderr
    print("navigation subscription accepted/declined, duplicate reply, malformed and UTF-8 turn reports")

    # Exercise the recorder pipe, partial reads, repeated requests and cleanup using known PCM.
    recorder = temp / "arecord"
    recorder.write_text(
        "#!/usr/bin/python3\nimport os, sys, time\n"
        "assert sys.argv[1:] == '-q -D plug:mic -t raw -f S16_LE -r 16000 -c 1'.split()\n"
        "with open(os.environ['MIC_PIDS'], 'a') as f: print(os.getpid(), file=f)\n"
        "data = bytes(range(256)) * 4\nos.write(1, data[:17])\ntime.sleep(.12)\n"
        "os.write(1, data[17:] + b'partial')\ntime.sleep(30)\n", encoding="utf-8")
    recorder.chmod(0o700)
    pids = temp / "recorder-pids"
    mic_env = dict(os.environ, PATH=str(temp) + ":" + os.environ["PATH"], MIC_PIDS=str(pids))
    prepared = packet(1, 0x18072)
    pcm_tx = packet(5, 0x58001, bytes(range(256)) * 4)
    mic_log = temp / "mic.log"
    mic_tx = temp / "mic.tx"
    with mic_log.open("wb") as log, mic_tx.open("wb") as tx, subprocess.Popen(
            command + ["--mic-device", "plug:mic"], env=mic_env, stdin=subprocess.PIPE,
            stdout=tx, stderr=log) as proc:
        proc.stdin.write(packet(1, 0x10024) + usb_video + packet(1, 0x10071) + packet(1, 0x10022))
        proc.stdin.flush()
        wait_for(mic_tx, expected_handshake + prepared + pcm_tx)
        proc.stdin.write(packet(1, 0x10023))
        proc.stdin.flush()
        wait_for(mic_log, b"MIC closed, session total 1 frames")
        proc.stdin.write(packet(1, 0x10024) * 2)
        proc.stdin.flush()
        wait_for(mic_tx, pcm_tx * 2)
        proc.communicate(timeout=10)
    assert proc.returncode == 0 and mic_tx.read_bytes() == expected_handshake + prepared + pcm_tx * 2
    children = pids.read_text().splitlines()
    assert len(children) == 2 and all(not Path("/proc", pid).exists() for pid in children)
    result = subprocess.run(command, env=mic_env, input=usb_video + packet(1, 0x10024),
                            capture_output=True, timeout=10)
    assert result.stdout == expected_handshake and pids.read_text().splitlines() == children
    print("microphone prepare/wakeup/recognition, exact 1 KiB PCM frames, stop, disconnect and opt-out")
    # Split one outer header across reads and coalesce multiple other records.
    with subprocess.Popen(command + ["--capture", str(capture), "--viewer", str(wrapper)],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
        proc.stdin.write(version_match[:5])
        proc.stdin.flush()
        time.sleep(0.15)
        inbound = version_match[5:] + encoder_done + packet(2, 0x20002) + packet(2, 0x20001)
        inbound += packet(3, 0x30001, b"\x08\x80\xf7\x02\x10\x02\x18\x10")
        inbound += packet(3, 0x30006, b"\0" * 2560)
        inbound += packet(2, 0x20001, first) + packet(2, 0x20001, second)
        tx, log = proc.communicate(inbound, timeout=15)
    assert proc.returncode == 0 and tx == expected_handshake, (proc.returncode, tx.hex(), log)
    assert b"VIDEO_READY" in log and b"RESULT VIDEO_OK:" in log, log
    assert b"RESULT SHOWN:" in log and b"VIEW exit=0" in log, log
    assert b"AUDIO channel=3 rate=48000 channels=2 bits=16" in log, log
    assert b"AUDIO totals: media=2560 B" in log, log
    assert capture.read_bytes() == fixture[:8 + length + second_length]
    print("fragmented input, full handshake, lossless capture and real ARM viewer pipeline")

    android_clip = os.environ.get("CARLIFE_ANDROID_CLIP")
    if android_clip:
        h264 = Path(android_clip).read_bytes()
        aud = [m.start() for m in re.finditer(rb"\x00\x00\x00?\x01\x09", h264)]
        assert len(aud) >= 2, "Android clip must be Annex B with access-unit delimiters"
        boundaries = [0, *aud[1:], len(h264)]
        units = [h264[a:b] for a, b in zip(boundaries, boundaries[1:])]
        capture = temp / "android.hvf"
        with subprocess.Popen(command + ["--capture", str(capture), "--viewer", str(wrapper)],
                              env=dict(os.environ, CARLIFE_TEST_VIEW_DELAY="0.12"),
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            try:
                proc.stdin.write(version_match + encoder_done)
                started = time.monotonic()
                for index, unit in enumerate(units):
                    proc.stdin.write(packet(2, 0x20001, unit))
                    proc.stdin.flush()
                    time.sleep(max(0, started + (index + 1) / 30 - time.monotonic()))
                _, log = proc.communicate(timeout=15)
            finally:
                if proc.poll() is None:
                    proc.kill()
        assert proc.returncode == 0 and f"RESULT SHOWN: {len(units)} access units".encode() in log, log
        assert f"viewer units={len(units)}, viewer drops=0".encode() in log, log
        assert capture.read_bytes() == b"".join(struct.pack(">I", len(u)) + u for u in units)
        print(f"Android MediaCodec clip: {len(units)} access units displayed at 30 fps without skips, capture identical")

    # The first IDR may arrive separately from the parameter sets.
    sps, pps, idr = (b"\0\0\0\1" + nal for nal in (b"\x67abc", b"\x68def", b"\x65ghi"))
    capture = temp / "separate.hvf"
    stream = version_match + encoder_done
    stream += b"".join(packet(2, 0x20001, part) for part in (sps, pps, idr))
    proc = subprocess.run(command + ["--capture", str(capture)], input=stream,
                          capture_output=True, timeout=15)
    assert proc.returncode == 0 and b"VIDEO_READY" in proc.stderr, proc
    assert capture.read_bytes() == struct.pack(">I", len(sps + pps + idr)) + sps + pps + idr
    previous = capture.read_bytes()
    proc = subprocess.run(command + ["--capture", str(capture)], input=b"",
                          capture_output=True, timeout=15)
    assert proc.returncode == 2 and capture.read_bytes() == previous, proc
    print("separate SPS/PPS assembly and capture overwrite protection")

    bus_config = temp / "bus.conf"
    address = "unix:path=" + str(temp / "am.sock")
    bus_config.write_text(
        "<busconfig><type>custom</type><listen>" + address + "</listen><auth>EXTERNAL</auth>"
        '<policy context="default"><allow send_destination="*" eavesdrop="true"/>'
        '<allow eavesdrop="true"/><allow own="*"/></policy></busconfig>',
        encoding="utf-8",
    )
    player = temp / "music-player"
    player.write_text(
        "#!/bin/sh\nexec " + shlex.join(["qemu-arm", "-L", str(sysroot), str(viewer)])
        + ' "$@" --am-bus ' + shlex.quote(address) + " --sink fakesink\n",
        encoding="utf-8",
    )
    os.chmod(player, 0o700)
    music_log = temp / "music.log"
    am_log = temp / "am.log"
    intro = version_match + encoder_done + packet(2, 0x20001, first)
    pcm = packet(3, 0x30006, b"\0\1" * 1200)
    pcm_format = packet(3, 0x30001, b"\x08\xc4\xd8\x02\x10\x01\x18\x10")
    test_command = command + ["--music-player", str(player)]
    with subprocess.Popen(["dbus-daemon", "--nofork", "--config-file", str(bus_config)]) as bus:
        try:
            for service_mode in ("request", "deny"):
                am_log.write_text("", encoding="utf-8")
                with subprocess.Popen(
                    [sys.executable, str(root / "au/hicar/fake_am.py"), address, str(am_log), service_mode]
                ) as service:
                    try:
                        wait_for(am_log, b"ready")
                        if service_mode == "deny":
                            proc = subprocess.run(test_command, input=intro + pcm_format + pcm,
                                                  capture_output=True, timeout=15)
                            assert proc.returncode == 0 and b"RESULT FOCUS_UNAVAILABLE" in proc.stderr, proc
                            assert b"RESULT PLAYED" not in proc.stderr, proc
                            assert b"audioActive 7 1" not in am_log.read_bytes(), am_log.read_text()
                            print("focus denied: no music played and video stayed active")
                            continue
                        with music_log.open("wb") as log, subprocess.Popen(
                            test_command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log
                        ) as proc:
                            proc.stdin.write(intro + pcm_format + pcm)
                            proc.stdin.flush()
                            wait_for(music_log, b"first PCM chunk pushed")
                            proc.stdin.write(packet(3, 0x30003) + pcm)
                            proc.stdin.flush()
                            wait_for(music_log, b"MUSIC player exit=0")
                            tx, _ = proc.communicate(
                                packet(3, 0x30004) + pcm + packet(3, 0x30002) + pcm, timeout=15
                            )
                            assert proc.returncode == 0 and tx == expected_handshake, proc.returncode
                        log = music_log.read_bytes()
                        assert log.count(b"RESULT PLAYED: 1 PCM chunks, 2400 bytes") == 2, log
                        assert b"PCM S16LE 44100 Hz, 1 channel(s)" in log, log
                        assert b"MUSIC PCM submitted=4800 B, dropped=0 B" in log, log
                        am = am_log.read_bytes()
                        assert am.count(b"Request closeSession") == 2, am
                        assert am.count(b'"playing":true') == am.count(b'"playing":false') == 2, am
                        print("44.1 kHz mono PCM, Mazda JSON audio focus, pause/resume and stop")
                        prompt_format = bytes([8, 128, 125, 16, 1, 24, 16])  # 16 kHz mono
                        with music_log.open("wb") as log, subprocess.Popen(
                            test_command + ["--prompt-player", str(player)], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=log
                        ) as proc:
                            proc.stdin.write(intro + pcm_format + pcm)
                            proc.stdin.flush()
                            wait_for(music_log, b"first PCM chunk pushed")
                            for channel, init, data, end, name in (
                                (4, 0x40001, 0x40003, 0x40002, "Navi"),
                                (5, 0x50002, 0x50003, 0x50004, "SYSVR"),
                            ):
                                chunk = packet(channel, data, b"\x01\x00" * 512)
                                proc.stdin.write(packet(channel, init, prompt_format) + chunk)
                                proc.stdin.flush()
                                wait_for(am_log, ('"streamModeName":"' + name + '"').encode())
                                if channel == 5:
                                    wait_for(music_log, b"VOICE idle, releasing focus")
                                    assert b"MUSIC idle" not in music_log.read_bytes()
                                proc.stdin.write(packet(channel, end) + chunk + pcm)
                                if channel == 4:
                                    proc.stdin.write(packet(channel, init, prompt_format) + chunk + packet(channel, end))
                                proc.stdin.flush()
                            tx, _ = proc.communicate(timeout=15)
                        assert proc.returncode == 0 and tx == expected_handshake
                        log = music_log.read_bytes()
                        assert b"VOICE PCM submitted=1024 B, dropped=0 B" in log, log
                        assert b"TTS PCM submitted=2048 B, dropped=0 B" in log, log
                        assert log.count(b"RESULT PLAYED: 1 PCM chunks, 1024 bytes") == 3, log
                        assert b"RESULT PLAYED: 3 PCM chunks, 7200 bytes" in log, log
                        am = am_log.read_bytes()
                        for name, typ in ((b"Navi", b"InfoMix"), (b"SYSVR", b"VR")):
                            assert b'"streamModeName":"' + name + b'","streamType":"' + typ + b'","focusType":"transient"' in am, am
                        assert am.count(b"Request closeSession") == 6, am
                        print("music alongside 16 kHz navigation and voice PCM, independent transient focus and teardown")
                    finally:
                        service.terminate()
        finally:
            bus.terminate()

    # 0.8: CarLife route -> HUD, the Android Auto shim's GuidanceChangedForHUD on the service bus
    # (au/common/hud_out.cpp). A second private bus stands in for the CMU's service bus.
    hud_config = temp / "hud-bus.conf"
    hud_address = "unix:path=" + str(temp / "service.sock")
    hud_config.write_text(
        "<busconfig><type>custom</type><listen>" + hud_address + "</listen><auth>EXTERNAL</auth>"
        '<policy context="default"><allow send_destination="*" eavesdrop="true"/>'
        '<allow eavesdrop="true"/><allow own="*"/></policy></busconfig>',
        encoding="utf-8",
    )
    reply = bytes([8, 1, 18, 4, 8, 0, 16, 1])

    def turn_msg(action, code, road, remaining, total=5000):
        road = road.encode()
        return packet(1, 0x10030, bytes([8, action, 16, code, 26, len(road)]) + road
                      + bytes([32]) + varint(total) + bytes([40]) + varint(remaining) + bytes([50, 0]))

    def varint(v):
        out = b""
        while True:
            b = v & 127
            v >>= 7
            out += bytes([b | (128 if v else 0)])
            if not v:
                return out

    hud_in = (usb_video + packet(1, 0x10043) + packet(1, 0x10044, reply)
              + turn_msg(1, 7, "Miller St", 35)
              + turn_msg(2, 7, "Miller St", 30)          # same arrow, 30 m: sent
              + turn_msg(2, 7, "Miller St", 31)          # still shows 30 m: not sent again
              + turn_msg(2, 73, "Pacific Hwy", 1234)     # right exit at a roundabout, 1.2 km
              + turn_msg(3, 0, "", 0))                    # route ended: blank
    monitor_log = temp / "hud-monitor.txt"
    with subprocess.Popen(["dbus-daemon", "--nofork", "--config-file", str(hud_config)]) as bus:
        try:
            for _ in range(50):
                if (temp / "service.sock").exists():
                    break
                time.sleep(0.1)
            with monitor_log.open("wb") as mlog, subprocess.Popen(
                    ["dbus-monitor", "--address", hud_address,
                     "type='signal',interface='com.NNG.Api.Server.Guidance',member='GuidanceChangedForHUD'"],
                    stdout=mlog, stderr=subprocess.DEVNULL) as monitor:
                try:
                    time.sleep(0.5)
                    result = subprocess.run(command + ["--hud-bus", hud_address], input=hud_in,
                                            capture_output=True, timeout=15)
                    time.sleep(0.5)
                finally:
                    monitor.terminate()
            assert result.returncode == 0 and b"RESULT VIDEO_OK" in result.stderr, result
            err = result.stderr
            assert b"HUD output on " + hud_address.encode() in err, err
            assert b'HUD glyph=2 dist=350 unit=1 street="To Miller St"' in err, err
            assert b'HUD glyph=2 dist=300 unit=1 street="To Miller St"' in err, err
            assert b'HUD glyph=58 dist=12 unit=3 street="To Pacific Hwy"' in err, err
            assert err.count(b"HUD glyph=") == 4 and b"HUD frames=4" in err, err
            mon = monitor_log.read_text(encoding="utf-8", errors="replace")
            sigs = mon.split("member=GuidanceChangedForHUD")[1:]
            assert len(sigs) == 4, mon
            def args(sig):
                return [line.strip() for line in sig.strip().splitlines()[:14]]
            first = args(sigs[0])
            assert first[:6] == ["int32 2", "int32 350", "int32 1", 'string "To Miller St"', "int32 65535", "int32 0"], first
            assert first[6:] == ["int32 0"] * 8, first
            assert args(sigs[2])[:4] == ["int32 58", "int32 12", "int32 3", 'string "To Pacific Hwy"'], args(sigs[2])
            assert args(sigs[3])[:5] == ["int32 0", "int32 0", "int32 0", 'string ""', "int32 65535"], args(sigs[3])
            print("CarLife route on the HUD: AA's GuidanceChangedForHUD, change-gated, roundabout exit, km, blank at the end")
        finally:
            bus.terminate()
    nobus = subprocess.run(command + ["--hud-bus", "unix:path=" + str(temp / "absent.sock")],
                           input=usb_video + packet(1, 0x10043) + packet(1, 0x10044, reply)
                           + turn_msg(1, 7, "Miller St", 35), capture_output=True, timeout=15)
    assert nobus.returncode == 0 and b"HUD unavailable" in nobus.stderr and b"RESULT VIDEO_OK" in nobus.stderr, nobus
    assert b"HUD glyph=" not in nobus.stderr and b"HUD frames=" not in nobus.stderr, nobus.stderr
    print("no service bus: no HUD, the session runs on")
