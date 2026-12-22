# CN 版悦联 G5（德赛西威）导航 HUD（实验，未上车）

国产马自达悦联车机（Desay SV G5，TI DRA7）与 AU 的 CMU150 是两套完全不同的系统：
没有 JCI 服务总线和 svcjcinavi，没有 U 盘自动运行，C 库是 armhf 的 glibc 2.15。
CN 版沿用 AU 版的数据模型（三种协议先算成同一套马自达图标，见 `mazda/patches/common/hud_glyph.h`），
只把最后一步换成 G5 的 HUD 通道。

> **状态**：支持 `KD5J-31-042.1` 和 `KD5T-31-042.1` 两份原厂固件，**不可混刷**，选法见[安装](#安装刷机盘)。目前**无实车验证**，只在电脑上用 G5 自己的库（qemu）验证过。箭头编号是推断，需要用校准盘核对。

## 能做什么

| 功能 | 状态 |
|---|---|
| CarLife 转向箭头 + 距离上原厂 HUD | 已实现，离线测试通过，待实车 |
| 路线结束 / CarLife 连接异常 / 30 秒无转向时清空 HUD | 已实现，离线测试通过 |
| 箭头校准盘（不刷机，插盘重启后 HUD 轮播箭头 0..15） | 已实现，离线测试通过 |
| 车道、路名 | G5 的 HUD 没有路名命令；车道字节含义未知，暂不发送 |
| CarPlay HUD | 实验：iAP2 入站链路回放通过，未接入 G5 原厂会话和路线订阅 |
| HiCar HUD | 实验：模拟手机配对、投屏数据接收、花瓣地图转向及 G5 命令通过，待验证 USB、实机播放器和音频 |

## CarPlay 和 HiCar 台架程序

成品包把 CarPlay、HiCar 实验程序放在 `cn/experimental/`。**只有 CarLife 支持制盘安装**，CarPlay/HiCar 仍为实验程序。三种来源都读取同一套箭头校准，暂时只支持单一来源独占 HUD，未实现跨进程切换。

**CarPlay** 的 `g5carplay` 从标准输入读取单条手机到车机的二进制 iAP2 链路流（含 FF 5A 包头及校验），不接受裸 TLV、十六进制文本或 AU 的进程消息。复用项目的 `iap2_parser.cpp`、从 AU 提取的 `common/cp_turn.h` 和共享图标表。按 0x5202 缓存转向，按 0x5201 的列表首项和下一转向距离显示。切换索引时不沿用旧距离，收到结束、到达、断流或超时后清屏。字段布局参考[公开 iAP2 消息表](https://github.com/lvalen91/CPC200-CCPA_resources/blob/main/documentation/02_Protocol_Reference/iap2_message_catalog.md)，未使用外部实现。

当前只验证合成输入。还需要确认原厂 G5 会话是否声明路线引导能力、发送 0x5200，能否提供 0x5201 和 0x5202。程序本身不改变手机会话，也不会自动获取数据。

**HiCar** 的 `hicar-probe` 使用 AU 的配对、HiSight、导航通道和花瓣地图图标解析代码，链接 G5 的 HUD 输出。测试通过 `--conf au/hicar/nav-hud.conf` 开启导航，用模拟手机和模拟播放器验证收发。该配置仅提供导航相关选项。G5 的 USB 网络接口、显示层和音频焦点仍需单独验证，未移植 AU 的驻留启动脚本。

## G5 的 HUD 通道（从原厂 `navi` 还原）

原厂导航（`app-navi/bin/navi`，类 `SVPCanService`）经 `/svp/lib/libremote.so` 的
`SVPRmtAdapter::SendCommand` 把命令交给 devicemgr → MCU → CAN：

| 命令 | 内容 |
|---|---|
| `0x7262` | 1 字节 `00`，打开 HUD 通道时发一次 |
| `0x725C` | 1 字节箭头号，0 = 无箭头 |
| `0x725E` | 2 字节小端，到路口的米数 |
| `0x725D` | 8 字节车道，全 0 = 无车道 |

原厂 CarLife 的转向在 `carlifeservice` 里只转发给应用（`OnHUDChanged`），导航应用对它的处理是空的，所以原厂 CarLife 不上 HUD。
本项目的 `libcphud-cn-carlife.so` 预加载进 `carlifeservice`，包住 `CCarLifeLib::cmdRegisterNaviNextTurnInfo` 注册的回调：
先发 HUD，再原样调用原厂回调。

距离沿用项目 `common/hud_dist.h` 的公制规则，G5 最终仍接收小端米数。20 米以内逐米显示，从 20、100、500 米起分别按 5、10、50 米取整，975 米起显示为 1 公里，之后按 100 米取整。G5 保留 10 公里起按整公里取整、最高 65 公里的限制。

只有发出新 HUD 帧时才记录转向日志，日志省略路名。重复消息仍会刷新超时计时，并原样交给原厂回调。校准期间收到 CarLife 转向消息会停止轮播，保留 `sweep.txt` 供下次重启重试。本次进程收到过转向消息后也不会再启动轮播。

## 目录

| 路径 | 内容 |
|---|---|
| `hud/g5_hud.{h,cpp}` | G5 HUD 输出：libremote 运行时加载、只发变化、距离取整、箭头表 |
| `hud/g5_arrow.h` | 马自达图标 → G5 箭头号（推断，可用 arrows.conf 按车覆盖） |
| `hud/hud_out_g5.cpp` | AU 的 `au/common/hud_out.h` 接口在 G5 上的实现 |
| `carlife/hook.cpp` | 预加载进 carlifeservice 的 CarLife 钩子，含 U 盘校准 |
| `tools/g5hud.c` | 手动驱动 HUD、回放、轮播（台架或 qemu 用） |
| `test/` | 主机单元测试、qemu 回放、CarLife 钩子与校准盘测试 |

## 编译与测试

```bash
# Zig（官方包，解压到 ~/zig）：以 glibc 2.15 为目标交叉编译；AU 的 m3-toolchain 是软浮点，不能用于 G5
sh cn/build.sh arm          # → cn/out/{g5hud,g5carplay,libcphud-cn-carlife.so}
sh cn/build.sh hicar        # 额外构建 cn/out/hicar-probe，依赖 G5ROOT/lib/libz.so.1
sh cn/build.sh test-hicar   # 单独验证 HiCar，含模拟手机和播放器
sh cn/build.sh test         # 主机测试 + ARM 构建 + qemu 测试（需要 G5ROOT，见下）
```

qemu 测试要一份 G5 根文件系统（`G5ROOT`，默认 `~/g5-root`），由私有 devkit 的 `devkit/cn/mkroot.sh` 从固件样本只读导出；不随仓库分发。
`tools/build_bundle.sh` 在有 Zig 时自动把 CN 组件放进成品包的 `cn/`。

### KD5T 离线验证

在仓库根目录运行以下命令。第一个目录是已解包的分析副本，最后一个目录是带 7 个镜像及校验文件的原厂包。两份固件分开建测试目录，制盘验证只写临时目录。

```sh
sh devkit/cn/mkroot.sh firmware/g5_KD5T-31-042.1_CX-5-analysis
export G5ROOT="$HOME/g5-root-kd5t-042-1"
sh product/cn/build.sh test
sh devkit/cn/check_stick.sh firmware/g5_KD5T-31-042.1_CX-5
```

这两份样本的原厂导航、CarLife 服务及车辆库、CarPlay 服务、iAP2 库、libremote 和服务启动脚本逐字节相同，因此复用同一套 HUD 程序。应用包、DSP 和收音机镜像有差异。制盘时会拦截已知属于另一份固件的镜像，即使它附带匹配的 MD5。该检查无法识别车辆本身，也不能证明固件来源。

## 安装（刷机盘）

G5 只能通过固件升级装程序，制盘安装目前仅支持 CarLife。制盘软件选「CN 版 悦联 G5」，指向**与车机对应的原厂固件**（文件夹或 zip），两份**不可混刷**。

| 固件 | MCU 里的零件号 | 功放固件 |
|---|---|---|
| `KD5J-31-042.1` | `KD5J-669C0` | 4AMP |
| `KD5T-31-042.1` | `KD5T-669C0` | Bose |

**按车机选固件，不要按车型选。** 两份固件的 MCU 都自称 `J72Y`，社区所说的「昂克赛拉 / CX-5」只是样本的发布标题。刷机前核对车机当前软件版本、零件号和是否 Bose 音响，有一项对不上就不要刷：刷机会一起写入功放和 MCU 固件。制盘软件只能检查固件包自身，认不出车机。

- **安装**：校验 7 个镜像的 MD5 和版本（只接受上述对应版本），逐项复制 `svp.bin`，只改
  `/svp/etc/func_startstop.sh`（carlifeservice 启动时预加载钩子）并加入 `/svp/cphud-cn/`，读回逐项比对；其他 6 个镜像原样复制。
- **还原原厂**：原样复制与车机对应的原厂固件。
- **箭头校准盘**：不刷机。已安装的车插上后重启，HUD 依次显示箭头 0..15（距离 = 编号 × 100 m），日志写在盘上的 `cphud-cn/logs/`。
  把核对结果写成 `arrows.conf` 放进 `cphud-cn/`，下次插盘时会存进车机 `/storage/data/cphud-cn/`，不用重刷。

刷入步骤按社区资料（未核实）：发动机运转时插盘，进工厂菜单（音乐 + 收藏 + 静音同按 3~5 秒）输入 `99`。
停用钩子而不刷机：车机上存在 `/storage/data/cphud-cn.off` 时不加载（需要 adb 等方式创建）。
