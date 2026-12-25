# Mazda Connect Nexus：CarPlay / Android Auto / HiCar 导航上原厂 HUD

将 CarPlay 和 Android Auto 导航信息显示在受支持马自达车型的原厂 HUD 上。面向 CMU150 74.00.324A 固件，HiCar 为可选功能；欧版和北美版仅经模拟器验证。

Show CarPlay and Android Auto directions on the factory Mazda HUD. Targets CMU150 firmware 74.00.324A, with optional HiCar; EU and North American builds are emulator-tested only.

## English overview

**Mazda Connect Nexus** is an unofficial community modification that brings smartphone navigation to the
factory head-up display (HUD) of supported Mazda vehicles. It targets the **CMU150** infotainment unit on
firmware **74.00.324A**, with packages for Australia/New Zealand (`ADR 4A N`), Europe (`EU`), and North
America (`NA`). The installer rejects other firmware versions.

The project shows turn arrows, distances, street names, lane guidance, and speed-limit information on the
original HUD for CarPlay and Android Auto. Optional features add Huawei HiCar projection with HUD navigation
and a circular gauge page overlaid on the center display. Features can be enabled individually when preparing
the USB drive with **StickMaker**, a Python desktop application with both a graphical interface and a command
line.

**Installation and safety.** Use StickMaker to write a FAT32 USB drive, insert it into the car while the engine
is running, and follow the countdown or on-screen menu. Before changing anything, the installer performs a
read-only compatibility check. It records every change it makes, so uninstalling reverts only this package and
leaves other modifications intact. Select the region and steering side when creating the stick; the on-unit
check compares them with the vehicle. The EU and NA packages have completed installation, verification, and
uninstall in an emulator with their respective OEM firmware, but have not yet been tested on a real vehicle.

**Chinese-market head units.** The `cn/` directory is a separate, experimental implementation for the Desay SV
G5 (Yuelian G5) head unit. Its CarLife HUD supports firmware `KD5J-31-042.1` and `KD5T-31-042.1`; these images
must never be mixed. Choose by firmware version, part number, and Bose versus non-Bose amplifier, not by
vehicle model. It has not been verified on a real car, and only CarLife currently supports StickMaker
installation; CarPlay and HiCar support there remain experimental.

