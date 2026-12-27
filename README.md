<div align="center">

# HakiOS — 小米 10S（`thyme`）

**在小米 10S（骁龙 870 / SM8250-AC）真机上运行开源 Darwin/XNU 内核与原生 iOS 16.5 用户态**

[![Release](https://img.shields.io/github/v/release/printlndarling/hakios-thyme?include_prereleases&style=flat-square&label=release)](https://github.com/printlndarling/hakios-thyme/releases/latest)
[![CI](https://img.shields.io/github/actions/workflow/status/printlndarling/hakios-thyme/ci.yml?branch=main&style=flat-square&label=CI)](https://github.com/printlndarling/hakios-thyme/actions/workflows/ci.yml)
![Device](https://img.shields.io/badge/Device-Xiaomi%20Mi%2010S%20(thyme)-FF6900?style=flat-square)
![SoC](https://img.shields.io/badge/SoC-SM8250--AC%20(SD870)-3253DC?style=flat-square)
![Kernel](https://img.shields.io/badge/XNU-8796.121.2%20(iOS%2016.5)-000000?style=flat-square)
[![License](https://img.shields.io/badge/License-APSL--2.0%20%2F%20MIT-blue?style=flat-square)](LICENSE)

中文 · [English](docs/i18n/README.en.md) · [Українська](docs/i18n/README.uk.md)

[亮点](#1-核心亮点) · [支持状态](#2-支持状态) · [快速开始](#3-快速开始) · [常见问题](#4-常见问题) · [仓库结构](#5-仓库结构) · [法律与致谢](#6-法律与致谢)

</div>

> **实验阶段**：本项目基于 [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) 长期维护小米 10S（`thyme`）移植版。默认采用无损 **RAM 启动**（零 UFS 写入，重启回 Android）；持久化双系统仅使用独立 `darwin` 分区与 `boot_b`，操作前请先备份分区与个人数据。
>
> **已知问题**：当前真机日常使用**暂存在异常发热问题**，正在排查优化中。

---

## 1. 核心亮点

- **全套核心硬件实机跑通**：60 Hz TE 同步 OLED、Adreno 650 硬件渲染 + GMU DVFS、FTS521 触控、双 CS35L41 立体声 + 单声道低噪录音 + AW8697 震动、前后摄（AF/AE/闪光灯）、Wi-Fi 2.4/5 GHz、蓝牙 A2DP、200 Hz SLPI 传感器与指南针/水平仪、CDSP、红外遥控。
- **App 级 OpenGL ES 3.2 与 Metal 双向突破**：`EAGLContext` 完整接通 Adreno FD650 Mesa Freedreno（`SystemCheck` GPU Check **60+ PASS**，含 `es2/es3.screen` 33–34 fps、4× MSAA、GLKit 与 ETC2/ASTC/DXT 压缩纹理）；`hakios-metal` 支持 App-only 作用域（`metal_apps=2`），Metal Check 达 **58–60 PASS / 0 CRASH**。
- **双模式交付，免线双系统**：支持零风险 USB **RAM Edition** 与真机已通的 **UFS 持久化 Installed Edition**（`boot_b` + 10 秒 OpenCore 引导菜单 + `ab_switch_back()` / `bBootLunEn` 自动回 Android `_a` + `boot-hakios.sh --auto` 零触控启动）。
- **开箱即用中文生态与调试**：默认简体中文 + 全 6 字重 `PingFangSC` + 拼音候选词输入，内置 **Sileo（11 个国内源）**、**TrollStore（`ldid`）** 与 **TrollApps**；支持 LAN SSH、Linux/Windows 原生 USB HDB 与 `usb_gadget=3` 爱思助手识别。

---

## 2. 支持状态

✅ 已验证通过　🟡 基础可用 / 持续完善中　❌ 暂不支持

> 更细粒度的逐项验收与日志证据见 [`devices/thyme/CHECKLIST.md`](devices/thyme/CHECKLIST.md)，近期变更见 [`CHANGELOG.md`](CHANGELOG.md)。

| 状态 | 模块 | 说明 |
| :---: | --- | --- |
| ✅ | **启动与桌面** | RAM 独立启动与 UFS 持久化双启动均直达 `launchd`、`backboardd` 与 SpringBoard；`coreduetd`/`biomed` 禁用后待机负载降至 ~1.2 |
| ✅ | **显示与触控** | 1080×2340 OLED，60 Hz TE 同步（`fb_hz=60`）、亮度调节与最低亮度防黑屏下限；FTS521 多点触控与物理按键正常 |
| ✅ | **GPU OpenGL ES 3.2** | Adreno 650 Mesa/Freedreno + GMU DVFS（305–587 MHz）；App 侧 `EAGLContext` + `CAEAGLLayer` 上屏已打通，GPU Check **60 PASS / 8 FAIL（ES1/sharegroup）/ 5 SKIP / 1 CRASH** |
| 🟡 | **Metal 图形栈** | `hakios-metal` + `HakiosMetalCA` 支持 `/var/jb/Applications` 与 `/var/hakios/jb/Applications`（百度地图渲染正常），Metal Check **58–60 PASS / 0 CRASH**；`metal.mps`/`cvtexture`/`spritekit` 等持续补齐 |
| ✅ | **音频与触感** | 双 CS35L41 扬声器、蓝牙 A2DP、AW8697 震动、单声道 ADC1 低噪录音（`-47.9 dBFS`）、通话听筒/双扬声器实时切换 |
| ✅ | **相机与闪光灯** | 前后摄预览/切换、PM8150L 闪光灯、后摄 AE/AF 修复、`MD_ZOOM` 锐度优化、`mediaserverd` `BWMultiFilterThumbnailNode` 闪退修复 |
| ✅ | **Wi-Fi（QCA6390）** | 2.4/5 GHz WPA2、DHCP/TLS、`CN` 地区码、65 s 锁屏唤醒、断电/踢下线自动重连 |
| ✅ | **传感器（SLPI）** | `fastrpc_early` 自动自愈与 `SNS_SERVICE` 延迟重查；`200 Hz` IMU + `50 Hz` 磁力计 AP 融合（原生指南针/水平仪 1:1 跟手）、光感、气压计 |
| ✅ | **CDSP / 红外 / RTC / WDT** | CDSP TZ 启动与 FastRPC、38 kHz NEC 红外、SPMI RTC 校时、TRNG、APSS 看门狗 |
| ✅ | **越狱与调试工具链** | Sileo（已修复添加软件源弹窗闪退）、TrollStore（已修复持久化 UFS 下 `ldid` 自动初始化）、TrollApps；LAN SSH、Linux `libusb-1.0` / Windows WinUSB `hdb --usb`、`usb_gadget=3` 爱思助手识别与流式安装 |
| 🟡 | **CPU 与电池温控** | 7 核在线 + EPSS 调频（8 核已验证），外接供电稳态充电防反复震动；**暂存在异常发热问题，正在排查中**。深睡与快充推进中 |
| 🟡 | **蜂窝与双卡 VoLTE** | SDX55M 双卡 LTE 附着（`460-02` / `460-15`），中国移动 `1008611` 与中国广电 `10099` VoLTE 实机拨通；单射频 DSDS 副卡中断与来电振铃完善中 |
| ✅ | **蓝牙与定位** | 3 Mbaud H4、耳机配对与 A2DP 已通，日常定位与地图刷新正常；HFP/SCO 通话、AVRCP 与室外纯卫星 3D 定位持续完善 |
| 🟡 | **Apple 服务与天气** | 零虚拟机机内 FairPlay `.cred` 自签发 + `redwood_anisetted` + `sapd`（`STOREFRONT=1` 国区）已验证 App Store 中文目录加载、Apple ID 登录与跨重启持久化、**已购 App 零虚拟机下载 / FairPlay 解密 / `.sinf` 注入 / `ldid` 重签安装并从桌面直接启动**（已实测抖音 `Aweme.app`）与原生天气零闪退滑动；未购免费 App 首次「获取」受限于 Apple GSA 对 clean-room `apple-auth v0.1.3` 返回 `ec=-20970`，iCloud、Apple Pay、APNs、iMessage 与 FaceTime 暂不支持 |
| ✅ | **中文生态与界面** | 默认简体中文、全 6 字重 `PingFangSC`、拼音输入候选词正常；通知/闹钟/控制中心逐项验收中 |
| ✅ | **双模式存储与双启动** | **RAM Edition** 零写入启动；**Installed Edition**（`darwin` UFS APFS `/` + `24 GiB` HFSX `/private/var`、`boot_b` 10 s OpenCore 菜单自动回 Android `_a`、`boot-hakios.sh --auto`）及自带“文件”App「我的 iPhone」与子目录浏览已真机验证 |
| 🟡 | **NFC 与视频 VPU** | `/dev/hakios-nfc` NCI 2.0 轮询与 Venus 时钟/电源门控已验证；实体卡读写与硬解待通 |

---

## 3. 快速开始

完整分步说明（含备份、RAM 启动、UFS 双系统、源码构建、USB 模式与排错）请阅读 **[`docs/user-guide.md`](docs/user-guide.md)**。

### 让 AI Agent 引导体验

```text
请先阅读 https://github.com/printlndarling/hakios-thyme 中的 docs/user-guide.md，先确认我的宿主机系统和启动模式（RAM 版或持久化双系统），提醒我备份分区，然后一步步引导我准备输入并完成启动；涉及任何分区或 boot_b 写入前先等我确认。
```

### 一键启动概览（RAM Edition）

1. 解锁 Bootloader 的小米 10S 开启 USB 调试，电脑安装 Python 3.8+。
2. 将同一次构建的 `xnu-usb.img`、`hakios-kernel`、`root.apfs`、`system.apfs` 放入 `thyme-bundle/`。
3. 运行启动脚本（首次自动下载 Platform-Tools）：
   ```sh
   # Linux / macOS
   sh devices/thyme/ram-boot.sh
   # Windows PowerShell
   .\devices\thyme\ram-boot.bat
   ```

> 开源预编译产物（内核与 `xnuloader`）可在 [Releases](https://github.com/printlndarling/hakios-thyme/releases) 下载。本仓库不分发 Apple IPSW/闭源框架或厂商固件，需由用户本地提供并组装。

---

## 4. 常见问题

- **会清空 Android 数据吗？** 默认 RAM 版完全零 UFS 写入，重启即回 Android。持久化双系统仅使用独立 `darwin` 分区与 `boot_b`，不修改 `boot_a` 与 Android 数据（仍须先用 `tools/backup-partitions.py` 备份）。
- **如何从 Android 一键重启进 HakiOS？** 安装完成后执行 `adb shell su -c "sh /data/local/tmp/boot-hakios.sh --auto"`（详见 [体验指南](docs/user-guide.md#4-模式-bufs-持久化免线双启动)）。
- **为什么不提供完整刷机包？** 请参阅 [`docs/legal/LEGAL.md`](docs/legal/LEGAL.md) 与 [`docs/legal/COMPLIANCE.md`](docs/legal/COMPLIANCE.md)。

---

## 5. 仓库结构

```text
.
├── .github/
│   ├── CONTRIBUTING.md     # 贡献指南
│   └── workflows/
│       ├── ci.yml          # 自动检查（语法、文档链接、来源合规、单测、XNU 补丁校验）
│       └── release.yml     # 开源预编译产物自动打包与 Release 发布
├── devices/thyme/          # 小米 10S 专属驱动、启动脚本、CHECKLIST 与设备文档
├── drivers/                # 通用外设驱动（按子系统分类）
├── hakios-metal/           # Adreno Metal 命令层
├── docs/
│   ├── user-guide.md       # 快速开始与完整体验指南
│   ├── legal/              # 合规、法律声明、第三方许可与社区规范
│   ├── i18n/               # 其他语言 README 翻译（README.uk.md）
│   └── ...                 # 架构、启动参数、安全安装、移植手册
├── scripts/                # 顶层入口脚本（xl、mkxnuimg.py、xnu-build.sh、xnu-env.sh）
├── socs/                   # SoC 公共层
├── sysimage/               # 本地 IPSW 解包脚本
├── tools/                  # 备份、调试、HDB、打包与自动化测试工具
├── userland/               # 开源用户态服务、注入库（eagl/HakiosMetalCA）与构建脚本
├── xnu/  xnuloader/        # XNU 补丁集与 UEFI 引导器
├── Makefile                # 顶层构建入口
├── CHANGELOG.md            # 版本与里程碑变更日志
└── VERSION                 # 内核版本号定义
```

---

## 6. 法律与致谢

- **开源协议**：XNU 补丁及派生代码遵循 [APSL 2.0](docs/LICENSE.APSL)，其余原创代码遵循 [MIT](LICENSE)。详见 [NOTICE](NOTICE)、[第三方许可](docs/legal/THIRD_PARTY_LICENSES.md)、[合规清单](docs/legal/COMPLIANCE.md) 与 [法律声明](docs/legal/LEGAL.md)。
- **上游仓库**：基于 [`oosexgang/hakios-xnu-kernel`](https://github.com/oosexgang/hakios-xnu-kernel) 构建；文档与发布结构参考了 [`iola1999/hackios-redmi-k90-annibale`](https://github.com/iola1999/hackios-redmi-k90-annibale)。
- **免责声明**：独立技术研究项目，**与 Apple 无任何关联或背书关系**。
