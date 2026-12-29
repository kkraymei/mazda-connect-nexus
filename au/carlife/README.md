# Mazda CMU150 有线 CarLife 探针 0.8

目标车机是澳洲版悦联 CMU150 ADR 74.00.324。探针经 Android Open Accessory（AOA）连接 Android 手机，协商 800×480 H.264 投屏。它是单次运行的诊断程序，默认收到可解码视频后运行 20 秒。每次启动须指定手机的 USB 物理端口。可用 `--capture` 录制现有 HiCar 播放器可回放的视频，最多 64 MiB。

## 开源参考

| 项目 | 用途 |
| --- | --- |
| [Apollo-DuerOS 镜像](https://github.com/fgrcwp/apollo-DuerOS/tree/master/CarLife-Vehicle-Lib) | 百度车机 C++ 库和 Android 车机端，Apache-2.0。用提交 `fddb0be12a24b501bee435a56be3f564a158fd39` 核对 1.0 消息、Protobuf 字段和 AOA 写入边界。 |
| [HSD HeadUnit Emulator](https://github.com/SadykovIV/HSD-HeadUnit-Emulator) | Apache-2.0 桌面车机端。用提交 `2c125d801e582b48083d9deabc642ec59d23f454` 核对有线枚举、帧格式和 CarLife 按键码。 |
| [Carlife_on_box](https://github.com/SadykovIV/Carlife_on_box) | Apache-2.0 的 Android Box 手机端参考和独立测试车机，可用于核对手机端行为。 |
| [HeadSwap](https://github.com/YegorkaPomidorka/headswap/blob/main/docs/carlife-v2-handshake.md) | GPL-3.0 的手机端桥接项目，记录了实际 2.0 会话和不同车机的行为。 |

第三方项目用于核对协议。交付包由本仓库的探针源码和现有播放器构建。

## 构建与验证

```sh
sh au/carlife/build.sh test
sh au/carlife/build.sh package
```

使用 WSL 的 `~/m3-toolchain`、`qemu-arm` 和 `~/aa-sim/root`。可以用 `M3TOOLCHAIN`、`AASIM_ROOT`、`CARLIFE_VIEWER` 指定已有环境。测试和打包默认重编共享的 HiCar 播放器。测试用模拟手机和悦联音频管理器验证协商、录制、PCM 播放、焦点拒绝及暂停后恢复。

QEMU 的 USB 测试直接运行交付的 ARM 二进制，只替换系统 USB 和输入设备。覆盖 AOA 重枚举及端口选择、接口占用、短写后的终止、按键映射及断开释放。可用 `CARLIFE_ANDROID_CLIP` 指定带 AUD 的 Annex B H.264，额外核对 Android 编码的画面。实例 5 的测试片用 `screenrecord --size 800x480` 录制，再经 FFmpeg 的 `h264_mp4toannexb,h264_metadata=aud=insert` 处理。

0.5 的播放器入口最多缓存 8 个视频单元，并会在管道有待写数据时缩短 USB 读取等待。播放器启动稍慢或遇到大关键帧时，可以继续接收并顺序提交后续画面。缓冲耗尽时丢帧并等待下一个关键帧。回归按 30 fps 发送实例 5 的编码片，并给播放器增加 120 ms 启动延迟，检查录像和播放器帧数。

当前使用 **MuMu 实例 5（Android 12）**。打开实例及 CarLife+ 后使用以下命令。脚本通过同目录的 `mumu-cli.exe` 查询实例 5 的端口，结束时清理本次建立的转发。可用 `--instance` 切换实例，也可用 `--serial` 指定已连接的 ADB 设备。

```powershell
python au/carlife/test_mumu.py --adb "E:/Program Files/Netease/MuMu Player 12/nx_main/adb.exe" -- wsl.exe -e sh -lc 'exec qemu-arm -L ~/aa-sim/root au/carlife/out/carlife-probe --stdio --major 2'
```

实例 5 上的 CarLife+ 8.9.5（版本号 283）监听了七个 TCP 通道，1.0 和 2.0 的版本请求都超时。桥接脚本会报告各通道发送、收到的帧和字节，便于区分应用没有回包和收到不完整帧。该实例此前记录过 `MusicPlayService` 无响应，也缺 USB accessory 设备，真实 AOA 需用物理手机验证。

`smoke_mumu.py` 在实例 5 的 Android 回环接口临时启动测试监听口，并用实际 ADB 转发和 ARM 探针完成一轮模拟会话。输入是用实例 5 的 MediaCodec 编码的 800×480 片段和构造的音频／导航消息。演练核对握手、订阅、退出消息及完整的 H.264 录像。请为 `--verify-capture` 与探针的 `--capture` 指定同一个新文件，前者使用 Windows 路径，后者使用 WSL 路径。命令参数示例见下。

```powershell
python au/carlife/smoke_mumu.py --adb "E:/Program Files/Netease/MuMu Player 12/nx_main/adb.exe" --clip au/carlife/out/mumu5-800x480.h264 --verify-capture au/carlife/out/mumu5-smoke.hvf -- wsl.exe -e sh -lc 'exec qemu-arm -L ~/aa-sim/root au/carlife/out/carlife-probe --stdio --seconds 7 --capture au/carlife/out/mumu5-smoke.hvf'
```

## 实车测试顺序

首轮驻车执行。在车机已有的本地命令环境中，从解包目录运行 `run-parked.sh`。它会把两个 ARM 程序复制到车机 RAM，在指定的可写日志目录中创建独立的 `run-*` 目录，并将会话限制为出图后 90 秒。先退出其他投屏，再以普通 USB 模式接入 Android 手机。按实车 HiCar 030 和 032 的设备记录，同一插口的手机在 `1-1.1`。换插口时通过 `/sys/bus/usb/devices/` 的 `idVendor`、`idProduct` 和插拔变化确认。弹出配件确认时选择 CarLife 应用。

```sh
# 在 U 盘 cphud-carlife-parked 目录运行
sh ./run-parked.sh 1-1.1 ./logs
```

- 先看 `probe.log` 中的 `USB ACCESSORY_READY`、`ENCODER` 和 `VIDEO_READY`。USB 在原物理端口重新枚举。末尾状态另存为 `result.txt`，区分未检测到手机、配件模式重枚举超时和 USB 接口已被占用等情况。启动脚本会在 HiCar 探针运行时提示先断开 HiCar 手机。关机前从脚本打印的目录带回日志。需要回放时，在命令末尾加 `--capture` 才会生成最多 64 MiB 的 `video.hvf`。
- 同一轮确认屏幕出图、旋钮响应、音乐播放和暂停恢复，以及结束后原厂界面和音源恢复。0.8 使用 HiCar 14.13 的播放器（查看器 8：音量变化 0.2 秒后才露出原厂界面）。驻车目录没有主页按钮脚本，所以 CarLife 下仍是整屏露出原厂界面 1.25 秒；只叠音量条要等 CarLife 有常驻入口。转音量旋钮时核对原厂音量数字和投屏恢复，在 `probe.log` 里查 `VOLUME popup`。
- HOME 短按或长按都在松开时发送一次投屏主页键，按住期间不重复发送，也不切回原厂画面。投屏期间可继续使用旋钮、音乐键和导航键。
- 旋钮顺逆时针映射下、上，拨杆映射方向，按压映射确认。投屏时短按返回通常发给手机，若手机报告小度处于语音状态，则只发停止语音。长按返回约 1.2 秒退出投屏（`USER_EXIT`）。音乐和导航发对应的 CarLife 硬按键码。方向盘接听键只在来电时应答，挂断键在来电、去电和通话中发送拒接或挂断。语音键随手机报告的语音模块状态发送启动或关闭。按键帧见 `KEY`，退出时释放输入设备。通话音路仍由手机和车机决定。
- 若手机没有发播报结束标记，导航和语音通道各自在 1 秒无数据后开始释放焦点，媒体仍为 2 秒。查看 `TTS idle` 和 `VOICE idle`，并确认播报尾音完整、音乐音量恢复。
- 驻车脚本在出图后连续 15 秒收不到完整协议帧时结束会话（`LINK_IDLE`）。若音频或控制消息仍在流动，但视频和视频心跳持续中断，也会结束（`VIDEO_IDLE`）。静态画面上的视频心跳会维持会话。日志介质被拔出时，USB 重枚举或播放流程会结束（`MEDIA_REMOVED`）。单独运行探针可用 `--idle-timeout` 和 `--watch-path` 启用这些检查。驻车时一起确认长按返回和拔手机后屏幕、旋钮及音源恢复。
- `--major 2` 可测试 2.0 的版本协商。当前实现走 1.0 的基本投屏序列。若出现 `AUTH_REQUIRED`，该会话需要额外的认证或加密流程。对端回复不同分辨率时会记录其实际值并返回 `MODE_MISMATCH`。
- 加 `--music-player ./hicar-view` 启用 USB 音乐，可单独验证声音，也可和画面一起测试。音乐通道支持 44.1/48 kHz、单声道或立体声的 PCM S16LE。沿用 HiCar 实车验证的 `MLENT` 音频焦点和 `entertainmentMl` 输出。收到焦点后开始播，暂停、停止、断开或约两秒无音乐数据会释放。日志中的 `RESULT PLAYED` 表示数据已推入播放管线，是否出声仍要听车上喇叭。若日志只有 `AUDIO totals` 且音乐为 0 字节，需确认手机是否选择了 Bluetooth 音频。
- `--prompt-player` 启用导航和语音应答。两条通道分别向 CMU 申请临时焦点，导航使用 `Navi / InfoMix / informationNavi`，语音使用 `SYSVR / VR / vrGeneric`。只播放已授予焦点的 S16LE 单声道或双声道 PCM，支持 8、16、22.05、24、32、44.1、48 kHz。上一条播报释放焦点期间，可缓存下一条；管道满时按通道统计丢弃字节。驻车时可在音乐中启动导航并询问小度，听提示音是否完整、播完音乐是否恢复。检查 `TTS PCM`、`VOICE PCM`、`RESULT PLAYED` 及音频管理器的回包。
- `--mic-device mic` 启用车机麦克风。收到手机的唤醒监听或识别请求才启动 `arecord`，以 16 kHz 单声道 S16LE、每帧 1024 字节向手机发送。停止请求和断开连接都会关闭录音。查看 `MIC requested`、`MIC closed` 和累计帧数，再用手机的实际识别结果核对。省略此参数时探针不会启动录音。
- 手机查询可订阅数据时，探针申请逐向导航；手机确认支持后开始订阅。看 `NAV subscription started` 和 `NAV action=… turn=… total=… remaining=… icon_bytes=… road=…`，将同一条指令与手机上的箭头、距离和路名对照。0.8 起加 `--hud`（驻车脚本已带上）把路线送上 HUD：与 Android Auto 补丁走同一条路，在服务总线上发 `GuidanceChangedForHUD`，由原厂导航服务转给 HUD，限速沿用原厂导航。箭头表在 `mazda/patches/common/hud_carlife.h`（转向编号含义依开源项目 CarPToCarL 从 CarLife 车机 APK 还原的 74 项对照；澳洲左行，掉头向右，环岛用 CarPlay 已实车验证的顺时针图标），路名用 AA 同款 `To <路名>`，距离取 `remaining`（字段 5），1 km 以下按米、以上按 0.1 km，取整规则与 AA 共用 `common/hud_dist.h`。只在 HUD 显示会变时发送，路线结束（action 3）、取消订阅或退出时清空。日志里每条发送记为 `HUD glyph=… dist=… unit=… street=…`，结尾 `HUD frames=`。驻车时对照手机箭头和 HUD；若 HUD 上的距离和手机不符，看同一行 `NAV` 的 `total` 是否才是到路口的距离。消息字段参见[百度逐向导航协议](https://github.com/fgrcwp/apollo-DuerOS/blob/fddb0be12a24b501bee435a56be3f564a158fd39/CarLife-Android-Vehicle-V2.0/carlife-sdk/src/main/proto/CarlifeNaviNextTurnInfoProto.proto)。
- 上述新增通道已用模拟手机和原厂 ARM 用户态库验证。实车 USB 接口、手机授权、扬声器混音、拾音与 HUD 映射仍需驻车核对。无线、自动重连和新版认证尚未实现。
