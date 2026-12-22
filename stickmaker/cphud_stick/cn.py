# SPDX-License-Identifier: AGPL-3.0-or-later
"""CN (Desay SV G5, KD5J and KD5T firmware) sticks.

The G5 runs nothing from a USB stick: programs reach it only through a firmware update
(factory menu, code 99), which flashes the .bin files from the stick root after checking
each against its .md5. So a CN install stick is the owner's own stock firmware with one
image changed:

  svp.bin   (tar.gz, mounted at /svp)   + /svp/cphud-cn/{lib/libcphud-cn-carlife.so,
                                          bin/g5hud, arrows.conf, VERSION}
                                        ~ /svp/etc/func_startstop.sh: carlifeservice starts
                                          with LD_PRELOAD of the hook (only while the hook
                                          file exists and /storage/data/cphud-cn.off does not)

Every other image is copied byte for byte. The patched svp.bin is written member by
member from the stock one (same headers, modes, owners and links) and read back against
it before anything reaches the stick. Firmware is never shipped: the owner points the
maker at their own stock package (the folder with the .bin files, or its zip).

Modes:
  cn-install    stock firmware + patched svp.bin
  cn-restore    stock firmware unchanged (flash it to return to stock)
  cn-calibrate  no firmware: cphud-cn/sweep.txt (+ arrows.conf) for the HUD arrow sweep the
                installed hook runs from a stick (see product/cn/carlife/hook.cpp)
"""
import gzip
import hashlib
import io
import os
import re
import shutil
import tarfile
import tempfile
import time
import zipfile

from .core import Plan, StickError

# Firmware the patch was built and checked against (svp.bin's /svp/etc/env_setup.sh).
SUPPORTED = {
    "KD5J-31-042.1": "KD5J-31-042.1（零件号 KD5J-669C0，4AMP 功放固件）",
    "KD5T-31-042.1": "KD5T-31-042.1（零件号 KD5T-669C0，Bose 功放固件）",
}
# Part number and amplifier are what radio.bin and dsp.bin say about themselves. Both call
# themselves J72Y, so the car model does not tell which package a unit needs.
MATCH_ADVICE = ("请按车机选固件，不要按车型选：车机当前软件版本和零件号（KD5J / KD5T-669C0）、是否 Bose 音响，"
                "都要与固件一致。刷机会一起写入功放和 MCU 固件，选错可能没有声音或无法使用；有一项对不上就不要刷。")
# A foreign image copied together with its own .md5 passes the file integrity
# check. Recognize known mixes of the two packages, without treating MD5 as provenance.
MODEL_IMAGES = {
    "KD5J-31-042.1": {
        "app-pkg.bin": "bfab227aca116dd4ce1eba7d460bc4cb",
        "dsp.bin": "498485bd4c6467caab3aa0069b1ffa89",
        "radio.bin": "895063ce1c13f68a6680292fee665b07",
    },
    "KD5T-31-042.1": {
        "app-pkg.bin": "166ab9db86492472deb40d6bb94b5799",
        "dsp.bin": "69e551753d0a0f196a388d53610a6119",
        "radio.bin": "1969eb281eb63f2acf661671c4d80b1e",
    },
}
IMAGES = ("os.bin", "svp.bin", "app-pkg.bin", "radio.bin", "dsp.bin", "gps-boot.bin", "gps-upgrade.bin")
EXTRAS = ("mksdupgrade",)                     # copied when the package has it
BUNDLE_FILES = ("cn/libcphud-cn-carlife.so", "cn/g5hud", "cn/arrows.conf", "cn/VERSION")
HOOK = "/svp/cphud-cn/lib/libcphud-cn-carlife.so"
MARK = "cphud-cn"
START_LINE = "\tnice -n $service_prio $service_cmd &\n"
PATCHED_START = (
    "\t# cphud-cn: CarLife turns on the HUD. Inactive when the hook is gone or\n"
    "\t# /storage/data/cphud-cn.off exists.\n"
    "\tif [ \"$service_name\" = \"carlifeservice\" ] && [ -f " + HOOK + " ] && [ ! -f /storage/data/cphud-cn.off ]; then\n"
    "\t\tLD_PRELOAD=" + HOOK + " nice -n $service_prio $service_cmd &\n"
    "\telse\n"
    "\t\tnice -n $service_prio $service_cmd &\n"
    "\tfi\n"
)
CN_MODES = ("cn-install", "cn-restore", "cn-calibrate")
STICK_README = (
    "cphud-cn：马自达悦联 G5 CarLife HUD\n"
    "logs/  钩子日志（插着这个 U 盘开车时写入）\n"
    "sweep.txt     有它时开机后 HUD 依次显示箭头 0..15（距离 = 编号 x 100 m），用于核对箭头编号；完成后改名为 sweep.done\n"
    "arrows.conf   有它时复制到车机 /storage/data/cphud-cn/，改写箭头表（每行：马自达图标号 G5箭头号）\n"
)


