# SPDX-License-Identifier: AGPL-3.0-or-later
"""Auto-update from GitHub Releases of kkraymei/mazda-connect-nexus.

The stick maker and the on-car product share one release (tag vX.Y.Z):
  cphud-stickmaker-X.Y.Z.zip   this desktop program
  cphud-bundle-X.Y.Z.zip      the finished product bundle for making a stick
  SHA256SUMS                   SHA-256 of both archives

An update is downloaded into a staging folder next to the installed program, checked
against SHA256SUMS (and GitHub's recorded asset digest when present), unpacked with path
checks, and only then handed to apply_update.py, which swaps it in after the old window
has closed. Personal files (settings.local.json, pairing records) are never part of a
release and are preserved locally.
"""
import hashlib
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
import zipfile
import zlib
from dataclasses import dataclass, field
from typing import Callable, Dict, Optional

from . import __version__, apply_update

REPOSITORY = "kkraymei/mazda-connect-nexus"
REPO_URL = "https://github.com/" + REPOSITORY
RELEASES_URL = REPO_URL + "/releases"
LATEST_API_URL = "https://api.github.com/repos/" + REPOSITORY + "/releases/latest"
USER_AGENT = "mazda-connect-nexus-stickmaker/" + __version__

HERE = os.path.dirname(os.path.abspath(__file__))
APP_ROOT = os.path.dirname(HERE)                   # .../stickmaker
PRODUCT_ROOT = os.path.dirname(APP_ROOT)           # the folder the release zip was unpacked into

MAX_METADATA_BYTES = 2 << 20
MAX_UNPACKED_BYTES = 1 << 30
_VERSION_RE = re.compile(r"^[vV]?(\d+)\.(\d+)\.(\d+)$")
_SUM_RE = re.compile(r"^([0-9a-fA-F]{64}) [ *](.+)$")


class UpdateError(Exception):
    """A problem checking, downloading or preparing an update (shown to the user as is)."""


# --------------------------------------------------------------------------- version --

def version_tuple(value):
    m = _VERSION_RE.match(str(value or "").strip())
    if not m:
        raise UpdateError("版本号格式不对：%r（应为 X.Y.Z）" % (value,))
    return tuple(int(x) for x in m.groups())


def normalize_version(value):
    return ".".join(str(x) for x in version_tuple(value))


def is_newer(candidate, current=__version__):
    """True when candidate is a strictly newer X.Y.Z than current."""
    return version_tuple(candidate) > version_tuple(current)


# --------------------------------------------------------------------------- release --

@dataclass(frozen=True)
class Asset:
    name: str
    url: str
    size: int = 0
    digest: str = ""


@dataclass
class Release:
    version: str
    tag: str
    html_url: str
    published_at: str = ""
    notes: str = ""
    assets: Dict[str, Asset] = field(default_factory=dict)

    def asset(self, name):
        return self.assets.get(name)


def asset_names(version):
    """Release asset names written by .github/workflows/build.yml."""
    v = normalize_version(version)
    return {"stickmaker": "cphud-stickmaker-%s.zip" % v,
            "bundle": "cphud-bundle-%s.zip" % v,
            "checksums": "SHA256SUMS"}


def _request(url, accept):
    return urllib.request.Request(url, headers={"Accept": accept, "User-Agent": USER_AGENT,
                                                "X-GitHub-Api-Version": "2022-11-28"})


def _http_error(action, e):
    if isinstance(e, urllib.error.HTTPError):
        if e.code == 404:
            return UpdateError("%s：仓库还没有发布可用的版本（HTTP 404）。" % action)
        if e.code in (403, 429):
            return UpdateError("%s：GitHub 暂时限制了请求（HTTP %d），请稍后再试。" % (action, e.code))
        return UpdateError("%s：GitHub 返回 HTTP %d %s。" % (action, e.code, e.reason))
    reason = getattr(e, "reason", None) or e
    return UpdateError("%s失败：无法连接 GitHub（%s）。" % (action, reason))


