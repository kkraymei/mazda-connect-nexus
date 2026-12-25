# SPDX-License-Identifier: AGPL-3.0-or-later
"""Command line of the stick maker (same core as the window).

  python product/stickmaker --version
  python product/stickmaker --check-update
  python product/stickmaker --list --source product/out/bundle-1.0.0
  python product/stickmaker --source <bundle> --target K: --mode auto-install --features speedlimit,androidauto,iap2
  python product/stickmaker --source <bundle> --folder D:\\stick-copy --features all
  python product/stickmaker --verify K:
  python product/stickmaker --source <bundle> --features all --patch --target K: [--check]   只写有变化的文件
  python product/stickmaker --patch <补丁文件夹> --target K: [--check]
  CN（悦联 G5，刷机盘）：
  python product/stickmaker --source <bundle> --mode cn-install --firmware <原厂固件文件夹或 zip> --target K:
  python product/stickmaker --mode cn-restore --firmware <原厂固件> --target K:
  python product/stickmaker --mode cn-calibrate [--arrows arrows.conf] --target K:
"""
import argparse
import os
import sys

from . import __version__, cn, core, drives, patch, settings, updater


def parse(argv):
    p = argparse.ArgumentParser(prog="stickmaker", description="制作 Mazda Connect Nexus 安装 U 盘")
    p.add_argument("--version", action="store_true", help="显示制盘软件版本号")
    p.add_argument("--check-update", action="store_true", help="向 GitHub 检查新版本（不下载、不修改）")
    p.add_argument("--update", action="store_true", help="下载、校验并安装最新版制盘软件和成品包（发布包）")
    p.add_argument("--download-update", metavar="DIR", help="只下载并校验最新版更新包到 DIR，不安装")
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
    p.add_argument("--patch", metavar="DIR", nargs="?", const="", default=None,
                   help="小补丁：只更新已制好的盘上有变化的文件。DIR = 补丁文件夹；不填 = 按 --source 和所选功能比较")
    p.add_argument("--check", action="store_true", help="配合 --patch：只检查并列出要改的文件，不写入")
    p.add_argument("--yes", action="store_true", help="写 U 盘前不再确认")
    return p.parse_args(argv)


def main(argv):
    for stream in (sys.stdout, sys.stderr):   # a GBK / cp1252 console must not stop the program
        try:
            stream.reconfigure(errors="replace")
        except (AttributeError, ValueError):
            pass
    a = parse(argv)
    if a.version:
        print("Mazda Connect Nexus stickmaker %s" % __version__)
        return 0
    if a.check_update or a.update or a.download_update:
        return update_main(a)
    if a.verify:
        return 1 if core.verify(a.verify) else 0
    if a.check and a.patch is None:
        print("--check 要和 --patch 一起用（校验整张盘用 --verify）", file=sys.stderr)
        return 2
    if a.patch is not None and (a.mode in cn.CN_MODES or not (a.target or a.folder)):
        print("--patch 只用于 AU 盘，并且要用 --target 指定 U 盘（或用 --folder 指定一份盘的副本）", file=sys.stderr)
        return 2
    if a.patch:
        try:
            return write_patch(patch.from_folder(a.patch), a)
        except core.StickError as e:
            print("错误：%s" % e, file=sys.stderr)
            return 2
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
        if a.patch is not None:
            return write_patch(patch.from_plan(plan), a)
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


def write_patch(pt, a):
    d = None if a.folder else _pick_drive(a)
    target = a.folder or d.root
    changed = patch.check(pt, target)
    if not changed:
        print("盘上已经是 %s，不用写。" % pt.version)
        return 0
    print("新版本 %s，要改 %d 个文件：\n  %s" % (pt.version, len(changed), "\n  ".join(changed)))
    if a.check:
        print("检查通过，没有写入。")
        return 0
    if not a.yes and input("写入 %s ？旧文件会先备份到盘上的 %s*（输入 y 确认）：" % (
            d.title() if d else target, core.OLD_PREFIX)).strip().lower() != "y":
        return 1
    return 1 if patch.write(pt, target) else 0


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


def update_main(a):
    """Command line side of updater.py: report, download, or schedule an install."""
    try:
        rel = updater.fetch_latest_release()
    except updater.UpdateError as e:
        print("检查更新失败：%s" % e, file=sys.stderr)
        return 1
    print("当前版本 %s，GitHub 最新正式版 v%s（%s）。" % (__version__, rel.version, updater.REPOSITORY))
    try:
        newer = updater.is_newer(rel.version, __version__)
    except updater.UpdateError as e:
        print("检查更新失败：%s" % e, file=sys.stderr)
        return 1
    if not newer:
        print("已经是最新版本，无需更新。")
        return 0
    print("发现新版本 v%s：%s" % (rel.version, rel.html_url))
    if a.check_update:
        return 0
    if a.download_update:
        dest = os.path.abspath(os.path.expanduser(a.download_update))
        try:
            paths = updater.download_release(rel, dest, log=lambda m: print(m))
        except updater.UpdateError as e:
            print("下载更新失败：%s" % e, file=sys.stderr)
            return 1
        print("已下载并通过 SHA-256 校验：")
        for label in ("stickmaker", "bundle"):
            print("  %s" % paths[label])
        return 0
    if updater.is_source_checkout(settings.PRODUCT):
        print("当前在源码目录中运行，不会覆盖源码。请用 git pull 获取源码；"
              "要拿发布包可用 --download-update DIR。", file=sys.stderr)
        return 2
    if getattr(sys, "frozen", False):
        print("这是打包后的程序，不能原地自动更新；请从 Releases 下载新版。", file=sys.stderr)
        return 2
    if not a.yes:
        try:
            answer = input("下载、校验并安装 v%s？安装在本命令退出后进行，个人设置会保留（输入 y 确认）：" % rel.version)
        except EOFError:
            return 1
        if answer.strip().lower() != "y":
            print("已取消。")
            return 1
    try:
        staged = updater.stage_update(rel, settings.PRODUCT, log=lambda m: print(m))
        log_path = updater.spawn_apply(staged, app_root=updater.APP_ROOT, product_root=settings.PRODUCT,
                                       python_exe=sys.executable, relaunch=False)
    except updater.UpdateError as e:
        print("更新失败：%s" % e, file=sys.stderr)
        return 1
    print("更新 v%s 已下载并通过校验，安装程序会在本命令退出后替换程序文件并保留 settings.local.json。" % rel.version)
    print("更新日志：%s" % log_path)
    print("几秒后运行 `python stickmaker --version` 应显示 %s。" % rel.version)
    return 0
