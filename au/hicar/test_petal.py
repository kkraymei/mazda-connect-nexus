#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Exercise the signed-byte wire format on a private loopback link."""
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import zlib


def chunk(name, data):
    return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name+data))


def image(rows):
    raw = bytearray()
    for row in rows:
        raw.extend((b"\0" + b"".join(bytes([255, 255, 255, 255 if row & (1 << x) else 0])*4
                                    for x in range(16))) * 4)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 64, 64, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def update(png, meters=60):
    return json.dumps(dict(type="update", navData=dict(
        RoadName="Quarry St", Distance=meters, AppName="com.huawei.maps.app",
        NavTurnImage=[b if b < 128 else b-256 for b in png])))


def run():
    expected = dict(STRAIGHT=1, LEFT=2, RIGHT=3, SLIGHT_LEFT=4, SLIGHT_RIGHT=5,
                    SHARP_RIGHT=9, U_TURN_RIGHT=10, SHARP_LEFT=11, U_TURN_LEFT=13)
    samples = {}
    for name, data in re.findall(r"PETAL_(\w+), \{ ([^}]+)", Path(__file__).with_name("petal_features.inc").read_text()):
        samples[name] = image([int(i, 16) for i in data.split(",")])
    assert samples.keys() == expected.keys()
    packets = []
    remove = '{"type":"remove"}'
    for name in expected:
        packets.extend([update(samples[name]), remove])
    packets.extend([update(image([0]*16)), update(samples["RIGHT"][:-1]),
                    update(samples["LEFT"], -1), update(samples["RIGHT"]).replace("com.huawei.maps.app", "test"),
                    '{"type":"update","navData":{"NavTurnImage":[-129]}}'])
    preview = json.loads(update(samples["RIGHT"]))
    preview["navData"]["IntersectionView"] = [-123] * 3000
    packets.append(json.dumps(preview))
    preview["navData"]["IntersectionView"][-1] = 256
    packets.append(json.dumps(preview))
    preview["navData"]["IntersectionView"][-1] = 0
    packets.append(json.dumps(preview, sort_keys=True))
    packets.append(remove)
    preview["navData"]["extra"] = "x" * 9000
    packets.append(json.dumps(preview))
    proc = subprocess.run(sys.argv[1:], input="\n".join(packets)+"\n",
                          text=True, stdout=subprocess.PIPE, check=True, timeout=30)
    glyphs = [int(x) for x in re.findall(r"recognized glyph=(\d+)", proc.stdout)]
    assert glyphs == list(expected.values()) + [3, 3], proc.stdout
    assert proc.stdout.count("NAV HUD clear") == 11, proc.stdout
    for reason in ("remove", "unknown-icon", "png", "distance", "app", "image-array",
                   "preview-array", "metadata-size"):
        assert "skip=" + reason in proc.stdout, proc.stdout
    assert re.search(r"rows=[0-9a-f]{64}", proc.stdout)
    assert "Quarry" not in proc.stdout and "com.huawei" not in proc.stdout
    print("Petal: 9 directions, clear, malformed/unknown input, fragmented stream and bad tag passed")


if __name__ == "__main__":
    run()
