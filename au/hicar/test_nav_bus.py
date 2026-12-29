#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Run the ARM receiver on a private test bus. Optional next argument: --nav-out capture."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile
import time

from test_petal import image, update


def samples():
    features = Path(__file__).with_name("petal_features.inc").read_text()
    right = re.search(r"PETAL_RIGHT, \{ ([^}]+)", features).group(1)
    arrow = image([int(i, 16) for i in right.split(",")])
    lines = [update(arrow, m) for m in (1200, 975, 550, 60, 60, 59, 3)]
    lines += [update(image([0]*16)), update(arrow, 15), '{"type":"remove"}']
    return "\n".join(lines)+"\n"


def main():
    if sys.argv[1:2] != ["--private"]:
        return subprocess.call(["dbus-run-session", "--", sys.executable, __file__, "--private", *sys.argv[1:]])
    env = os.environ.copy()
    env["JCI_SERVICE_BUS"] = env["DBUS_SESSION_BUS_ADDRESS"]
    sim = env.get("AASIM_ROOT", os.path.expanduser("~/aa-sim/root"))
    test = Path(__file__).resolve().parent / "out/test_nav517-arm"
    capture = Path(sys.argv[2]).read_text() if len(sys.argv)>2 else None
    with tempfile.TemporaryFile() as log:
        monitor = subprocess.Popen(["dbus-monitor", "--session", "type='signal',member='GuidanceChangedForHUD'"],
                                   stdout=log)
        try:
            for _ in range(100):
                if os.fstat(log.fileno()).st_size:
                    break
                time.sleep(.02)
            subprocess.run(["qemu-arm", "-L", sim, test], input=capture or samples(),
                           env=env, text=True, timeout=30, check=True)
            time.sleep(.1)
        finally:
            monitor.terminate()
            monitor.wait()
        log.seek(0)
        signals = log.read().decode().split("member=GuidanceChangedForHUD")[1:]
    frames = []
    for signal in signals:
        fields = re.findall(r"^\s+(?:int32|string) (.+)$", signal, re.MULTILINE)
        assert len(fields)==14 and fields[4:]==["65535"]+["0"]*9, fields
        frames.append(tuple(map(int, fields[:3])))
        if not capture:
            assert fields[3] == ('"To Quarry St"' if frames[-1][0] else '""'), fields
    if not capture:
        assert frames == [(3,12,3), (3,10,3), (3,5500,1), (3,600,1), (3,30,1),
                          (0,0,0), (3,150,1), (0,0,0)], frames
    print("Bus frames (glyph, distance x10, unit)", frames)
    return 0


if __name__ == "__main__":
    sys.exit(main())
