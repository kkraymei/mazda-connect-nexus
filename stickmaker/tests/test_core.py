# SPDX-License-Identifier: AGPL-3.0-or-later
"""Stick maker core: plans and writes from a stand-in source (no car, no real binaries).
The end-to-end check against the installer lives in the devkit suite (section "sm")."""
import hashlib
import os
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from cphud_stick import core  # noqa: E402


def make_source(root, skip=()):
    feats = core.load_features()
    for ft in feats["features"]:
        if ft["id"] in skip:
            continue
        for rel in core.feature_paths(ft):
            p = os.path.join(root, *rel.split("/"))
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "wb") as f:
                f.write(("stand-in %s\n" % rel).encode())
    with open(os.path.join(root, "cphud-au", "VERSION"), "w") as f:
        f.write("au-1.2.3+old\n")


class CoreTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="stickmaker-test-")
        self.src = os.path.join(self.tmp, "src")
        make_source(self.src, skip=("diagnostics",))
        self.source = core.Source(self.src)

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def plan(self, mode="auto-install", feats=("speedlimit",), **kw):
        return core.make_plan(self.source, core.Options(mode, feats, **kw))

    def test_availability(self):
        by = self.source.features["by_id"]
        self.assertTrue(self.source.available(by["hicar"]))
        self.assertFalse(self.source.available(by["diagnostics"]))
        self.assertIn("6/7", self.source.describe())

    def test_shim_sums_and_version(self):
        p = self.plan(feats=("speedlimit", "androidauto"))
        sums = p.read("cphud-au/MD5SUMS").decode()
        for name in ("libpatch-blmjcicarplay.so", "libpatch-svcjcinavi.so", "libpatch-blmjciaapa.so", "libpatch.conf"):
            want = hashlib.md5(p.read("cphud-au/" + name)).hexdigest()
            self.assertIn("%s  %s\n" % (want, name), sums)
        self.assertTrue(p.version.startswith("au-1.2.3+sl.aa-"))
        self.assertEqual(p.read("cphud-au/auto_action"), b"install\n")
        self.assertNotIn("cphud-au/hicar/hicar-probe", p.files)

    def test_version_changes_with_content(self):
        a = self.plan().version
        with open(os.path.join(self.src, "cphud-au", "libpatch-svcjcinavi.so"), "ab") as f:
            f.write(b"rebuilt")
        self.assertNotEqual(a, self.plan().version)

    def test_unavailable_feature_refused(self):
        with self.assertRaises(core.StickError):
            self.plan(feats=("diagnostics",))

    def test_gauge_not_with_menu(self):
        with self.assertRaises(core.StickError):
            self.plan(mode="menu", feats=("gauge",))
        self.assertIn("cphud-combo", self.plan(feats=("gauge",)).files)

    def test_hicar_bt_and_sums(self):
        p = self.plan(feats=("hicar",), bt_address="aa:bb:cc:dd:ee:ff")
        conf = p.read("cphud-au/hicar/hicar.conf").decode()
        self.assertTrue(conf.endswith("bt=AA:BB:CC:DD:EE:FF\n"))
        sums = p.read("cphud-au/hicar/MD5SUMS").decode()
        self.assertIn("%s  hicar.conf" % hashlib.md5(conf.encode()).hexdigest(), sums)
        self.assertEqual(len(sums.splitlines()), 10)
        with self.assertRaises(core.StickError):
            self.plan(feats=("hicar",), bt_address="nope")
        self.assertTrue(self.plan(feats=("hicar",)).notes)

    def test_check_only_has_no_shims(self):
        p = self.plan(mode="check-only", feats=("speedlimit", "androidauto", "gauge"))
        self.assertFalse([r for r in p.files if r.endswith(".so")])
        self.assertEqual(p.read("cphud-au/MD5SUMS"), b"")
        self.assertNotIn("cphud-au/auto_action", p.files)

    def test_uninstall_carries_scripts_only(self):
        p = self.plan(mode="auto-uninstall", feats=("speedlimit", "hicar", "gauge"))   # iap2 added by itself
        self.assertEqual(p.read("cphud-au/auto_action"), b"uninstall\n")
        self.assertEqual(sorted(p.features), ["core", "iap2"])
        self.assertIn("cphud-au/iap2/uninstall.sh", p.files)
        self.assertNotIn("cphud-au/libpatch-blmjcicarplay.so", p.files)

    def test_cr_refused(self):
        with open(os.path.join(self.src, "cphud-au", "run.sh"), "wb") as f:
            f.write(b"echo hi\r\n")
        with self.assertRaises(core.StickError):
            self.plan()

    def test_write_moves_old_program_files_and_keeps_logs(self):
        stick = os.path.join(self.tmp, "stick")
        core.write_plan(self.plan(feats=("androidauto", "hicar")), stick, log=lambda m: None)
        os.makedirs(os.path.join(stick, "cphud-au", "logs", "001_probe"))
        with open(os.path.join(stick, "cphud-au", "logs", "001_probe", "REPORT.txt"), "w") as f:
            f.write("PASS")
        os.makedirs(os.path.join(stick, "cphud-au", "hicar", "state"))
        with open(os.path.join(stick, "cphud-au", "hicar", "state", "hichain.dat"), "w") as f:
            f.write("pairing")
        bad = core.write_plan(self.plan(feats=("speedlimit",)), stick, log=lambda m: None)
        self.assertEqual(bad, 0)
        self.assertFalse(os.path.exists(os.path.join(stick, "cphud-au", "libpatch-blmjciaapa.so")))
        self.assertFalse(os.path.exists(os.path.join(stick, "cphud-au", "hicar", "hicar-probe")))
        self.assertTrue(os.path.isfile(os.path.join(stick, "cphud-au", "logs", "001_probe", "REPORT.txt")))
        self.assertTrue(os.path.isfile(os.path.join(stick, "cphud-au", "hicar", "state", "hichain.dat")))
        old = [d for d in os.listdir(stick) if d.startswith(core.OLD_PREFIX)]
        self.assertEqual(len(old), 1)
        self.assertTrue(os.path.isfile(os.path.join(stick, old[0], "cphud-au", "libpatch-blmjciaapa.so")))
        for name in core.UP_NAMES:
            self.assertTrue(os.path.isfile(os.path.join(stick, name)))

    def test_folder_export_needs_empty_folder(self):
        out = os.path.join(self.tmp, "out")
        self.assertEqual(core.write_plan(self.plan(), out, log=lambda m: None, stick=False), 0)
        with self.assertRaises(core.StickError):
            core.write_plan(self.plan(), out, log=lambda m: None, stick=False)

    def test_verify_detects_damage(self):
        stick = os.path.join(self.tmp, "stick")
        core.write_plan(self.plan(), stick, log=lambda m: None)
        with open(os.path.join(stick, "cphud-au", "run.sh"), "ab") as f:
            f.write(b"x")
        self.assertEqual(core.verify(stick, log=lambda m: None), 1)

    def region_of(self, plan):
        return dict(l.split("=", 1) for l in plan.read("cphud-au/region").decode().splitlines() if "=" in l)

    def test_region_defaults(self):
        want = {"au": ("rhd", "left", "metric"), "eu": ("lhd", "right", "metric"),
                "uk": ("rhd", "left", "uk"), "na": ("lhd", "right", "imperial")}
        for region, (st, tr, un) in want.items():
            r = self.region_of(self.plan(region=region))
            self.assertEqual((r["region"], r["steering"], r["traffic"], r["units"]), (region, st, tr, un), region)

    def test_default_is_au_rhd(self):
        r = self.region_of(self.plan())
        self.assertEqual((r["region"], r["steering"], r["traffic"], r["units"]), ("au", "rhd", "left", "metric"))

    def test_steering_override_follows_to_traffic(self):
        p = self.plan(region="eu", steering="rhd")           # a right-hand-drive car on the EU firmware
        r = self.region_of(p)
        self.assertEqual((r["steering"], r["traffic"]), ("rhd", "left"))
        self.assertTrue(any("驾驶位" in n or "右舵" in n for n in p.notes))
        r = self.region_of(self.plan(region="na", steering="rhd", traffic="right"))   # explicit traffic wins
        self.assertEqual((r["steering"], r["traffic"]), ("rhd", "right"))

    def test_region_reaches_hicar_conf_and_gauge(self):
        p = self.plan(feats=("hicar", "gauge"), region="na")
        conf = p.read("cphud-au/hicar/hicar.conf").decode()
        self.assertIn("\ntraffic=right\n", conf)
        self.assertIn("\nunits=imperial\n", conf)
        self.assertEqual(p.read("cphud-gauge-trial/units"), b"mph\n")
        p = self.plan(feats=("hicar", "gauge"), region="au")
        self.assertIn("\ntraffic=left\n", p.read("cphud-au/hicar/hicar.conf").decode())
        self.assertEqual(p.read("cphud-gauge-trial/units"), b"kmh\n")
        self.assertEqual(self.plan(feats=("gauge",), region="uk").read("cphud-gauge-trial/units"), b"mph\n")

    def test_region_changes_version(self):
        self.assertNotEqual(self.plan(region="au").version, self.plan(region="na").version)

    def test_bad_region_refused(self):
        for kw in ({"region": "xx"}, {"steering": "mid"}, {"units": "furlong"}, {"traffic": "up"}):
            with self.assertRaises(core.StickError, msg=str(kw)):
                self.plan(**kw)

    def test_uninstall_stick_still_marked(self):
        r = self.region_of(self.plan(mode="auto-uninstall", region="na"))
        self.assertEqual(r["region"], "na")

    def test_up_names_decode(self):
        name = core.up_name("sh /mnt/sd[abcd]1/t")
        codes = name.split("sprintf(s,")[1].split(")")[0]
        self.assertEqual("".join(chr(int(c)) for c in codes.split(",")), "sh /mnt/sd[abcd]1/t")
        for ch in '\\/:*?"<>|':
            self.assertNotIn(ch, name)


if __name__ == "__main__":
    unittest.main()
