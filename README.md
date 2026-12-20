# HakiOS — 小米 10S（`thyme`）

<p align="left">
  <img src="https://img.shields.io/badge/Device-Xiaomi%20Mi%2010S%20(thyme)-FF6900?style=flat-square" alt="Device: Xiaomi Mi 10S (thyme)" />
  <img src="https://img.shields.io/badge/SoC-Snapdragon%20870%20(SM8250--AC)-3253DC?style=flat-square" alt="SoC: Snapdragon 870" />
  <img src="https://img.shields.io/badge/Kernel-XNU%208796.121.2%20(Darwin%2022.5.0)-000000?style=flat-square" alt="Kernel: XNU 8796.121.2" />
  <img src="https://img.shields.io/badge/Boot-RAM%20Boot%20%7C%20UFS%20Dual--Boot-2EA44F?style=flat-square" alt="Boot Modes" />
  <img src="https://img.shields.io/badge/License-APSL--2.0%20%2F%20MIT-blue?style=flat-square" alt="License: APSL-2.0 / MIT" />
  <a href="https://hakios-developers.com/"><img src="https://img.shields.io/badge/Website-hakios--developers.com-0A66C2?style=flat-square" alt="Website: hakios-developers.com" /></a>
</p>

中文 · [English](README.en.md) · [Українська](README.uk.md)

**在小米 10S（`thyme`，骁龙 870 / SM8250-AC）真机上运行开源 Darwin/XNU 内核（`xnu-8796.121.2`）与未修改 iOS 16.5 用户态的长期维护移植版。**  
本项目基于 [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) 构建，默认采用无损 RAM 方式通过 USB 引导启动，不刷写、不修改原有 Android 分区与用户数据，重启即可回到 Android。

---

## 核心亮点

- **全套核心硬件驱动实机跑通**：60 Hz TE 同步 OLED 显示、Adreno 650 硬件渲染 + GMU 动态调频、FTS521 多点触控、双 CS35L41 立体声扬声器 + 单声道低噪录音 + AW8697 震动马达、前后摄 + 对焦 + 闪光灯、Wi-Fi 2.4/5 GHz、蓝牙 A2DP 音频、全套 SLPI 传感器、CDSP 与红外遥控。
- **零风险 RAM 启动，原机数据无损**：无需重分区或擦除 Android，支持 Windows / Linux / macOS 跨平台一键 USB 启动，并可选电脑端 `/private/var` 状态归档与恢复。
- **开箱即用的越狱与中文生态**：开机默认简体中文界面与苹方字体，预置 **Sileo（11 个国内源）**、**TrollStore 巨魔商店（预装 `ldid`）** 与 **TrollApps（6 个国内源）**。
- **完善的真机调试链路**：支持固定密钥 LAN SSH、Windows WinUSB 与 Linux 原生 `libusb-1.0` usbmux 传输、`hdb --usb`、Lockdown TLS、AFC 文件传输及实时全分辨率截图。
- **持续演进的蜂窝与免线双系统**：SDX55M 基带支持 LTE 附着、VoLTE IMS/RTP 及原生双卡 (DSDS) / 5G NR 适配推进中；真机已通过 UFS `darwin` 分区持久化、10 秒 OpenCore 引导菜单与 `boot_b` 免线双启动（自动切回 Android `_a`）。

---

## 启动链与架构概览

```text
  Power On
     │
     ▼
  Qualcomm ABL (已解锁 Bootloader)
     │
     ▼
  Mu-Silicium UEFI (kona) + xnuloader (EFI 引导器)
     │
     ▼
  自构建 XNU 内核 (xnu-8796.121.2 + devices/thyme 硬件驱动)
     │
     ├──► RAM Edition（默认）     : USB 加载镜像至内存，零 UFS 写入，重启即回 Android
     └──► Installed Edition（已通）: 独立 darwin 分区持久化 + boot_b 免线双启动（OpenCore 菜单自动回 Android）
     │
     ▼
  init ──► launchd ──► backboardd ──► SpringBoard (iOS 16.5 用户态 + Sileo / TrollStore)
```

---

## 硬件与功能实测状态

> 以下状态均基于**小米 10S 真机实测**持续更新；更细粒度的逐项验收与日志证据见 [`devices/thyme/CHECKLIST.md`](devices/thyme/CHECKLIST.md)。

