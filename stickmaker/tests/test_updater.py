# SPDX-License-Identifier: AGPL-3.0-or-later
"""Auto-updater: GitHub release parsing, download verification, staging and the swap/rollback."""
import contextlib
import glob
import hashlib
import io
import json
import os
import shutil
import stat
import sys
import tempfile
import unittest
import urllib.error
import zipfile
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from cphud_stick import __version__, apply_update, cli, updater  # noqa: E402

PRODUCT_DIR = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def quiet(_msg):
    pass


def sha(data):
    return hashlib.sha256(data).hexdigest()


def read_bytes(path):
    with open(path, "rb") as f:
        return f.read()


def make_zip(path, files):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as zf:
        for name, data in sorted(files.items()):
            zf.writestr(name, data)
    with open(path, "rb") as f:
        return f.read()


def app_zip_bytes(version):
    files = {
        "stickmaker/__main__.py": b"print('new stickmaker')\n",
        "stickmaker/features.json": b'{"features": [], "modes": []}\n',
        "stickmaker/cphud_stick/__init__.py": ('__version__ = "%s"\n' % version).encode(),
        "stickmaker/cphud_stick/updater.py": b"# updater\n",
        "stickmaker/cphud_stick/apply_update.py": b"# helper\n",
        "stickmaker/cphud_stick/new_module.py": b"NEW = True\n",
    }
    tmp = tempfile.mkdtemp(prefix="nexus-zip-")
    try:
        return make_zip(os.path.join(tmp, "stickmaker.zip"), files)
    finally:
        shutil.rmtree(tmp)


def bundle_zip_bytes(version):
    root = "bundle-%s/" % version
    payload = {
        "cphud-au/run.sh": b"#!/bin/sh\necho new product\n",
        "cphud-au/VERSION": (version + "+sl-12345678\n").encode(),
        "cphud-au/libpatch-svcjcinavi.so": b"\x7fELF stand-in for a rebuilt shim\n",
    }
    manifest = {"version": version, "built": "2026-12-25 12:00:00", "covers": False,
                "files": {rel: sha(data) for rel, data in sorted(payload.items())}}
    files = {root + rel: data for rel, data in payload.items()}
    files[root + "bundle.json"] = json.dumps(manifest, indent=1, sort_keys=True).encode()
    tmp = tempfile.mkdtemp(prefix="nexus-zip-")
    try:
        return make_zip(os.path.join(tmp, "bundle.zip"), files)
    finally:
        shutil.rmtree(tmp)


def release_doc(version, app_bytes, bundle_bytes, digest_app=None, digest_bundle=None):
    names = updater.asset_names(version)
    base = "https://github.com/kkraymei/mazda-connect-nexus/releases/download/v%s/" % version
    sums = ("%s  ./%s\n%s  ./%s\n" % (sha(app_bytes), names["stickmaker"],
                                      sha(bundle_bytes), names["bundle"])).encode()
    assets = [
        {"name": names["stickmaker"], "browser_download_url": base + names["stickmaker"],
         "size": len(app_bytes), "digest": "sha256:" + (digest_app or sha(app_bytes))},
        {"name": names["bundle"], "browser_download_url": base + names["bundle"],
         "size": len(bundle_bytes), "digest": "sha256:" + (digest_bundle or sha(bundle_bytes))},
        {"name": "SHA256SUMS", "browser_download_url": base + "SHA256SUMS", "size": len(sums),
         "digest": "sha256:" + sha(sums)},
    ]
    return {"tag_name": "v" + version, "name": "v" + version, "draft": False, "prerelease": False,
            "html_url": "https://github.com/kkraymei/mazda-connect-nexus/releases/tag/v" + version,
            "published_at": "2026-12-25T01:00:00Z", "body": "Fixes and a new gauge", "assets": assets}


