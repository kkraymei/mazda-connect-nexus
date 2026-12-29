# SPDX-License-Identifier: AGPL-3.0-or-later
"""Make the display test clip for the HiCar probe stick (stage 1 of probe 10.1).

    python make_view_test.py <ffmpeg> <out.hvf>

FFmpeg draws 10 s of its testsrc2 pattern (moving colour bars and a running clock) as H.264
baseline 800x480 at 30 fps with a key frame every second, the format the phone sends over
HiSight. The Annex-B stream is cut into access units and stored as BE32 length || access unit,
the input format of hicar-view.
"""
import struct
import subprocess
import sys


def nal_units(data):
    """(start, end, type) of each NAL unit in an Annex-B stream (start = first byte after the start code)."""
    starts = []
    i, n = 0, len(data)
    while i + 3 <= n:
        if data[i] == 0 and data[i + 1] == 0 and data[i + 2] == 1:
            starts.append(i + 3)
            i += 3
        else:
            i += 1
    out = []
    for k, s in enumerate(starts):
        e = starts[k + 1] - 3 if k + 1 < len(starts) else n
        while e > s and data[e - 1] == 0:            # the leading zero of a 4-byte start code
            e -= 1
        out.append((s, e, data[s] & 0x1F))
    return out


def access_units(data):
    """Group NAL units into access units: a new one starts at an AUD / SPS / PPS / SEI or at a
    slice after a slice (x264 writes one slice per frame)."""
    aus, cur, has_slice = [], [], False
    for s, e, t in nal_units(data):
        if (t in (1, 5) and has_slice) or (t in (6, 7, 8, 9) and has_slice):
            aus.append(b"".join(cur))
            cur, has_slice = [], False
        cur.append(b"\x00\x00\x00\x01" + data[s:e])
        if t in (1, 5):
            has_slice = True
    if cur:
        aus.append(b"".join(cur))
    return aus


def main():
    ffmpeg, out = sys.argv[1], sys.argv[2]
    h264 = subprocess.run([
        ffmpeg, "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=800x480:rate=30:duration=10",
        "-c:v", "libx264", "-profile:v", "baseline", "-level", "3.1", "-pix_fmt", "yuv420p",
        "-x264-params", "keyint=30:min-keyint=30:scenecut=0:bframes=0:slices=1", "-b:v", "1500k",
        "-f", "h264", "-"], check=True, stdout=subprocess.PIPE).stdout
    aus = access_units(h264)
    with open(out, "wb") as f:
        for au in aus:
            f.write(struct.pack(">I", len(au)) + au)
    keys = sum(1 for au in aus if any(t == 5 for _, _, t in nal_units(au)))
    print("%s: %d access units, %d key frames, %d bytes of H.264" % (out, len(aus), keys, len(h264)))


if __name__ == "__main__":
    main()
