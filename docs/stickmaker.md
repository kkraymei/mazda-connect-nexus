# U 盘制作软件（stickmaker）

把成品包里你需要的功能写到 FAT32 U 盘上，生成车机能识别的触发文件，并逐个文件读回校验。

## 运行

- **Windows**：双击 `stickmaker/StickMaker.cmd`。需要 Python 3.8 或更新版本（python.org 安装包默认带 Tk 界面库）。
- **macOS / Linux**：`python3 stickmaker`（Linux 需要系统的 `python3-tk` 包）。macOS 上 U 盘是 `/Volumes/<卷标>`，如 `--target /Volumes/KINGSTON`；Anaconda 的 Python 自带 Tk。
- **命令行**（任何系统）：

  ```bash
  python stickmaker --list --source out/bundle-1.0.0            # 看成品里有哪些功能、电脑上有哪些 U 盘
  python stickmaker --source out/bundle-1.0.0 --target K: --features speedlimit,androidauto,iap2
  python stickmaker --source out/bundle-1.0.0 --folder D:/stick-copy --features all
  python stickmaker --source out/bundle-1.0.0 --target K: --region na                 # 北美（左舵，英制）
  python stickmaker --source out/bundle-1.0.0 --target K: --region eu --steering rhd  # 右舵的欧版车
  python stickmaker --verify K:                                       # 只校验一张已写好的 U 盘
  python stickmaker --source out/bundle-1.0.0 --features all --patch --target K: --check   # 小补丁，见下
  ```

## 自动更新（GitHub Releases）

更新来源固定为 <https://github.com/kkraymei/mazda-connect-nexus> 的正式 Releases。制盘软件窗口启动后会在后台自动检查一次；
底部显示当前版本 `1.0.0`，发现更新后按钮变成「更新到 vX.Y.Z」，确认后自动下载、校验、安装并重启。

- 只接受 `vX.Y.Z` 标签的正式版，草稿和预发布版不参与。一次更新包含两件公开发布的成品：
  `cphud-stickmaker-X.Y.Z.zip`（制盘软件）和 `cphud-bundle-X.Y.Z.zip`（车机成品包），以及 `SHA256SUMS`。
- 下载后逐个核对 `SHA256SUMS`（GitHub 返回了资产摘要时也一并核对），再检查压缩包路径、新版程序自报的版本和成品包里的 `bundle.json` 全部文件哈希；
  任何一项不符都会放弃，不改现有文件。
- 新成品包安装到软件旁边的 `out/bundle-X.Y.Z/`，下次制盘默认选它；已有同名文件夹会改名备份为 `*-old-<时间>`。
- 新版程序由独立的小助手在原窗口退出后替换：旧程序备份为 `stickmaker-old-<旧版本>-<时间>/`，失败会恢复旧程序并撤回新成品包；
  成功后自动重新打开新版。下载暂存和安装日志在隐藏文件夹 `.nexus-update-*`，重启确认无误后可删除。
- **个人数据只在本地**：`stickmaker/settings.local.json`（含车机蓝牙地址、上次的选择）、`hichain.dat` 配对记录、录制日志都不在发布包里，
  也不会被上传；更新时 `settings.local.json` 原样带到新版程序，只把成品来源改到刚安装的成品包。
- 从源码目录（含 `au/VERSION` 和 `tools/build_bundle.sh` 的 git 检出）运行时不会覆盖源码，只提示新版本；开发者用 `git pull`，
  或用 `--download-update DIR` 获取并校验发布包。PyInstaller 之类的单文件打包也不原地替换，请从 Releases 手动下载。

命令行：

```bash
python stickmaker --version                         # Mazda Connect Nexus stickmaker 1.0.0
python stickmaker --check-update                    # 只检查并报告，不下载
python stickmaker --update --yes                    # 发布包：下载、校验，本命令退出后安装（装在别处的源码副本仍拒绝覆盖）
python stickmaker --download-update D:/nexus-update # 只下载两个 zip 到文件夹并校验，适合开发者或离线转存
```

检查、下载需要能访问 `api.github.com` 和 `github.com`；离线或 GitHub 限流时只在记录区提示，不影响制盘。
更新包不是代码签名程序，SHA-256 用于发现下载损坏或与发布清单不一致；信任根是这个 GitHub 仓库的 HTTPS 发布页。

## 界面上的四步

1. **成品来源**：`tools/build_bundle.sh` 生成的 `out/bundle-<版本>/`，或 Releases 下载解压的文件夹。
   一份完整的旧 U 盘内容（备份）也可以直接当来源。
   默认选 `out/` 里和当前版本（`au/VERSION`）一致的成品；名字带 `-old` 的和没建完的不会被选中。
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

## 地区与左右舵

澳洲版（`cmu150_ADR`）、欧版（`cmu150_EU`）和北美版（`cmu150_NA`）的 74.00.324A 固件里，补丁要改的文件
（`sm.conf`、`blmjciaapa.so`、`aap_service`、`svcjcinavi.so`、`svcjciusbmgr.so` 等）逐字节相同（2026-12-23 用三份升级包核对），
所以三个地区装同一套程序；地区只决定**本地化的几项**，制盘时在「功能开关」上方选：

| 地区 | 固件 | 默认驾驶位 | 通行 | 距离单位 |
|---|---|---|---|---|
| `au` 澳洲 / 新西兰（默认） | `cmu150_ADR` | 右舵 | 靠左 | m / km |
| `eu` 欧洲大陆 | `cmu150_EU` | 左舵 | 靠右 | m / km |
| `uk` 英国 / 爱尔兰 | `cmu150_EU` | 右舵 | 靠左 | yd / mi |
| `na` 北美 | `cmu150_NA` | 左舵 | 靠右 | ft / mi |