class FakeOpener:
    """Stands in for urllib.request.urlopen: maps URL -> bytes (or raises HTTP 404)."""

    def __init__(self, pages):
        self.pages = dict(pages)
        self.requests = []

    def __call__(self, request, timeout=None):
        self.requests.append(request)
        if request.full_url not in self.pages:
            raise urllib.error.HTTPError(request.full_url, 404, "Not Found", {}, None)
        return io.BytesIO(self.pages[request.full_url])


def release_pages(version="2.0.0", digest_app=None, digest_bundle=None):
    app, bundle = app_zip_bytes(version), bundle_zip_bytes(version)
    doc = release_doc(version, app, bundle, digest_app, digest_bundle)
    names = updater.asset_names(version)
    sums = ("%s  ./%s\n%s  ./%s\n" % (sha(app), names["stickmaker"], sha(bundle), names["bundle"])).encode()
    pages = {updater.LATEST_API_URL: json.dumps(doc).encode(),
             doc["assets"][2]["browser_download_url"]: sums,
             doc["assets"][0]["browser_download_url"]: app,
             doc["assets"][1]["browser_download_url"]: bundle}
    return doc, pages, app, bundle


class VersionTest(unittest.TestCase):
    def test_project_version_is_unified_at_1_0_0(self):
        self.assertEqual(__version__, "1.0.0")
        for rel in ("VERSION", "au/VERSION", "cn/VERSION"):
            with open(os.path.join(PRODUCT_DIR, *rel.split("/")), encoding="utf-8") as f:
                self.assertEqual(f.read().strip(), __version__, rel)

    def test_official_repository(self):
        self.assertEqual(updater.REPOSITORY, "kkraymei/mazda-connect-nexus")
        self.assertEqual(updater.LATEST_API_URL,
                         "https://api.github.com/repos/kkraymei/mazda-connect-nexus/releases/latest")

    def test_semver_compare(self):
        self.assertTrue(updater.is_newer("1.0.1", "1.0.0"))
        self.assertTrue(updater.is_newer("v1.10.0", "1.9.9"))
        self.assertFalse(updater.is_newer("1.0.0", "1.0.0"))
        self.assertFalse(updater.is_newer("0.9.9", "1.0.0"))
        self.assertEqual(updater.normalize_version("v1.2.3"), "1.2.3")
        for bad in ("", "1.0", "v1.0.0-beta", "latest", None):
            with self.assertRaises(updater.UpdateError, msg=repr(bad)):
                updater.version_tuple(bad)


