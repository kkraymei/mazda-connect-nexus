# SPDX-License-Identifier: AGPL-3.0-or-later
"""Small patch: change only the files that differ on a stick this program made.

What a stick holds is known from its manifest (cphud-stick.json), so no version or file list is
written down anywhere: the stick must match its own manifest, and the patch must bring every file in
which the new manifest differs. Anything else is refused before the first write.

A patch comes from a plan (source + options, like a full write), or from a folder in stick layout
that holds only the changed files, the new cphud-stick.json and, if wanted, SHA256SUMS.
"""
import hashlib
import json
import os
import re
import shutil
import time

from . import core
from .core import MANIFEST, StickError

SUMS = "SHA256SUMS"
VERSION = "cphud-au/VERSION"
STAGED = ".cphud-new"
MD5_LISTS = ("cphud-au/MD5SUMS", "cphud-au/hicar/MD5SUMS", "cphud-au/iap2/MD5SUMS")


class Patch:
    """version, files (stick path -> sha256 of the whole new stick), manifest (bytes), read(path)."""

    def __init__(self, manifest, reader):
        try:
            info = json.loads(manifest.decode("utf-8"))
            self.version, self.files, up = info["version"], dict(info["files"]), info.get("up_triggers", True)
        except (ValueError, KeyError, TypeError, AttributeError):
            raise StickError("补丁里的 %s 读不懂" % MANIFEST)
        if not up:
            raise StickError("CN 刷机盘不能用小补丁，请完整制盘。")
        for rel in self.files:
            if not _program_path(rel):
                raise StickError("补丁里有不该写的路径：%s" % rel)
        self.manifest = manifest
        self.read = reader                      # bytes, or None when the patch does not bring the file


def _program_path(rel):
    """Only the files a full write puts on a stick; nothing outside it, whatever a manifest says."""
    parts = rel.split("/")
    if "\\" in rel or ":" in rel or any(not p or p != p.rstrip(" .") for p in parts):
        return False
    return rel in core.PROGRAM_ROOT_FILES if len(parts) == 1 else parts[0] in core.PROGRAM_DIRS


def from_plan(plan):
    files = {rel: core.sha256_bytes(plan.read(rel)) for rel in plan.files}
    return Patch(core.manifest_bytes(plan, files), lambda rel: plan.read(rel) if rel in plan.files else None)


def from_folder(root):
    def read(rel):
        try:
            with open(os.path.join(root, *rel.split("/")), "rb") as f:
                return f.read()
        except OSError:
            return None
    manifest = read(MANIFEST)
    if manifest is None:
        raise StickError("这个文件夹不是小补丁（没有 %s）：%s" % (MANIFEST, root))
    patch = Patch(manifest, read)
    for rel, _full in core._walk(root):
        if rel not in patch.files and rel not in (MANIFEST, SUMS):
            raise StickError("补丁里多出一个清单上没有的文件：%s" % rel)
    for line in (read(SUMS) or b"").decode("utf-8", "replace").splitlines():
        m = re.match(r"^([0-9a-f]{64}) [ *](.+)$", line)
        if not m or core.sha256_bytes(read(m.group(2)) or b"") != m.group(1):
            raise StickError("补丁文件损坏（%s）：%s" % (SUMS, line[66:] or line))
    return patch