「驾驶位」可单独改（`--steering rhd|lhd`，通行侧随之变；极少数左右舵与通行侧不对应时用 `--traffic`），「单位」也可单独改（`--units`）。
这些设置写进 `cphud-au/region`、HiCar 的 `hicar.conf`（`traffic=`、`units=`）和仪表的 `cphud-gauge-trial/units`，影响：

- **CarLife / HiCar 的导航上 HUD**：掉头画在哪一侧、环岛按顺时针还是逆时针出口，以及无单位的米数怎么折成 ft / yd / mi。
  CarPlay 和 Android Auto 每个转向都带着通行侧和单位，不依赖这里。
- **仪表盘**：北美和英国显示 mph（速度条上限 110 / 160 / 200），其余 km/h。
- **车上的只读检查**：核对 U 盘地区与车机固件（`JCI_SW_FLAVOR`）、与车机出厂的 `LhdRhd` 是否一致；不一致只提示，不拒绝安装
  （英国车用欧版固件，出厂是左舵，U 盘选「英国」时属正常）。地区会记进车上的安装记录。
- 限速标志的数值和单位直接取自原厂导航，原厂显示什么 HUD 就显示什么。

没有 `region` 文件的旧盘按澳洲处理，行为和以前完全一样。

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
python stickmaker --source out/bundle-1.0.0 --mode cn-install --firmware D:/AXELA-KD5J-31-42.1.zip --target K:
python stickmaker --mode cn-restore --firmware D:/AXELA-KD5J-31-42.1.zip --target K:
python stickmaker --mode cn-calibrate --arrows my-arrows.conf --target K:
```

CN 盘不写 `.up` 触发文件。原厂固件只在本机读取，不进成品包。说明见 [cn/README.md](../cn/README.md)。

## 写盘时会做什么

- U 盘上旧的程序文件先**移到** `_cphud-old-<时间>/`（同一个盘里改名，不删除），这样没勾选的功能不会因为旧文件残留而被安装。
  `cphud-au/logs/`（检查和录制记录）、`cphud-au/hicar/state/`（配对记录）、仪表的 `trial.log` 留在原处。
  确认新盘没问题后，可以自己删掉 `_cphud-old-*`。
- 按勾选生成 `cphud-au/MD5SUMS`（安装器只认清单里的补丁）、`VERSION`、`auto_action`、HiCar 和 iAP2 各自的清单。
- `VERSION` 形如 `1.0.0+sl.aa.ip-1a2b3c4d`：项目版本、功能代号加内容哈希。功能或任何文件变了，版本号就变，车机才会重新安装；完全相同的盘再插不会重复安装。
- 生成两个 `.up` 触发文件（车机更新扫描程序据此启动 U 盘上的 `t`）。
- 最后写 `cphud-stick.json`（写了什么、各文件 SHA-256），并逐个读回比对。

## 小补丁：只写有变化的文件

盘已经由制盘软件做好，只改了几个文件时，不用整盘重写。界面上勾「只写有变化的文件」再点「写入」，或点「补丁文件夹…」；命令行：

```bash
python stickmaker --source out/bundle-1.0.0 --features all --patch --target K: --check   # 和所选成品比较，只列出要改的文件
python stickmaker --source out/bundle-1.0.0 --features all --patch --target K:           # 写入
python stickmaker --patch <补丁文件夹> --target K:                                            # 用补丁文件夹
```

- **补丁文件夹**：按 U 盘的目录结构放有变化的文件，加上新的 `cphud-stick.json`（列出更新后整张盘的文件），可以再放一份 `SHA256SUMS`。
- **写之前先检查**，有一项不符就拒绝，盘上不会改动：盘上的程序文件要和它自己的清单一致；补丁要正好补齐新清单里有变化的文件；`MD5SUMS` 要对得上；版本号必须变（否则车机不会重装）；盘上不能有安装失败的标记。
- 小补丁不删文件，也不碰日志和配对记录。去掉功能、换安装方式或 CN 盘，请完整制盘。
- 旧文件先备份到盘上的 `_cphud-old-<时间>/`，新文件全部写好并读回核对后才换上，`VERSION` 最后换。中途出错会恢复旧文件；如果盘被拔掉，请完整制盘。

## 功能清单 features.json

每个功能列出它在 U 盘上的文件（`files`）和补丁库（`shims`）。成品来源里缺文件的功能自动变为不可用；
`optional` 里的文件有就复制，缺了也不影响该功能可用；`modes` 限定能用的安装方式。新增功能时，只要在这里加一项、并让 `tools/build_bundle.sh` 把文件放进成品包。

## 以后的打包和跨平台

- 界面（`cphud_stick/gui.py`）、磁盘检测（`drives.py`）和制盘逻辑（`core.py`）分开；`core.py` 不依赖任何界面或系统接口。
- 想要免安装 Python 的单个 exe / app，可以用 PyInstaller：`pyinstaller --onefile --windowed --add-data "features.json;." __main__.py`（macOS 用 `:` 分隔）。
- macOS 和 Linux 的磁盘检测已有基础实现（`diskutil` / `/proc/mounts`），尚未在真机上测试。

## 弹窗样式

U 盘脚本自己的提示用仪表的 EVA 风格（`cphud-au/libdlgfont.so`，源码 `au/hicar/dlgskin.c`）。样式写在 U 盘的 `cphud-au/dialog_skin`：
`fc`（暗红，默认）、`fd`（白蓝）或 `off`（只换字体）。原厂自己的弹窗不变，车机上也不装任何东西；库自检不过或画图出错时用原版弹窗。
