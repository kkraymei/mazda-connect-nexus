# SPDX-License-Identifier: AGPL-3.0-or-later
"""CN (G5) sticks from a stand-in firmware: the patched svp.bin keeps every stock member,
changes only func_startstop.sh and adds /svp/cphud-cn; wrong or modified firmware is refused.
The real-firmware run is in devkit/cn/check_stick.sh."""
import hashlib
import io
import os
import shutil
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from cphud_stick import cn, core  # noqa: E402

STARTSTOP = ("#!/bin/sh\nsvp_start_service()\n{\n\tservice_prio=$1\n\tservice_name=$2\n"
             "\tservice_cmd=\"$service_name $3\"\n" + cn.START_LINE + "\treturn 0\n}\n")
INIT = "#!/bin/sh\n\t\t\tsvp_start_service -7  carlifeservice\n\t\t\t#svp_start_service -7  androidautoservice\n"


def make_svp(path, version="KD5J-31-042.1", startstop=STARTSTOP, init=INIT):
    with tarfile.open(path, "w:gz", format=tarfile.GNU_FORMAT) as t:
        def add(name, data=None, mode=0o777, kind=tarfile.REGTYPE, link=""):
            ti = tarfile.TarInfo(name)
            ti.type, ti.mode, ti.uid, ti.gid, ti.uname, ti.gname, ti.mtime = kind, mode, 1000, 0, "ubuntu", "root", 1586512781
            ti.linkname = link
            if data is not None:
                ti.size = len(data)
            t.addfile(ti, io.BytesIO(data) if data is not None else None)
        add("./bin", kind=tarfile.DIRTYPE)
        add("./bin/carlifeservice", b"\x7fELF stand-in")
        add("./etc", kind=tarfile.DIRTYPE)
        add("./etc/env_setup.sh", ('export SOFTWARE_VERSION="%s"\n' % version).encode())
        add("./etc/func_startstop.sh", startstop.encode())
        add("./etc/init.sh", init.encode())
        add("./lib", kind=tarfile.DIRTYPE)
        add("./lib/libremote.so.1.0.0", b"lib")
        add("./lib/libremote.so", kind=tarfile.SYMTYPE, link="libremote.so.1.0.0")


def make_firmware(root, **kw):
    os.makedirs(root)
    for i in cn.IMAGES:
        p = os.path.join(root, i)
        if i == "svp.bin":
            make_svp(p, **kw)
        else:
            with open(p, "wb") as f:
                f.write(("image %s\n" % i).encode() * 100)
        with open(p + ".md5", "w") as f:
            f.write("%s  %s\n" % (cn.md5_path(p), i if i != "os.bin" else "/build/host/path/os.bin"))
    with open(os.path.join(root, "mksdupgrade"), "wb") as f:
        f.write(b"tool")


def make_bundle(root):
    os.makedirs(os.path.join(root, "cn"))
    for rel, data in (("cn/libcphud-cn-carlife.so", b"hook"), ("cn/g5hud", b"tool"),
                      ("cn/arrows.conf", b"# none\n"), ("cn/VERSION", b"cn-9.9.9\n")):
        with open(os.path.join(root, *rel.split("/")), "wb") as f:
            f.write(data)


def members(path):
    with tarfile.open(path, "r:gz") as t:
        return {m.name: (m, t.extractfile(m).read() if m.isfile() else None) for m in t}


class CnTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="stickmaker-cn-")
        self.fw = os.path.join(self.tmp, "fw")
        self.bundle = os.path.join(self.tmp, "bundle")
        make_firmware(self.fw)
        make_bundle(self.bundle)
        self.logs = []

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def plan(self, mode="cn-install", fw=None, **kw):
        p = cn.make_cn_plan(self.bundle, mode, fw or self.fw, log=self.logs.append, **kw)
        self.addCleanup(p.cleanup)
        return p

    def write(self, plan):
        out = os.path.join(self.tmp, "stick")
        self.assertEqual(core.write_plan(plan, out, log=self.logs.append, stick=False), 0)
        return out

    def test_install(self):
        out = self.write(self.plan())
        old, new = members(os.path.join(self.fw, "svp.bin")), members(os.path.join(out, "svp.bin"))
        for name, (m, data) in old.items():
            if name == "./etc/func_startstop.sh":
                continue
            n, d = new[name]
            self.assertEqual((m.mode, m.uid, m.type, m.linkname, data), (n.mode, n.uid, n.type, n.linkname, d), name)
        text = new["./etc/func_startstop.sh"][1].decode()
        self.assertIn("LD_PRELOAD=" + cn.HOOK, text)
        self.assertIn("\t\tnice -n $service_prio $service_cmd &\n", text)          # other services as before
        self.assertEqual(new["./cphud-cn/lib/libcphud-cn-carlife.so"][1], b"hook")
        self.assertEqual(new["./cphud-cn/lib/libcphud-cn-carlife.so"][0].mode, 0o755)
        self.assertEqual(new["./cphud-cn/bin/g5hud"][0].uid, 1000)
        self.assertEqual(new["./cphud-cn/VERSION"][1], b"cn-9.9.9 KD5J-31-042.1\n")
        for i in cn.IMAGES:
            if i != "svp.bin":
                with open(os.path.join(self.fw, i), "rb") as a, open(os.path.join(out, i), "rb") as b:
                    self.assertEqual(a.read(), b.read(), i)
        self.assertEqual(cn.read_md5_file(os.path.join(out, "svp.bin.md5")), cn.md5_path(os.path.join(out, "svp.bin")))
        self.assertTrue(os.path.isfile(os.path.join(out, "mksdupgrade")))
        self.assertFalse([n for n in os.listdir(out) if n.endswith(".up")])      # no AU triggers
        self.assertEqual(core.verify(out, log=self.logs.append), 0)

    def test_zip_source(self):
        z = os.path.join(self.tmp, "fw.zip")
        with zipfile.ZipFile(z, "w") as zf:
            for n in os.listdir(self.fw):
                zf.write(os.path.join(self.fw, n), "PKG/" + n)
        p = self.plan(fw=z)
        self.assertEqual(p.version, "cn-9.9.9+KD5J-31-042.1")

    def test_restore_is_stock(self):
        out = self.write(self.plan("cn-restore"))
        for n in os.listdir(self.fw):
            with open(os.path.join(self.fw, n), "rb") as a, open(os.path.join(out, n), "rb") as b:
                self.assertEqual(a.read(), b.read(), n)

    def test_cx5_kd5t_recognized(self):
        cx5 = os.path.join(self.tmp, "cx5")
        make_firmware(cx5, version="KD5T-31-042.1")
        self.assertEqual(self.plan(fw=cx5).version, "cn-9.9.9+KD5T-31-042.1")

    def test_notes_match_by_unit_not_car_model(self):
        kd5t = os.path.join(self.tmp, "kd5t-note")
        make_firmware(kd5t, version="KD5T-31-042.1")
        for fw, amp in ((None, "4AMP"), (kd5t, "Bose 功放")):
            for mode in ("cn-install", "cn-restore"):
                note = "".join(self.plan(mode, fw=fw).notes)
                self.assertIn(amp, note)
                self.assertIn(cn.MATCH_ADVICE, note)

    def test_cx5_kd5t_install_version(self):
        cx5 = os.path.join(self.tmp, "cx5")
        make_firmware(cx5, version="KD5T-31-042.1")
        out = self.write(self.plan(fw=cx5))
        new = members(os.path.join(out, "svp.bin"))
        self.assertEqual(new["./cphud-cn/VERSION"][1], b"cn-9.9.9 KD5T-31-042.1\n")

    def test_cx5_kd5t_restore_is_stock(self):
        cx5 = os.path.join(self.tmp, "cx5")
        make_firmware(cx5, version="KD5T-31-042.1")
        p = self.plan("cn-restore", fw=cx5)
        self.assertEqual(p.version, "stock+KD5T-31-042.1")
        out = self.write(p)
        for n in os.listdir(cx5):
            with open(os.path.join(cx5, n), "rb") as a, open(os.path.join(out, n), "rb") as b:
                self.assertEqual(a.read(), b.read(), n)

    def test_cx5_kd5t_unknown_version_refused(self):
        other = os.path.join(self.tmp, "other")
        make_firmware(other, version="KD5T-31-042-M")
        with self.assertRaisesRegex(core.StickError, "未经验证"):
            self.plan(fw=other)

    def test_cx5_foreign_image_with_matching_md5_refused(self):
        cx5 = os.path.join(self.tmp, "cx5")
        make_firmware(cx5, version="KD5T-31-042.1")
        foreign = cn.MODEL_IMAGES["KD5J-31-042.1"]
        for name in foreign:
            digest = cn.md5_path(os.path.join(cx5, name))
            with self.subTest(name=name), patch.dict(foreign, {name: digest}):
                for mode in ("cn-install", "cn-restore"):
                    with self.assertRaisesRegex(core.StickError, "不匹配"):
                        self.plan(mode, fw=cx5)

    def test_calibrate_needs_no_firmware(self):
        p = cn.make_cn_plan("", "cn-calibrate", None, sweep_seconds=2)
        self.addCleanup(p.cleanup)
        self.assertEqual(p.read("cphud-cn/sweep.txt"), b"2\n")
        self.assertFalse([r for r in p.files if r.endswith(".bin")])

    def test_unknown_version_refused(self):
        other = os.path.join(self.tmp, "other")
        make_firmware(other, version="KD5J-31-042-M")
        with self.assertRaisesRegex(core.StickError, "未经验证"):
            self.plan(fw=other)

    def test_patched_firmware_refused(self):
        other = os.path.join(self.tmp, "patched")
        make_firmware(other, startstop=cn.patch_startstop(STARTSTOP))
        with self.assertRaisesRegex(core.StickError, "已经装过"):
            self.plan(fw=other)

    def test_bad_md5_refused(self):
        with open(os.path.join(self.fw, "dsp.bin"), "ab") as f:
            f.write(b"x")
        with self.assertRaisesRegex(core.StickError, "dsp.bin 的 MD5"):
            self.plan()

    def test_carlife_not_started_noted(self):
        other = os.path.join(self.tmp, "j71r")
        make_firmware(other, init="\t\t\t#svp_start_service -7  carlifeservice\n")
        self.assertTrue(any("没有启动 carlifeservice" in n for n in self.plan(fw=other).notes))

    def test_patch_is_exact(self):
        self.assertEqual(cn.patch_startstop(STARTSTOP).count("LD_PRELOAD"), 1)
        with self.assertRaises(core.StickError):
            cn.patch_startstop(STARTSTOP.replace(cn.START_LINE, ""))


if __name__ == "__main__":
    unittest.main()
