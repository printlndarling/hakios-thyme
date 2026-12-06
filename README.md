# HakiOS — 小米 10S（`thyme`）移植版

中文 · [English](README.en.md) · [Українська](README.uk.md)

**本项目为 [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) 的小米 10S（`thyme`，骁龙 870 / SM8250-AC）长期维护分支。**
系统默认以 RAM 方式引导 Apple 开源 Darwin/XNU 内核（`xnu-8796.121.2`），不刷写、不修改原有 Android 分区与用户数据；保留经真机验证的 `thyme` 专属驱动与修复，并选择性合并上游通用更新。

> 下表 `PASS` 表示已在小米 10S 真机完成端到端实测；`PARTIAL` 表示驱动或基础路径已打通，但仍存在发热、稳定性或日常使用待验收项。完整逐项清单请见 [`devices/thyme/CHECKLIST.md`](devices/thyme/CHECKLIST.md)。

## 硬件与功能状态

| 功能模块 | 状态 | 实测摘要 |
|---|---|---|
| 系统启动与桌面 | **PASS** | `SCENE=daily` 独立脱线启动（`devices/thyme/ram-boot.bat` / `ram-boot.sh`）至 `launchd`、`backboardd` 与 SpringBoard |
| CPU 与动态调频 | **PARTIAL** | 默认 7 核在线并支持 EPSS 调频，独立 RAM Boot 已验证 8 核与原生 UFS；桌面态负载偏高且 `CPU0` 尚未默认放开 |
| 显示与刷新率 | **PARTIAL** | 1080 × 2340 OLED，90 Hz（`INTF_1` TE 同步）与锁屏灭背光已通；低亮度稳定性、自动亮度与 60/90 Hz 动态切换[待验收](devices/thyme/CHECKLIST.md#camera-photos-and-display) |
| GPU（OpenGL）与调频 | **PASS** | Adreno 650 经 Mesa/Freedreno 硬件渲染 + GMU HFI 运行时调频（305–587 MHz） |
| Metal | **PARTIAL** | `hakios-metal` 可编译（已修 `metal_apps=1` `backboardd` 豁免）；系统 `MTLDevice` 稳定性待测 |
| 触控与按键 | **PASS** | FTS521 多点触控、手势、电源键与音量键正常 |
| 音频与触感 | **PARTIAL** | 双 CS35L41 立体声/听筒、双麦（`mic=4`）与 AW8697 触感驱动已通；原生语音备忘录、音量 HUD、系统提示音、静音模式及 USB-C/BT 自动切换[待验收](devices/thyme/CHECKLIST.md#audio-input-voice-memos-and-system-controls) |
| 相机与闪光灯 | **PARTIAL** | 前后摄均出真图、支持自动对焦与闪光灯；取景跟手性与前摄画质[待验收](devices/thyme/CHECKLIST.md#camera-photos-and-display) |
| 蜂窝与通话 | **PARTIAL** | SDX55M（`pcie2_mhi=2` 原生 `AppleBaseband`/`CommCenter`）4G LTE 与 VoLTE 去电已通；短信收发、来电接听、飞行模式及数据开关[待验收](devices/thyme/CHECKLIST.md#cellular-phone-and-messages) |
| 双卡 | **PARTIAL** | 双 SIM 就绪并完成分组域附着；独立切卡与双卡设置[待验收](devices/thyme/CHECKLIST.md#cellular-phone-and-messages) |
| GPS 与日常定位 | **PARTIAL** | Wi-Fi 辅助定位与地图刷新已确认；室外纯卫星 3D 定位[待验收](devices/thyme/CHECKLIST.md#maps-and-positioning) |
| Wi-Fi（QCA6390） | **PASS** | 2.4/5 GHz WPA2、DHCP/TLS、国家码（`CN`）、65 s 锁屏唤醒、AP 踢下线与断电自动重连 |
| 蓝牙（QCA6390） | **PARTIAL** | 3 Mbaud H4、耳机 A2DP 播放、配对与 BlueTool 休眠已通；HFP/SCO 通话、AVRCP 与 HID 键盘鼠标[待测](devices/thyme/CHECKLIST.md#3-existing-subsystem-daily-driver-completeness) |
| 真机调试与 USB | **PARTIAL** | LAN SSH、WinUSB usbmux/Lockdown TLS、AFC 传输与截图已验证（见[调试说明](devices/thyme/docs/debug.md)）；USB 安装与助手识别待通 |
| 电池与温控 | **PARTIAL** | 电量计、PM8150B/TSENS/`bq25970` 遥测与锁屏待机（`~40.5 °C`）已测；但冷启动或 90 Hz 解锁桌面（`backboardd` 约 44%–46% CPU、整机约 48%–50%）易发烫（当前 `ram.args` 暂设 `thermal_stop=0`），深睡与主动快充/无线充待通 |
| 传感器（SLPI） | **PARTIAL** | LSM6DSO、50 Hz `mag_cal` 指南针、前后光感与气压计已通；ADSP 超声波距离传感器与霍尔传感器尚未接入 |
| CDSP / 红外 / RTC / WDT | **PASS** | `CDSP` TZ 启动与 FastRPC 会话、`/dev/hakios-ir`（38 kHz NEC）、SPMI RTC 校时、TRNG、APSS 看门狗、CPU0 真机 PSCI 回退 |
| NFC 与视频 VPU | **PARTIAL** | `/dev/hakios-nfc` NCI 2.0 轮询与 Venus 时钟/电源门控已验证；实体卡读写与 VPU 硬解待通 |
| 中文界面与日常应用 | **PARTIAL** | 开机默认简体中文界面与苹方字体；拼音切换、设置与控制中心联动、通知闹钟及系统应用日常交互[待验收](devices/thyme/CHECKLIST.md#audio-input-voice-memos-and-system-controls) |
| Sileo 与巨魔商店 | **PASS** | Sileo（11 个国内源）、TrollStore（预装 `ldid`）、TrollApps（6 个国内源）开箱即用 |
| 存储与双模式引导 | **PARTIAL** | 真机已验证 RAM 启动和归档恢复。QEMU 已从原生 UFS 启动到 SpringBoard，验证了 HFSX 日志重放与 SQLite 数据恢复。离线已验证保留数据的 F2FS 缩容、GPT 回滚及 APFS 系统恢复。真机安装待测。 |

## 正式交付模式

统一代码仓库（共享内核、驱动、框架与 `init`/`var_store`）长期维护两种正式模式：

- **RAM 临时启动版（RAM Edition）**：电脑辅助 USB 启动，默认零分区修改、重启回 Android，支持可选电脑端 `/private/var` 归档保存与恢复（`var_store=1`，含扩展属性）。真机已验证大扩展属性恢复和新归档的校验。
- **UFS 持久化安装版（Installed Edition，开发中）**：目标是在独立 `darwin` 分区上持久化数据、免电脑启动并与 Android 共存。见[安装进度](docs/install-safe.md)。

## 快速启动

Windows、Linux、macOS 都可以直接通过 USB 启动 HakiOS。**HakiOS 从 RAM 运行，重启手机即回到 Android。**

先准备：

- 一台已解锁 Bootloader 的小米 10S（`thyme`），手机开在 Android，打开 USB 调试并接受本机授权。使用数据线，电量至少 40%，电池温度低于 45 °C。
- Python 3.8 或更新版本。在 Windows 上从 [Python 官网](https://www.python.org/downloads/windows/) 安装。Linux 或 macOS 上可用包管理器安装 `python3`。
- [下载项目 ZIP](https://github.com/printlndarling/hakios-thyme/archive/refs/heads/main.zip) 并解压，或克隆仓库。把同一次构建的 `xnu-usb.img`、`hakios-kernel`、`root.apfs`、`system.apfs` 放在仓库内的 `thyme-bundle` 目录中。首次运行时，脚本会将缺失的 [Google Platform-Tools](https://developer.android.com/tools/releases/platform-tools) 下载到本地缓存。

### Windows

双击 `devices\thyme\ram-boot.bat`，或在解压后的目录打开 PowerShell 执行：

```powershell
.\devices\thyme\ram-boot.bat
```

若 Android 可见但进入 Fastboot 后失联，请检查 Windows USB 驱动和数据线。

### Linux

```sh
sh devices/thyme/ram-boot.sh
```

出现 USB 权限错误时，先为 Android/Fastboot 配置本发行版的 udev 规则。

### macOS

```sh
sh devices/thyme/ram-boot.sh
```

脚本使用原生 macOS Platform-Tools。传输镜像时请保持 USB 连接。

### 首次自动下载镜像

如果你有获授权的镜像下载地址，在启动命令后加上 `--bundle-url https://your-host/thyme-ram-boot.json`。脚本自动下载并校验每个镜像的 SHA-256，此后复用校验通过的缓存。清单格式见 [跨平台启动说明](devices/thyme/docs/ram-boot.md)。

目前项目没有发布公共的完整镜像包。请用自备 IPSW 和从自有设备取得的固件生成镜像，或从你获授权的私有 HTTPS 清单下载。

### 在 Linux 上准备镜像

先安装构建依赖并按 [设备文档](devices/thyme/README.md) 准备本地固件和 UEFI 输入。Linux 实机、Linux 虚拟机和 WSL2 都可以构建。构建完成后可在原目录启动，或将四个镜像复制到其他启动主机的 `thyme-bundle`。

```sh
make doctor
make thyme_defconfig
make unpack IPSW=/path/to/iPhone10,3_16.5_Restore.ipsw
make kernel JOBS=8
SYSTEM=1 SCENE=daily devices/thyme/build-root.sh
devices/thyme/build-loader.sh
```

可加 `--check` 在连接手机前检查输入和载荷大小。构建输出位置、清单及异常恢复步骤见 [跨平台启动说明](devices/thyme/docs/ram-boot.md)。

## 后续重点

- **定位与蜂窝完善**：室外开阔天空下验证 `umi_gnssd` 3D 卫星定位注入，按需补充短信测试。
- **视频硬解与 USB 设备连接**：推进 `pil-venus` VPU 硬解、配对与信任、标准设备管理服务，以及爱思助手和 iTunes 的原生识别。
- **图形栈与持久化**：推进系统级 `MTLDevice` 支持以及安全可控的持久化存储方案。

## 上游与相关仓库

本分支跟踪 [`oosexgang/hakios-xnu-kernel`](https://github.com/oosexgang/hakios-xnu-kernel) 的通用内核、引导器、用户空间与工具链更新，小米 10S 专属适配集中维护于 `devices/thyme/`。

| 仓库 | 说明 |
|---|---|
| [hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) | 上游公共内核移植、驱动、引导器、用户空间与工具 |
| [`hakios-metal/`](hakios-metal) | 基于内核 GPU 驱动的 Adreno Metal 命令层 |
| [hakios-sm7325](https://github.com/oosexgang/hakios-sm7325) | POCO X5 Pro 5G（SC7280）设备适配 |
| [xnu-opencore](https://github.com/oosexgang/xnu-opencore) | OpenDuet、EFI 配置和 RAM 启动工具 |
| [hakios-uefi](https://github.com/oosexgang/hakios-uefi) | 基于设备配置的 U-Boot EFI 与恢复工具 |
| [hackios-web](https://github.com/oosexgang/hackios-web) | 项目官网 |

两套加载器的 thyme 兼容性和 QEMU 结果见[上游启动链评估](devices/thyme/docs/upstream-bootloaders.md)。

## 法律声明与致谢

- **不包含 Apple 或厂商闭源固件**：用户空间由用户自行提供的 IPSW 解包，固件从用户自有设备提取。上游公开实验与 Apple ID、App Store、FairPlay、WeatherKit 的真机验收状态见 [兼容性记录](devices/thyme/UPSTREAM.md#apple-services-compatibility-review)。
- **开源协议**：XNU 补丁及其派生代码遵循 [APSL 2.0](LICENSE.APSL)，其余原创代码遵循 [MIT](LICENSE)。详见 [NOTICE](NOTICE)、[THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)、[COMPLIANCE.md](COMPLIANCE.md) 与 [LEGAL.md](LEGAL.md)。
- **免责声明**：本项目为独立研究项目，**与 Apple 无任何关联或背书关系**。
- **致谢**：感谢 HakiOS 上游团队以及高通 SLPI/QMI 开源逆向社区。