**Getting started.** Download `cphud-bundle-<version>.zip` from
[GitHub Releases](https://github.com/kkraymei/mazda-connect-nexus/releases), then follow the
[StickMaker guide](docs/stickmaker.md) (in Chinese). StickMaker checks this repository for updates
automatically and can download, verify with SHA-256, and install new versions of both the desktop app and the
product bundle. StickMaker keeps personal settings locally; the head unit's Bluetooth address and optional
pairing data are used only for the stick you create and are never uploaded to this repository. Build
instructions and technical notes are under [docs/](docs/) and in the Chinese sections below.

Mazda Connect Nexus is free software under the GNU Affero General Public License v3.0 (see [LICENSE](LICENSE)).
It is an independent community project, not affiliated with or endorsed by Mazda Motor Corporation. Use at your
own risk.

把手机导航的转向箭头、距离、路名和限速显示到马自达原厂抬头显示（HUD）上，并可选装 HiCar 投屏和仪表盘页面。
目标车机：CMU150，固件 74.00.324A，澳洲版（ADR 4A N）、欧版（EU）、北美版（NA）三个升级包。其他固件版本安装时会被拒绝。
制盘时选地区和左右舵（右舵靠左行驶、左舵靠右行驶），见 [docs/stickmaker.md](docs/stickmaker.md#地区与左右舵)；
欧版和北美版在模拟器里按各自的原厂固件跑通了安装、检查和卸载，**还没有上过实车**。
国产悦联 G5 的 CarLife HUD 支持 `KD5J-31-042.1` 和 `KD5T-31-042.1` 两份固件，**不可混刷**；按车机版本、零件号和是否 Bose 选，不要按车型选。目前**无实车验证**，只有 CarLife 支持制盘安装，CarPlay/HiCar 仍为实验程序，见 [cn/README.md](cn/README.md)。

> **免责声明 / Disclaimer.** 这是非官方的社区改装，与马自达公司没有任何关系。“Mazda” 仅用于说明运行硬件。
> 风险自负，可能影响车辆保修，作者不提供任何担保（见 [LICENSE](LICENSE)）。
> This is an unofficial, community-developed modification, not affiliated with or endorsed by Mazda Motor
> Corporation. Use at your own risk; there is no warranty of any kind (see [LICENSE](LICENSE)).

## 功能（制作 U 盘时可单独开关）

| 功能 | 说明 |
|---|---|
| CarPlay HUD（核心） | iPhone CarPlay 的转向箭头、距离、路名上 HUD |
| 限速标志 | 从原厂导航取限速值；HUD 不在投屏与原厂导航之间闪烁（需导航 SD 卡） |
| Android Auto HUD | Google 地图、Waze 的转向、距离、车道上 HUD |
| CarPlay 车道（iAP2） | 从 iPhone 的 iAP2 数据取车道信息 |
| 华为 HiCar | 常驻 HiCar 投屏、主页按钮、导航上 HUD；含 CarLife 试验 |
| 仪表盘页面 | 中控屏叠加圆环仪表（转速、车速、G 力、油耗） |

安装只改补丁需要的几处配置并逐项记录，卸载按记录撤销，其他改装的改动保留；安装前的只读检查不通过就什么都不改。
详细改动见 [au/README.md](au/README.md)。

## 快速开始

1. **拿到成品包**：从 GitHub Releases 下载 `cphud-bundle-<版本>.zip` 并解压；或自己编译（见下）。
2. **制作 U 盘**：准备一个 FAT32 格式的 U 盘，双击 `stickmaker/StickMaker.cmd`（需要 [Python 3.8+](https://www.python.org/downloads/)），
   选成品包 → 选 U 盘 → 勾选功能 → 写入。说明见 [docs/stickmaker.md](docs/stickmaker.md)。
3. **上车**：发动机运转时插入 U 盘。默认的「自动安装」会倒计时 20 秒（拔盘即取消），安装后车机自动重启一次；之后再插只做只读检查。
4. **卸载**：用制盘软件做一张「自动卸载」盘插上即可。

制盘软件会向本仓库的 [GitHub Releases](https://github.com/kkraymei/mazda-connect-nexus/releases) 自动检查更新，
确认后下载新版制盘软件和成品包、校验 SHA-256 并自动重启；个人设置保留在本机。详见
[docs/stickmaker.md 的「自动更新」](docs/stickmaker.md#自动更新github-releases)。

## 从源码编译

WSL 或 Linux，需要 [m3-toolchain](https://github.com/lmagder/m3-toolchain)（ARM 交叉编译器）、node 和 python3。
所用版本固定在 [`mazda/m3-toolchain.commit`](mazda/m3-toolchain.commit)，不随本仓库分发：

```bash
git clone https://github.com/lmagder/m3-toolchain ~/m3-toolchain
git -C ~/m3-toolchain checkout "$(tr -d '[:space:]' < mazda/m3-toolchain.commit)"
M3TOOLCHAIN=~/m3-toolchain sh tools/build_bundle.sh
# → out/bundle-<版本>/，在制盘软件里选它
```

补丁库的编译细节和新增补丁目标见 [docs/build.md](docs/build.md)；整体设计见 [docs/unified.md](docs/unified.md)。

## 目录

| 路径 | 内容 |
|---|---|
| `stickmaker/` | U 盘制作软件：图形界面 + 命令行，功能清单在 `features.json` |
| `tools/build_bundle.sh` | 一次编译全部组件并生成成品包 |
| `mazda/` | 车机补丁（每个 OEM 库一个 `LD_PRELOAD` 补丁）源码与 Makefile |
| `au/usb/` | U 盘上运行的脚本（菜单、安装、卸载、只读检查、HiCar 守护、仪表启动） |
| `au/hicar/`、`au/carlife/`、`au/common/` | HiCar / CarLife 程序与共用的 HUD 输出 |
| `au/ui/` | 仪表盘页面 |
| `install/` | iAP2 补丁的安装与卸载脚本 |
| `cn/` | 国产悦联 G5：HUD 输出、CarLife 钩子、校准工具（实验） |

## 许可与致谢

GNU Affero General Public License v3.0，见 [LICENSE](LICENSE)。基于
[KidMixer/mazda-carplay-hud](https://github.com/KidMixer/mazda-carplay-hud)、
[ilshyma/mazda-carplay-hud](https://github.com/ilshyma/mazda-carplay-hud)、
[VitaliyKurokhtin/oem-aa-mod](https://github.com/VitaliyKurokhtin/oem-aa-mod)（原 README 存于
[docs/upstream-oem-aa-mod.md](docs/upstream-oem-aa-mod.md)），部分代码来自
[Trevelopment/headunit](https://github.com/Trevelopment/headunit)，见 [NOTICE.md](NOTICE.md)。
第三方库：mbedtls（Apache-2.0）、vo-aacenc（Apache-2.0，`au/hicar/aacenc/NOTICE`）。
