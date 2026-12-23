# SPDX-License-Identifier: AGPL-3.0-or-later
"""Small patch (patch.py), the command line around it, and which bundle is picked by default."""
import contextlib
import hashlib
import io
import json
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cphud_stick import cli, core, patch, settings  # noqa: E402
from test_core import make_source  # noqa: E402

SHIM = "cphud-au/libpatch-svcjcinavi.so"
WANT = [SHIM, "cphud-au/MD5SUMS", "cphud-au/VERSION"]


def quiet(_msg):
    pass


def put(root, rel, data):
    p = os.path.join(root, *rel.split("/"))
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(data)


def tree(root):
    out = {}
    for rel, full in core._walk(root):
        with open(full, "rb") as f:
            out[rel] = f.read()
    return out


class PatchTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="stickmaker-patch-")
        self.addCleanup(shutil.rmtree, self.tmp)
        self.src = os.path.join(self.tmp, "src")
        self.stick = os.path.join(self.tmp, "stick")
        self.new_stick()

    def new_stick(self):
        make_source(self.src)
        core.write_plan(self.plan(), self.stick, log=quiet)
        put(self.stick, "cphud-au/logs/001/REPORT.txt", b"PASS")
        put(self.stick, "cphud-au/hicar/state/hichain.dat", b"pairing")
        put(self.stick, "Music/a.flac", b"music")

    def plan(self, feats=("speedlimit", "hicar", "iap2"), **kw):
        return core.make_plan(core.Source(self.src), core.Options("auto-install", feats, **kw))

    def rebuilt(self, **kw):
        put(self.src, SHIM, b"rebuilt shim")
        return self.plan(**kw)

    def folder(self, plan, rels=None):
        """A patch folder with the changed files of plan."""
        out = os.path.join(self.tmp, "payload")
        pt = patch.from_plan(plan)
        for rel in WANT if rels is None else rels:
            put(out, rel, plan.read(rel))
        put(out, core.MANIFEST, pt.manifest)
        put(out, "SHA256SUMS", "".join("%s  %s\n" % (hashlib.sha256(d).hexdigest(), r)
                                       for r, d in sorted(tree(out).items())).encode())
        return out

    def refused(self, pt, text):
        before = tree(self.stick)
        with self.assertRaises(core.StickError) as cm:
            patch.write(pt, self.stick, log=quiet)
        self.assertIn(text, str(cm.exception))
        self.assertEqual(tree(self.stick), before, "a refused patch must not touch the stick")

    def test_writes_only_what_differs(self):
        for how in ("plan", "folder"):
            with self.subTest(how):
                shutil.rmtree(self.stick)
                self.new_stick()
                plan = self.rebuilt()
                pt = patch.from_plan(plan) if how == "plan" else patch.from_folder(self.folder(plan))
                before = tree(self.stick)
                self.assertEqual(patch.check(pt, self.stick), WANT)
                self.assertEqual(tree(self.stick), before)
                self.assertEqual(patch.write(pt, self.stick, log=quiet), 0)
                after = tree(self.stick)
                parked = {r: d for r, d in after.items() if r.startswith(core.OLD_PREFIX)}
                self.assertEqual({r.split("/", 1)[1]: d for r, d in parked.items()},
                                 {r: before[r] for r in WANT + [core.MANIFEST]})
                self.assertEqual(sorted(r for r in after if r not in parked and after[r] != before.get(r)),
                                 sorted(WANT + [core.MANIFEST]))
                self.assertEqual(after["cphud-au/VERSION"].decode().strip(), plan.version)
                self.assertEqual(patch.check(pt, self.stick), [])       # again: nothing to do
                self.assertEqual(patch.write(pt, self.stick, log=quiet), 0)
                self.assertEqual(tree(self.stick), after)

    def test_same_result_as_a_full_write(self):
        plan = self.rebuilt()
        patch.write(patch.from_plan(plan), self.stick, log=quiet)
        full = os.path.join(self.tmp, "full")
        core.write_plan(plan, full, log=quiet)
        got = tree(self.stick)
        for rel, data in tree(full).items():
            if rel != core.MANIFEST:                     # holds the time of writing
                self.assertEqual(got[rel], data, rel)

    def test_added_file(self):
        self.assertEqual(patch.write(patch.from_plan(self.plan(feats=("speedlimit", "hicar", "iap2", "androidauto"))),
                                     self.stick, log=quiet), 0)
        self.assertTrue(os.path.isfile(os.path.join(self.stick, "cphud-au", "libpatch-blmjciaapa.so")))

    def test_refuses_a_damaged_stick(self):
        put(self.stick, "cphud-au/run.sh", b"cut")
        self.refused(patch.from_plan(self.rebuilt()), "对不上")

    def test_refuses_the_wrong_base(self):
        folder = self.folder(self.rebuilt())
        put(self.src, "cphud-au/run.sh", b"another build")
        core.write_plan(self.plan(), self.stick, log=quiet)
        self.refused(patch.from_folder(folder), "还差")

    def test_refuses_removed_files(self):
        self.refused(patch.from_plan(self.plan(feats=("speedlimit",))), "不删文件")

    def test_refuses_a_failed_or_foreign_stick(self):
        put(self.stick, "cphud-au/auto_failed", b"")
        pt = patch.from_plan(self.rebuilt())
        self.refused(pt, "auto_failed")
        os.remove(os.path.join(self.stick, "cphud-au", "auto_failed"))
        os.remove(os.path.join(self.stick, core.MANIFEST))
        self.refused(pt, "不是制盘软件写的")

    def test_refuses_a_bad_folder(self):
        folder = self.folder(self.rebuilt())
        good = tree(folder)
        put(folder, SHIM, b"damaged")
        with self.assertRaises(core.StickError):
            patch.from_folder(folder)
        os.remove(os.path.join(folder, "SHA256SUMS"))            # without the sums the manifest still catches it
        self.refused(patch.from_folder(folder), "清单对不上")
        put(folder, SHIM, good[SHIM])
        put(folder, "cphud-au/extra.sh", b"x")
        with self.assertRaises(core.StickError):
            patch.from_folder(folder)
        with self.assertRaises(core.StickError):
            patch.from_folder(self.src)                          # no manifest: not a patch

    def edited(self, change):
        folder = self.folder(self.rebuilt())
        os.remove(os.path.join(folder, "SHA256SUMS"))
        m = json.loads(tree(folder)[core.MANIFEST].decode())
        change(folder, m)
        put(folder, core.MANIFEST, json.dumps(m).encode())
        return folder

    def test_refuses_paths_outside_the_program(self):
        for rel in ("../evil", "cphud-au/../../evil", "C:/evil", "/evil", "cphud-au\\evil", "Music/a.flac", "evil.up",
                    "cphud-au/.. /evil", "cphud-au//evil"):
            folder = self.edited(lambda _f, m: m["files"].update({rel: "0" * 64}))
            with self.assertRaises(core.StickError, msg=rel):
                patch.from_folder(folder)
            shutil.rmtree(folder)

    def test_refuses_logs_and_pairing(self):
        def change(folder, m):
            put(folder, "cphud-au/hicar/state/hichain.dat", b"other")
            m["files"]["cphud-au/hicar/state/hichain.dat"] = hashlib.sha256(b"other").hexdigest()
        self.refused(patch.from_folder(self.edited(change)), "配对记录")

    def test_refuses_sums_that_do_not_fit(self):
        def change(folder, m):
            put(folder, "cphud-au/MD5SUMS", b"%s  libpatch-svcjcinavi.so\n" % (b"0" * 32))
            m["files"]["cphud-au/MD5SUMS"] = hashlib.sha256(tree(folder)["cphud-au/MD5SUMS"]).hexdigest()
        self.refused(patch.from_folder(self.edited(change)), "MD5SUMS")

    def test_refuses_without_a_new_version(self):
        old = self.plan().version
        def change(folder, m):
            put(folder, "cphud-au/VERSION", (old + "\n").encode())
            m["version"] = old
            m["files"]["cphud-au/VERSION"] = hashlib.sha256((old + "\n").encode()).hexdigest()
        self.refused(patch.from_folder(self.edited(change)), "版本号")

    def test_an_error_half_way_puts_the_old_files_back(self):
        pt = patch.from_plan(self.rebuilt())
        before, real = tree(self.stick), os.replace
        for fail_at in range(1, len(WANT) + 2):
            calls = []

            def replace(a, b):
                calls.append(b)
                if len(calls) == fail_at:
                    raise OSError("pulled")
                real(a, b)
            with mock.patch.object(patch.os, "replace", replace), self.assertRaises(core.StickError) as cm:
                patch.write(pt, self.stick, log=quiet)
            self.assertIn("已恢复", str(cm.exception))
            after = {r: d for r, d in tree(self.stick).items() if not r.startswith(core.OLD_PREFIX)}
            self.assertEqual(after, before, "failed at rename %d" % fail_at)
        self.assertEqual(patch.write(pt, self.stick, log=quiet), 0)

    def run_cli(self, *args):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            rc = cli.main(list(args))
        return rc, out.getvalue()

    def test_command_line(self):
        folder = self.folder(self.rebuilt())
        before = tree(self.stick)
        self.assertEqual(self.run_cli("--patch", folder)[0], 2)                     # no target
        self.assertEqual(self.run_cli("--check", "--folder", self.stick)[0], 2)     # --check alone
        self.assertEqual(self.run_cli("--patch", folder, "--mode", "cn-install", "--folder", self.stick)[0], 2)
        rc, out = self.run_cli("--patch", folder, "--folder", self.stick, "--check")
        self.assertEqual((rc, "要改 3 个文件" in out), (0, True), out)
        rc, out = self.run_cli("--patch", "--source", self.src, "--bt", "", "--features", "speedlimit,hicar,iap2",
                               "--region", "au", "--folder", self.stick, "--check")
        self.assertEqual((rc, "要改 3 个文件" in out), (0, True), out)
        self.assertEqual(tree(self.stick), before)
        rc, out = self.run_cli("--patch", folder, "--folder", self.stick, "--yes")
        self.assertEqual(rc, 0, out)
        self.assertEqual(core.verify(self.stick, log=quiet), 0)


class DefaultSourceTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="stickmaker-src-")
        self.addCleanup(shutil.rmtree, self.tmp)
        put(self.tmp, "au/VERSION", b"au-1.2.3\n")
        p = mock.patch.object(settings, "PRODUCT", self.tmp)
        p.start()
        self.addCleanup(p.stop)

    def bundle(self, name, ver, built):
        put(self.tmp, "out/%s/bundle.json" % name, json.dumps({"version": ver, "built": built}).encode())
        return os.path.join(self.tmp, "out", name)

    def test_current_version_first(self):
        self.assertEqual(settings.default_source(), "")
        self.bundle("bundle-au-1.2.3-old-20261223-1228", "au-1.2.3", "2026-12-23 12:00:00")
        os.makedirs(os.path.join(self.tmp, "out", "bundle-au-1.2.3-half"))           # no bundle.json
        self.assertEqual(settings.default_source(), "")
        later = self.bundle("bundle-au-1.3.0", "au-1.3.0", "2027-01-01 00:00:00")
        self.assertEqual(settings.default_source(), later)                           # nothing of this version
        trial = self.bundle("bundle-trial", "au-1.2.3", "2026-12-24 00:00:00")
        self.assertEqual(settings.default_source(), trial)
        cur = self.bundle("bundle-au-1.2.3", "au-1.2.3", "2026-12-23 13:00:00")
        self.assertEqual(settings.default_source(), cur)

    def test_window_does_not_reopen_an_old_bundle(self):
        old = self.bundle("bundle-au-1.2.2", "au-1.2.2", "2026-12-01 00:00:00")
        cur = self.bundle("bundle-au-1.2.3", "au-1.2.3", "2026-12-23 13:00:00")
        self.assertEqual(settings.first_source({"source": old}), cur)
        self.assertEqual(settings.first_source({}), cur)
        self.assertEqual(settings.first_source({"source": os.path.join(self.tmp, "gone")}), cur)
        other = os.path.join(self.tmp, "stick-copy")
        os.makedirs(other)
        self.assertEqual(settings.first_source({"source": other}), other)            # picked by hand


if __name__ == "__main__":
    unittest.main()
