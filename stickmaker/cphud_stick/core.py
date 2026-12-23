# SPDX-License-Identifier: AGPL-3.0-or-later
"""Stick maker core: plan which files go on the stick, then write and verify them.

No GUI and no platform code here (see drives.py and gui.py), so the same plan can be
driven from the Tk window, the command line or a test.

A *source* is a folder laid out like a stick: a bundle from tools/build_bundle.sh, or any
earlier full stick / dist package. features.json says which stick paths belong to which
feature; the maker copies the chosen ones and writes the files that depend on the choice
itself (MD5SUMS, VERSION, auto_action, the .up triggers, a manifest).
"""
import hashlib
import json
import os
import re
import shutil
import time

HERE = os.path.dirname(os.path.abspath(__file__))
# features.json sits next to the package; a PyInstaller build unpacks it into sys._MEIPASS.
FEATURES_JSON = os.path.join(getattr(__import__("sys"), "_MEIPASS", os.path.dirname(HERE)), "features.json")

MANIFEST = "cphud-stick.json"          # what the maker wrote, read back on the next write
OLD_PREFIX = "_cphud-old-"             # earlier program files are moved here, never deleted
BT_RE = re.compile(r"^[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}$")

# Files on an existing stick that belong to a program (moved aside before writing, so a
# feature left out cannot stay active through a stale file). Recordings stay where they are.
KEEP_ON_STICK = ("cphud-au/logs/", "cphud-au/hicar/state/", "cphud-gauge-trial/trial.log", "cphud-cn/logs/")
# The CN (G5) firmware images a CN stick carries (cn.py), so an AU stick made over a CN one,
# or the other way round, cannot keep a stale image.
CN_ROOT_FILES = tuple(n + s for n in ("os.bin", "svp.bin", "app-pkg.bin", "radio.bin", "dsp.bin",
                                      "gps-boot.bin", "gps-upgrade.bin") for s in ("", ".md5")) + ("mksdupgrade",)
PROGRAM_ROOT_FILES = ("t", "tweaks.sh", "jci-autoupdate", "gauge.sh", "gauge-after-hud.sh",
                      "cphud-combo", MANIFEST) + CN_ROOT_FILES
PROGRAM_DIRS = ("cphud-au", "cphud-gauge-trial", "cphud-cn")


# Regions a stick can be made for. The three CMU150 packages (ADR = Australia, EU, NA) carry
# byte-identical patch targets, so the program is the same; the region only sets what is
# local: the steering side, from it the traffic side (CarLife / HiCar U-turns and roundabouts), the
# distance units of sources that give bare metres, and the gauge's speed unit. "flavor" is
# JCI_SW_FLAVOR of the unit's firmware, which the on-unit check compares with.
REGIONS = {
    "au": {"name": "澳洲 / 新西兰", "flavor": "cmu150_ADR", "steering": "rhd", "units": "metric"},
    "eu": {"name": "欧洲大陆", "flavor": "cmu150_EU", "steering": "lhd", "units": "metric"},
    "uk": {"name": "英国 / 爱尔兰", "flavor": "cmu150_EU", "steering": "rhd", "units": "uk"},
    "na": {"name": "北美", "flavor": "cmu150_NA", "steering": "lhd", "units": "imperial"},
}
STEERINGS = {"rhd": "右舵（驾驶位在右）", "lhd": "左舵（驾驶位在左）"}
UNITS = {"metric": "公制（m / km）", "imperial": "英制（ft / mi）", "uk": "英国（yd / mi）"}


def region_defaults(region):
    r = REGIONS[region]
    return r["steering"], r["units"]


def traffic_side(steering):
    """Right-hand drive cars drive on the left (AU, NZ, UK, IE, JP ...), left-hand drive on the right."""
    return "left" if steering == "rhd" else "right"


class StickError(Exception):
    """A problem the user has to fix (shown as is)."""


def load_features(path=FEATURES_JSON):
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    data["by_id"] = {ft["id"]: ft for ft in data["features"]}
    return data


def feature_paths(ft):
    return list(ft.get("files", [])) + list(ft.get("shims", []))


