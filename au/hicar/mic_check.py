#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# (13) Decode test_mic's AAC with an independent decoder (FFmpeg) and compare it with the input:
#   python3 mic_check.py out/mic-test.aac out/mic-test-in.raw [ffmpeg]
# Prints the decoder's view of the stream, the delay and the SNR of each test segment
# (1 kHz tone, sweep, two tones); fails below 20 dB.
import struct, subprocess, sys, math

aac, raw = sys.argv[1], sys.argv[2]
ff = sys.argv[3] if len(sys.argv) > 3 else "ffmpeg"
src_path = raw
if ff.lower().endswith(".exe"):   # a Windows ffmpeg run from WSL needs a Windows path
    aac = subprocess.run(["wslpath", "-w", aac], capture_output=True, text=True, check=True).stdout.strip()
probe =subprocess.run([ff, "-hide_banner", "-i", aac], capture_output=True, text=True).stderr
print("\n".join(l.strip() for l in probe.splitlines() if "Audio:" in l))
dec = subprocess.run([ff, "-v", "error", "-i", aac, "-f", "s16le", "-ac", "2", "-ar", "48000", "-"],
                     capture_output=True, check=True).stdout
src = open(raw, "rb").read()
d = struct.unpack("<%dh" % (len(dec) // 2), dec)[0::2]
s = struct.unpack("<%dh" % (len(src) // 2), src)[0::2]
print("samples: input %d, decoded %d" % (len(s), len(d)))

def snr(lag, a, b):
    sig = err = 0.0
    for i in range(a, b):
        j = i + lag
        if j < 0 or j >= len(d): continue
        sig += s[i] * s[i]; e = d[j] - s[i]; err += e * e
    return 10 * math.log10(sig / err) if err else 99.0

# the encoder delay: the lag (0..4096) that matches the sweep best (a tone repeats every period)
best = max(range(0, 4096, 1), key=lambda L: -sum((d[i + L] - s[i]) ** 2 for i in range(60000, 60960) if i + L < len(d)))
print("delay %d samples" % best)
ok = True
for name, a, b in (("1 kHz tone", 4800, 43200), ("sweep 300-3400 Hz", 52800, 91200), ("440 + 2500 Hz", 100800, 139200)):
    v = snr(best, a, b)
    print("%-18s SNR %.1f dB" % (name, v))
    ok &= v >= 20
print("mic_check:", "ok" if ok else "FAILED")
sys.exit(0 if ok else 1)