def release_from_json(data):
    if not isinstance(data, dict):
        raise UpdateError("GitHub 返回的发布信息读不懂。")
    if data.get("draft") or data.get("prerelease"):
        raise UpdateError("最新发布还是草稿或预发布版，暂时不能自动更新。")
    tag = str(data.get("tag_name") or "")
    version = normalize_version(tag)
    assets = {}
    for item in data.get("assets") or []:
        if not isinstance(item, dict):
            continue
        name, url = item.get("name"), item.get("browser_download_url")
        if not isinstance(name, str) or not isinstance(url, str):
            continue
        try:
            size = int(item.get("size") or 0)
        except (TypeError, ValueError):
            size = 0
        assets[name] = Asset(name, url, size, str(item.get("digest") or ""))
    return Release(version=version, tag=tag, html_url=str(data.get("html_url") or RELEASES_URL),
                   published_at=str(data.get("published_at") or ""),
                   notes=str(data.get("body") or ""), assets=assets)


def fetch_latest_release(api_url=LATEST_API_URL, opener=urllib.request.urlopen, timeout=15):
    """Latest stable release of the official repository, as a Release."""
    try:
        with opener(_request(api_url, "application/vnd.github+json"), timeout=timeout) as resp:
            raw = resp.read(MAX_METADATA_BYTES + 1)
    except (urllib.error.URLError, OSError) as e:
        raise _http_error("检查更新", e)
    if len(raw) > MAX_METADATA_BYTES:
        raise UpdateError("GitHub 返回的发布信息过大。")
    try:
        data = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, ValueError):
        raise UpdateError("GitHub 返回的发布信息读不懂。")
    return release_from_json(data)


# ------------------------------------------------------------------------ checksums --

def parse_sha256sums(text):
    """sha256sum output (hash, space or star, name; optional ./ prefix) -> {name: hash}."""
    sums = {}
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        m = _SUM_RE.match(line)
        if not m:
            raise UpdateError("SHA256SUMS 格式不对：%s" % line[:100])
        name = m.group(2).strip()
        if name.startswith("./"):
            name = name[2:]
        if not name or os.path.basename(name) != name or "\\" in name:
            raise UpdateError("SHA256SUMS 里有不该有的文件名：%s" % name[:100])
        sums[name] = m.group(1).lower()
    return sums


def _release_files(release):
    names = asset_names(release.version)
    found = {}
    missing = []
    for label in ("stickmaker", "bundle", "checksums"):
        asset = release.asset(names[label])
        if asset is None:
            missing.append(names[label])
        else:
            found[label] = asset
    if missing:
        raise UpdateError("v%s 的发布缺少更新文件：%s" % (release.version, "、".join(missing)))
    return found


def fetch_checksums(release, opener=urllib.request.urlopen, timeout=30):
    asset = _release_files(release)["checksums"]
    try:
        with opener(_request(asset.url, "application/octet-stream"), timeout=timeout) as resp:
            raw = resp.read(1 << 20)
    except (urllib.error.URLError, OSError) as e:
        raise _http_error("下载 SHA256SUMS ", e)
    sums = parse_sha256sums(raw.decode("utf-8-sig", "replace"))
    names = asset_names(release.version)
    lacked = [names[k] for k in ("stickmaker", "bundle") if names[k] not in sums]
    if lacked:
        raise UpdateError("SHA256SUMS 里缺少：%s" % "、".join(lacked))
    for label in ("stickmaker", "bundle"):
        _check_github_digest(release, names[label], sums[names[label]])
    return sums


def _check_github_digest(release, name, expected):
    """When GitHub reports a SHA-256 digest for the asset, it must agree with SHA256SUMS."""
    asset = release.asset(name)
    digest = (asset.digest if asset else "").strip().lower()
    if not digest:
        return
    algo, sep, value = digest.partition(":")
    if not sep or algo != "sha256":
        raise UpdateError("GitHub 记录的 %s 摘要格式不认识：%s" % (name, asset.digest))
    if value != expected.lower():
        raise UpdateError("发布清单和 GitHub 记录的摘要不一致：%s" % name)


# -------------------------------------------------------------------------- download --

