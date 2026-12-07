# HakiOS — 小米 10S（`thyme`）移植版

<p align="center">
  <img src="https://img.shields.io/badge/Device-Xiaomi%20Mi%2010S%20(thyme)-orange?style=flat-square" alt="Device" />
  <img src="https://img.shields.io/badge/SoC-Snapdragon%20870%20(SM8250--AC)-blue?style=flat-square" alt="SoC" />
  <img src="https://img.shields.io/badge/Kernel-XNU%208796.121.2%20(iOS%2016.5)-black?style=flat-square" alt="Kernel" />
  <img src="https://img.shields.io/badge/License-APSL%202.0%20%2F%20MIT-green?style=flat-square" alt="License" />
</p>

<p align="center">
  <b>中文</b> · <a href="README.en.md">English</a> · <a href="README.uk.md">Українська</a>
</p>

<p align="center">
  <a href="#核心亮点">核心亮点</a> ·
  <a href="#硬件适配状态">硬件适配状态</a> ·
  <a href="#架构与运行模式">架构与运行模式</a> ·
  <a href="#快速开始">快速开始</a> ·
  <a href="#从源码构建镜像">从源码构建</a> ·
  <a href="#开发路线图">路线图</a> ·
  <a href="#法律声明与致谢">法律声明</a>
</p>

**在小米 10S（`thyme`，骁龙 870 / SM8250-AC）真机上运行 Apple 开源 Darwin/XNU 内核（`xnu-8796.121.2`）与未修改的 iOS 16.5 用户空间。**
本项目为 [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) 的小米 10S 长期独立维护分支，默认采用 **RAM 临时引导**，不刷写、不改动原有 Android 分区与用户数据，重启手机即可回到 Android。

<!-- 可在此处补充 2-3 张小米 10S 真机实拍图或桌面/Sileo/相机截图 -->

---

## 核心亮点

- **全套主流外设驱动已真机验证**：1080 × 2340 OLED 显示（60 Hz TE 同步与 DCS 亮度控制）、Adreno 650 硬件渲染与 GMU 动态调频、FTS521 多点触控、双 CS35L41 立体声扬声器 + 单声道 ADC1 麦克风录音、AW8697 线性马达震动、前后置摄像头与闪光灯、QCA6390 Wi-Fi 与蓝牙 A2DP、SLPI 全套传感器（陀螺仪 / 指南针 / 前后光感 / 气压计）、Hexagon CDSP 及红外遥控均已实机打通。
- **越狱与侧载生态开箱即用**：内置 Rootless 越狱环境，集成 **Sileo（11 个国内源）**、**TrollStore（预装 `ldid`）** 与 **TrollApps（6 个国内源）**，默认简体中文界面与苹方字体。
- **零风险跨平台 RAM 启动**：支持 Windows、Linux、macOS 一键 USB 引导进入 SpringBoard，不触碰手机物理分区；支持可选的电脑端 `/private/var` 归档保存与恢复（`var_store=1`）。
- **蜂窝基带与真机调试持续演进**：已接入 SDX55M 原生 `AppleBaseband` / `CommCenter`（LTE 附着、VoLTE IMS/RTP、原生双卡 DSDS 与 5G NR 适配推进中），同时完整支持 LAN SSH、Windows WinUSB 与 Linux 原生 `libusb-1.0` usbmux、`hdb --usb`、Lockdown TLS、AFC 文件传输及实时截图。

---

## 硬件适配状态

> ✅ **已验证（PASS）** 表示已在小米 10S 真机完成端到端实测；🟡 **完善中（PARTIAL）** 表示驱动或基础路径已可用，但仍有稳定性、功耗或日常细节待验收。完整逐项记录请见 [`devices/thyme/CHECKLIST.md`](devices/thyme/CHECKLIST.md)。

### ✅ 已完成端到端真机验证