### ✅ 已验证通过（Verified on Mi 10S）

| 模块 | 实机验证详情 |
|---|---|
| **系统启动与桌面** | `SCENE=daily` 独立脱线启动（`devices/thyme/ram-boot.bat` / `ram-boot.sh`）至 `launchd`、`backboardd` 与 SpringBoard |
| **显示与刷新率** | 1080 × 2340 OLED，60 Hz TE 同步（`fb_hz=60`）、自动锁屏、DCS 亮度调节与最低亮度防黑屏下限 |
| **GPU（OpenGL）与调频** | Adreno 650 经 Mesa/Freedreno 硬件渲染 + GMU HFI 运行时调频（305–587 MHz） |
| **触控与实体按键** | FTS521 多点触控、系统手势、电源键与音量键正常 |
| **音频与触感** | 双 CS35L41 立体声扬声器、蓝牙 A2DP 播放、AW8697 震动、单声道 ADC1 低噪录音（静室实测 `-47.9 dBFS`），以及 `Baseband Voice` / `Built-In Receiver` 通话听筒与双扬声器免提实时切换 |
| **相机与闪光灯** | 前后摄出图与切换、PM8150L 闪光灯、后摄 AE 曝光修复、AK7377 自动对焦扫峰（零丢帧）、`MD_ZOOM` 预览锐度优化及 `mediaserverd` `BWMultiFilterThumbnailNode` 崩溃修复（`metal_apps=2` 下零闪退） |
| **Wi-Fi（QCA6390）** | 2.4/5 GHz WPA2、DHCP/TLS、国家码（`CN`）、65 s 锁屏唤醒、AP 踢下线与断电自动重连 |
| **传感器（SLPI）** | `fastrpc_early` 快速注册（含 FastRPC 窗口失配单次自动自愈重试）与 `SNS_SERVICE` 启动延迟后自动重查防静默，稳定启用 `200 Hz` LSM6DSO 加速度计/陀螺仪（`5 ms` HID）+ 连续磁力计 AP 融合（原生指南针/水平仪 1:1 跟手）、前后光感、气压计与方向传感器 |
| **CDSP / 红外 / RTC / WDT** | `CDSP` TZ 启动与 FastRPC 会话、`/dev/hakios-ir`（38 kHz NEC）、SPMI RTC 校时、TRNG、APSS 看门狗与 CPU0 PSCI 回退 |
| **Sileo 与巨魔商店** | Sileo（11 个国内源）、TrollStore（预装 `ldid`）、TrollApps（6 个国内源）开箱即用 |
| **真机调试与 USB** | LAN SSH、Windows WinUSB 与 Linux 原生 `libusb-1.0` usbmux、`hdb --usb`、`usb_gadget=3` Apple `05ac:12a8` 模拟与爱思助手实机识别（实时电量/诊断、流式 TLS USB IPA 及目录安装卸载）、Lockdown TLS、AFC 与实时截图（[调试说明](devices/thyme/docs/debug.md)） |

### 🟡 基础可用 / 持续完善中（Working / In Progress）

