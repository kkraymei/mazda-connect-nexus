# CarPlay 导航上 HUD：澳洲版（CMU150 · 74.00.324 4A N）

把 iPhone CarPlay 的转向箭头、距离和路名显示到马自达原厂 HUD 上。
基于 [ilshyma/mazda-carplay-hud](https://github.com/ilshyma/mazda-carplay-hud) 的 `unified-carplay-aa` 分支，
该分支又基于 [KidMixer/mazda-carplay-hud](https://github.com/KidMixer/mazda-carplay-hud)。协议 AGPL-3.0。

目标车辆：2016 CX-9 Azami（澳洲），已改装 CarPlay，有原厂 HUD，仪表换装 2021 款。

0.3.2：稍向左／右转时，没有可用路名则显示 `To Slip Lane`；`Unnamed Road` 原样显示。

## 和上游的区别

| 项目 | 上游 | 澳洲版 |
|---|---|---|
| 环岛出口 | 左侧通行时左右画反 | 左侧通行改用 `180 + 方位角`，右侧通行输出保持不变（见 `mazda/patches/blmjcicarplay/hud/roundabout.h`） |
| 限速标志 | 显示，单位编号两位作者说法相反 | 0.1.1 起默认显示（`AU_SPLIM=1`）：限速值和单位原样取自原厂导航（经 svcjcinavi 合并补丁），和原厂导航显示的完全一样；`AU_SPLIM=0` 即 0.1.0 的行为，不发送限速 |
| 安装范围 | CarPlay + Android Auto + 原厂导航合并 | CarPlay 补丁，加原厂导航合并补丁（只为限速标志，`jcinavi` 装不上时自动跳过）；0.3.5 起加 Android Auto HUD（`jciAAPA` 装不上时自动跳过，不影响 CarPlay），只改 HUD 相关设置，媒体、静音、触摸、音频保持原厂 |
| AA 属性文件 | 整份替换 `/etc/aap_system_attributes*.xml` | 只改导航订阅两行（`<subscribe>TRUE` 加 `<cluster_type>ENUM`），其余照车上原样；卸载还原到逐字节相同 |
| AA 路名 | 越南文折叠 | 和 CarPlay 路名条同一规则（`hud_street_au`）：去掉 HUD 字库没有的中文等字符，普通路名显示 `To <路名>` |
| U 盘菜单 | 含 SSH 按钮，会把 root 密码设成 `mazda` | 没有 SSH，不改任何密码，不带无线 CarPlay 改装 |
| 卸载 | 部分版本用旧备份整文件覆盖 | 只撤销本次安装记录的改动；其他改装的改动保留 |
| 安装前 | 只给警告 | 只读检查不通过就拒绝安装，什么都不改 |

## 目录

```
（仓库根目录）
  stickmaker/                   U 盘制作软件（勾选功能、写盘、校验）
  tools/build_bundle.sh         从源码编译全部组件，生成制盘软件用的成品包 out/bundle-<版本>/
  mazda/                        车机补丁源码（LD_PRELOAD 补丁库）和交叉编译 Makefile
  au/usb/                       U 盘上运行的脚本：t、tweaks.sh、cphud-au/（安装/卸载/检查）、cphud-hicar/、combo/
  au/hicar/  au/carlife/        HiCar、CarLife 程序源码（含各自的单元测试）
  au/ui/trial/  au/ui/design/   仪表盘页面
  install/                      iAP2 补丁的安装/卸载脚本
```

## 车上会改动什么

安装（`install.sh`）只改这几处，每处改动都记录在 `/data_persist/cphud-au/state`，卸载时据此撤销：

1. 补丁库复制到 `/data_persist/cphud-au/libpatch-blmjcicarplay.so`。
2. 在当前生效的 `sm.conf`（原厂无线板子是 `sm_WCP.conf`）的 `jciCARPLAY` 服务里加一行 `LD_PRELOAD`；如果这个服务原来没有 `LD_LIBRARY_PATH`，再加一行。同时把它的 `reset_board` 改成 `no`，补丁出错时不会让车机反复重启。
3. `/etc/devmgr_config_master.xml` 里的 `NaviSupported` 改成 `TRUE`，iPhone 才会发转向数据。
4. 如果安装包里有 `libpatch-svcjcinavi.so`（限速标志）：复制到同一目录，在 `jcinavi` 服务里加它的 `LD_PRELOAD`，并同样把 `jcinavi` 的 `reset_board` 改成 `no`。
5. （0.3.5 起）如果安装包里有 Android Auto 补丁且 `jciAAPA` 能接：复制 `libpatch-blmjciaapa.so`、`libpatch.conf`（`aap_service` 也能接时再加 `libpatch-aap_service.so`，用 GAL 1.6 拿车道），在 `jciAAPA`／`aap_service` 服务里各加一行 `LD_PRELOAD`，`reset_board` 改成 `no`；`/etc/aap_system_attributes.xml` 和 `_UCP.xml` 只把导航订阅改为开启（两行）。设置说明见 `cphud-au/libpatch.conf`。`aap_service` 不能接时自动改 `use_protocol_v1_6 = false`；没装限速补丁时改 `hud_transport = vbs`。

首次安装会把改动的文件备份到 `/data_persist/cphud-au/backup/`，卸载后备份仍保留，留作手动救援用。

如果 U 盘写不进去（屏幕提示 `ERROR: cannot write to USB stick`），原因会存到车机的 `/data_persist/cphud-fail/`：挂载状态、报错和内核日志，最多 5 份，不含位置和手机数据。下一次插盘检查会把它们复制到这次记录的 `earlier-failures/`，复制成功后在车机里移到 `sent/`（保留最新 5 份），之后的检查不再重复带回；卸载时连同 `sent/` 一起复制并删除。

## 步骤

1. **编译成品包**（WSL / Linux，需要 m3-toolchain）：
   ```bash
   git clone --depth 1 https://github.com/lmagder/m3-toolchain.git ~/m3-toolchain
   M3TOOLCHAIN=$HOME/m3-toolchain sh tools/build_bundle.sh
   ```
   也可以直接下载 GitHub Releases 里的 `cphud-bundle-<版本>.zip` 并解压。
2. **制作 U 盘**：双击 `stickmaker/StickMaker.cmd`（需要 Python 3.8+），选成品包、选 FAT32 U 盘、勾选功能、点「写入」。详见 [制盘软件说明](../docs/stickmaker.md)。
3. **上车**：发动机运转，插入 U 盘。「自动安装」盘会倒计时 20 秒（拔盘可取消）后安装并重启一次；之后再插只做只读检查。
   装好后在 iPhone 上删掉这台车的 CarPlay 配对、重新配对，先用有线加 Apple 地图测试，再换无线。
4. **卸载**：用制盘软件做一张「自动卸载」盘插上即可，只撤销本补丁记录的改动。

## 注意

- 只支持固件 74.00.324。其他版本安装时会直接拒绝。
- 不要同时装其他 HUD 补丁（KidMixer 原版、ilshyma 工具包、oem-aa-mod 的 CarPlay 部分）。只读检查发现 `jciCARPLAY` 上已经有别的 `LD_PRELOAD` 时会拒绝安装。
- 安装过程中别熄火、别拔 U 盘。屏幕黑一会儿是正常现象。
- Waze 走 CarPlay 时（2026-11-13 记录）：会发转向类型、路名和当前转向序号，部分时段也发距离（10 m 一档），但 `VisibleInApp=0`、早期记录里没有距离。0.3.5 修了 Waze 接管时可能残留上一个 App 车道的问题；Waze 实际在 HUD 上显示什么仍待实车确认。Waze 走 Android Auto 时用 AA 补丁，上游在欧版 CX-9 上已验证箭头和距离。
- 这些脚本在 WSL 的 dash 里离线测试过，还没在 busybox 和真车上跑过。
