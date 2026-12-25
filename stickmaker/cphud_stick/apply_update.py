# SPDX-License-Identifier: AGPL-3.0-or-later
"""Replace an installed stick maker with an already downloaded and verified update.

updater.py copies this file next to the staging folder and starts it as a separate Python
process. The helper waits until the old window has closed, keeps the personal
settings.local.json, swaps the program directory (rolling back if a rename fails), installs
the new bundle under out/, and starts the new version again. It only uses the standard
library so it can also run outside the package.
"""
import argparse
import ctypes
import json
import os
import subprocess
import sys
import time


def _log(msg):
    print("apply_update: " + msg, flush=True)


def wait_for_exit(pid, timeout=30.0):
    """Wait until process pid is gone. True when it exited in time."""
    if not pid:
        return True
    if os.name == "nt":
        kernel32 = ctypes.windll.kernel32
        kernel32.OpenProcess.restype = ctypes.c_void_p
        kernel32.OpenProcess.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_uint32]
        kernel32.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
        kernel32.WaitForSingleObject.restype = ctypes.c_uint32
        kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
        handle = kernel32.OpenProcess(0x00100000, 0, int(pid))   # SYNCHRONIZE
        if not handle:
            return True                                          # already gone
        try:
            return kernel32.WaitForSingleObject(handle, int(timeout * 1000)) == 0
        finally:
            kernel32.CloseHandle(handle)
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            os.kill(int(pid), 0)
        except ProcessLookupError:
            return True
        except PermissionError:
            pass
        time.sleep(0.1)
    return False


def _unique(path):
    if not os.path.exists(path):
        return path
    n = 2
    while os.path.exists("%s-%d" % (path, n)):
        n += 1
    return "%s-%d" % (path, n)


def _personal_settings(old_file, new_bundle):
    """Bytes for the new program's settings.local.json: all personal choices kept, the
    source moved to the freshly installed bundle. None when there is no settings file."""
    if not os.path.isfile(old_file):
        return None
    with open(old_file, "rb") as f:
        raw = f.read()
    try:
        cfg = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, ValueError):
        return raw                         # unreadable: an exact copy is still the safest
    if not isinstance(cfg, dict):
        return raw
    cfg["source"] = new_bundle
    return json.dumps(cfg, ensure_ascii=False, indent=1).encode("utf-8")


def _put(path, data):
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


def _launch(python, app_root, product_root):
    args = [python, os.path.join(app_root, "__main__.py")]
    kw = {"cwd": product_root, "stdin": subprocess.DEVNULL, "close_fds": True}
    if os.name == "nt":
        kw["creationflags"] = (getattr(subprocess, "DETACHED_PROCESS", 0)
                               | getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0))
    else:
        kw["start_new_session"] = True
    return subprocess.Popen(args, **kw)