def md5_file(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


# --------------------------------------------------------------------------- source --

class Source:
    """A folder with stick paths; tells which features it can supply."""

    def __init__(self, root, features=None):
        self.root = os.path.abspath(root)
        if not os.path.isdir(self.root):
            raise StickError("成品来源不存在：%s" % self.root)
        self.features = features or load_features()
        self.info = {}
        bj = os.path.join(self.root, "bundle.json")
        if os.path.isfile(bj):
            with open(bj, encoding="utf-8") as f:
                self.info = json.load(f)

    def has(self, rel):
        return os.path.isfile(self.path(rel))

    def path(self, rel):
        return os.path.join(self.root, *rel.split("/"))

    def missing(self, ft):
        return [p for p in feature_paths(ft) if not self.has(p)]

    def available(self, ft):
        return not self.missing(ft)

    def base_version(self):
        v = self.info.get("version")
        if not v and self.has("cphud-au/VERSION"):
            with open(self.path("cphud-au/VERSION"), encoding="utf-8") as f:
                v = f.read().strip()
        v = (v or "au-unknown").split("+", 1)[0]
        return v

    def describe(self):
        core = self.features["by_id"]["core"]
        if not self.available(core):
            raise StickError("这个文件夹不是成品（缺少 %s）。请选 build_bundle.sh 生成的 bundle，或一份完整的 U 盘内容。"
                             % ", ".join(self.missing(core)[:3]))
        n = sum(1 for ft in self.features["features"] if self.available(ft))
        return "%s · 可用功能 %d/%d%s" % (self.base_version(), n, len(self.features["features"]),
                                      " · 含本机封面底图" if self.info.get("covers") else "")


# ----------------------------------------------------------------------------- plan --

class Options:
    def __init__(self, mode="auto-install", features=(), gps=False, bt_address="",
                 pairing_file="", countdown=None, region="au", steering="", units="", traffic=""):
        self.region = region or "au"
        self.steering = steering        # "" = the region's usual side
        self.units = units              # "" = the region's usual units
        self.traffic = traffic          # "" = from the steering side
        self.mode = mode
        self.features = set(features) | {"core"}
        self.gps = gps
        self.bt_address = bt_address.strip()
        self.pairing_file = pairing_file.strip()
        self.countdown = countdown


class Plan:
    """files: stick path -> bytes (generated) or source path (copied)."""

    def __init__(self):
        self.files = {}
        self.version = ""
        self.features = []
        self.notes = []
        self.region = {}

    def add_copy(self, rel, src_path):
        self.files[rel] = ("copy", src_path)

    def add_data(self, rel, data):
        if isinstance(data, str):
            data = data.encode("utf-8")
        self.files[rel] = ("data", data)

    def read(self, rel):
        kind, v = self.files[rel]
        if kind == "data":
            return v
        with open(v, "rb") as f:
            return f.read()

    def total_size(self):
        return sum(len(v) if k == "data" else os.path.getsize(v) for k, v in self.files.values())


def check_options(source, opt):
    """Return the feature list actually used, or raise StickError."""
    feats = source.features
    modes = [m["id"] for m in feats["modes"]]
    if opt.mode not in modes:
        raise StickError("未知的安装方式：%s" % opt.mode)
    chosen = []
    for ft in feats["features"]:
        if ft["id"] not in opt.features:
            continue
        miss = source.missing(ft)
        if miss:
            raise StickError("「%s」在成品中不完整，缺少：%s" % (ft["name"], ", ".join(miss[:4])))
        if opt.mode == "auto-uninstall" and ft["id"] not in ("core", "iap2"):
            continue                                   # a removal stick carries only the scripts
        if "modes" in ft and opt.mode not in ft["modes"]:
            raise StickError("「%s」不能与「%s」同用。" % (ft["name"], dict((m["id"], m["name"]) for m in feats["modes"])[opt.mode]))
        chosen.append(ft)
    if opt.mode == "auto-uninstall":
        # A removal stick takes the iAP2 hook out too whenever it can (run.sh removes it only when
        # the stick carries its scripts), whatever was ticked.
        ip = feats["by_id"]["iap2"]
        if ip not in chosen and source.available(ip):
            chosen.append(ip)
    unknown = opt.features - set(feats["by_id"])
    if unknown:
        raise StickError("未知功能：%s" % ", ".join(sorted(unknown)))
    if opt.region not in REGIONS:
        raise StickError("未知地区：%s（可选 %s）" % (opt.region, " / ".join(REGIONS)))
    if opt.steering and opt.steering not in STEERINGS:
        raise StickError("驾驶位应为 rhd（右舵）或 lhd（左舵）：%s" % opt.steering)
    if opt.units and opt.units not in UNITS:
        raise StickError("单位应为 %s：%s" % (" / ".join(UNITS), opt.units))
    if opt.traffic and opt.traffic not in ("left", "right"):
        raise StickError("通行侧应为 left 或 right：%s" % opt.traffic)
    if opt.bt_address and not BT_RE.match(opt.bt_address):
        raise StickError("车机蓝牙地址格式应为 AA:BB:CC:DD:EE:FF")
    if opt.pairing_file and not os.path.isfile(opt.pairing_file):
        raise StickError("找不到配对记录文件：%s" % opt.pairing_file)
    return chosen


def make_plan(source, opt):
    chosen = check_options(source, opt)
    ids = [ft["id"] for ft in chosen]
    plan = Plan()
    install_capable = opt.mode in ("auto-install", "menu")

    for ft in chosen:
        if opt.mode == "auto-uninstall" and ft["id"] not in ("core", "iap2"):
            continue                                   # removal needs only the scripts
        for rel in ft.get("files", []):
            plan.add_copy(rel, source.path(rel))
        for rel in ft.get("optional", []):             # sources from before these files work without them
            if source.has(rel):
                plan.add_copy(rel, source.path(rel))
        if install_capable or (opt.mode == "auto-uninstall" and ft["id"] == "iap2"):
            for rel in ft.get("shims", []):
                plan.add_copy(rel, source.path(rel))
    used = [ft for ft in chosen if opt.mode != "auto-uninstall" or ft["id"] in ("core", "iap2")]
    plan.features = [ft["id"] for ft in used]

    # The unit's update scanner only looks at a stick with this file (plus the .up triggers).
    plan.add_data("jci-autoupdate", "\n")

    # Region: steering side, traffic side and units (cphud-au/region, read by the on-unit check, the
    # HiCar daemon through hicar.conf, and the gauge).
    steering = opt.steering or region_defaults(opt.region)[0]
    units = opt.units or region_defaults(opt.region)[1]
    traffic = opt.traffic or traffic_side(steering)
    plan.region = {"region": opt.region, "steering": steering, "traffic": traffic, "units": units}
    plan.add_data("cphud-au/region", "# made by the stick maker: %s\n%s" % (
        REGIONS[opt.region]["name"], "".join("%s=%s\n" % kv for kv in plan.region.items())))
    if opt.steering and opt.steering != region_defaults(opt.region)[0]:
        plan.notes.append("%s通常是%s，这张盘按%s做。" % (
            REGIONS[opt.region]["name"], STEERINGS[region_defaults(opt.region)[0]].split("（")[0],
            STEERINGS[steering].split("（")[0]))
    if traffic != traffic_side(steering):
        plan.notes.append("通行侧与驾驶位不对应（%s + %s通行），请确认。" % (STEERINGS[steering].split("（")[0], traffic))

    # HiCar: the unit's BT address and an optional pairing record, both personal, never in the source.
    if "hicar" in plan.features and install_capable:
        conf = plan.read("cphud-au/hicar/hicar.conf").decode("utf-8")
        conf = conf.rstrip("\n") + "\n# added by the stick maker (region: %s)\ntraffic=%s\nunits=%s\n" % (
            opt.region, traffic, units)
        if opt.bt_address:
            conf = conf.rstrip("\n") + "\n# added by the stick maker (this car's BT address)\nbt=%s\n" % opt.bt_address.upper()
        else:
            plan.notes.append("未填车机蓝牙地址：HiCar 能投屏，但经车机打电话的蓝牙配对会失败。")
        plan.add_data("cphud-au/hicar/hicar.conf", conf)
        names = [os.path.basename(p) for p in feature_paths(source.features["by_id"]["hicar"])
                 if p.startswith("cphud-au/hicar/")]
        plan.add_data("cphud-au/hicar/MD5SUMS", "".join(
            "%s  %s\n" % (hashlib.md5(plan.read("cphud-au/hicar/" + n)).hexdigest(), n) for n in names))
        if opt.pairing_file:
            with open(opt.pairing_file, "rb") as f:
                plan.add_data("cphud-au/hicar/state/hichain.dat", f.read())

    # Diagnostics: GPS track recording is off unless asked for (it records where the car went).
    if "diagnostics" in plan.features:
        plan.add_data("cphud-au/gps", "1\n" if opt.gps else "0\n")

    # Gauge: the combo marker makes the root t start it after the check (gauge-after-hud.sh).
    if "gauge" in plan.features:
        plan.add_data("cphud-combo", "HUD + gauge, made by the stick maker\n")
        plan.add_data("cphud-gauge-trial/units", "mph\n" if units in ("imperial", "uk") else "kmh\n")

    # iAP2 hook: its own version and sums (its installer checks them).
    if "iap2" in plan.features:
        so = "cphud-au/iap2/libpatch-ipoddev_full_auth.so"
        if so in plan.files:
            m = hashlib.md5(plan.read(so)).hexdigest()
            plan.add_data("cphud-au/iap2/MD5SUMS", "%s  libpatch-ipoddev_full_auth.so\n" % m)
            plan.add_data("cphud-au/iap2/VERSION", "iap2-%s\n" % m[:8])

    # Shim sums (install.sh refuses a shim whose md5 is not listed) and the version. The version
    # carries the features and a content hash: the unit reinstalls only when it changes, so a
    # stick with other features or other builds must not look "already installed".
    sums = [rel for rel in sorted(plan.files) if rel.startswith("cphud-au/") and rel.count("/") == 1
            and (rel.endswith(".so") or rel == "cphud-au/libpatch.conf")]
    if install_capable:
        plan.add_data("cphud-au/MD5SUMS", "".join(
            "%s  %s\n" % (hashlib.md5(plan.read(r)).hexdigest(), r.split("/", 1)[1]) for r in sums))
    else:
        plan.add_data("cphud-au/MD5SUMS", "")           # no shims: install.sh refuses, the stick only checks
    h = hashlib.sha256()
    for rel in sorted(plan.files):
        h.update(rel.encode("utf-8") + b"\0" + plan.read(rel) + b"\0")
    codes = [source.features["by_id"][i]["code"] for i in plan.features if source.features["by_id"][i]["code"]]
    plan.version = "%s+%s-%s" % (source.base_version(), ".".join(codes) or "cp", h.hexdigest()[:8])
    plan.add_data("cphud-au/VERSION", plan.version + "\n")

    if opt.mode in ("auto-install", "auto-uninstall"):
        plan.add_data("cphud-au/auto_action", opt.mode.split("-", 1)[1] + "\n")
        if opt.countdown is not None:
            plan.add_data("cphud-au/auto_countdown", "%d\n" % int(opt.countdown))
    if opt.mode == "menu" and "gauge" in plan.features:
        raise StickError("仪表盘不能与屏幕菜单同用。")

    # The unit runs these with busybox sh: a CR line ending breaks them.
    for rel in plan.files:
        if rel.endswith((".sh", ".conf", ".awk")) or rel in ("t",):
            if b"\r" in plan.read(rel):
                raise StickError("%s 含 Windows 换行（CR），车机无法执行。请重新生成成品。" % rel)
    return plan


# ---------------------------------------------------------------- trigger file names --

def up_name(cmd):
    """CVE-2024-8359: the CMU update scanner hands .up file names to system() unsanitised.
    The name runs awk, which rebuilds the command from character codes (FAT32 forbids '/')."""
    codes = ",".join(str(ord(c)) for c in cmd)
    fs = " ".join(["f"] * len(cmd))
    return "$(awk -v f=%%c 'BEGIN{s=%s;system(sprintf(s,%s))}').up" % (fs, codes)


UP_NAMES = [up_name("sh /mnt/sd[abcd]1/t"), up_name("sh /tmp/mnt/sd[abcd]1/t")]


# ---------------------------------------------------------------------------- write --

def _walk(root):
    for d, _dirs, files in os.walk(root):
        for f in files:
            full = os.path.join(d, f)
            yield os.path.relpath(full, root).replace(os.sep, "/"), full


def program_files_on(target):
    """Earlier program files on a stick (relative paths) that the new write replaces."""
    found = []
    for name in PROGRAM_ROOT_FILES:
        if os.path.isfile(os.path.join(target, name)):
            found.append(name)
    for name in os.listdir(target):
        if name.endswith(".up") and os.path.isfile(os.path.join(target, name)):
            found.append(name)
    for d in PROGRAM_DIRS:
        base = os.path.join(target, d)
        if not os.path.isdir(base):
            continue
        for rel, _full in _walk(base):
            rel = d + "/" + rel
            if not any(rel.startswith(k) or rel == k.rstrip("/") for k in KEEP_ON_STICK):
                found.append(rel)
    return sorted(set(found))


def manifest_bytes(plan, files):
    """cphud-stick.json for a stick with these files (stick path -> sha256)."""
    return json.dumps({"made_by": "cphud stickmaker", "version": plan.version, "features": plan.features,
                       "time": time.strftime("%Y-%m-%d %H:%M:%S"), "up_triggers": getattr(plan, "up_triggers", True),
                       "files": files}, ensure_ascii=False, indent=1).encode("utf-8")


def write_plan(plan, target, log=print, stick=True):
    """Write plan into target (a stick root or an empty folder). Earlier program files are
    moved to _cphud-old-<time>/ on the same disk; recordings and the pairing record stay."""
    target = os.path.abspath(target)
    if not os.path.isdir(target):
        os.makedirs(target)
    old = program_files_on(target)
    if old:
        if not stick:
            raise StickError("目标文件夹里已有程序文件，请选一个空文件夹。")
        park = os.path.join(target, OLD_PREFIX + time.strftime("%Y%m%d-%H%M%S"))
        log("把 %d 个旧程序文件移到 %s（记录和配对文件保留原处）" % (len(old), os.path.basename(park)))
        for rel in old:
            src = os.path.join(target, *rel.split("/"))
            dst = os.path.join(park, *rel.split("/"))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            os.replace(src, dst)
        for d in PROGRAM_DIRS:                       # drop folders the move left empty (deepest first)
            for dirpath, _dirs, _files in os.walk(os.path.join(target, d), topdown=False):
                try:
                    os.rmdir(dirpath)
                except OSError:
                    pass

    need = plan.total_size()
    free = shutil.disk_usage(target).free
    if free < need + (1 << 20):
        raise StickError("空间不足：需要 %.1f MB，剩余 %.1f MB" % (need / 1e6, free / 1e6))

    written = {}
    n = len(plan.files)
    for i, rel in enumerate(sorted(plan.files), 1):
        dst = os.path.join(target, *rel.split("/"))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        kind, v = plan.files[rel]
        h = hashlib.sha256()
        with open(dst, "wb") as f:
            if kind == "data":
                f.write(v)
                h.update(v)
            else:                          # copied in blocks: CN firmware images are hundreds of MB
                with open(v, "rb") as fi:
                    for block in iter(lambda: fi.read(1 << 20), b""):
                        f.write(block)
                        h.update(block)
            f.flush()
            os.fsync(f.fileno())
        written[rel] = h.hexdigest()
        if i % 10 == 0 or i == n:
            log("已写入 %d/%d" % (i, n))
    up = getattr(plan, "up_triggers", True)  # a CN stick (cn.py) is a firmware stick: no AU triggers
    if up:
        for name in UP_NAMES:              # also in an exported folder: copied to a stick as they are
            with open(os.path.join(target, name), "wb"):
                pass
    with open(os.path.join(target, MANIFEST), "wb") as f:
        f.write(manifest_bytes(plan, written))
        f.flush()
        os.fsync(f.fileno())
    return verify(target, stick=stick, log=log)


def verify(target, stick=True, log=print):  # noqa: ARG001 - stick kept for callers
    """Read every file back against the manifest. Returns the number of problems."""
    with open(os.path.join(target, MANIFEST), encoding="utf-8") as f:
        manifest = json.load(f)
    bad = 0
    for rel, want in manifest["files"].items():
        p = os.path.join(target, *rel.split("/"))
        try:
            h = hashlib.sha256()
            with open(p, "rb") as f:
                for block in iter(lambda: f.read(1 << 20), b""):
                    h.update(block)
            got = h.hexdigest()
        except OSError:
            got = None
        if got != want:
            log("校验失败：%s" % rel)
            bad += 1
    for name in UP_NAMES if manifest.get("up_triggers", True) else ():
        if not os.path.isfile(os.path.join(target, name)):
            log("缺少触发文件 %s" % name)
            bad += 1
    log("校验完成：%d 个文件，%d 个问题" % (len(manifest["files"]), bad))
    return bad
