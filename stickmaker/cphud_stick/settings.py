# SPDX-License-Identifier: AGPL-3.0-or-later
"""Local settings (last choices, the car's BT address). Kept next to the program in
settings.local.json, which is git-ignored: it may hold personal data."""
import glob
import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
STICKMAKER = os.path.dirname(HERE)
PRODUCT = os.path.dirname(STICKMAKER)
PATH = os.path.join(STICKMAKER, "settings.local.json")


def load():
    try:
        with open(PATH, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def save(cfg):
    tmp = PATH + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        json.dump(cfg, f, ensure_ascii=False, indent=1)
    os.replace(tmp, PATH)


def default_source():
    """The newest bundle from tools/build_bundle.sh, if there is one."""
    found = sorted(glob.glob(os.path.join(PRODUCT, "out", "bundle-*")), key=os.path.getmtime)
    found = [p for p in found if os.path.isdir(p)]
    return found[-1] if found else ""