| 功能模块 | 实机验证摘要 |
|---|---|
| **系统启动与桌面** | `SCENE=daily` 独立脱线 RAM 启动（`devices/thyme/ram-boot.bat` / `ram-boot.sh`）直达 `launchd` → `backboardd` → SpringBoard |
| **显示与刷新率** | 1080 × 2340 OLED，60 Hz TE 同步（`fb_hz=60`）、触控显示、自动锁屏、DCS 亮度调节与最低亮度防黑屏下限 |
| **GPU（OpenGL）与调频** | Adreno 650 经 Mesa / Freedreno 硬件渲染 + GMU HFI 运行时动态调频（305–587 MHz） |
| **触控与按键** | FTS521 多点触控、全面屏手势、电源键与音量键正常响应 |
| **音频与触感** | 双 CS35L41 立体声扬声器、蓝牙 A2DP 音频、AW8697 触感与单声道 ADC1 麦克风录音（消除 SoundWire 4687.5 Hz 杂音，静室实测 `-47.9 dBFS`） |
| **相机与闪光灯** | 前后摄（S5KHMX / S5K3T2）出图与切换、PM8150L 闪光灯正常；修复后摄 AE 锁死过曝、优化 AK7377 对焦扫峰与预览锐度（零丢帧） |
| **Wi-Fi（QCA6390）** | 2.4 / 5 GHz WPA2、DHCP / TLS、国家码（`CN`）、65 s 锁屏唤醒、AP 踢下线与断电自动重连 |
| **传感器（SLPI）** | `fastrpc_early` 快速注册稳定启用 LSM6DSO 加速度计/陀螺仪、静态偏置归零指南针、前后光感、气压计与方向传感器 |
| **CDSP / 红外 / RTC / WDT** | `CDSP` TrustZone 启动与 FastRPC 会话、`/dev/hakios-ir`（38 kHz NEC）、SPMI RTC 校时、TRNG、APSS 看门狗与 CPU0 真机 PSCI 回退 |
| **真机调试与 USB** | LAN SSH、Windows WinUSB 与 Linux 原生 `libusb-1.0` usbmux 传输、`hdb --usb`、Lockdown TLS、AFC 与实时截图（[调试说明](devices/thyme/docs/debug.md)） |
| **Sileo 与巨魔商店** | Sileo（11 个国内源）、TrollStore（预装 `ldid`）、TrollApps（6 个国内源）开箱即用 |

### 🟡 基础路径已通 / 持续完善中