| 模块 | 当前进展与后续项 |
|---|---|
| **CPU 与电池温控** | 7 核在线 + EPSS 调频（8 核已实机验证）；外接供电稳态充电标志位消除零电流附近反复震动提示；默认 60 Hz 调优后待机约 `495 mA`、电池 `36–37 °C`、SoC `49.0 °C`（`backboardd` ~`19%`）。深睡、快充与 `CPU0` 默认放开推进中 |
| **蜂窝网络与双卡** | SDX55M（原生 `AppleBaseband`/`CommCenter`）支持双卡 LTE 附着（`460-02` / `460-15`），中国移动（`1008611`）与中国广电（`10099`）VoLTE IMS/RTP 实机拨通（含 `volte_rtp` 抖动缓冲/AMR PLC 优化与通话听筒/免提切换）；单射频 DSDS 副卡空口中断与来电振铃完善中 |
| **蓝牙（QCA6390）** | 3 Mbaud H4、扫描、蓝牙耳机配对与 A2DP 播放已实机通过；HFP/SCO 通话、AVRCP 与 HID 键鼠待测 |
| **GPS 与定位** | Wi-Fi 辅助定位与地图刷新已确认；室外纯卫星 3D 定位验收中 |
| **Metal 图形栈** | `hakios-metal` 可编译，已纳入 `/var/jb/Applications` 与持久化 `/var/hakios/jb/Applications` 作用域并验证百度地图道路与标注渲染（[说明](devices/thyme/docs/ram-boot.md#app-only-metal)）；系统级 `MTLDevice` 稳定性完善中 |
| **Apple 服务与原生天气** | 集成设备端 `sapd`（`STOREFRONT=1`，国区简体中文 `143465-19,29`）并保留 `WeatherUI` Mica 贴图及 `RenderBox`/`WeatherMaps`/`CoreImage` `.metallib`（`Weather` 纳入 Metal 作用域），实机验证 App Store 中文目录加载及原生天气（城市/逐小时/AQI/动态背景/全页滑动）零闪退运行；FairPlay 加密应用下载与 Apple ID/iCloud 仍不支持 |
| **中文界面与日常交互** | 开机默认简体中文，保留 `PingFangSC` 全部 6 种字重（修复 FaceTime 等 `Light`/`Thin`/`Ultralight` 细字重方框问题）及 `System/Library/LinguisticData`（`RequiredAssets_zh-Hans.bundle` + `RequiredAssets_zh.bundle`），实机已验证简体中文拼音输入与候选词正常；控制中心联动及通知闹钟逐项验收中 |
| **NFC 与视频 VPU** | `/dev/hakios-nfc` NCI 2.0 轮询与 Venus 时钟/电源门控已验证；实体卡读写与 VPU 硬件解码待通 |
| **双模式存储与安装** | **RAM Edition** 已通过真机验证（含归档恢复）；**Installed Edition** 已通过真机验证（`darwin` UFS APFS `/` + HFSX `24 GiB` `/private/var`、持久化 `/var/jb -> /private/var/hakios/jb`、`boot-hakios.sh` + `boot_b` 免线双启动及 10 秒 OpenCore 菜单 `ab_switch_back()`/`bBootLunEn` 自动回 Android `_a`） |

---

## 正式交付模式

统一代码仓库（共享内核、驱动、框架与 `init`/`var_store`）长期并存以下两种正式模式：

| 模式 | 运行方式 | 原 Android 数据 | 适用场景 | 当前状态 |
|---|---|---|---|---|
| **RAM 临时启动版**（RAM Edition） | 电脑 USB Fastboot 加载至内存，重启即回 Android | **完全零修改**，支持可选 `/private/var` 归档恢复（`var_store=1`） | 日常体验、开发调试、自动化测试 | ✅ 真机已通 |
| **UFS 持久化安装版**（Installed Edition） | 安装至独立 `darwin` 分区，免电脑独立双系统启动 | 与 Android 隔离共存，含备份/卸载/回滚机制（[规范](docs/install-safe.md)） | 独立日常使用、完整数据持久化 | ✅ 真机实测通过（UFS 持久化 + boot_b 免线双启动 + OpenCore 菜单自动回 Android） |

---

## 快速启动（RAM Edition）

支持在 Windows、Linux 或 macOS 上通过 USB 直接启动。**HakiOS 运行在 RAM 中，重启手机即可回到 Android。**

### 前置准备

1. 一台已解锁 Bootloader 的小米 10S（`thyme`），处于 Android 系统下并开启且授权 **USB 调试**；使用可靠的数据线，电量 ≥ 40%，电池温度 < 45 °C。
2. 安装 **Python 3.8+**（Windows 可在 [Python 官网](https://www.python.org/downloads/windows/) 安装，Linux/macOS 使用系统包管理器）。
3. [下载项目 ZIP](https://github.com/printlndarling/hakios-thyme/archive/refs/heads/main.zip) 并解压（或 `git clone` 本仓库），将同一次构建产出的 4 个镜像文件放入仓库内的 `thyme-bundle/` 目录：
   `xnu-usb.img`、`hakios-kernel`、`root.apfs`、`system.apfs`
   > 首次运行脚本会自动将缺失的 [Google Platform-Tools](https://developer.android.com/tools/releases/platform-tools) 下载至本地缓存。

### 启动命令

**Windows**（双击 `devices\thyme\ram-boot.bat` 或在 PowerShell 中运行）：

```powershell
.\devices\thyme\ram-boot.bat
```

> 若 Android 可见但进入 Fastboot 后失联，请检查 Windows USB 驱动与数据线。

**Linux / macOS**：

```sh
sh devices/thyme/ram-boot.sh
```

> Linux 若提示 USB 权限不足，请先配置 Android/Fastboot 的 udev 规则；macOS 使用原生 Platform-Tools，传输期间请保持数据线连接。

### 从私有清单下载镜像（可选）

若你有获授权的私有 HTTPS 镜像清单，可在启动命令后附加 `--bundle-url` 自动下载并校验 SHA-256（清单格式见 [跨平台启动说明](devices/thyme/docs/ram-boot.md)）：

```sh
sh devices/thyme/ram-boot.sh --bundle-url https://your-host/thyme-ram-boot.json
```

> 本仓库不分发包含 Apple 或厂商闭源文件的完整镜像包，请使用自备 IPSW 与自有设备固件本地构建。

<details>
<summary><b>在 Linux / WSL2 上从源码构建镜像（点击展开）</b></summary>

按 [设备文档](devices/thyme/README.md) 安装构建依赖并准备本地固件与 UEFI 输入后，执行：

```sh
make doctor
make thyme_defconfig
make unpack IPSW=/path/to/iPhone10,3_16.5_Restore.ipsw
make kernel JOBS=8
SYSTEM=1 SCENE=daily devices/thyme/build-root.sh
devices/thyme/build-loader.sh
```

可附加 `--check` 在连接手机前预检输入与载荷体积。构建输出路径、清单配置与异常恢复详见 [跨平台启动说明](devices/thyme/docs/ram-boot.md)。

</details>

---

## 后续重点

- **存储与双系统（P0）**：推进原生 UFS（`ufs_native=1`）、完整 `/private/var` 持久化及安全可控的真机双系统安装（[`docs/install-safe.md`](docs/install-safe.md)）。
- **8 核与深睡功耗（P0/P1）**：放开 `CPU0` 实现 8 核日常运行，落地 `PSCI_CPU_SUSPEND` 深睡与主动快充/无线充（[`power-validation.md`](devices/thyme/docs/power-validation.md)）。
- **视频硬解与图形栈**：推进 `pil-venus` VPU 硬件视频解码与系统级 `MTLDevice` 支持。
- **蜂窝、定位与生态**：完善原生双卡/5G NR/VoLTE 通话、室外开阔天空 `umi_gnssd` 3D 卫星定位，以及第三方助手原生识别（[`debug.md`](devices/thyme/docs/debug.md)）。

---

## 上游与相关仓库

本仓库持续同步 [`oosexgang/hakios-xnu-kernel`](https://github.com/oosexgang/hakios-xnu-kernel) 的通用内核、引导器、用户空间与工具链更新，小米 10S 专属适配集中维护于 `devices/thyme/`。

| 仓库 / 站点 | 说明 |
|---|---|
| [hakios-developers.com](https://hakios-developers.com/) | HakiOS 官方网站 |
| [hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) | 上游公共内核移植、驱动、引导器、用户空间与工具 |
| [`hakios-metal/`](hakios-metal) | 基于内核 GPU 驱动的 Adreno Metal 命令层 |
| [hakios-sm7325](https://github.com/oosexgang/hakios-sm7325) | POCO X5 Pro 5G（SC7280）设备适配 |
| [hakios-uefi](https://github.com/oosexgang/hakios-uefi) | HakiOS 所用 Mu-Silicium UEFI 与 U-Boot 引导固件 |

---

## 法律声明与致谢

- **不包含 Apple 或厂商闭源固件**：用户空间由用户自行提供的 IPSW 解包，硬件固件从用户自有设备提取。Apple 服务兼容性与实机验收记录见 [兼容性记录](devices/thyme/UPSTREAM.md#apple-services-compatibility-review)。
- **开源协议**：XNU 补丁及其派生代码遵循 [APSL 2.0](docs/LICENSE.APSL)，其余原创代码遵循 [MIT](LICENSE)。详见 [NOTICE](NOTICE)、[THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)、[COMPLIANCE.md](COMPLIANCE.md) 与 [LEGAL.md](LEGAL.md)。
- **免责声明**：本项目为独立技术研究项目，**与 Apple 无任何关联或背书关系**。
- **致谢**：感谢 HakiOS 上游维护团队以及高通 SLPI/QMI 开源逆向社区。