class ReleaseTest(unittest.TestCase):
    def test_fetch_latest_official_release(self):
        doc, pages, _app, _bundle = release_pages()
        opener = FakeOpener(pages)
        rel = updater.fetch_latest_release(opener=opener)
        self.assertEqual((rel.tag, rel.version, rel.notes), ("v2.0.0", "2.0.0", "Fixes and a new gauge"))
        self.assertEqual(updater.asset_names(rel.version)["stickmaker"], "cphud-stickmaker-2.0.0.zip")
        self.assertEqual(updater.asset_names(rel.version)["bundle"], "cphud-bundle-2.0.0.zip")
        self.assertEqual(opener.requests[0].full_url, updater.LATEST_API_URL)
        self.assertEqual(opener.requests[0].get_header("User-agent"), updater.USER_AGENT)

    def test_draft_prerelease_and_bad_tags_are_refused(self):
        doc, _pages, _app, _bundle = release_pages()
        for change in ({"draft": True}, {"prerelease": True}, {"tag_name": "nightly"}, {"tag_name": "v2.0.0-rc1"}):
            bad = dict(doc, **change)
            with self.assertRaises(updater.UpdateError, msg=str(change)):
                updater.release_from_json(bad)

    def test_http_errors_become_readable(self):
        with self.assertRaises(updater.UpdateError) as cm:
            updater.fetch_latest_release(opener=FakeOpener({}))
        self.assertIn("404", str(cm.exception))
        self.assertIn("没有发布", str(cm.exception))

    def test_sha256sums_formats(self):
        h = "ab" * 32
        sums = updater.parse_sha256sums("# comment\n%s  ./a.zip\n%s *b.zip\n" % (h.upper(), h))
        self.assertEqual(sums, {"a.zip": h, "b.zip": h})
        for bad in ("%s a.zip" % ("0" * 63), "%s  ../evil.zip" % h, "garbage"):
            with self.assertRaises(updater.UpdateError, msg=bad):
                updater.parse_sha256sums(bad)

    def test_download_and_verify(self):
        _doc, pages, app, bundle = release_pages()
        tmp = tempfile.mkdtemp(prefix="nexus-dl-")
        self.addCleanup(shutil.rmtree, tmp)
        opener = FakeOpener(pages)
        rel = updater.fetch_latest_release(opener=opener)
        paths = updater.download_release(rel, tmp, opener=opener, log=quiet)
        self.assertEqual(read_bytes(paths["stickmaker"]), app)
        self.assertEqual(read_bytes(paths["bundle"]), bundle)
        self.assertEqual(sorted(os.listdir(tmp)), ["cphud-bundle-2.0.0.zip", "cphud-stickmaker-2.0.0.zip"])

    def test_tampered_download_is_rejected_and_removed(self):
        _doc, pages, app, _bundle = release_pages()
        pages[next(u for u in pages if u.endswith("cphud-stickmaker-2.0.0.zip"))] = b"X" * len(app)
        tmp = tempfile.mkdtemp(prefix="nexus-dl-")
        self.addCleanup(shutil.rmtree, tmp)
        opener = FakeOpener(pages)
        rel = updater.fetch_latest_release(opener=opener)
        with self.assertRaises(updater.UpdateError) as cm:
            updater.download_release(rel, tmp, opener=opener, log=quiet)
        self.assertIn("SHA-256 校验失败", str(cm.exception))
        self.assertEqual(os.listdir(tmp), [])

    def test_github_digest_must_agree_with_sha256sums(self):
        _doc, pages, _app, _bundle = release_pages(digest_app="0" * 64)
        opener = FakeOpener(pages)
        rel = updater.fetch_latest_release(opener=opener)
        with self.assertRaises(updater.UpdateError) as cm:
            updater.download_release(rel, tempfile.gettempdir(), opener=opener, log=quiet)
        self.assertIn("摘要不一致", str(cm.exception))

    def test_release_missing_assets_is_refused(self):
        doc, _pages, _app, _bundle = release_pages()
        doc["assets"] = [a for a in doc["assets"] if a["name"] != "SHA256SUMS"]
        rel = updater.release_from_json(doc)
        with self.assertRaises(updater.UpdateError) as cm:
            updater.fetch_checksums(rel, opener=FakeOpener({}))
        self.assertIn("SHA256SUMS", str(cm.exception))


class ZipSafetyTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="nexus-zip-test-")
        self.addCleanup(shutil.rmtree, self.tmp)

    def test_paths_outside_the_archive_are_refused(self):
        for bad in ("../evil", "stickmaker/../../evil", "/abs/evil", "C:/evil", "stickmaker//evil"):
            path = os.path.join(self.tmp, "bad.zip")
            make_zip(path, {bad: b"x"})
            with self.assertRaises(updater.UpdateError, msg=bad):
                updater.extract_zip(path, os.path.join(self.tmp, "out"))
            self.assertFalse(os.path.exists(os.path.join(tempfile.gettempdir(), "evil")))
        with self.assertRaises(updater.UpdateError):
            updater._zip_parts("stickmaker\\evil")            # zipfile turns it into / on Windows when writing

    def test_symlink_is_refused(self):
        path = os.path.join(self.tmp, "link.zip")
        with zipfile.ZipFile(path, "w") as zf:
            info = zipfile.ZipInfo("stickmaker/link")
            info.external_attr = (stat.S_IFLNK | 0o777) << 16
            zf.writestr(info, "target")
        with self.assertRaises(updater.UpdateError) as cm:
            updater.extract_zip(path, os.path.join(self.tmp, "out"))
        self.assertIn("符号链接", str(cm.exception))


class StageAndApplyTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="nexus-stage-")
        self.addCleanup(shutil.rmtree, self.tmp)
        self.product = os.path.join(self.tmp, "nexus")
        self.app = os.path.join(self.product, "stickmaker")
        os.makedirs(os.path.join(self.app, "cphud_stick"))
        self.put(self.app, "__main__.py", b"print('old stickmaker')\n")
        self.put(self.app, "features.json", b"{}\n")
        self.put(self.app, "cphud_stick/__init__.py", b'__version__ = "1.0.0"\n')
        self.personal = {"bt_address": "02:11:22:33:44:55", "features": ["speedlimit"], "region": "au",
                         "source": os.path.join(self.product, "out", "bundle-0.9.0")}
        self.put(self.app, "settings.local.json", json.dumps(self.personal, indent=1).encode())
        self.doc, self.pages, self.app_bytes, self.bundle_bytes = release_pages("2.0.0")
        self.opener = FakeOpener(self.pages)
        self.pages = self.opener.pages                 # later edits must be seen by the opener
        self.rel = updater.fetch_latest_release(opener=self.opener)

    def put(self, root, rel, data):
        p = os.path.join(root, *rel.split("/"))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)

    def read(self, root, rel):
        with open(os.path.join(root, *rel.split("/")), "rb") as f:
            return f.read()

    def stage(self):
        return updater.stage_update(self.rel, self.product, opener=self.opener, log=quiet)

    def test_stage_downloads_and_unpacks_both_parts(self):
        staged = self.stage()
        self.assertEqual(staged.version, "2.0.0")
        self.assertEqual(staged.bundle_name, "bundle-2.0.0")
        self.assertEqual(updater.read_package_version(staged.app_dir), "2.0.0")
        self.assertEqual(updater.validate_bundle(staged.bundle_dir, "2.0.0"), "2.0.0")
        self.assertTrue(os.path.isfile(os.path.join(staged.app_dir, "cphud_stick", "new_module.py")))
        self.assertTrue(os.path.isfile(os.path.join(staged.bundle_dir, "bundle.json")))
        self.assertEqual(len(glob.glob(os.path.join(self.product, ".nexus-update-2.0.0-*"))), 1)

    def test_stage_bad_zip_leaves_nothing_behind(self):
        url = next(u for u in self.pages if u.endswith("cphud-stickmaker-2.0.0.zip"))
        bad = b"this is not a zip archive"
        self.pages[url] = bad
        # Rebuild the release (and its checksums/digests) around the corrupted archive.
        doc = release_doc("2.0.0", bad, self.bundle_bytes)
        names = updater.asset_names("2.0.0")
        sums = ("%s  ./%s\n%s  ./%s\n" % (sha(bad), names["stickmaker"], sha(self.bundle_bytes), names["bundle"])).encode()
        self.pages[updater.LATEST_API_URL] = json.dumps(doc).encode()
        self.pages[doc["assets"][2]["browser_download_url"]] = sums
        self.rel = updater.fetch_latest_release(opener=self.opener)
        with self.assertRaises(updater.UpdateError) as cm:
            self.stage()
        self.assertIn("损坏或无法解压", str(cm.exception))
        self.assertEqual(glob.glob(os.path.join(self.product, ".nexus-update-*")), [])
        self.assertEqual(self.read(self.app, "cphud_stick/__init__.py"), b'__version__ = "1.0.0"\n')

    def test_stage_refuses_a_package_with_another_version(self):
        bad_app = app_zip_bytes("9.9.9")
        doc = release_doc("2.0.0", bad_app, self.bundle_bytes)
        names = updater.asset_names("2.0.0")
        sums = ("%s  ./%s\n%s  ./%s\n" % (sha(bad_app), names["stickmaker"], sha(self.bundle_bytes), names["bundle"])).encode()
        self.pages[updater.LATEST_API_URL] = json.dumps(doc).encode()
        self.pages[doc["assets"][2]["browser_download_url"]] = sums
        self.pages[doc["assets"][0]["browser_download_url"]] = bad_app
        self.rel = updater.fetch_latest_release(opener=self.opener)
        with self.assertRaises(updater.UpdateError) as cm:
            self.stage()
        self.assertIn("自报版本 9.9.9", str(cm.exception))
        self.assertEqual(glob.glob(os.path.join(self.product, ".nexus-update-*")), [])

    def test_apply_swaps_program_keeps_personal_settings_and_installs_bundle(self):
        staged = self.stage()
        before = self.read(self.app, "settings.local.json")
        summary = apply_update.apply_staged(self.product, self.app, staged.app_dir, staged.bundle_dir,
                                            staged.bundle_name, version="2.0.0", relaunch_python="", log=quiet)
        # New program is in place; old one is kept as a backup with the personal file untouched.
        self.assertIn(b'__version__ = "2.0.0"', self.read(self.app, "cphud_stick/__init__.py"))
        self.assertTrue(os.path.isfile(os.path.join(self.app, "cphud_stick", "new_module.py")))
        backups = glob.glob(os.path.join(self.product, "stickmaker-old-*"))
        self.assertEqual(len(backups), 1)
        self.assertEqual(summary["backup_app"], backups[0])
        self.assertIn(b'__version__ = "1.0.0"', self.read(backups[0], "cphud_stick/__init__.py"))
        self.assertEqual(self.read(backups[0], "settings.local.json"), before)
        # Personal settings follow into the new version; only the source now points at the new bundle.
        cfg = json.loads(self.read(self.app, "settings.local.json").decode("utf-8"))
        want = dict(self.personal, source=os.path.join(self.product, "out", "bundle-2.0.0"))
        self.assertEqual(cfg, want)
        # Finished product bundle is installed under out/ where settings.default_source() looks.
        bundle_dir = os.path.join(self.product, "out", "bundle-2.0.0")
        self.assertEqual(summary["bundle"], bundle_dir)
        self.assertEqual(updater.validate_bundle(bundle_dir, "2.0.0"), "2.0.0")
        self.assertEqual(self.read(bundle_dir, "cphud-au/run.sh"), b"#!/bin/sh\necho new product\n")
        self.assertFalse(os.path.exists(staged.app_dir))
        self.assertFalse(os.path.exists(staged.bundle_dir))
        self.assertIsNone(summary["pid"])

    def test_failed_program_swap_restores_old_program_and_removes_new_bundle(self):
        staged = self.stage()
        before_settings = self.read(self.app, "settings.local.json")
        old_init = self.read(self.app, "cphud_stick/__init__.py")
        real_replace = os.replace
        want_app = os.path.abspath(self.app)
        want_new = os.path.abspath(staged.app_dir)

        def flaky(src, dst):
            if os.path.abspath(dst) == want_app and os.path.abspath(src) == want_new:
                raise PermissionError("pretend a file in the new program is locked")
            return real_replace(src, dst)

        with mock.patch.object(apply_update.os, "replace", side_effect=flaky):
            with self.assertRaises(RuntimeError) as cm:
                apply_update.apply_staged(self.product, self.app, staged.app_dir, staged.bundle_dir,
                                          staged.bundle_name, version="2.0.0", relaunch_python="", log=quiet)
        self.assertIn("已恢复旧程序", str(cm.exception))
        self.assertEqual(self.read(self.app, "cphud_stick/__init__.py"), old_init)
        self.assertEqual(self.read(self.app, "settings.local.json"), before_settings)
        self.assertFalse(os.path.exists(os.path.join(self.product, "out", "bundle-2.0.0")))
        self.assertTrue(os.path.isdir(staged.bundle_dir))            # put back in staging
        self.assertEqual(glob.glob(os.path.join(self.product, "stickmaker-old-*")), [])

    def test_existing_bundle_with_the_same_name_is_backed_up(self):
        old_bundle = os.path.join(self.product, "out", "bundle-2.0.0")
        os.makedirs(old_bundle)
        with open(os.path.join(old_bundle, "marker.txt"), "w") as f:
            f.write("previous")
        staged = self.stage()
        summary = apply_update.apply_staged(self.product, self.app, staged.app_dir, staged.bundle_dir,
                                            staged.bundle_name, version="2.0.0", relaunch_python="", log=quiet)
        self.assertTrue(summary["backup_bundle"].startswith(old_bundle + "-old-"))
        self.assertIn("-old-", os.path.basename(summary["backup_bundle"]))
        with open(os.path.join(summary["backup_bundle"], "marker.txt")) as f:
            self.assertEqual(f.read(), "previous")
        self.assertEqual(updater.validate_bundle(old_bundle, "2.0.0"), "2.0.0")

    def test_source_checkout_detection(self):
        self.assertFalse(updater.is_source_checkout(self.product))
        self.put(self.product, "au/VERSION", b"1.0.0\n")
        self.assertFalse(updater.is_source_checkout(self.product))
        self.put(self.product, "tools/build_bundle.sh", b"#!/bin/sh\n")
        self.assertTrue(updater.is_source_checkout(self.product))
        self.assertTrue(updater.is_source_checkout(PRODUCT_DIR))


