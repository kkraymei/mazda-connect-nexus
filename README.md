# Mazda Connect Nexus

**用 CarPlay 或 Android Auto 导航，在马自达原厂抬头显示（HUD）上看下一步转向、距离和推荐车道。**

See the next turn, distance and lane guidance from Apple CarPlay or Android Auto on your factory Mazda HUD.

**[下载 / Releases](https://github.com/kkraymei/mazda-connect-nexus/releases/latest)** · [兼容性](#兼容性) · [快速开始](#快速开始) · [仪表演示](#仪表演示) · [English](#english) · [Build](#build)

![示意图：250 米后右转进入 Harbour Rd，建议走右侧车道，原厂导航限速为 60。Illustration of a right turn, lane guidance and OEM speed limit.](docs/hud-example.svg)

*HUD 信息示意，实际布局和可显示的内容取决于仪表与导航应用。Illustration only. Layout and available guidance vary by cluster and app.*

## 兼容性

先确认车机型号、固件版本和原厂 HUD。**CMU150 仅面向 `74.00.324A`**，需要车机已支持相应的 CarPlay 或 Android Auto 投屏。

| 车机与地区 | 制盘预设 | 验证范围 |
| --- | --- | --- |
| CMU150 · 澳洲 / 新西兰 `ADR 4A N` | `au` · 右舵 · m / km | 主要开发平台，参考车辆为澳洲版 CX-9，已换装 2021 款仪表 |
| CMU150 · 欧洲 `EU` | `eu` · 左舵 · m / km，英国 / 爱尔兰用 `uk` · 右舵 · yd / mi | 仅在对应原厂固件的模拟器中验证安装、检查与卸载 |
| CMU150 · 北美 `NA` | `na` · 左舵 · ft / mi | 同样仅经模拟器验证，尚无实车验证 |
| 国产悦联 G5 · 德赛西威 | [独立实验方案](cn/README.md) | 仅 CarLife 可制盘安装，无实车验证 |

> **悦联 G5 需要单独刷写固件，请跳过下方 CMU150 安装步骤。** `KD5J-31-042.1` 与 `KD5T-31-042.1` 不可混刷，须逐项核对版本、零件号和 Bose / 非 Bose 功放。G5 目前实现了 CarLife 转向、距离和箭头校准，未提供路名或车道提示。CarPlay、HiCar 仍处于台架实验阶段。

## CMU150 功能

一张 U 盘可同时配置 CarPlay 和 Android Auto。手机导航结束后，原厂导航可重新接管 HUD。

| 功能 | 上车后能看到什么 | 使用条件 |
| --- | --- | --- |
| **Apple CarPlay** · 核心 | 转向箭头、剩余距离和路名。长直路上可显示当前道路，接近转弯时切回目标道路 | 取决于 iPhone 和地图应用提供的数据及 HUD 字库 |
| **CarPlay 车道引导** | 在多车道路口显示推荐车道 | 勾选 iAP2 补丁，U 盘会保留少量有容量上限的记录 |
| **Android Auto** | Google 地图、Waze 的转向、距离、路名及可用的车道提示，保留原厂媒体、触摸与音频设置 | 车道依赖手机和车机协商的协议版本 |
| **原厂限速标志** | 手机导航时保留马自达地图的限速值和单位，减少两套导航争用 HUD 造成的闪烁 | 需要原厂导航 SD 卡，缺卡时跳过限速模块 |
| **华为 HiCar** · 可选 | 有线投屏、主页入口、旋钮和音乐 / 导航快捷键，媒体、语音与导航提示分开处理 | [HiCar 导航上 HUD](au/hicar/nav-hud.conf) 和随附的 [CarLife 探针](au/carlife/README.md) 仍属实验功能 |
| **中控仪表** · 可选 | RXFC 红琥珀 / RXFD 白蓝双表盘，显示转速、车速、挡位、G 值及最近 30 秒的转速和油耗曲线 | 只读车辆信号，使用期间保持插盘。拔盘或重启后恢复原厂页面 |

[地区与左右舵](docs/stickmaker.md#地区与左右舵)可单独调整，影响 HiCar / CarLife 的环岛出口、掉头方向和距离单位，以及仪表的 km/h 或 mph 显示。开发者还可查阅 [C3 / MdPilot 限速同步](docs/unified.md)，该实验选项默认关闭。

## 仪表演示

**电脑上就能试。** 下载并解压 [源码 ZIP](https://github.com/kkraymei/mazda-connect-nexus/archive/refs/heads/main.zip)，用浏览器打开 [`au/ui/design/analog.html`](au/ui/design/analog.html) 即可看到模拟数据。按 **Enter** 进入设置或修改选项，**M / N** 移动选择，**← / →** 翻页，**Esc** 返回。

在车上，等到 **Gauge ready** 出现，再用旋钮打开 **应用 → 油耗监视器**。制盘时可选「只读检查」并勾选「仪表盘页面」，无需安装 HUD 补丁。仪表也支持「自动安装」模式，与「屏幕菜单」不兼容。请在停车时调整设置。[仪表使用说明](au/ui/trial/README.md)

## 快速开始

1. **下载两个同版本的压缩包**。在 [Releases](https://github.com/kkraymei/mazda-connect-nexus/releases/latest) 的 Assets 中下载并解压 `cphud-stickmaker-<版本>.zip`（电脑制盘工具）和 `cphud-bundle-<版本>.zip`（车机成品包）。已有 StickMaker 的用户可直接在工具内检查更新。
2. **先制作检查盘**。准备 FAT32 U 盘和带 Tk 的 [Python 3.8+](https://www.python.org/downloads/)。Windows 双击 `stickmaker/StickMaker.cmd`，macOS / Linux 在解压目录运行 `python3 stickmaker`。选择 `bundle-<版本>` 文件夹、U 盘、地区和驾驶位，选「只读检查」后写入。macOS / Linux 的磁盘检测尚未实机验证。
3. **检查车机**。停车并保持发动机运转，插盘查看结果。地区或左右舵不匹配只会提示，请核对后再继续。不要与其他 HUD 补丁叠装。
4. **选择功能并重新制盘**。可选「屏幕菜单」或「自动安装」。自动安装有 20 秒倒计时，期间拔盘可取消。**安装开始后不要拔盘或熄火**。车机会重启一次，同一张自动安装盘再次插入时只做检查。首次测试 CarPlay 建议重新配对，用有线连接和 Apple 地图验证。
5. **需要撤销时**，制作「自动卸载」盘。安装器按记录撤销本项目的改动，保留其他改装。详见[车机改动与卸载说明](au/README.md)。

**[StickMaker](docs/stickmaker.md)** 提供图形界面和命令行，支持导出到文件夹、逐文件读回校验、只写变化文件和失败回退。确认更新后，工具会下载制盘程序和成品包并核对 SHA-256。个人设置、车机蓝牙地址和配对资料不会上传到 GitHub。

## English

**Mazda Connect Nexus** brings turn-by-turn directions to the factory head-up display on **CMU150 firmware 74.00.324A**. Your unit needs a factory HUD and support for the phone projection system you use. Australia / New Zealand (`ADR 4A N`) is the main development target. **EU and NA installation, checks and removal have only been tested in an emulator.**

- **CarPlay** shows the turn, distance and street name. On long stretches, the HUD can show your current road until the next turn approaches. Enable the optional iAP2 module for lane guidance.
- **Android Auto** adds Google Maps and Waze guidance, including lanes when available, while keeping Mazda’s media, touch and audio settings. Both phone platforms can share the **factory speed-limit sign** with a Mazda navigation SD card. The stock navigation system resumes control when phone guidance ends.
- **Wired Huawei HiCar** adds a home-screen shortcut, commander controls and separate audio handling for music, navigation and voice prompts. HiCar HUD output and the bundled CarLife probe are experimental.
- **USB gauges** temporarily overlay the Fuel Economy Monitor with speed, RPM, gear, G-force and 30-second trends. Try both designs offline by opening [`analog.html`](au/ui/design/analog.html) from the extracted source tree. Press **Enter** for settings, **M / N** to select, **← / →** to change pages and **Esc** to return.

**CMU150 setup** · Extract both `cphud-stickmaker-<version>.zip` and `cphud-bundle-<version>.zip` from the [same release](https://github.com/kkraymei/mazda-connect-nexus/releases/latest). With Python 3.8+ and Tk, run `stickmaker/StickMaker.cmd` on Windows or `python3 stickmaker` on macOS / Linux. Select the bundle folder, FAT32 drive, region and steering side. Start with **只读检查** (check only). Review warnings before proceeding. Avoid combining HUD patches.

While parked with the engine running, use **自动安装** (auto-install) or **屏幕菜单** (menu). You can cancel during the 20-second auto-install countdown. Once installation starts, keep the USB drive connected and the engine running through the reboot. **自动卸载** (auto-uninstall) reverses the recorded changes. [StickMaker](docs/stickmaker.md) verifies writes, supports incremental updates and checks release downloads against SHA-256. Settings and pairing data stay local.

**Desay SV G5** is a [separate experimental platform](cn/README.md) with no in-car validation. Only CarLife turns and distances are installable. Never mix `KD5J-31-042.1` and `KD5T-31-042.1`. Match firmware, part number and amplifier before flashing.

## Build

在公开仓库根目录使用 WSL 或 Linux，需 Node.js、Python 3 和固定版本的 [m3-toolchain](https://github.com/lmagder/m3-toolchain)。

From the public repository root on WSL or Linux, use Node.js, Python 3 and the pinned ARM toolchain.

```bash
git clone https://github.com/lmagder/m3-toolchain ~/m3-toolchain
git -C ~/m3-toolchain checkout "$(tr -d '[:space:]' < mazda/m3-toolchain.commit)"
python3 -m unittest discover -s stickmaker/tests
M3TOOLCHAIN=~/m3-toolchain sh tools/build_bundle.sh
```

输出目录 / Output · `out/bundle-<version>/` · [编译说明 / Build guide](docs/build.md) · [HUD 数据流 / Architecture](docs/unified.md) · [功能清单 / Feature manifest](stickmaker/features.json)

<details>
<summary>源码目录 / Source map</summary>

| 路径 | 内容 |
| --- | --- |
| [stickmaker/](stickmaker/) · [tools/build_bundle.sh](tools/build_bundle.sh) | 制盘软件与成品包构建脚本 |
| [mazda/](mazda/) · [install/](install/) | CMU150 补丁、Makefile 与 iAP2 安装脚本 |
| [au/usb/](au/usb/) | 检查、安装、卸载与启动脚本 |
| [au/hicar/](au/hicar/) · [au/carlife/](au/carlife/) · [au/common/](au/common/) | 手机投屏与共用 HUD 输出 |
| [au/ui/](au/ui/) | 中控仪表页面及测试 |
| [cn/](cn/) | 悦联 G5 实验项目 |

</details>

## 许可与致谢

本项目为独立社区改装，与马自达公司无关联，可能影响车辆保修。使用风险自负，作者不提供担保。

This independent community project is unaffiliated with Mazda Motor Corporation. Modifications may affect your warranty. Use at your own risk. Distributed under [AGPL-3.0](LICENSE) without warranty.

GNU Affero General Public License v3.0，见 [LICENSE](LICENSE)。基于
[KidMixer/mazda-carplay-hud](https://github.com/KidMixer/mazda-carplay-hud)、
[ilshyma/mazda-carplay-hud](https://github.com/ilshyma/mazda-carplay-hud)、
[VitaliyKurokhtin/oem-aa-mod](https://github.com/VitaliyKurokhtin/oem-aa-mod)（原 README 存于
[docs/upstream-oem-aa-mod.md](docs/upstream-oem-aa-mod.md)），部分代码来自
[Trevelopment/headunit](https://github.com/Trevelopment/headunit)，见 [NOTICE.md](NOTICE.md)。
第三方库：mbedtls（Apache-2.0）、vo-aacenc（Apache-2.0，`au/hicar/aacenc/NOTICE`）。