def download_asset(asset, dest_dir, expected_sha256, opener=urllib.request.urlopen, timeout=180):
    """Download one asset to dest_dir/asset.name and accept it only when its SHA-256 matches."""
    name = asset.name
    if not name or os.path.basename(name) != name or name in (".", "..") or "\\" in name:
        raise UpdateError("发布里的文件名不对：%r" % (name,))
    try:
        os.makedirs(dest_dir, exist_ok=True)
    except OSError as e:
        raise UpdateError("不能创建更新下载目录 %s：%s" % (dest_dir, e))
    final = os.path.join(dest_dir, name)
    part = final + ".part"
    digest = hashlib.sha256()
    total = 0
    try:
        with opener(_request(asset.url, "application/octet-stream"), timeout=timeout) as resp, \
                open(part, "wb") as out:
            while True:
                chunk = resp.read(1 << 20)
                if not chunk:
                    break
                total += len(chunk)
                if asset.size and total > asset.size:
                    raise UpdateError("下载的 %s 比发布记录的大，已放弃。" % name)
                digest.update(chunk)
                out.write(chunk)
            out.flush()
            os.fsync(out.fileno())
        if asset.size and total != asset.size:
            raise UpdateError("下载的 %s 大小不对（%d，应为 %d 字节）。" % (name, total, asset.size))
        got = digest.hexdigest()
        if got != expected_sha256.lower():
            raise UpdateError("%s 的 SHA-256 校验失败：文件损坏或被替换，已放弃。" % name)
        os.replace(part, final)
    except UpdateError:
        try:
            os.remove(part)
        except OSError:
            pass
        raise
    except urllib.error.HTTPError as e:
        try:
            os.remove(part)
        except OSError:
            pass
        raise _http_error("下载 %s " % name, e)
    except (urllib.error.URLError, OSError) as e:
        try:
            os.remove(part)
        except OSError:
            pass
        raise _http_error("下载 %s " % name, e)
    return final


def download_release(release, dest_dir, opener=urllib.request.urlopen, timeout=180, log=None):
    """Download and verify both release archives. Returns {'stickmaker': path, 'bundle': path}."""
    files = _release_files(release)
    sums = fetch_checksums(release, opener=opener, timeout=min(timeout, 30))
    paths = {}
    for label in ("stickmaker", "bundle"):
        asset = files[label]
        if log:
            log("下载 %s%s…" % (asset.name, "（%.1f MB）" % (asset.size / 1e6) if asset.size else ""))
        paths[label] = download_asset(asset, dest_dir, sums[asset.name], opener=opener, timeout=timeout)
        if log:
            log("SHA-256 校验通过：%s" % asset.name)
    return paths


# ----------------------------------------------------------------------- unpack/check --

def _zip_parts(name):
    if not name or "\\" in name or name.startswith("/") or re.match(r"^[A-Za-z]:", name):
        raise UpdateError("更新压缩包里有不安全的路径：%r" % (name,))
    is_dir = name.endswith("/")
    raw = name[:-1] if is_dir else name
    parts = raw.split("/")
    if not raw or any(p in ("", ".", "..") for p in parts):
        raise UpdateError("更新压缩包里有不安全的路径：%r" % (name,))
    return parts, is_dir


def extract_zip(zip_path, dest):
    """Extract one release zip (single top folder, regular files only); returns that folder."""
    os.makedirs(dest, exist_ok=True)
    total = 0
    top = None
    try:
        with zipfile.ZipFile(zip_path) as zf:
            infos = zf.infolist()
            if not infos:
                raise UpdateError("更新压缩包是空的：%s" % os.path.basename(zip_path))
            for info in infos:
                parts, is_dir = _zip_parts(info.filename)
                mode = (info.external_attr >> 16) & 0xFFFF
                if stat.S_ISLNK(mode):
                    raise UpdateError("更新压缩包里有符号链接：%s" % info.filename)
                kind = stat.S_IFMT(mode)
                if kind not in (0, stat.S_IFDIR if is_dir else stat.S_IFREG):
                    raise UpdateError("更新压缩包里有特殊文件：%s" % info.filename)
                if info.flag_bits & 0x1:
                    raise UpdateError("更新压缩包不能加密：%s" % info.filename)
                if top is None:
                    top = parts[0]
                elif parts[0] != top:
                    raise UpdateError("更新压缩包有多个顶层文件夹：%s" % info.filename)
                target = os.path.join(dest, *parts)
                if is_dir:
                    os.makedirs(target, exist_ok=True)
                    continue
                total += info.file_size
                if total > MAX_UNPACKED_BYTES:
                    raise UpdateError("更新压缩包解压后太大，已放弃。")
                os.makedirs(os.path.dirname(target), exist_ok=True)
                with zf.open(info) as src, open(target, "wb") as out:
                    shutil.copyfileobj(src, out, 1 << 20)
                if os.name == "posix" and mode:
                    os.chmod(target, (mode & 0o777) | 0o600)
    except UpdateError:
        raise
    except (zipfile.BadZipFile, zlib.error, EOFError, RuntimeError, OSError) as e:
        raise UpdateError("更新压缩包损坏或无法解压：%s" % e)
    return os.path.join(dest, top)


