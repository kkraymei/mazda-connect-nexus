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


def _bundles():
    """(folder, version, build time) of the finished bundles in out/. Folders with "-old" in the
    name were put aside, and a folder without bundle.json is not a finished bundle."""
    found = []
    for d in glob.glob(os.path.join(PRODUCT, "out", "bundle-*")):
        if "-old" in os.path.basename(d):
            continue
        try:
            with open(os.path.join(d, "bundle.json"), encoding="utf-8") as f:
                info = json.load(f)
            found.append((d, info.get("version", ""), info.get("built", "")))
        except (OSError, ValueError, AttributeError):
            continue
    return found


def default_source():
    """The bundle of this checkout's version (au/VERSION): bundle-<version> itself, else the last one
    built with that version, else the last one built. "" when there is none."""
    try:
        with open(os.path.join(PRODUCT, "au", "VERSION"), encoding="utf-8") as f:
            ver = f.read().strip()
    except OSError:
        ver = ""
    found = sorted(_bundles(), key=lambda b: (b[1] == ver, os.path.basename(b[0]) == "bundle-" + ver, b[2]))
    return found[-1][0] if found else ""


def first_source(cfg):
    """What the window opens with: the folder used last time, unless that is gone or is one of our own
    bundles in out/, where the current version comes first."""
    last = cfg.get("source") or ""
    out = os.path.normcase(os.path.join(PRODUCT, "out"))
    if os.path.isdir(last) and os.path.normcase(os.path.dirname(os.path.abspath(last))) != out:
        return last
    return default_source() or last
