# SPDX-License-Identifier: AGPL-3.0-or-later
"""Command line of the stick maker (same core as the window).

  python product/stickmaker --list --source product/out/bundle-au-0.3.12
  python product/stickmaker --source <bundle> --target K: --mode auto-install --features speedlimit,androidauto,iap2
  python product/stickmaker --source <bundle> --folder D:\\stick-copy --features all
  python product/stickmaker --verify K:
  CN（悦联 G5，刷机盘）：
  python product/stickmaker --source <bundle> --mode cn-install --firmware <原厂固件文件夹或 zip> --target K:
  python product/stickmaker --mode cn-restore --firmware <原厂固件> --target K:
  python product/stickmaker --mode cn-calibrate [--arrows arrows.conf] --target K:
"""
import argparse
import os
import sys

from . import cn, core, drives, settings


def parse(argv):
    p = argparse.ArgumentParser(prog="stickmaker", description="制作马自达 CPHUD 安装 U 盘")
    p.add_argument("--source", help="成品文件夹（bundle 或完整 U 盘内容）")
    p.add_argument("--target", help="U 盘盘符或挂载点，如 K: 或 /Volumes/STICK")
    p.add_argument("--folder", help="导出到空文件夹（之后整体拷到 U 盘根目录）")
    p.add_argument("--mode", default="auto-install",
                   help="auto-install | menu | check-only | auto-uninstall；CN：cn-install | cn-restore | cn-calibrate")
    p.add_argument("--firmware", default="", help="CN：车主自己的原厂固件（含 svp.bin 等的文件夹或 zip）")
    p.add_argument("--arrows", default="", help="CN：随盘带上的 arrows.conf（箭头表覆盖）")
    p.add_argument("--sweep", type=int, default=4, help="CN 校准：每个箭头显示的秒数")
    p.add_argument("--region", default=None, choices=sorted(core.REGIONS),
                   help="地区：au 澳洲/新西兰（默认）| eu 欧洲大陆 | uk 英国/爱尔兰 | na 北美")
    p.add_argument("--steering", default="", choices=["", "rhd", "lhd"],
                   help="驾驶位：rhd 右舵 | lhd 左舵（不填：按地区，au/uk 右舵，eu/na 左舵）")
    p.add_argument("--units", default="", choices=["", "metric", "imperial", "uk"], help="距离单位（不填：按地区）")
    p.add_argument("--traffic", default="", choices=["", "left", "right"], help="通行侧（不填：右舵靠左，左舵靠右）")
    p.add_argument("--features", default="default",
                   help="逗号分隔的功能 id；all = 成品中全部可用的；default = 默认组合")
    p.add_argument("--gps", action="store_true", help="诊断录制时同时记录 GPS 轨迹")
    p.add_argument("--bt", default=None, help="车机蓝牙地址（HiCar），默认取 settings.local.json")
    p.add_argument("--pairing", default="", help="HiCar 配对记录 hichain.dat（可选）")
    p.add_argument("--countdown", type=int, default=None, help="自动安装/卸载前的倒计时秒数（默认 20）")
    p.add_argument("--list", action="store_true", help="列出成品中的功能和可用的 U 盘，不写入")
    p.add_argument("--verify", metavar="DIR", help="只校验已写好的 U 盘")
    p.add_argument("--yes", action="store_true", help="写 U 盘前不再确认")
    return p.parse_args(argv)


