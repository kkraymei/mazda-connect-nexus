# SPDX-License-Identifier: AGPL-3.0-or-later
"""Tk window of the stick maker. All decisions live in core.py; this only collects choices."""
import json
import os
import queue
import sys
import threading
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

from . import __version__, cn, core, drives, patch, settings, updater

APP = "Mazda Connect Nexus · U 盘制作"


class App(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title(APP)
        self.minsize(720, 640)
        self.features = core.load_features()
        self.cfg = settings.load()
        self.source = None
        self.drive_list = []
        self.logq = queue.Queue()
        self.busy = False
        self.update_busy = False
        self.latest_release = None
        self.closing = False

        self.v_source = tk.StringVar(value=settings.first_source(self.cfg))
        self.v_target_kind = tk.StringVar(value=self.cfg.get("target_kind", "drive"))
        self.v_drive = tk.StringVar()
        self.v_folder = tk.StringVar(value=self.cfg.get("folder", ""))
        self.v_allfixed = tk.BooleanVar(value=False)
        self.v_mode = tk.StringVar(value=self.cfg.get("mode", "auto-install"))
        saved = set(self.cfg.get("features") or [f["id"] for f in self.features["features"] if f.get("default")])
        self.v_feat = {f["id"]: tk.BooleanVar(value=f.get("required") or f["id"] in saved)
                       for f in self.features["features"]}
        self.v_gps = tk.BooleanVar(value=bool(self.cfg.get("gps", False)))
        self.v_bt = tk.StringVar(value=self.cfg.get("bt_address", ""))
        self.v_pair = tk.StringVar(value=self.cfg.get("pairing_file", ""))
        self.v_region = tk.StringVar(value=self.cfg.get("region", "au"))
        self.v_steering = tk.StringVar(value=self.cfg.get("steering", ""))   # "" = the region's usual side
        self.v_units = tk.StringVar(value=self.cfg.get("units", ""))
        self.v_platform = tk.StringVar(value=self.cfg.get("platform", "au"))
        self.v_cn_mode = tk.StringVar(value=self.cfg.get("cn_mode", "cn-install"))
        self.v_cn_fw = tk.StringVar(value=self.cfg.get("cn_firmware", ""))
        self.v_cn_arrows = tk.StringVar(value=self.cfg.get("cn_arrows", ""))
        self.v_patch = tk.BooleanVar(value=False)            # not kept: a full write is the normal way
        self.v_summary = tk.StringVar()
        self.v_source_info = tk.StringVar()
        self.v_update = tk.StringVar(value="当前版本 %s · 启动后自动检查 GitHub 更新" % __version__)

        self._build()
        self.load_source()
        self.refresh_drives()
        for v in [self.v_mode, self.v_patch, self.v_gps, self.v_bt, self.v_pair, self.v_target_kind, self.v_platform,
                  self.v_cn_mode, self.v_cn_fw, self.v_cn_arrows] + list(self.v_feat.values()):
            v.trace_add("write", lambda *_: self.update_state())
        self.after(100, self._pump_log)
        self.after(1200, lambda: self.check_updates(auto=True))

    # ------------------------------------------------------------------ layout --
    def _build(self):
        pad = {"padx": 8, "pady": 4}
        outer = ttk.Frame(self, padding=8)
        outer.pack(fill="both", expand=True)
        outer.columnconfigure(0, weight=1)

        f1 = ttk.LabelFrame(outer, text="1  成品来源")
        f1.grid(row=0, column=0, sticky="ew", **pad)
        f1.columnconfigure(0, weight=1)
        ttk.Entry(f1, textvariable=self.v_source).grid(row=0, column=0, sticky="ew", padx=6, pady=4)
        ttk.Button(f1, text="浏览…", command=self.pick_source).grid(row=0, column=1, padx=4)
        ttk.Button(f1, text="读取", command=self.load_source).grid(row=0, column=2, padx=4)
        ttk.Label(f1, textvariable=self.v_source_info, foreground="#555").grid(row=1, column=0, columnspan=3, sticky="w", padx=6)

        f2 = ttk.LabelFrame(outer, text="2  写到哪里")
        f2.grid(row=1, column=0, sticky="ew", **pad)
        f2.columnconfigure(1, weight=1)
        ttk.Radiobutton(f2, text="U 盘", value="drive", variable=self.v_target_kind).grid(row=0, column=0, sticky="w", padx=6)
        self.cb_drive = ttk.Combobox(f2, textvariable=self.v_drive, state="readonly")
        self.cb_drive.grid(row=0, column=1, sticky="ew", padx=4, pady=4)
        self.cb_drive.bind("<<ComboboxSelected>>", lambda e: self.update_state())
        ttk.Button(f2, text="刷新", command=self.refresh_drives).grid(row=0, column=2, padx=4)
        ttk.Checkbutton(f2, text="显示固定磁盘", variable=self.v_allfixed, command=self.refresh_drives).grid(row=0, column=3, padx=4)
        ttk.Radiobutton(f2, text="文件夹", value="folder", variable=self.v_target_kind).grid(row=1, column=0, sticky="w", padx=6)
        ttk.Entry(f2, textvariable=self.v_folder).grid(row=1, column=1, sticky="ew", padx=4, pady=4)
        ttk.Button(f2, text="浏览…", command=self.pick_folder).grid(row=1, column=2, padx=4)
        ttk.Label(f2, text="（导出到空文件夹，之后把全部内容拷到 U 盘根目录）", foreground="#777").grid(row=1, column=3, sticky="w")

        fp = ttk.LabelFrame(outer, text="车机")
        fp.grid(row=2, column=0, sticky="ew", **pad)
        ttk.Radiobutton(fp, text="AU 版 CMU150（74.00.324A，U 盘自动安装）", value="au", variable=self.v_platform,
                        command=self.show_platform).grid(row=0, column=0, sticky="w", padx=6)
        ttk.Radiobutton(fp, text="CN 版 悦联 G5（KD5J / KD5T-31-042.1，刷机盘，实验）", value="cn", variable=self.v_platform,
                        command=self.show_platform).grid(row=0, column=1, sticky="w", padx=6)

        f3 = ttk.LabelFrame(outer, text="3  安装方式")
        f3.grid(row=3, column=0, sticky="ew", **pad)
        self.f3 = f3
        for i, m in enumerate(self.features["modes"]):
            ttk.Radiobutton(f3, text=m["name"], value=m["id"], variable=self.v_mode).grid(row=i, column=0, sticky="w", padx=6)
            ttk.Label(f3, text=m["desc"], foreground="#666", wraplength=520).grid(row=i, column=1, sticky="w", padx=4)

        f4 = ttk.LabelFrame(outer, text="4  功能开关")
        f4.grid(row=4, column=0, sticky="ew", **pad)
        self.f4 = f4
        f4.columnconfigure(1, weight=1)
        self.cb_feat = {}
        self.lb_feat = {}
        fr = ttk.Frame(f4)
        fr.grid(row=0, column=0, columnspan=2, sticky="ew", padx=6, pady=2)
        ttk.Label(fr, text="地区").grid(row=0, column=0, sticky="w")
        self.cb_region = ttk.Combobox(fr, state="readonly", width=16,
                                      values=["%s  (%s)" % (v["name"], k) for k, v in core.REGIONS.items()])
        self.cb_region.set(self._region_label(self.v_region.get()))
        self.cb_region.grid(row=0, column=1, padx=4)
        self.cb_region.bind("<<ComboboxSelected>>", self._region_picked)
        ttk.Label(fr, text="驾驶位").grid(row=0, column=2, sticky="w", padx=(12, 0))
        self.cb_steer = ttk.Combobox(fr, state="readonly", width=16, values=["按地区"] + list(core.STEERINGS.values()))
        self.cb_steer.grid(row=0, column=3, padx=4)
        self.cb_steer.bind("<<ComboboxSelected>>", self._steer_picked)
        ttk.Label(fr, text="单位").grid(row=0, column=4, sticky="w", padx=(12, 0))
        self.cb_units = ttk.Combobox(fr, state="readonly", width=14, values=["按地区"] + list(core.UNITS.values()))
        self.cb_units.grid(row=0, column=5, padx=4)
        self.cb_units.bind("<<ComboboxSelected>>", self._units_picked)
        self.lb_region = ttk.Label(fr, foreground="#666", wraplength=700)
        self.lb_region.grid(row=1, column=0, columnspan=6, sticky="w")
        self._region_labels()
        r = 1
        for ft in self.features["features"]:
            cb = ttk.Checkbutton(f4, text=ft["name"], variable=self.v_feat[ft["id"]])
            cb.grid(row=r, column=0, sticky="w", padx=6, pady=1)
            lb = ttk.Label(f4, text=ft["desc"], foreground="#666", wraplength=470)
            lb.grid(row=r, column=1, sticky="w", padx=4)
            self.cb_feat[ft["id"]], self.lb_feat[ft["id"]] = cb, lb
            r += 1
            if ft["id"] == "hicar":
                sub = ttk.Frame(f4)
                sub.grid(row=r, column=0, columnspan=2, sticky="ew", padx=28)
                sub.columnconfigure(1, weight=1)
                ttk.Label(sub, text="车机蓝牙地址").grid(row=0, column=0, sticky="w")
                self.e_bt = ttk.Entry(sub, textvariable=self.v_bt, width=20)
                self.e_bt.grid(row=0, column=1, sticky="w", padx=4)
                ttk.Label(sub, text="例 AA:BB:CC:DD:EE:FF，只存在本机 settings.local.json", foreground="#777").grid(row=0, column=2, sticky="w")
                ttk.Label(sub, text="配对记录（可选）").grid(row=1, column=0, sticky="w")
                self.e_pair = ttk.Entry(sub, textvariable=self.v_pair)
                self.e_pair.grid(row=1, column=1, sticky="ew", padx=4)
                self.b_pair = ttk.Button(sub, text="浏览…", command=self.pick_pairing)
                self.b_pair.grid(row=1, column=2, sticky="w")
                r += 1
            if ft["id"] == "diagnostics":
                self.cb_gps = ttk.Checkbutton(f4, text="同时记录 GPS 行车轨迹（含精确位置，借出 U 盘前请删除）", variable=self.v_gps)
                self.cb_gps.grid(row=r, column=0, columnspan=2, sticky="w", padx=28)
                r += 1

        fc = ttk.LabelFrame(outer, text="3  CN 悦联 G5：CarLife 转向上 HUD（未上车验证）")
        fc.grid(row=3, column=0, rowspan=2, sticky="ew", **pad)
        fc.columnconfigure(1, weight=1)
        self.fcn = fc
        for i, (mid, name, desc) in enumerate((
                ("cn-install", "安装", "原厂固件 + 改过的 svp.bin（只多 /svp/cphud-cn、改一处启动脚本）"),
                ("cn-restore", "还原原厂", "原样复制原厂固件，刷入即回到原厂"),
                ("cn-calibrate", "箭头校准盘", "不刷机：已安装的车插上后重启，HUD 依次显示箭头 0..15"))):
            ttk.Radiobutton(fc, text=name, value=mid, variable=self.v_cn_mode).grid(row=i, column=0, sticky="w", padx=6)
            ttk.Label(fc, text=desc, foreground="#666").grid(row=i, column=1, columnspan=3, sticky="w", padx=4)
        ttk.Label(fc, text="原厂固件").grid(row=3, column=0, sticky="w", padx=6, pady=4)
        ttk.Entry(fc, textvariable=self.v_cn_fw).grid(row=3, column=1, sticky="ew", padx=4)
        ttk.Button(fc, text="文件夹…", command=self.pick_cn_folder).grid(row=3, column=2, padx=2)
        ttk.Button(fc, text="zip…", command=self.pick_cn_zip).grid(row=3, column=3, padx=2)
        ttk.Label(fc, text="arrows.conf（可选）").grid(row=4, column=0, sticky="w", padx=6, pady=4)
        ttk.Entry(fc, textvariable=self.v_cn_arrows).grid(row=4, column=1, sticky="ew", padx=4)
        ttk.Button(fc, text="浏览…", command=self.pick_cn_arrows).grid(row=4, column=2, padx=2)
        ttk.Label(fc, text="固件只从你自己的原厂包生成，不随软件分发；版本不符或 MD5 不对会拒绝。\n" + cn.MATCH_ADVICE,
                  foreground="#777", wraplength=700, justify="left").grid(row=5, column=0, columnspan=4, sticky="w", padx=6)

        f5 = ttk.Frame(outer)
        f5.grid(row=5, column=0, sticky="ew", **pad)
        f5.columnconfigure(0, weight=1)
        ttk.Label(f5, textvariable=self.v_summary, foreground="#225").grid(row=0, column=0, sticky="w")
        self.b_write = ttk.Button(f5, text="写入", command=self.write)
        self.b_write.grid(row=0, column=3, padx=4)
        self.cb_patch = ttk.Checkbutton(f5, text="只写有变化的文件", variable=self.v_patch)
        self.cb_patch.grid(row=0, column=1, padx=4)
        self.b_patch = ttk.Button(f5, text="补丁文件夹…", command=self.pick_patch)
        self.b_patch.grid(row=0, column=2, padx=4)
        self.b_update = ttk.Button(f5, text="检查更新", command=self.on_update_click)
        self.b_update.grid(row=1, column=3, sticky="e", padx=4, pady=(6, 0))
        ttk.Label(f5, textvariable=self.v_update, foreground="#555", wraplength=650, justify="left").grid(
            row=1, column=0, columnspan=3, sticky="w", pady=(6, 0))

        lf = ttk.LabelFrame(outer, text="记录")
        lf.grid(row=6, column=0, sticky="nsew", **pad)
        outer.rowconfigure(6, weight=1)
        self.show_platform()
        self.txt = tk.Text(lf, height=9, wrap="word", state="disabled")
        sb = ttk.Scrollbar(lf, command=self.txt.yview)
        self.txt.configure(yscrollcommand=sb.set)
        self.txt.pack(side="left", fill="both", expand=True)
        sb.pack(side="right", fill="y")

    # ------------------------------------------------------------------ actions --
    def log(self, msg):
        self.logq.put(msg)

    def _pump_log(self):
        while True:
            try:
                msg = self.logq.get_nowait()
            except queue.Empty:
                break
            if isinstance(msg, tuple) and len(msg) == 3 and msg[0] == "update":
                self._update_event(msg[1], msg[2])
                continue
            if msg is _DONE:
                self.busy = False
                self.update_state()
                continue
            self.txt.configure(state="normal")
            self.txt.insert("end", msg + "\n")
            self.txt.see("end")
            self.txt.configure(state="disabled")
        if self.closing:
            return
        self.after(100, self._pump_log)

    # -------------------------------------------------------------------- updates --
    def _refresh_update_button(self):
        if not hasattr(self, "b_update"):
            return
        busy = self.busy or self.update_busy
        self.b_update.state(["disabled"] if busy else ["!disabled"])

    def on_update_click(self):
        if self.busy or self.update_busy:
            return
        if self.latest_release is not None:
            self.ask_update(self.latest_release)
        else:
            self.check_updates(auto=False)

    def check_updates(self, auto=False):
        """Ask GitHub Releases for the latest stable version, off the UI thread."""
        if self.busy or self.update_busy:
            return
        self.update_busy = True
        self._refresh_update_button()
        self.v_update.set("正在检查更新…（当前版本 %s）" % __version__)
        self.log("—— 检查更新：%s" % updater.REPOSITORY)

        def work():
            try:
                rel = updater.fetch_latest_release()
                newer = updater.is_newer(rel.version, __version__)
                self.logq.put(("update", "checked", (rel, newer, auto)))
            except updater.UpdateError as e:
                self.logq.put(("update", "error", (str(e), auto)))

        threading.Thread(target=work, daemon=True).start()

    def _update_event(self, action, payload):
        if action == "checked":
            rel, newer, auto = payload
            self.update_busy = False
            if newer:
                self.latest_release = rel
                self.log("发现新版本 v%s（当前 %s）：%s" % (rel.version, __version__, rel.html_url))
                if updater.is_source_checkout():
                    self.v_update.set("发现新版本 v%s。当前在源码目录中运行，不会覆盖源码；请 git pull，"
                                      "或用 --download-update DIR 获取发布包。" % rel.version)
                    self._refresh_update_button()
                    if not auto:
                        messagebox.showinfo(APP, "发现新版本 v%s。\n\n当前从源码目录运行，自动更新不会覆盖源码。\n"
                                            "请用 git pull，或运行 python stickmaker --download-update DIR 下载发布包。\n\n%s"
                                            % (rel.version, rel.html_url))
                    return
                self.v_update.set("发现新版本 v%s（当前 %s）" % (rel.version, __version__))
                self.b_update.configure(text="更新到 v%s" % rel.version)
                self._refresh_update_button()
                self.ask_update(rel)
                return
            self.latest_release = None
            self.v_update.set("已是最新版本 %s" % __version__)
            self.b_update.configure(text="检查更新")
            self.log("已是最新版本 %s。" % __version__)
            self._refresh_update_button()
            if not auto:
                messagebox.showinfo(APP, "当前已是最新版本 v%s。" % __version__)
            return
        if action == "error":
            msg, auto = payload
            self.update_busy = False
            self.v_update.set("检查更新失败（当前版本 %s，稍后可以再试）" % __version__)
            self.b_update.configure(text="检查更新")
            self.log("检查更新失败：%s" % msg)
            self._refresh_update_button()
            if not auto:
                messagebox.showwarning(APP, "检查更新失败：\n\n%s" % msg)
            return
        if action == "staged":
            staged = payload
            self.busy = False
            self.log("更新 v%s 已下载、解压并通过校验，正在退出以安装…" % staged.version)
            self.v_update.set("正在安装 v%s 并重启…" % staged.version)
            try:
                self.save_settings()
                updater.spawn_apply(staged, app_root=updater.APP_ROOT, product_root=settings.PRODUCT,
                                    python_exe=sys.executable, relaunch=True)
            except (OSError, updater.UpdateError) as e:
                self.log("安装更新失败：%s" % e)
                self.v_update.set("安装更新失败，仍在使用 %s" % __version__)
                self.latest_release = staged.release
                self.b_update.configure(text="重试更新 v%s" % staged.release.version)
                self._refresh_update_button()
                updater.discard_staged(staged)
                messagebox.showerror(APP, "安装更新失败：\n\n%s" % e)
                return
            self.update_idletasks()
            self.closing = True
            self.destroy()
            return
        if action == "failed":
            msg, rel = payload
            self.busy = False
            self.v_update.set("更新 v%s 失败，仍在使用 %s" % (rel.version, __version__))
            self.latest_release = rel
            self.b_update.configure(text="重试更新 v%s" % rel.version)
            self.log("更新失败：%s" % msg)
            self._refresh_update_button()
            messagebox.showerror(APP, "下载或校验更新失败：\n\n%s" % msg)

    def ask_update(self, rel):
        if self.busy or self.update_busy or self.latest_release is None:
            return
        if updater.is_source_checkout() or getattr(sys, "frozen", False):
            messagebox.showinfo(APP, "当前运行方式不能原地自动更新，请从发布页获取新版：\n%s" % rel.html_url)
            return
        notes = rel.notes.strip()
        if len(notes) > 700:
            notes = notes[:700].rstrip() + "…"
        msg = "发现新版本 v%s（当前 v%s）。\n\n%s\n\n现在下载、校验并安装吗？\n" \
              "制盘软件会自动重启，个人设置 settings.local.json 保留不动。" % (
                  rel.version, __version__, notes or "发布页：" + rel.html_url)
        if not messagebox.askyesno(APP, msg):
            self.v_update.set("发现新版本 v%s，尚未安装（当前 %s）" % (rel.version, __version__))
            return
        self.save_settings()
        self.busy = True
        self.update_state()
        self.v_update.set("正在下载并校验更新 v%s…" % rel.version)
        self.log("—— 下载并校验更新 v%s" % rel.version)

        def work():
            try:
                staged = updater.stage_update(rel, settings.PRODUCT, log=self.log)
                self.logq.put(("update", "staged", staged))
            except updater.UpdateError as e:
                self.logq.put(("update", "failed", (str(e), rel)))
            except OSError as e:
                self.logq.put(("update", "failed", (str(e), rel)))

        threading.Thread(target=work, daemon=True).start()

    def pick_source(self):
        d = filedialog.askdirectory(title="选择成品文件夹（bundle 或完整 U 盘内容）", initialdir=self.v_source.get() or None)
        if d:
            self.v_source.set(d)
            self.load_source()

    def pick_folder(self):
        d = filedialog.askdirectory(title="选择导出用的空文件夹")
        if d:
            self.v_folder.set(d)
            self.v_target_kind.set("folder")

    def show_platform(self):
        cn_on = self.v_platform.get() == "cn"
        for w in (self.f3, self.f4):
            w.grid_remove() if cn_on else w.grid()
        self.fcn.grid() if cn_on else self.fcn.grid_remove()
        self.update_state()

    def pick_cn_folder(self):
        d = filedialog.askdirectory(title="选择原厂固件文件夹（含 os.bin、svp.bin 等）")
        if d:
            self.v_cn_fw.set(d)

    def pick_cn_zip(self):
        f = filedialog.askopenfilename(title="选择原厂固件 zip", filetypes=[("zip", "*.zip"), ("全部", "*.*")])
        if f:
            self.v_cn_fw.set(f)

    def pick_cn_arrows(self):
        f = filedialog.askopenfilename(title="选择 arrows.conf", filetypes=[("arrows.conf", "*.conf"), ("全部", "*.*")])
        if f:
            self.v_cn_arrows.set(f)

    def cn_summary(self):
        """Cheap checks only: the real plan (MD5 of every image, the new svp.bin) is built on Write."""
        mode = self.v_cn_mode.get()
        fw = self.v_cn_fw.get().strip()
        if mode == "cn-install" and (self.source is None or not cn.bundle_has_cn(self.source.root)):
            return False, "成品里没有 CN 组件（cn/ 文件夹）。请用装了 Zig 的环境重新生成成品。"
        if mode != "cn-calibrate" and not (fw and os.path.exists(fw)):
            return False, "请选择原厂固件（含 svp.bin 等的文件夹或 zip）。"
        if self.v_cn_arrows.get().strip() and not os.path.isfile(self.v_cn_arrows.get().strip()):
            return False, "找不到 arrows.conf。"
        what = {"cn-install": "安装盘：写入前校验原厂 MD5 并生成新 svp.bin（约 1 分钟，约 340 MB）",
                "cn-restore": "还原盘：原样复制原厂固件（约 340 MB）",
                "cn-calibrate": "箭头校准盘（几 KB，不刷机）"}[mode]
        return True, what

    def pick_pairing(self):
        f = filedialog.askopenfilename(title="选择 HiCar 配对记录 hichain.dat", filetypes=[("hichain.dat", "*.dat"), ("全部", "*.*")])
        if f:
            self.v_pair.set(f)

    def load_source(self):
        path = self.v_source.get().strip()
        self.source = None
        if not path:
            self.v_source_info.set("请选择成品文件夹：tools/build_bundle.sh 生成的 out/bundle-*，或一份完整的 U 盘内容。")
        else:
            try:
                self.source = core.Source(path, self.features)
                self.v_source_info.set(self.source.describe())
            except core.StickError as e:
                self.v_source_info.set(str(e))
        self.update_state()

    def refresh_drives(self):
        try:
            self.drive_list = drives.list_drives(include_fixed=self.v_allfixed.get())
        except Exception as e:  # noqa: BLE001 - shown to the user
            self.drive_list = []
            self.log("读取磁盘列表失败：%s" % e)
        titles = []
        for d in self.drive_list:
            p = d.problem()
            titles.append(d.title() + ("  × " + p if p else ""))
        self.cb_drive["values"] = titles
        ok = [i for i, d in enumerate(self.drive_list) if not d.problem()]
        if ok and (self.v_drive.get() not in titles):
            self.cb_drive.current(ok[0])
        elif not titles:
            self.v_drive.set("")
        self.update_state()

    def selected_drive(self):
        t = self.v_drive.get()
        for d in self.drive_list:
            if t.startswith(d.title()):
                return d
        return None

    def _region_label(self, region):
        v = core.REGIONS.get(region) or core.REGIONS["au"]
        return "%s  (%s)" % (v["name"], region if region in core.REGIONS else "au")

    def _region_picked(self, _e=None):
        self.v_region.set(self.cb_region.get().rsplit("(", 1)[1].rstrip(")"))
        self._region_labels()
        self.update_state()

    def _steer_picked(self, _e=None):
        i = self.cb_steer.current()
        self.v_steering.set("" if i <= 0 else list(core.STEERINGS)[i - 1])
        self._region_labels()
        self.update_state()

    def _units_picked(self, _e=None):
        i = self.cb_units.current()
        self.v_units.set("" if i <= 0 else list(core.UNITS)[i - 1])
        self._region_labels()
        self.update_state()

    def _region_labels(self):
        reg = self.v_region.get() if self.v_region.get() in core.REGIONS else "au"
        st, un = core.region_defaults(reg)
        self.cb_steer.current(0 if not self.v_steering.get() else list(core.STEERINGS).index(self.v_steering.get()) + 1)
        self.cb_units.current(0 if not self.v_units.get() else list(core.UNITS).index(self.v_units.get()) + 1)
        st, un = self.v_steering.get() or st, self.v_units.get() or un
        self.lb_region.configure(text="%s · %s通行 · %s。地区决定 CarLife / HiCar 的掉头和环岛方向、距离单位和仪表速度单位；"
                                      "CarPlay 和 Android Auto 的方向由手机给出。英国、爱尔兰选「英国」（右舵）。" % (
                                          core.STEERINGS[st].split("（")[0], "左" if core.traffic_side(st) == "left" else "右",
                                          core.UNITS[un]))

    def options(self):
        return core.Options(mode=self.v_mode.get(),
                            features=[k for k, v in self.v_feat.items() if v.get()],
                            gps=self.v_gps.get(), bt_address=self.v_bt.get(), pairing_file=self.v_pair.get(),
                            region=self.v_region.get(), steering=self.v_steering.get(), units=self.v_units.get())

    def update_state(self):
        if not hasattr(self, "b_write"):
            return
        self._refresh_update_button()
        d = self.selected_drive()
        can_patch = (self.v_platform.get() == "au" and self.v_target_kind.get() == "drive"
                     and d is not None and not d.problem() and not self.busy)
        for w in (self.cb_patch, self.b_patch):
            w.state(["!disabled"] if can_patch else ["disabled"])
        if self.v_platform.get() == "cn":
            target_ok = (self.selected_drive() is not None and not self.selected_drive().problem()) \
                if self.v_target_kind.get() == "drive" else bool(self.v_folder.get().strip())
            can, summary = self.cn_summary()
            if not target_ok:
                summary += "\n请选择可写入的 FAT32 U 盘或导出文件夹。"
            self.v_summary.set(summary)
            self.b_write.state(["!disabled"] if can and target_ok and not self.busy else ["disabled"])
            return
        mode = self.v_mode.get()
        for ft in self.features["features"]:
            cb, lb, fid = self.cb_feat[ft["id"]], self.lb_feat[ft["id"]], ft["id"]
            why = ""
            if self.source is None:
                why = "（先选成品）"
            elif not self.source.available(ft):
                why = "（成品中没有）"
            elif "modes" in ft and mode not in ft["modes"]:
                why = "（此安装方式不可用）"
            if ft.get("required"):
                self.v_feat[fid].set(True)
                cb.state(["disabled"])
            elif why:
                cb.state(["disabled"])
                # Untick only what this source or mode cannot do; before a source is read keep the choice.
                if self.source is not None and self.v_feat[fid].get():
                    self.v_feat[fid].set(False)
            else:
                cb.state(["!disabled"])
            lb.configure(text=ft["desc"] + (" " + why if why and not ft.get("required") else ""))
        hc = self.v_feat["hicar"].get() and mode in ("auto-install", "menu")
        for w in (self.e_bt, self.e_pair, self.b_pair):
            w.state(["!disabled"] if hc else ["disabled"])
        self.cb_gps.state(["!disabled"] if self.v_feat["diagnostics"].get() else ["disabled"])

        target_ok = (self.selected_drive() is not None and not self.selected_drive().problem()) \
            if self.v_target_kind.get() == "drive" else bool(self.v_folder.get().strip())
        summary = ""
        can = False
        if self.source is not None:
            try:
                plan = core.make_plan(self.source, self.options())
                summary = "将写入 %d 个文件，%.1f MB · 版本 %s" % (len(plan.files), plan.total_size() / 1e6, plan.version)
                if self.v_patch.get() and can_patch:
                    summary = "只写其中有变化的文件 · 版本 %s" % plan.version
                if plan.notes:
                    summary += "\n" + "\n".join("注意：" + n for n in plan.notes)
                can = target_ok
            except core.StickError as e:
                summary = str(e)
        if not target_ok:
            summary += ("\n" if summary else "") + "请选择可写入的 FAT32 U 盘或导出文件夹。"
        self.v_summary.set(summary)
        self.b_write.state(["!disabled"] if can and not self.busy else ["disabled"])

    def save_settings(self):
        self.cfg.update({
            "source": self.v_source.get().strip(), "target_kind": self.v_target_kind.get(),
            "folder": self.v_folder.get().strip(), "mode": self.v_mode.get(),
            "features": [k for k, v in self.v_feat.items() if v.get()], "gps": self.v_gps.get(),
            "bt_address": self.v_bt.get().strip(), "pairing_file": self.v_pair.get().strip(),
            "region": self.v_region.get(), "steering": self.v_steering.get(), "units": self.v_units.get(),
            "platform": self.v_platform.get(), "cn_mode": self.v_cn_mode.get(),
            "cn_firmware": self.v_cn_fw.get().strip(), "cn_arrows": self.v_cn_arrows.get().strip(),
        })
        settings.save(self.cfg)

    def write_cn(self):
        mode = self.v_cn_mode.get()
        if self.v_target_kind.get() == "drive":
            d = self.selected_drive()
            target, stick = d.root, True
            where = "%s（%s）" % (d.root, d.label or "无卷标")
        else:
            target, stick = self.v_folder.get().strip(), False
            where = target
        name = {"cn-install": "CN 安装盘", "cn-restore": "CN 还原盘", "cn-calibrate": "CN 箭头校准盘"}[mode]
        msg = "写入%s到 %s？\n\nU 盘上原有的程序和固件文件会移到 %s* 文件夹（不删除）。" % (name, where, core.OLD_PREFIX)
        if mode != "cn-calibrate":
            msg += "\n\n" + cn.MATCH_ADVICE
        if mode == "cn-install":
            msg += "\n\n这个版本没有在 CN 车上验证过。刷机有风险，请先确认手里有可用的原厂固件和还原盘。"
        if not messagebox.askyesno(APP, msg):
            return
        self.save_settings()
        self.busy = True
        self.update_state()
        self.log("—— 开始制作%s" % name)
        src = self.source.root if self.source is not None else ""
        fw, arrows = self.v_cn_fw.get().strip(), self.v_cn_arrows.get().strip()

        def work():
            plan = None
            try:
                plan = cn.make_cn_plan(src, mode, fw, arrows, log=self.log)
                for n in plan.notes:
                    self.log("注意：" + n)
                bad = core.write_plan(plan, target, log=self.log, stick=stick)
                self.log("完成：没有问题，可以安全弹出。" if not bad else "完成，但有 %d 个校验问题，请重新写入。" % bad)
                if not stick:
                    self.log("把导出文件夹里的全部内容拷到 FAT32 U 盘根目录即可。")
            except core.StickError as e:
                self.log("失败：%s" % e)
            except OSError as e:
                self.log("写入出错：%s" % e)
            finally:
                if plan is not None:
                    plan.cleanup()
                self.log(_DONE)
        threading.Thread(target=work, daemon=True).start()

    def write(self):
        if self.v_platform.get() == "cn":
            self.write_cn()
            return
        try:
            plan = core.make_plan(self.source, self.options())
        except core.StickError as e:
            messagebox.showerror(APP, str(e))
            return
        if self.v_target_kind.get() == "drive" and self.v_patch.get():
            self.save_settings()
            self.write_patch(patch.from_plan(plan))
            return
        if self.v_target_kind.get() == "drive":
            d = self.selected_drive()
            target, stick = d.root, True
            msg = ("写入 %s（%s）？\n\n版本 %s\n功能：%s\n\nU 盘上原有的程序文件会移到 %s* 文件夹（不删除），"
                   "录制记录和 HiCar 配对记录保留原处。" % (d.root, d.label or "无卷标", plan.version,
                                                     "、".join(self.features["by_id"][i]["name"] for i in plan.features),
                                                     core.OLD_PREFIX))
        else:
            target, stick = self.v_folder.get().strip(), False
            msg = "导出到 %s？\n\n版本 %s" % (target, plan.version)
        if not messagebox.askyesno(APP, msg):
            return
        self.save_settings()
        self.busy = True
        self.update_state()
        self.log("—— 开始写入 %s" % target)

        def job():
            bad = core.write_plan(plan, target, log=self.log, stick=stick)
            self.log(_done_text(bad))
            if not stick:
                self.log("把导出文件夹里的全部内容（含两个 .up 文件）拷到 FAT32 U 盘根目录即可。")
        self._run(job)

    def pick_patch(self):
        folder = filedialog.askdirectory(title="选择小补丁文件夹（里面有 %s）" % core.MANIFEST)
        if not folder:
            return
        try:
            self.write_patch(patch.from_folder(folder))
        except core.StickError as e:
            messagebox.showerror(APP, str(e))

    def write_patch(self, pt):
        d = self.selected_drive()
        try:
            changed = patch.check(pt, d.root)
        except (core.StickError, OSError) as e:
            messagebox.showerror(APP, "不能写小补丁。\n\n%s" % e)
            return
        if not changed:
            messagebox.showinfo(APP, "盘上已经是 %s，不用写。" % pt.version)
            return
        if not messagebox.askyesno(APP, "更新 %s（%s）上的 %d 个文件？\n\n版本 %s\n%s\n\n旧文件会先备份到盘上的 %s* 文件夹。" % (
                d.root, d.label or "无卷标", len(changed), pt.version,
                "\n".join(changed[:12]) + ("\n…" if len(changed) > 12 else ""), core.OLD_PREFIX)):
            return
        self.busy = True
        self.update_state()
        self.log("—— 开始写小补丁 %s" % d.root)
        self._run(lambda: self.log(_done_text(patch.write(pt, d.root, log=self.log))))

    def _run(self, job):
        def work():
            try:
                job()
            except core.StickError as e:
                self.log("失败：%s" % e)
            except OSError as e:
                self.log("写入出错：%s" % e)
            finally:
                self.log(_DONE)
        threading.Thread(target=work, daemon=True).start()


_DONE = object()


def _done_text(bad):
    return "完成：没有问题，可以安全弹出后插到车上。" if not bad else "完成，但有 %d 个校验问题，请重新写入。" % bad


def main():
    if sys.platform == "win32":
        try:                                   # sharp text on high-DPI screens
            import ctypes
            ctypes.windll.shcore.SetProcessDpiAwareness(1)
        except Exception:  # noqa: BLE001
            pass
    App().mainloop()