def check(patch, target):
    """The files to write, VERSION last; [] when the stick already is this version. Writes nothing."""
    def on_stick(rel):
        return os.path.join(target, *rel.split("/"))
    try:
        with open(on_stick(MANIFEST), encoding="utf-8") as f:
            now = json.load(f)
        files, version = now["files"], now["version"]
    except (OSError, ValueError, KeyError, TypeError):
        raise StickError("这张盘不是制盘软件写的（没有可用的 %s），请完整制盘。" % MANIFEST)
    if not now.get("up_triggers", True):
        raise StickError("这是 CN 刷机盘，不能用小补丁，请完整制盘。")
    if os.path.exists(on_stick("cphud-au/auto_failed")):
        raise StickError("这张盘在车上装失败过（有 auto_failed）。先取回日志，再完整制盘。")
    problems = []
    if core.verify(target, log=problems.append):
        raise StickError("盘上的程序文件和它自己的清单对不上，请完整制盘：\n  " + "\n  ".join(problems[:5]))
    gone = sorted(set(files) - set(patch.files))
    if gone:
        raise StickError("新版本少了 %d 个文件（%s），小补丁不删文件，请完整制盘。" % (len(gone), ", ".join(gone[:4])))
    changed = [rel for rel, sha in patch.files.items() if files.get(rel) != sha]
    if not changed:
        return []
    kept = [r for r in changed if r.lower().startswith(core.KEEP_ON_STICK)]
    if kept:
        raise StickError("补丁不能改录制记录和配对记录：%s" % ", ".join(kept[:4]))
    data = {rel: patch.read(rel) for rel in changed}
    absent = sorted(r for r in changed if data[r] is None)
    if absent:
        raise StickError("补丁不是给盘上这一版（%s）用的，还差：%s" % (version, ", ".join(absent[:4])))
    for rel in changed:
        if core.sha256_bytes(data[rel]) != patch.files[rel]:
            raise StickError("补丁文件和清单对不上：%s" % rel)
    # The unit reinstalls only when VERSION changes.
    if patch.version == version or (data.get(VERSION) or b"").decode("utf-8", "replace").strip() != patch.version:
        raise StickError("补丁改了文件，但没有相应的新版本号，车机不会重新安装。请完整制盘。")
    # The unit's installer goes by these lists: they must fit the stick as it will be.
    for lst in MD5_LISTS:
        if lst not in patch.files:
            continue
        for line in _new(lst, data, on_stick).decode("utf-8", "replace").splitlines():
            m = re.match(r"^([0-9a-f]{32}) [ *]([A-Za-z0-9_.-]+)$", line)
            rel = lst.rsplit("/", 1)[0] + "/" + m.group(2) if m else ""
            if rel not in patch.files or hashlib.md5(_new(rel, data, on_stick)).hexdigest() != m.group(1):
                raise StickError("补丁的 %s 和文件对不上：%s" % (lst, line[34:] or line))
    for rel in changed + [MANIFEST]:
        if os.path.exists(on_stick(rel) + STAGED):
            raise StickError("盘上有上次没写完的文件 %s%s，请完整制盘。" % (rel, STAGED))
    if shutil.disk_usage(target).free < 2 * sum(map(len, data.values())) + (1 << 20):
        raise StickError("空间不足。")
    return sorted(changed, key=lambda r: (r == VERSION, r in MD5_LISTS, r))


def _new(rel, data, on_stick):
    if rel in data:
        return data[rel]
    with open(on_stick(rel), "rb") as f:
        return f.read()


def _put(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    with open(path, "rb") as f:
        if f.read() != data:
            raise OSError("读回的内容不一致：%s" % path)


def write(patch, target, log=print):
    """Check, copy the old files to _cphud-old-<time>/, stage all new ones, then rename them into
    place. An error on the way puts the old files back. Returns the number of problems found after."""
    changed = check(patch, target)
    if not changed:
        log("盘上已经是 %s，不用写。" % patch.version)
        return 0
    order = [r for r in changed if r != VERSION] + [MANIFEST, VERSION]
    paths = {rel: os.path.join(target, *rel.split("/")) for rel in order}
    park = name = os.path.join(target, core.OLD_PREFIX + time.strftime("%Y%m%d-%H%M%S"))
    n = 1
    while os.path.exists(park):
        n += 1
        park = "%s-%d" % (name, n)
    old, placed = {}, []
    try:
        for rel in order:
            if os.path.isfile(paths[rel]):
                with open(paths[rel], "rb") as f:
                    old[rel] = f.read()
                _put(os.path.join(park, *rel.split("/")), old[rel])
        log("旧文件 %d 个，已备份到盘上的 %s" % (len(old), os.path.basename(park)))
        for rel in order:
            _put(paths[rel] + STAGED, patch.manifest if rel == MANIFEST else patch.read(rel))
        for rel in order:
            placed.append(rel)
            os.replace(paths[rel] + STAGED, paths[rel])
            log("已更新 %s" % rel)
    except OSError as e:
        try:
            for rel in placed:
                if rel in old:
                    _put(paths[rel], old[rel])
                elif os.path.exists(paths[rel]):
                    os.remove(paths[rel])
            for rel in order:
                if os.path.exists(paths[rel] + STAGED):
                    os.remove(paths[rel] + STAGED)
        except OSError as e2:
            raise StickError("写入出错：%s；恢复旧文件也失败：%s。请完整制盘。" % (e, e2))
        raise StickError("写入出错，已恢复原来的文件：%s" % e)
    return core.verify(target, log=log)