def main(argv):
    for stream in (sys.stdout, sys.stderr):   # a GBK / cp1252 console must not stop the program
        try:
            stream.reconfigure(errors="replace")
        except (AttributeError, ValueError):
            pass
    a = parse(argv)
    if a.verify:
        return 1 if core.verify(a.verify) else 0
    if a.mode in cn.CN_MODES:
        return main_cn(a)
    feats = core.load_features()
    src = a.source or settings.default_source()
    if not src:
        print("请用 --source 指定成品文件夹", file=sys.stderr)
        return 2
    try:
        source = core.Source(src, feats)
        print("成品：%s（%s）" % (source.root, source.describe()))
        if a.list:
            for ft in feats["features"]:
                miss = source.missing(ft)
                print("  [%s] %-12s %s%s" % ("x" if not miss else " ", ft["id"], ft["name"],
                                            "" if not miss else "  缺少 %d 个文件" % len(miss)))
            print("U 盘：")
            for d in drives.list_drives(include_fixed=True):
                print("  %s%s" % (d.title(), ("  × " + d.problem()) if d.problem() else ""))
            return 0
        if a.features == "all":
            ids = [ft["id"] for ft in feats["features"] if source.available(ft)
                   and ("modes" not in ft or a.mode in ft["modes"])]
        elif a.features == "default":
            ids = [ft["id"] for ft in feats["features"] if ft.get("default") and source.available(ft)]
        else:
            ids = [x.strip() for x in a.features.split(",") if x.strip()]
        bt = a.bt if a.bt is not None else settings.load().get("bt_address", "")
        region = a.region or settings.load().get("region", "au")
        plan = core.make_plan(source, core.Options(a.mode, ids, a.gps, bt, a.pairing, a.countdown,
                                                   region, a.steering, a.units, a.traffic))
        r = plan.region
        print("地区：%s · %s · %s通行 · %s" % (core.REGIONS[region]["name"], core.STEERINGS[r["steering"]].split("（")[0],
                                           "左" if r["traffic"] == "left" else "右", core.UNITS[r["units"]]))
        for n in plan.notes:
            print("注意：" + n)
        print("版本 %s，功能 %s，%d 个文件，%.1f MB" % (plan.version, ",".join(plan.features), len(plan.files),
                                                plan.total_size() / 1e6))
        if a.folder:
            return 1 if core.write_plan(plan, a.folder, stick=False) else 0
        if not a.target:
            print("没有 --target 或 --folder：只显示计划，不写入。")
            return 0
        root = a.target if not a.target.endswith(":") else a.target + "\\"
        d = next((d for d in drives.list_drives(include_fixed=True)
                  if os.path.normcase(d.root.rstrip("\\/")) == os.path.normcase(root.rstrip("\\/"))), None)
        if d is None:
            print("找不到 %s" % a.target, file=sys.stderr)
            return 2
        if d.problem():
            print("不能写 %s：%s" % (a.target, d.problem()), file=sys.stderr)
            return 2
        if not a.yes and input("写入 %s ？旧程序文件会移到 %s*（输入 y 确认）：" % (d.title(), core.OLD_PREFIX)).strip().lower() != "y":
            return 1
        return 1 if core.write_plan(plan, d.root) else 0
    except core.StickError as e:
        print("错误：%s" % e, file=sys.stderr)
        return 2


def _pick_drive(a):
    root = a.target if not a.target.endswith(":") else a.target + "\\"
    d = next((d for d in drives.list_drives(include_fixed=True)
              if os.path.normcase(d.root.rstrip("\\/")) == os.path.normcase(root.rstrip("\\/"))), None)
    if d is None:
        raise core.StickError("找不到 %s" % a.target)
    if d.problem():
        raise core.StickError("不能写 %s：%s" % (a.target, d.problem()))
    return d


def main_cn(a):
    plan = None
    try:
        src = a.source or settings.default_source() or ""
        if a.mode == "cn-install" and not src:
            print("请用 --source 指定成品文件夹", file=sys.stderr)
            return 2
        plan = cn.make_cn_plan(src, a.mode, a.firmware, a.arrows, a.sweep)
        for n in plan.notes:
            print("注意：" + n)
        print("版本 %s，%d 个文件，%.1f MB" % (plan.version, len(plan.files), plan.total_size() / 1e6))
        if a.folder:
            return 1 if core.write_plan(plan, a.folder, stick=False) else 0
        if not a.target:
            print("没有 --target 或 --folder：只显示计划，不写入。")
            return 0
        d = _pick_drive(a)
        if not a.yes and input("写入 %s ？旧程序文件会移到 %s*（输入 y 确认）：" % (d.title(), core.OLD_PREFIX)).strip().lower() != "y":
            return 1
        return 1 if core.write_plan(plan, d.root) else 0
    except core.StickError as e:
        print("错误：%s" % e, file=sys.stderr)
        return 2
    finally:
        if plan is not None:
            plan.cleanup()