def _sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def read_package_version(app_dir):
    init = os.path.join(app_dir, "cphud_stick", "__init__.py")
    try:
        with open(init, encoding="utf-8") as f:
            text = f.read(1 << 20)
    except OSError:
        raise UpdateError("新版程序里缺少 cphud_stick/__init__.py。")
    m = re.search(r"(?m)^__version__\s*=\s*['\"]([^'\"]+)['\"]", text)
    if not m:
        raise UpdateError("新版程序里读不到版本号。")
    return normalize_version(m.group(1))


def validate_package(app_dir, expected_version):
    """The unpacked cphud-stickmaker zip must be complete and report the release version."""
    for rel in ("__main__.py", "features.json", "cphud_stick/__init__.py",
                "cphud_stick/updater.py", "cphud_stick/apply_update.py"):
        if not os.path.isfile(os.path.join(app_dir, *rel.split("/"))):
            raise UpdateError("新版程序不完整，缺少 %s。" % rel)
    got = read_package_version(app_dir)
    want = normalize_version(expected_version)
    if got != want:
        raise UpdateError("新版程序自报版本 %s 和发布 v%s 不一致。" % (got, want))
    return got


def validate_bundle(bundle_dir, expected_version=None):
    """Check bundle.json and every file it lists (the bundle's own integrity manifest)."""
    manifest = os.path.join(bundle_dir, "bundle.json")
    try:
        with open(manifest, encoding="utf-8") as f:
            info = json.load(f)
    except (OSError, ValueError):
        raise UpdateError("新版成品包里没有可用的 bundle.json。")
    if not isinstance(info, dict) or not isinstance(info.get("files"), dict):
        raise UpdateError("新版成品包的 bundle.json 读不懂。")
    raw_version = str(info.get("version") or "").split("+", 1)[0]
    base = re.sub(r"^(?:au|cn)-", "", raw_version)
    version = normalize_version(base)
    if expected_version is not None and version != normalize_version(expected_version):
        raise UpdateError("新版成品包版本 %s 和发布 v%s 不一致。" % (version, expected_version))
    listed = info["files"]
    for rel, want in listed.items():
        if not isinstance(rel, str) or not isinstance(want, str) or not re.fullmatch(r"[0-9a-f]{64}", want):
            raise UpdateError("新版成品包的 bundle.json 条目不对：%r" % (rel,))
        parts, is_dir = _zip_parts(rel)
        if is_dir or ".." in parts:
            raise UpdateError("新版成品包的 bundle.json 有不该有的路径：%s" % rel)
        full = os.path.join(bundle_dir, *parts)
        if not os.path.isfile(full):
            raise UpdateError("新版成品包缺少文件：%s" % rel)
        if _sha256_file(full) != want:
            raise UpdateError("新版成品包文件校验失败：%s" % rel)
    actual = set()
    for d, _dirs, names in os.walk(bundle_dir):
        for n in names:
            rel = os.path.relpath(os.path.join(d, n), bundle_dir).replace(os.sep, "/")
            if rel != "bundle.json":
                actual.add(rel)
    extra = sorted(actual - set(listed))
    if extra:
        raise UpdateError("新版成品包里有清单之外的文件：%s" % ", ".join(extra[:4]))
    return version


# --------------------------------------------------------------------------- staging --

@dataclass
class StagedUpdate:
    version: str
    workdir: str
    app_dir: str
    bundle_dir: str
    bundle_name: str
    release: Release