def md5_path(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def read_md5_file(path):
    """The digest in a .md5 file ("<hex> <name>", any spacing; os.bin.md5 names a build path)."""
    with open(path, "rb") as f:
        first = f.read(200).split()
    if not first or not re.match(rb"^[0-9a-fA-F]{32}$", first[0]):
        raise StickError("%s 不是 MD5 文件" % os.path.basename(path))
    return first[0].decode().lower()


# ------------------------------------------------------------------------- firmware --

class Firmware:
    """The owner's stock package: a folder with the images, or the zip they came in."""

    def __init__(self, path, workdir, log=print):
        self.src = os.path.abspath(path)
        self.log = log
        if os.path.isdir(self.src):
            self.root = self._find_root(self.src)
        elif zipfile.is_zipfile(self.src):
            self.root = os.path.join(workdir, "stock")
            self._unzip(self.src, self.root)
        else:
            raise StickError("原厂固件应为含 os.bin、svp.bin 等文件的文件夹或其 zip：%s" % self.src)
        self.version = ""
        self.init_starts_carlife = None

    @staticmethod
    def _find_root(top):
        for d, _dirs, files in os.walk(top):
            if "svp.bin" in files and "os.bin" in files:
                return d
        raise StickError("在 %s 里找不到 svp.bin 和 os.bin" % top)

    def _unzip(self, zpath, out):
        with zipfile.ZipFile(zpath) as z:
            names = [n for n in z.namelist() if os.path.basename(n) in
                     IMAGES + EXTRAS + tuple(i + ".md5" for i in IMAGES)]
            if not any(os.path.basename(n) == "svp.bin" for n in names):
                raise StickError("zip 里没有 svp.bin：%s" % zpath)
            os.makedirs(out, exist_ok=True)
            for n in names:
                self.log("解压 %s" % os.path.basename(n))
                with z.open(n) as fi, open(os.path.join(out, os.path.basename(n)), "wb") as fo:
                    shutil.copyfileobj(fi, fo, 1 << 20)

    def path(self, name):
        return os.path.join(self.root, name)

    def files(self):
        out = []
        for i in IMAGES:
            out += [i, i + ".md5"]
        out += [e for e in EXTRAS if os.path.isfile(self.path(e))]
        return out

    def check(self):
        """MD5 of every image, the firmware version and that it is not already patched."""
        digests = {}
        for i in IMAGES:
            for n in (i, i + ".md5"):
                if not os.path.isfile(self.path(n)):
                    raise StickError("原厂固件缺少 %s" % n)
        for i in IMAGES:
            want = read_md5_file(self.path(i + ".md5"))
            got = md5_path(self.path(i))
            digests[i] = got
            if got != want:
                raise StickError("%s 的 MD5 与 %s.md5 不符（文件损坏或被改过）" % (i, i))
            self.log("MD5 正确：%s" % i)
        env = startstop = init = None
        with tarfile.open(self.path("svp.bin"), "r:gz") as t:
            for m in t:
                if m.name in ("./etc/env_setup.sh", "./etc/func_startstop.sh", "./etc/init.sh") and m.isfile():
                    data = t.extractfile(m).read().decode("utf-8", "replace")
                    if m.name.endswith("env_setup.sh"):
                        env = data
                    elif m.name.endswith("func_startstop.sh"):
                        startstop = data
                    else:
                        init = data
        if env is None or startstop is None:
            raise StickError("svp.bin 里没有 etc/env_setup.sh 或 etc/func_startstop.sh，不是悦联 G5 固件")
        m = re.search(r'SOFTWARE_VERSION="([^"]+)"', env)
        self.version = m.group(1) if m else ""
        if self.version not in SUPPORTED:
            raise StickError("固件版本 %s 未经验证，拒绝制作（已验证：%s）"
                             % (self.version or "未知", "、".join(SUPPORTED)))
        for version, images in MODEL_IMAGES.items():
            if version != self.version:
                for name, digest in images.items():
                    if digests[name] == digest:
                        raise StickError("%s 属于 %s，与 svp.bin 的 %s 不匹配，请勿混用固件" %
                                         (name, version, self.version))
        if MARK in startstop:
            raise StickError("这份 svp.bin 已经装过 cphud-cn，请选原厂固件")
        if startstop.count(START_LINE) != 1:
            raise StickError("func_startstop.sh 与已知原厂内容不同，不能安全修改")
        self.init_starts_carlife = bool(init and re.search(r"^[ \t]*svp_start_service[^#\n]*carlifeservice", init, re.M))
        return self.version


# -------------------------------------------------------------------------- svp.bin --

def patch_startstop(text):
    if text.count(START_LINE) != 1 or MARK in text:
        raise StickError("func_startstop.sh 不能安全修改")
    return text.replace(START_LINE, PATCHED_START)


def _added_members(template, files):
    """TarInfo + data for the new files, owned like the stock /svp/etc entries."""
    out = []
    now = int(time.time())
    dirs = sorted({"./cphud-cn"} | {"./" + os.path.dirname(n) for n in files if "/" in n})
    for d in dirs:
        ti = tarfile.TarInfo(d)
        ti.type, ti.mode, ti.mtime = tarfile.DIRTYPE, 0o755, now
        out.append((ti, None))
    for name, (data, mode) in sorted(files.items()):
        ti = tarfile.TarInfo("./" + name)
        ti.size, ti.mode, ti.mtime = len(data), mode, now
        out.append((ti, data))
    for ti, _ in out:
        ti.uid, ti.gid, ti.uname, ti.gname = template.uid, template.gid, template.uname, template.gname
    return out


def build_svp(stock_svp, out_svp, files, log=print):
    """Copy stock svp.bin member by member, patch func_startstop.sh, add files
    (name relative to /svp -> (bytes, mode)). Returns the new func_startstop.sh."""
    patched = None
    with tarfile.open(stock_svp, "r:gz") as src:
        fmt = src.format
        tmp = out_svp + ".part"
        with open(tmp, "wb") as raw, gzip.GzipFile(filename="", mode="wb", fileobj=raw, mtime=0) as gz, \
                tarfile.open(fileobj=gz, mode="w", format=fmt) as dst:
            template = None
            for m in src:
                data = src.extractfile(m) if m.isfile() else None
                if m.name == "./etc/func_startstop.sh":
                    template = m
                    patched = patch_startstop(data.read().decode("utf-8")).encode("utf-8")
                    ti = tarfile.TarInfo(m.name)
                    for k in ("mode", "uid", "gid", "uname", "gname", "mtime", "type"):
                        setattr(ti, k, getattr(m, k))
                    ti.size = len(patched)
                    dst.addfile(ti, io.BytesIO(patched))
                else:
                    dst.addfile(m, data)
            if template is None:
                raise StickError("svp.bin 里没有 etc/func_startstop.sh")
            for ti, data in _added_members(template, files):
                dst.addfile(ti, io.BytesIO(data) if data is not None else None)
        os.replace(tmp, out_svp)
    log("已生成 svp.bin")
    return patched


def verify_svp(stock_svp, new_svp, files, log=print):
    """Read both back: every stock member unchanged except func_startstop.sh, plus exactly
    the added files with their bytes. Raises StickError on any difference."""
    def entries(path):
        out = {}
        with tarfile.open(path, "r:gz") as t:
            for m in t:
                h = hashlib.sha256(t.extractfile(m).read()).hexdigest() if m.isfile() else ""
                out[m.name] = (m.type, m.mode, m.uid, m.gid, m.linkname, m.size, h)
        return out
    a, b = entries(stock_svp), entries(new_svp)
    changed = [n for n in a if n in b and a[n] != b[n]]
    missing = [n for n in a if n not in b]
    added = sorted(set(b) - set(a))
    want_added = sorted({"./cphud-cn"} | {"./" + n for n in files} |
                        {"./" + os.path.dirname(n) for n in files if "/" in n})
    if missing or changed != ["./etc/func_startstop.sh"] or added != want_added:
        raise StickError("svp.bin 自检失败：缺少 %d、改动 %s、新增 %s" % (len(missing), changed[:3], added[:6]))
    for n, (data, _mode) in files.items():
        if b["./" + n][6] != hashlib.sha256(data).hexdigest():
            raise StickError("svp.bin 自检失败：%s 内容不对" % n)
    log("svp.bin 自检通过：%d 项原样，改 1 项，新增 %d 项" % (len(a) - 1, len(added)))


# ----------------------------------------------------------------------------- plan --

class CnPlan(Plan):
    """A Plan whose large files live in a work folder; call cleanup() after writing."""

    def __init__(self, workdir):
        super().__init__()
        self.workdir = workdir
        self.up_triggers = False          # AU's update-scanner triggers do not belong on a CN stick

    def cleanup(self):
        shutil.rmtree(self.workdir, ignore_errors=True)


def bundle_has_cn(source_root):
    return all(os.path.isfile(os.path.join(source_root, *p.split("/"))) for p in BUNDLE_FILES)


def make_cn_plan(source_root, mode, firmware=None, arrows_file="", sweep_seconds=4, log=print, workdir=None):
    if mode not in CN_MODES:
        raise StickError("未知的 CN 方式：%s" % mode)
    work = workdir or tempfile.mkdtemp(prefix="cphud-cn-")
    plan = CnPlan(work)
    try:
        plan.add_data("cphud-cn/README.txt", STICK_README)
        plan.add_data("cphud-cn/logs/README.txt", "钩子日志写在这里。\n")
        if arrows_file:
            with open(arrows_file, "rb") as f:
                data = f.read()
            if b"\r" in data:
                data = data.replace(b"\r", b"")
            plan.add_data("cphud-cn/arrows.conf", data)
        if mode == "cn-calibrate":
            plan.add_data("cphud-cn/sweep.txt", "%d\n" % int(sweep_seconds))
            plan.version = "cn-calibrate"
            plan.features = ["cn-calibrate"]
            plan.notes.append("这张盘不刷机：车机已装 cphud-cn 时，插上它重启车机即开始箭头轮播。")
            return plan
        if not firmware:
            raise StickError("请指定原厂固件（含 svp.bin 等的文件夹或 zip）")
        fw = Firmware(firmware, work, log)
        version = fw.check()
        plan.notes.append("识别为 %s。%s" % (SUPPORTED[version], MATCH_ADVICE))
        if mode == "cn-install":
            if not bundle_has_cn(source_root):
                raise StickError("成品里没有 CN 组件（%s）" % ", ".join(BUNDLE_FILES))
            def rd(rel):
                with open(os.path.join(source_root, *rel.split("/")), "rb") as f:
                    return f.read()
            cn_version = rd("cn/VERSION").decode().strip()
            files = {
                "cphud-cn/lib/libcphud-cn-carlife.so": (rd("cn/libcphud-cn-carlife.so"), 0o755),
                "cphud-cn/bin/g5hud": (rd("cn/g5hud"), 0o755),
                "cphud-cn/arrows.conf": (rd("cn/arrows.conf"), 0o644),
                "cphud-cn/VERSION": (("%s %s\n" % (cn_version, version)).encode(), 0o644),
            }
            for n, (data, _m) in files.items():
                if n.endswith(".conf") and b"\r" in data:
                    raise StickError("%s 含 Windows 换行（CR）" % n)
            new_svp = os.path.join(work, "svp.bin")
            build_svp(fw.path("svp.bin"), new_svp, files, log)
            verify_svp(fw.path("svp.bin"), new_svp, files, log)
            for n in fw.files():
                if n not in ("svp.bin", "svp.bin.md5"):
                    plan.add_copy(n, fw.path(n))
            plan.add_copy("svp.bin", new_svp)
            plan.add_data("svp.bin.md5", "%s  svp.bin\n" % md5_path(new_svp))
            plan.version = "%s+%s" % (cn_version, version)
            plan.features = ["cn-carlife"]
            if not fw.init_starts_carlife:
                plan.notes.append("这份固件的 init.sh 没有启动 carlifeservice：装上也不会有 CarLife HUD。")
        else:                                            # cn-restore
            for n in fw.files():
                plan.add_copy(n, fw.path(n))
            plan.version = "stock+%s" % version
            plan.features = ["cn-restore"]
        plan.notes.append("刷入方法按社区资料（本项目未上车核实）：发动机运转时插盘，进工厂菜单"
                          "（音乐 + 收藏 + 静音同按 3~5 秒）输入 99 升级；全程不要熄火或拔盘。")
        return plan
    except Exception:
        plan.cleanup()
        raise