| 功能模块 | 当前进展与待验收项 |
|---|---|
| **蜂窝、VoLTE 与双卡** | SDX55M（`pcie2_mhi=2` 原生 `AppleBaseband`/`CommCenter`）支持 LTE 附着、卡槽映射、VoLTE IMS/RTP 及原生 DSDS / 5G NR 适配；广电（`460-15`）语音拨号、短信与独立切卡[持续测试](devices/thyme/CHECKLIST.md#cellular-phone-and-messages) |
| **蓝牙（QCA6390）** | 3 Mbaud H4、设备扫描、蓝牙耳机配对与 A2DP 播放已实机验证；HFP/SCO 通话、AVRCP 与 HID 键鼠[待测](devices/thyme/CHECKLIST.md#3-existing-subsystem-daily-driver-completeness) |
| **电池与温控** | 电量计、PM8150B / TSENS / `bq25970` 遥测与保护机制生效；60 Hz 与调频优化后待机电流约 `495 mA`、电池 `36–37 °C`、SoC `49.0 °C`（`backboardd` ~`19%`）；深睡与主动快充/无线充待通 |
| **CPU 与动态调频** | 默认 7 核在线并支持 EPSS 调频，独立 RAM Boot 已验证 8 核与原生 UFS；桌面态负载优化及 `CPU0` 默认放开推进中 |
| **Metal 图形层** | `hakios-metal` 可编译，已将 `/var/jb/Applications` 纳入 `metal_apps` 作用域并修复 `backboardd` 豁免；系统 `MTLDevice` 稳定性待测 |
| **中文界面与日常应用** | 开机默认简体中文界面与苹方字体；百度地图道路与标注已在 [app-only Metal](devices/thyme/docs/ram-boot.md#app-only-metal) 下验证；拼音切换、控制中心联动与通知闹钟[待验收](devices/thyme/CHECKLIST.md#audio-input-voice-memos-and-system-controls) |
| **GPS 与日常定位** | Wi-Fi 辅助定位与地图刷新已确认；室外纯卫星 3D 定位[待验收](devices/thyme/CHECKLIST.md#maps-and-positioning) |
| **NFC 与视频 VPU** | `/dev/hakios-nfc` NCI 2.0 轮询与 Venus 时钟/电源门控已验证；实体卡读写与 VPU 硬解待通 |
| **存储与双模式引导** | **RAM 版（✅）**：真机已验证零写入 RAM 启动与 `/private/var` 归档恢复。**安装版（🚧）**：QEMU 已从原生 UFS 启动到 SpringBoard 并验证 HFSX 日志重放、SQLite 恢复与离线 F2FS 缩容/GPT 回滚，真机安装受[安全规范](docs/install-safe.md)门禁保护 |

---

## 架构与运行模式

### 引导链

```text
ABL (已解锁 Bootloader)
  └─► UEFI (Mu-Silicium, kona) + BootShim
        └─► xnuloader (USB RAM 加载 / UFS 引导)
              └─► XNU 8796.121.2 (Darwin 22.5.0, thyme 硬件驱动)
                    └─► launchd ─► backboardd ─► SpringBoard (iOS 16.5 用户态)
```

### 双模式长期并存

本项目基于统一代码库（共享内核、驱动、框架与 `init` / `var_store`），长期维护两种正式运行模式：

| 模式 | 状态 | 适用场景与特点 |
|---|---|---|
| **RAM 临时启动版（RAM Edition）** | ✅ 真机可用 | 电脑 USB 辅助引导，**零分区修改**、重启即回 Android；支持可选电脑端 `/private/var` 归档保存与恢复（`var_store=1`），适合体验、开发与调试 |
| **UFS 持久化安装版（Installed Edition）** | 🚧 QEMU 已通 / 真机待测 | 安装至独立 `darwin` 分区并保留完整用户数据，免电脑独立启动；与原 Android 双系统隔离共存，具备完整备份、卸载与回滚机制（[`docs/install-safe.md`](docs/install-safe.md)） |

---

## 快速开始

Windows、Linux、macOS 均可通过 USB 直接启动 HakiOS。**系统运行于 RAM 中，重启手机即可回到原 Android 系统。**

### 准备工作

1. 一台已解锁 Bootloader 的小米 10S（`thyme`），在 Android 下开启 USB 调试并授权本机；使用可靠数据线，电量 ≥ 40%，电池温度 < 45 °C。
2. 安装 **Python 3.8+**（Windows 可从 [Python 官网](https://www.python.org/downloads/windows/) 安装，Linux / macOS 使用包管理器安装 `python3`）。
3. [下载仓库 ZIP](https://github.com/printlndarling/hakios-thyme/archive/refs/heads/main.zip) 并解压（或 `git clone`），将同一次构建产出的 4 个镜像文件放入仓库根目录的 `thyme-bundle/` 文件夹：
   - `xnu-usb.img`、`hakios-kernel`、`root.apfs`、`system.apfs`
   - 首次运行时，脚本会自动将缺失的 [Google Android Platform-Tools](https://developer.android.com/tools/releases/platform-tools) 下载到本地缓存。

### 启动命令

**Windows**（双击 `devices\thyme\ram-boot.bat` 或在 PowerShell 中运行）：

```powershell
.\devices\thyme\ram-boot.bat
```

> 若 Android 下设备可见但进入 Fastboot 后失联，请检查 Windows Fastboot USB 驱动与数据线。

**Linux / macOS**：

```sh
sh devices/thyme/ram-boot.sh
```

> Linux 出现 USB 权限错误时，请配置发行版的 Android / Fastboot udev 规则；macOS 使用原生 Platform-Tools，传输镜像期间请保持连接。

### 使用私有镜像清单（可选）

如果你有获授权的私有 HTTPS 镜像清单，可在启动命令后追加 `--bundle-url` 自动下载并校验 SHA-256（清单格式见 [跨平台启动说明](devices/thyme/docs/ram-boot.md)）：

```sh
sh devices/thyme/ram-boot.sh --bundle-url https://your-host/thyme-ram-boot.json
```

> 本项目不分发包含 Apple 或厂商闭源内容的公共镜像包。请使用自备 IPSW 与从自有设备提取的固件自行构建。

---

## 从源码构建镜像

请先在 Linux（原生 Linux、虚拟机或 WSL2）中安装依赖，并按 [设备构建文档](devices/thyme/README.md) 准备本地固件与 UEFI 输入，然后执行：

```sh
make doctor
make thyme_defconfig
make unpack IPSW=/path/to/iPhone10,3_16.5_Restore.ipsw
make kernel JOBS=8
SYSTEM=1 SCENE=daily devices/thyme/build-root.sh
devices/thyme/build-loader.sh
```

构建完成后可在当前目录直接启动，或将生成的 4 个镜像复制到其他主机的 `thyme-bundle/` 目录。启动前可附加 `--check` 校验镜像与载荷大小；详细输出路径与异常恢复见 [跨平台启动说明](devices/thyme/docs/ram-boot.md)。

---

## 开发路线图

- **UFS 持久化安装版真机落地**：按 [`docs/install-safe.md`](docs/install-safe.md) 推进真机 `darwin` 分区部署、独立引导与 A/B 双系统切换。
- **8 核调度与深睡功耗优化**：放开 `CPU0` 默认调度、推进 `PSCI_CPU_SUSPEND` 深睡与主动快充/无线充（[`power-validation.md`](devices/thyme/docs/power-validation.md)）。
- **蜂窝与定位完善**：完成 VoLTE / DSDS / 5G NR 实机全链路验收、短信收发及室外开阔天空 `umi_gnssd` 3D 卫星定位。
- **多媒体与图形栈**：推进 `pil-venus` VPU 视频硬解、系统级 `MTLDevice` 稳定性与 NFC 实体卡读写。
- **桌面工具生态兼容**：完善 USB 日志流、应用安装及爱思助手 / iTunes 等原生设备识别（[`debug.md`](devices/thyme/docs/debug.md)）。

---

## 上游与相关仓库

本仓库跟踪 [`oosexgang/hakios-xnu-kernel`](https://github.com/oosexgang/hakios-xnu-kernel) 的通用内核、引导器、用户空间与工具链更新，小米 10S 专属适配集中维护于 `devices/thyme/`。

| 仓库 | 说明 |
|---|---|
| [hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) | 上游公共内核移植、驱动、引导器、用户空间与工具 |
| [`hakios-metal/`](hakios-metal) | 基于内核 GPU 驱动的 Adreno Metal 命令层 |
| [hakios-sm7325](https://github.com/oosexgang/hakios-sm7325) | POCO X5 Pro 5G（SC7280）设备适配 |
| [hakios-uefi](https://github.com/oosexgang/hakios-uefi) | HakiOS 所用 Mu-Silicium UEFI 与 U-Boot 引导固件 |
| [hackios-web](https://github.com/oosexgang/hackios-web) | 项目官网 |

---

## 法律声明与致谢

- **不包含 Apple 或厂商闭源固件**：用户空间由用户自备官方 IPSW 解包构建，硬件固件从用户自有设备提取。Apple ID、App Store、FairPlay、WeatherKit 等服务的上游实验与真机验收状态见 [兼容性记录](devices/thyme/UPSTREAM.md#apple-services-compatibility-review)。
- **开源协议**：XNU 补丁及派生代码遵循 [APSL 2.0](LICENSE.APSL)，其余原创代码遵循 [MIT](LICENSE)。详见 [NOTICE](NOTICE)、[THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)、[COMPLIANCE.md](COMPLIANCE.md) 与 [LEGAL.md](LEGAL.md)。
- **免责声明**：本项目为独立技术研究项目，**与 Apple 无任何关联或背书关系**。
- **致谢**：感谢 HakiOS 上游维护者以及开源高通 / SLPI / QMI 逆向社区。