def apply_staged(product_root, app_root, staged_app, staged_bundle, bundle_name, version="",
                 relaunch_python="", log=_log):
    """Install a staged program and bundle next to the installed copy. Returns a summary dict.

    Raises RuntimeError (after restoring the old state) when the program cannot be replaced.
    relaunch_python is empty in tests and for command line updates that should not open a window.
    """
    product_root = os.path.abspath(product_root)
    app_root = os.path.abspath(app_root)
    staged_app = os.path.abspath(staged_app)
    staged_bundle = os.path.abspath(staged_bundle)
    if os.path.dirname(app_root) != product_root:
        raise RuntimeError("程序目录不在安装目录里：%s" % app_root)
    if not os.path.isdir(app_root) or not os.path.isfile(os.path.join(app_root, "__main__.py")):
        raise RuntimeError("找不到当前的制盘软件：%s" % app_root)
    if not os.path.isdir(staged_app) or not os.path.isfile(os.path.join(staged_app, "__main__.py")):
        raise RuntimeError("下载的新版程序不完整：%s" % staged_app)
    if not os.path.isdir(staged_bundle):
        raise RuntimeError("下载的新版成品包不存在：%s" % staged_bundle)
    if (not bundle_name or os.path.basename(bundle_name) != bundle_name
            or not bundle_name.startswith("bundle-")):
        raise RuntimeError("成品包文件夹名不对：%s" % bundle_name)
    if os.path.basename(os.path.normpath(staged_bundle)) != bundle_name:
        raise RuntimeError("成品包目录与发布名称不一致：%s" % bundle_name)

    out_dir = os.path.join(product_root, "out")
    bundle_dest = os.path.join(out_dir, bundle_name)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup_bundle = None
    backup_app = None
    bundle_placed = False
    app_swapped = False
    try:
        # 1. The bundle goes where the stick maker already looks for its sources (out/bundle-*).
        os.makedirs(out_dir, exist_ok=True)
        if os.path.exists(bundle_dest):
            backup_bundle = _unique(bundle_dest + "-old-" + stamp)
            os.replace(bundle_dest, backup_bundle)
            log("旧成品包移到 %s" % os.path.basename(backup_bundle))
        os.replace(staged_bundle, bundle_dest)
        bundle_placed = True
        log("成品包已安装到 %s" % bundle_dest)

        # 2. Carry settings.local.json (personal data) into the new program before the swap.
        old_settings = os.path.join(app_root, "settings.local.json")
        kept = _personal_settings(old_settings, bundle_dest)
        if kept is not None:
            _put(os.path.join(staged_app, "settings.local.json"), kept)
            log("已保留个人设置 settings.local.json")

        # 3. Swap the program directory. A failed second rename puts the old program back.
        backup_app = _unique(app_root + "-old-" + stamp)
        try:
            os.replace(app_root, backup_app)
        except OSError as e:
            raise RuntimeError("无法移开旧程序（是否还有另一个 StickMaker 窗口在运行？）：%s" % e)
        try:
            os.replace(staged_app, app_root)
            app_swapped = True
        except OSError as e:
            try:
                os.replace(backup_app, app_root)
                backup_app = None
            except OSError as e2:
                raise RuntimeError("新程序放不进去（%s），旧程序也没能移回（%s）；旧程序在 %s"
                                   % (e, e2, backup_app))
            raise RuntimeError("新程序放不进去，已恢复旧程序：%s" % e)
        log("程序已更新到 v%s，旧程序备份在 %s" % (version or "?", os.path.basename(backup_app)))
    except Exception as e:
        # Nothing may be left half installed. Undo the bundle when the program was not swapped.
        if not app_swapped and bundle_placed:
            try:
                if os.path.exists(bundle_dest):
                    os.replace(bundle_dest, staged_bundle)
                if backup_bundle and os.path.exists(backup_bundle):
                    os.replace(backup_bundle, bundle_dest)
                    backup_bundle = None
                log("已撤回新成品包")
            except OSError as e2:
                log("撤回成品包失败：%s" % e2)
        if isinstance(e, OSError):
            raise RuntimeError(str(e))
        raise

    summary = {"app_root": app_root, "backup_app": backup_app, "bundle": bundle_dest,
               "backup_bundle": backup_bundle, "pid": None}
    if relaunch_python:
        try:
            proc = _launch(relaunch_python, app_root, product_root)
            summary["pid"] = proc.pid
            log("已启动新版制盘软件（进程 %d）" % proc.pid)
        except OSError as e:
            log("新版已安装，但自动启动失败，请手动运行 StickMaker.cmd：%s" % e)
    return summary


def main(argv=None):
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace")
        except (AttributeError, ValueError):
            pass
    p = argparse.ArgumentParser(prog="apply_update", description="安装已经校验过的制盘软件更新")
    p.add_argument("--product-root", required=True)
    p.add_argument("--app-root", required=True)
    p.add_argument("--staged-app", required=True)
    p.add_argument("--staged-bundle", required=True)
    p.add_argument("--bundle-name", required=True)
    p.add_argument("--version", default="")
    p.add_argument("--wait-pid", type=int, default=0)
    p.add_argument("--relaunch-python", default="")
    a = p.parse_args(argv)
    _log("等待旧程序退出" + ("（进程 %d）" % a.wait_pid if a.wait_pid else ""))
    if not wait_for_exit(a.wait_pid):
        _log("等待超时，更新未开始。请关闭制盘软件后重新点击更新。")
        return 1
    try:
        summary = apply_staged(a.product_root, a.app_root, a.staged_app, a.staged_bundle,
                               a.bundle_name, version=a.version, relaunch_python=a.relaunch_python)
    except Exception as e:  # noqa: BLE001 - the log file is the only place the user can read it
        _log("更新失败：%s" % e)
        return 1
    _log("更新完成：v%s；成品包 %s" % (a.version or "?", summary["bundle"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