def stage_update(release, parent_dir, opener=urllib.request.urlopen, timeout=180, log=None):
    """Download, verify and unpack a release into a fresh .nexus-update-* folder in parent_dir.

    parent_dir must be on the same disk as the installed program (it is renamed into place
    later). Nothing outside that staging folder is changed.
    """
    version = normalize_version(release.version)
    parent_dir = os.path.abspath(parent_dir)
    if not os.path.isdir(parent_dir):
        raise UpdateError("更新暂存目录的上级不存在：%s" % parent_dir)
    try:
        workdir = tempfile.mkdtemp(prefix=".nexus-update-%s-" % version, dir=parent_dir)
    except OSError as e:
        raise UpdateError("不能在 %s 建立更新暂存目录（没有写入权限？）：%s" % (parent_dir, e))
    try:
        paths = download_release(release, os.path.join(workdir, "downloads"), opener=opener,
                                 timeout=timeout, log=log)
        if log:
            log("解压并校验新版程序…")
        app_top = extract_zip(paths["stickmaker"], os.path.join(workdir, "extract", "app"))
        if os.path.basename(app_top) != "stickmaker":
            raise UpdateError("制盘软件压缩包的顶层文件夹应为 stickmaker。")
        validate_package(app_top, version)
        if log:
            log("解压并校验新版成品包…")
        bundle_top = extract_zip(paths["bundle"], os.path.join(workdir, "extract", "bundle"))
        bundle_name = os.path.basename(os.path.normpath(bundle_top))
        if bundle_name != "bundle-" + version:
            raise UpdateError("成品包文件夹应为 bundle-%s，实际是 %s。" % (version, bundle_name))
        validate_bundle(bundle_top, version)
        if log:
            log("更新 v%s 已下载、解压并通过校验。" % version)
        return StagedUpdate(version=version, workdir=workdir, app_dir=app_top, bundle_dir=bundle_top,
                            bundle_name=bundle_name, release=release)
    except Exception as e:
        shutil.rmtree(workdir, ignore_errors=True)
        if isinstance(e, UpdateError):
            raise
        if isinstance(e, OSError):
            raise UpdateError("准备更新失败：%s" % e)
        raise


def discard_staged(staged):
    """Remove a staged update the user chose not to install."""
    shutil.rmtree(staged.workdir, ignore_errors=True)


def is_source_checkout(product_root=PRODUCT_ROOT):
    """True in the git product/ tree (sources + build tools). Release zips hold stickmaker/ only."""
    return (os.path.isfile(os.path.join(product_root, "au", "VERSION"))
            and os.path.isfile(os.path.join(product_root, "tools", "build_bundle.sh")))


def spawn_apply(staged, app_root=APP_ROOT, product_root=PRODUCT_ROOT, python_exe=sys.executable,
                relaunch=True):
    """Start the detached apply helper; it waits for this process to exit, then swaps files.

    Returns the path of the helper's log file.
    """
    helper = os.path.join(staged.workdir, "apply_update.py")
    shutil.copyfile(os.path.abspath(apply_update.__file__), helper)
    log_path = os.path.join(staged.workdir, "apply.log")
    args = [python_exe, "-u", helper,
            "--product-root", os.path.abspath(product_root),
            "--app-root", os.path.abspath(app_root),
            "--staged-app", staged.app_dir,
            "--staged-bundle", staged.bundle_dir,
            "--bundle-name", staged.bundle_name,
            "--version", staged.version,
            "--wait-pid", str(os.getpid())]
    if relaunch:
        args += ["--relaunch-python", python_exe]
    kw = {"cwd": staged.workdir, "stdin": subprocess.DEVNULL, "close_fds": True}
    if os.name == "nt":
        kw["creationflags"] = (getattr(subprocess, "DETACHED_PROCESS", 0)
                               | getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0)
                               | getattr(subprocess, "CREATE_NO_WINDOW", 0))
    else:
        kw["start_new_session"] = True
    with open(log_path, "wb") as log_file:
        try:
            subprocess.Popen(args, stdout=log_file, stderr=subprocess.STDOUT, **kw)
        except OSError as e:
            raise UpdateError("无法启动更新安装程序：%s" % e)
    return log_path