class UpdateCommandTest(unittest.TestCase):
    def run_cli(self, *args):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            rc = cli.main(list(args))
        return rc, out.getvalue()

    def test_version_flag(self):
        rc, out = self.run_cli("--version")
        self.assertEqual(rc, 0)
        self.assertEqual(out.strip(), "Mazda Connect Nexus stickmaker 1.0.0")

    def test_check_update_reports_newer_and_up_to_date(self):
        doc, _pages, _app, _bundle = release_pages("2.0.0")
        with mock.patch.object(updater, "fetch_latest_release", return_value=updater.release_from_json(doc)):
            rc, out = self.run_cli("--check-update")
        self.assertEqual(rc, 0, out)
        self.assertIn("当前版本 1.0.0，GitHub 最新正式版 v2.0.0", out)
        self.assertIn("发现新版本 v2.0.0", out)
        same = updater.release_from_json(dict(doc, tag_name="v1.0.0"))
        with mock.patch.object(updater, "fetch_latest_release", return_value=same):
            rc, out = self.run_cli("--check-update")
        self.assertEqual(rc, 0, out)
        self.assertIn("已经是最新版本", out)

    def test_update_refuses_to_overwrite_a_source_checkout(self):
        doc, _pages, _app, _bundle = release_pages("2.0.0")
        rel = updater.release_from_json(doc)
        with mock.patch.object(updater, "fetch_latest_release", return_value=rel), \
                mock.patch.object(updater, "is_source_checkout", return_value=True):
            rc, out = self.run_cli("--update", "--yes")
        self.assertEqual(rc, 2, out)
        self.assertIn("不会覆盖源码", out)

    def test_download_update_writes_verified_zips_without_installing(self):
        _doc, pages, app, bundle = release_pages("2.0.0")
        opener = FakeOpener(pages)
        rel = updater.fetch_latest_release(opener=opener)
        tmp = tempfile.mkdtemp(prefix="nexus-cli-dl-")
        self.addCleanup(shutil.rmtree, tmp)
        # Call the real command with only the network opener replaced.
        real_download = updater.download_release
        with mock.patch.object(updater, "fetch_latest_release", return_value=rel), \
                mock.patch.object(updater, "download_release", side_effect=lambda r, d, **kw: real_download(r, d, opener=opener, **kw)):
            rc, out = self.run_cli("--download-update", tmp)
        self.assertEqual(rc, 0, out)
        self.assertIn("已下载并通过 SHA-256 校验", out)
        self.assertEqual(read_bytes(os.path.join(tmp, "cphud-stickmaker-2.0.0.zip")), app)
        self.assertEqual(read_bytes(os.path.join(tmp, "cphud-bundle-2.0.0.zip")), bundle)


if __name__ == "__main__":
    unittest.main()
