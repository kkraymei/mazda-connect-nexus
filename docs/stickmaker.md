# U 盘制作软件（stickmaker）

把成品包里你需要的功能写到 FAT32 U 盘上，生成车机能识别的触发文件，并逐个文件读回校验。

## 运行

- **Windows**：双击 `stickmaker/StickMaker.cmd`。需要 Python 3.8 或更新版本（python.org 安装包默认带 Tk 界面库）。
- **macOS / Linux**：`python3 stickmaker`（Linux 需要系统的 `python3-tk` 包）。
- **命令行**（任何系统）：

  ```bash
  python stickmaker --list --source out/bundle-au-0.3.12            # 看成品里有哪些功能、电脑上有哪些 U 盘
  python stickmaker --source out/bundle-au-0.3.12 --target K: --features speedlimit,androidauto,iap2
  python stickmaker --source out/bundle-au-0.3.12 --folder D:/stick-copy --features all
  python stickmaker --verify K:                                       # 只校验一张已写好的 U 盘
  ```

## 界面上的四步

1. **成品来源**：`tools/build_bundle.sh` 生成的 `out/bundle-<版本>/`，或 Releases 下载解压的文件夹。
   一份完整的旧 U 盘内容（备份）也可以直接当来源。
2. **写到哪里**：
   - **U 盘**：只列出可移动磁盘；不是 FAT32、或是系统盘时不允许写（软件不会替你格式化）。
   - **文件夹**：导出到一个空文件夹，之后把里面的全部内容（包括两个 `.up` 文件）拷到 U 盘根目录。
3. **安装方式**：
   | 方式 | 插盘后 |
   |---|---|
   | 自动安装（推荐） | 倒计时 20 秒（拔盘取消）→ 安装 → 重启一次；以后再插只检查 |
   | 屏幕菜单 | 弹菜单，点「Check」或「Install」；不能带仪表盘 |
   | 只读检查 | 不放补丁，只检查能否安装，不改车机 |
   | 自动卸载 | 倒计时后卸载本补丁并重启一次（自动带上 iAP2 补丁的卸载） |
4. **功能开关**：成品里没有的功能显示为灰色。HiCar 下可填：
   - **车机蓝牙地址**：HiCar 经车机打电话需要它（格式 `AA:BB:CC:DD:EE:FF`）。只保存在本机的
     `stickmaker/settings.local.json`，不会进 git。
   - **配对记录**（可选）：已有的 `hichain.dat`，手机就不用重新输配对码。U 盘上已有的配对记录会自动保留。

## CN 版 悦联 G5（刷机盘，实验）

支持 `KD5J-31-042.1`（4AMP 功放固件）和 `KD5T-31-042.1`（Bose 功放固件），**不可混刷**。按车机当前软件版本、零件号（KD5J / KD5T-669C0）和是否 Bose 音响选，**不要按车型选**，有一项对不上就不要刷。目前**无实车验证**，只有 CarLife 支持制盘安装，CarPlay/HiCar 仍为实验程序。

界面顶部「车机」选 CN 版后，第 3、4 步换成 CN 的选项。G5 不运行 U 盘上的脚本，所以 CN 的 U 盘是**刷机盘**：

| 方式 | 内容 |
|---|---|
| 安装 | 你自己的原厂固件 + 改过的 `svp.bin`（只多 `/svp/cphud-cn/`、改 `func_startstop.sh` 一处）。写入前校验 7 个镜像的 MD5 和固件版本（只接受 `KD5J-31-042.1` 或 `KD5T-31-042.1`；是否适合这台车机要自己核对），已装过的固件会被拒绝 |
| 还原原厂 | 原厂固件原样复制 |
| 箭头校准盘 | 不刷机，只有 `cphud-cn/sweep.txt`（和可选的 `arrows.conf`）；已安装的车插上后重启即轮播箭头 |

命令行：

```bash
python stickmaker --source out/bundle-au-0.3.12 --mode cn-install --firmware D:/AXELA-KD5J-31-42.1.zip --target K:
python stickmaker --mode cn-restore --firmware D:/AXELA-KD5J-31-42.1.zip --target K:
python stickmaker --mode cn-calibrate --arrows my-arrows.conf --target K:
```

CN 盘不写 `.up` 触发文件。原厂固件只在本机读取，不进成品包。说明见 [cn/README.md](../cn/README.md)。

## 写盘时会做什么

- U 盘上旧的程序文件先**移到** `_cphud-old-<时间>/`（同一个盘里改名，不删除），这样没勾选的功能不会因为旧文件残留而被安装。
  `cphud-au/logs/`（检查和录制记录）、`cphud-au/hicar/state/`（配对记录）、仪表的 `trial.log` 留在原处。
  确认新盘没问题后，可以自己删掉 `_cphud-old-*`。
- 按勾选生成 `cphud-au/MD5SUMS`（安装器只认清单里的补丁）、`VERSION`、`auto_action`、HiCar 和 iAP2 各自的清单。
- `VERSION` 形如 `au-0.3.12+sl.aa.ip-1a2b3c4d`：功能代号加内容哈希。功能或任何文件变了，版本号就变，车机才会重新安装；完全相同的盘再插不会重复安装。
- 生成两个 `.up` 触发文件（车机更新扫描程序据此启动 U 盘上的 `t`）。
- 最后写 `cphud-stick.json`（写了什么、各文件 SHA-256），并逐个读回比对。

## 功能清单 features.json

每个功能列出它在 U 盘上的文件（`files`）和补丁库（`shims`）。成品来源里缺文件的功能自动变为不可用；
`modes` 限定能用的安装方式。新增功能时，只要在这里加一项、并让 `tools/build_bundle.sh` 把文件放进成品包。

## 以后的打包和跨平台

- 界面（`cphud_stick/gui.py`）、磁盘检测（`drives.py`）和制盘逻辑（`core.py`）分开；`core.py` 不依赖任何界面或系统接口。
- 想要免安装 Python 的单个 exe / app，可以用 PyInstaller：`pyinstaller --onefile --windowed --add-data "features.json;." __main__.py`（macOS 用 `:` 分隔）。
- macOS 和 Linux 的磁盘检测已有基础实现（`diskutil` / `/proc/mounts`），尚未在真机上测试。
