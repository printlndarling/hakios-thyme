<div align="center">

# 小米 10S 运行原生 iOS 16.5

**`hakios-thyme` · XNU 8796.121.2 + 原版 iOS 16.5 用户态**

将 [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel)（开源 Darwin/XNU 内核 + 未修改的 iOS 用户态）移植到 **小米 10S（骁龙 870 / SM8250-AC，代号 `thyme`）**，支持零写入 RAM 启动与保留原厂 Android 的免线双系统切换。

[![Release](https://img.shields.io/github/v/release/printlndarling/hakios-thyme?include_prereleases&style=flat-square&label=release)](https://github.com/printlndarling/hakios-thyme/releases/latest)
[![CI](https://img.shields.io/github/actions/workflow/status/printlndarling/hakios-thyme/ci.yml?branch=main&style=flat-square&label=CI)](https://github.com/printlndarling/hakios-thyme/actions/workflows/ci.yml)
![Device](https://img.shields.io/badge/Device-Xiaomi%20Mi%2010S%20(thyme)-FF6900?style=flat-square)
![SoC](https://img.shields.io/badge/SoC-SM8250--AC%20(SD870)-3253DC?style=flat-square)
![iOS](https://img.shields.io/badge/iOS-16.5%20(20F66)-000000?style=flat-square)
[![License](https://img.shields.io/badge/License-APSL--2.0%20%2F%20MIT-blue?style=flat-square)](LICENSE)

中文 · [English](docs/i18n/README.en.md) · [Українська](docs/i18n/README.uk.md)

[亮点](#1-亮点) · [支持状态](#2-支持状态) · [体验与安装](#3-体验与安装) · [常见问题](#4-常见问题) · [工作原理](#5-工作原理) · [开发与仓库](#6-开发与仓库) · [免责声明](#7-免责声明)

</div>

> **实验阶段**：本项目在小米 10S（`thyme`）真机上持续开发验证。默认推荐无损 **RAM Edition**（零 UFS 写入，重启即回 Android）；持久化双系统仅使用独立 `darwin` 分区与 `boot_b`，操作前请务必先备份关键分区与个人数据，并阅读文末的[免责声明](#7-免责声明)。

---

## 1. 亮点

- **真机直接运行原版 iOS 16.5**：直接在骁龙 870 硬件上运行原生 iOS 16.5 用户态，锁屏、主屏、控制中心、通知中心及设置、Safari、天气、文件、地图、指南针等系统应用均可正常使用，默认简体中文、全 6 字重 `PingFangSC` 与拼音候选词输入开箱即用。
- **Adreno 650 双图形栈突破**：OpenGL ES 3.2（Mesa/Freedreno + GMU DVFS）已打通 App 侧 `EAGLContext` 上屏（`SystemCheck` GPU Check **60+ PASS**，含 `es2/es3.screen` 33–34 fps、4× MSAA 与 ETC2/ASTC/DXT 纹理）；`userland/metal` 支持 App-only 作用域（`metal_apps=2`），Metal Check 达 **58–60 PASS / 0 CRASH**，百度地图路网/地标/定位蓝点完整渲染。
- **双卡 VoLTE、全功能无线与 200 Hz 传感器**：支持 SDX55M 双卡 LTE 附着与移动/广电 VoLTE 通话、通话中听筒↔双扬声器实时切换、QCA6390 2.4/5 GHz Wi-Fi 自动重连、蓝牙耳机 A2DP 播放、GNSS 定位，以及 200 Hz SLPI 传感器与 AP 融合 1:1 跟手指南针/水平仪、红外遥控与 NFC 轮询。
- **零虚拟机 App Store 已购下载 + 自由侧载**：集成纯机内零虚拟机 FairPlay `.cred` 自签发、Variant B 解密/`.sinf` 注入、`ldid` 重签安装与 SpringBoard 容器信任放行，**无需 macOS 虚拟机与局域网服务即可直接下载并从桌面启动已购 App**（已实测抖音 `Aweme.app`）；同时内置 **Sileo（11 个国内源）**、**TrollStore** 与 **TrollApps**。
- **无损 RAM 启动 & 免线双系统**：支持零写入 USB **RAM Edition**，以及真机已通的 **UFS 持久化 Installed Edition**（独立 `darwin` APFS `/` + `24 GiB` HFSX `/private/var`，`boot_b` 10 秒 OpenCore 引导菜单 + 自动回 Android `_a` 保护 + `boot-hakios.sh --auto` 一键切换）。
- **完善的跨平台调试生态**：支持密钥鉴权 LAN SSH、Linux `libusb-1.0` 与 Windows WinUSB 原生 `hdb --usb` 调试桥，以及 `usb_gadget=3` 爱思助手识别与流式安装。

---

## 2. 支持状态

✅ 已验证通过　🟡 部分支持 / 持续完善中　❌ 暂不支持

> 更细粒度的逐项硬件验收与实测日志见 [`devices/thyme/CHECKLIST.md`](devices/thyme/CHECKLIST.md)，P0–P2 优化与深睡/温控实测记录见 [`devices/thyme/docs/p0-p2-optimization.md`](devices/thyme/docs/p0-p2-optimization.md)，里程碑变更见 [`CHANGELOG.md`](CHANGELOG.md)。

### 系统、存储与生态

| 状态 | 模块 | 说明 |
| :---: | --- | --- |
| ✅ | **启动与桌面** | RAM 启动与 UFS 持久化双启动均直达 `launchd`、`backboardd` 与 SpringBoard；`coreduetd`/`biomed` 禁用后待机负载降至 ~1.2 |
| ✅ | **双系统与持久化** | **RAM Edition** 零写入；**Installed Edition**（`darwin` APFS `/` + `24 GiB` HFSX `/private/var`、`boot_b` 10 s OpenCore 菜单、自动切回 Android `_a`、`boot-hakios.sh --auto`）及自带“文件”App「我的 iPhone」与子目录浏览已真机验证 |
| ✅ | **中文界面与输入** | 默认简体中文、全 6 字重 `PingFangSC`（修复细字重豆腐块）、`zh-Hans LinguisticData` 拼音候选词正常 |
| ✅ | **越狱与侧载生态** | 内置 `Sileo`（11 个国内源，修复添源弹窗闪退）、`TrollStore`（修复持久化 UFS 下 `ldid` 初始化）、`TrollApps`（6 个国内源） |
| ✅ | **天气与基础应用** | 原生 `Weather.app`（Mica `.heic` + `RenderBox`/`WeatherMaps`/`CoreImage` `.metallib`）零闪退流畅滑动；Safari、文件、指南针、百度地图等实机可用 |
| 🟡 | **App Store 与 FairPlay** | 纯机内零虚拟机 `.cred` 自签发 + `redwood_anisetted` + `sapd`（国区）已通中文目录、Apple ID 登录跨重启持久化、**已购 App 零虚拟机下载 / 解密 / 安装并从桌面直接启动**（实测抖音）；未购免费 App 首次「获取」受限于 Apple GSA 对 clean-room `apple-auth v0.1.3` 返回 `ec=-20970`，iCloud / Apple Pay / APNs / iMessage / FaceTime 暂不支持 |
| ✅ | **锁屏密码与钥匙串** | 持久化 `HKS2` keybag（`/private/var/keybags/systembag.kb`）、PBKDF2-HMAC-SHA256 + RFC 3394 AES-256 Key Wrap 真实钥匙串加密、开机 BFU 锁屏、电源键重新上锁与设置页密码管理已实机验证（`bfa95d69`）；Goodix 屏下指纹 Stage 1 `fp=1` 探针已确认 `GPIO 10/23` 受 TZ/XPU 保护，BiometricKit HAL 暂未集成（见[设计文档](devices/thyme/docs/goodix-fod-design.md)） |

### 显示、图形与交互

| 状态 | 模块 | 说明 |
| :---: | --- | --- |
| ✅ | **OLED 显示** | 6.67" 1080×2340 OLED，60/90 Hz（实测 `89.08–89.33 Hz`）TE 同步、DCS 亮度与防黑屏下限；支持默认关闭的 `disp_blank=1|2` 息屏真关显（DCS `0x28+0x10`/`0x11+0x29`）、`dl_scroll_max=1` 慢拖 90 Hz、`fb_swapwait=1|2`、`fb_frameinfo=1`（iOS 16.5 Type 3 TE 同步）、`fb_direct=1`（SM8250 DPU 6.0 `VIG0` + `apps_smmu` `CB4` 零拷贝翻页，1,108 次零错误）与 `fb_direct=2`（4-slot `IOSurface` 零拷贝直扫 + `QSEED3` v3.0 硬件缩放 `1125×2436 → 1080×2340` + DPU 硬件指纹自检守卫，99.79% 缓存命中、`fl=0`、零故障）；推荐日常参数见 [`devices/thyme/daily.args`](devices/thyme/daily.args) |
| ✅ | **GPU OpenGL ES 3.2** | Adreno 650 Mesa/Freedreno + GMU DVFS（305–587 MHz）；App 侧 `EAGLContext` + `CAEAGLLayer` 上屏已通，GPU Check **60 PASS / 8 FAIL（ES1/sharegroup）/ 5 SKIP / 1 CRASH**；新增 `kern.hakios.gmu_pm` 与默认关闭的 `gpu_oob_idle=1|2`、`gpu_slumber=1`（息屏 GX 断电、`3/3` 零错误恢复）与 `gpu_boost=1`（0 ms 触控/提交升频至 `525 MHz`） |
| 🟡 | **Metal 图形栈** | `userland/metal` + `HakiosMetalCA` 支持 `/var/jb/Applications` 与 `/var/hakios/jb/Applications`（百度地图渲染正常），已补齐在途命令缓冲 `IOSurfaceIncrementUseCount` 与 GPU/显示读写串行化（修复抖音画面黑条/撕裂）及 `@apps` 通用 VideoToolbox 软解回退；Metal Check **58–60 PASS / 0 CRASH**，`metal.mps`/`cvtexture`/`spritekit` 持续补齐 |
| ✅ | **触控与物理按键** | FocalTech `FTS521` 多点触控与边缘手势；支持可调 `touch_i2c_us`（实测 `2` 零错误、`kern.hakios.touch_stats`）与默认关闭的 `touch_raw=1` 轻滑直通；电源键、音量键、组合键截屏与唤醒正常 |

### 通信、定位与传感器

| 状态 | 模块 | 说明 |
| :---: | --- | --- |
| 🟡 | **蜂窝与双卡 VoLTE** | 外挂 `SDX55M`（PCIe2/MHI）双卡 LTE 附着（移动 `460-02` / 广电 `460-15`），实机拨通 `1008611` / `10099` VoLTE 并支持抖动缓冲与 PLC/CNG；新增默认关闭的 `pcie2_aspm=1` PCIe2 ASPM L1；单射频 DSDS 副卡抢占断续、5G NR 与来电振铃持续完善 |
| ✅ | **Wi-Fi（QCA6390）** | 2.4/5 GHz WPA2、DHCP/TLS、`CN` 地区码、65 s 锁屏唤醒、断电/踢下线自动重连；新增默认关闭的 `wifi_aspm=1` PCIe0 ASPM L1；WPA3-SAE 与个人热点待完善 |
| ✅ | **蓝牙（QCA6390）** | 3 Mbaud H4、`BlueTool`、耳机配对与 A2DP 播放、跨手机配对已通；HFP/SCO 通话与 AVRCP 按键持续完善 |
| ✅ | **定位（GNSS）** | `SDX55M QMI LOC` + `umi_gnssd` + Wi-Fi 辅助定位，日常定位与地图刷新正常；室外纯卫星 3D 定位持续验收 |
| ✅ | **传感器（SLPI）** | `fastrpc_early` 自愈与 `SNS_SERVICE` 延迟重查；`200 Hz` IMU + `50 Hz` 磁力计 AP 融合（原生指南针/水平仪 1:1 跟手）、前后光感、气压计、计步；新增默认关闭的 `sensor_dyn=1` ReportInterval 动态节流（静置 `backboardd` `21.7% → 0.0%`，`-93.2%`）；ADSP 超声波距离传感器未集成 |
| 🟡 | **NFC 与红外遥控** | 38 kHz NEC 红外（`/dev/hakios-ir`）已通；`/dev/hakios-nfc` NCI 2.0 初始化与 NFC-A 轮询已验证，实体卡读写与 CoreNFC 待通 |

### 影像、音频、电源与调试

| 状态 | 模块 | 说明 |
| :---: | --- | --- |
| 🟡 | **前后摄与闪光灯** | 后摄 108 MP `S5KHMX`（27 MP 输出 + `AK7377` AF/AE/锐度与变焦优化）、前摄 `S5K3T2` 切换、PM8150L 闪光灯与 `mediaserverd` 闪退修复已验证；预览帧率、录像、副摄与 OIS 伺服推进中 |
| ✅ | **音频与线性马达** | 双 `CS35L41` 立体声外放（全局 `hakios_scm_lock` + `EBUSY (-12)` 重试修复冷启动偶发无声、瞬态 I2C 复位与音量重试）+ 顶部听筒通话实时切换、单声道 ADC1 低噪录音（`-47.9 dBFS`）、`AW8697` CoreHaptics 线性震动 |
| 🟡 | **CPU、电池与温控** | 7 核在线 + EPSS 调频（8 核 RAM 启动已验证），`cpu_boost=1|2`、`pmic_fg=2`（`kern.hakios.pmic_fg_live`）、`thermald` 桥接 `com.apple.system.thermalpressurelevel`、`thermal_hid=1` 虚拟 HID 温度传感器（SoC/电池）、`psci_wfi=1` EL3 保持态空闲、`psci_pc=1`（`CPU1..7` `rail-pc` `0x40000004`，4 小时息屏实测 `859,979` 次热复位唤醒零错误、`38.9 °C`、`+53 mA`）、`qtimer_probe`（SM8250 QTimer Frame 0 / SPI 40 路由 `CPU0` 已验证）与 `kern.hakios.soc_sleep`（SM8250 `0x20` 字节 rpmh-stats）已验证；`CPU0` `rail-pc` / `llcc-off`（`0x4000c244`，`aosd > 0`）与 33 W/无线快充推进中 |
| 🟡 | **CDSP 与视频 VPU** | `ADSP` / `SLPI` / `CDSP` TZ 启动与 FastRPC 已通；Venus VPU `venus=6` 已打通 SMMU `CB8`/`SMR6` 零故障映射、`PAS_AUTH_AND_RESET(9)`、`SET_REMOTE_STATE(1,0)`、IRIS2 `hw=0x6010000a` 与干净 AXI 停止/关闭，HFI `SYS_INIT` 待补 `200 MHz` PLL / `mmcx` / NOC 投票 |
| ✅ | **调试与主机连接** | LAN SSH、独立 `boot_b` `usb_gadget=3`（`05ac:12a8` + `lockdown-usb` + 自动配对）与爱思助手/系统 `usbmuxd` 共存及 `hdb --usb`（优先经 `usbmuxd`，兜底 `usb_gadget=2` `libusb-1.0`/WinUSB、`hdb_ssh` 自动重试）、流式安装；新增一键脱敏诊断 `tools/hakios-diag.py` 与本机固件提取/屏幕批次预检 `tools/extract-thyme-fw.py`（`make firmware`） |

---

## 3. 体验与安装

完整分步教程（含分区备份、RAM 启动、UFS 持久化双系统、源码构建、USB 模式与排错）请阅读 **[`docs/user-guide.md`](docs/user-guide.md)**。

### 让 AI Agent 引导体验

```text
请先阅读 https://github.com/printlndarling/hakios-thyme 中的 docs/user-guide.md，先确认我的宿主机系统和启动模式（RAM 版或持久化双系统），提醒我备份分区，然后一步步引导我准备输入并完成启动；涉及任何分区或 boot_b 写入前先等我确认。
```

### 模式 A：RAM Edition（零写入，推荐首次体验）

1. 准备一台已解锁 Bootloader 的小米 10S 并开启 USB 调试，电脑安装 Python 3.8+。
2. 将同一次构建的 `xnu-usb.img`、`hakios-kernel`、`root.apfs`、`system.apfs` 放入 `thyme-bundle/`。
3. 运行一键脚本（首次自动下载 Android Platform-Tools）：
   ```sh
   # Linux / macOS
   sh devices/thyme/ram-boot.sh
   # Windows PowerShell
   .\devices\thyme\ram-boot.bat
   ```

### 模式 B：Installed Edition（UFS 持久化免线双系统）

1. 先运行 `python3 tools/backup-partitions.py` 备份关键分区。
2. 按 [`docs/user-guide.md`](docs/user-guide.md#4-模式-bufs-持久化免线双启动) 划分独立 `darwin` 分区并写入 `boot_b` 独立引导镜像（不修改 `boot_a` 与 Android 数据）。
3. 在 Android 下执行 `adb shell su -c "sh /data/local/tmp/boot-hakios.sh --auto"` 即可一键切入 HakiOS，开机提供 10 秒 OpenCore 菜单，冷重启自动切回 Android `_a`。

> 开源预编译产物（内核 `hakios-kernel` 与 `loader.efi`）发布在 [Releases](https://github.com/printlndarling/hakios-thyme/releases)。本仓库不分发任何 Apple IPSW/闭源框架或厂商固件，需由用户本地提供并组装。

---

## 4. 常见问题

- **会清空 Android 数据吗？** 默认 RAM 版完全零 UFS 写入，重启即回 Android。持久化双系统仅使用独立 `darwin` 分区与 `boot_b`，不修改 `boot_a` 与 Android 数据（仍须先完整备份）。
- **如何从 Android 一键重启进 HakiOS？** 安装完成后执行 `adb shell su -c "sh /data/local/tmp/boot-hakios.sh --auto"`。
- **App Store 为什么能下载已购 App，但首次「获取」未购免费 App 会报错？** 纯机内零虚拟机方案使用开源 clean-room `apple-auth v0.1.3`，目前 Apple GSA 服务端在首次「获取」密码重认证阶段返回 `ec=-20970`。可先在同账号其他 Apple 设备免费领取该 App，再在本机 App Store 点云朵图标零虚拟机下载并桌面直启。
- **为什么不提供完整刷机包？** 请参阅 [`docs/legal/LEGAL.md`](docs/legal/LEGAL.md) 与 [`docs/legal/COMPLIANCE.md`](docs/legal/COMPLIANCE.md)。

---

## 5. 工作原理

主机侧通过 [`tools/sysimage/unpack.sh`](tools/sysimage/unpack.sh) 在本地解包用户自备的官方 iOS 16.5（`20F66`）IPSW，结合从用户自己手机提取的 GPU、Wi-Fi、蓝牙、ADSP/SLPI、相机与基带固件，由 [`userland/build.sh`](userland/build.sh) 组装开源用户态注入库、系统镜像与 `root.apfs` / `system.apfs`。

手机端保留原厂高通 ABL 与 `_a` 槽位的 Android 系统：
- **RAM 启动**：通过 `fastboot boot` 将 Mu-Silicium UEFI 与 [`kernel/xnuloader`](kernel/xnuloader) 载入内存，由 USB 推送 XNU 8796.121.2 内核与 RAM 盘，全程零 UFS 写入。
- **持久化双系统**：从 `boot_b` 启动 Mu-Silicium UEFI 与 `xnuloader`，经 10 秒 OpenCore 菜单引导 XNU 与原版 iOS 16.5 用户态；UFS 独立 `darwin` 分区挂载为只读 APFS `/` 与 `24 GiB` 可写 HFSX `/private/var`，`ab_switch_back()` 与 `bBootLunEn` 保证重启后自动回到 Android `_a`。

---

## 6. 开发与仓库

仓库根目录精简为 **7 个一级目录**，内核、用户态、设备移植、文档与宿主机工具各自收拢在二级目录内：

```text
.
├── .github/                # CI 自动检查（语法、文档、合规、单测、XNU 补丁）与 Release 发布工作流
├── devices/
│   ├── thyme/              # 小米 10S 专属驱动、启动脚本、CHECKLIST 与设备文档
│   ├── qemu/               # QEMU 虚拟设备配置
│   └── socs/               # SoC 公共层说明与配置
├── docs/
│   ├── user-guide.md       # 快速开始与完整体验指南
│   ├── legal/              # NOTICE、合规清单、法律声明、第三方许可与社区规范
│   ├── i18n/               # 英文与乌克兰语 README
│   └── ...                 # 架构、启动参数、安全安装、移植手册
├── kernel/
│   ├── xnu/                # XNU 8796.121.2 补丁集与驱动同步脚本
│   ├── xnu-deps/           # Linux/macOS 交叉编译依赖与工具链封装
│   ├── drivers/            # 通用外设驱动（按子系统分类）
│   ├── wifi/               # Linux Wi-Fi 兼容层（ath11k）
│   ├── configs/            # 内核 defconfig、配置片段与 boot-args 校验表
│   └── xnuloader/          # UEFI 引导器、OpenCore 菜单与 payload 打包工具
├── prebuilt/               # 开源预编译内核、loader 与用户态组件
├── tools/
│   ├── scripts/            # 顶层运行与构建脚本（xl、mkxnuimg.py、xnu-build.sh、xnu-env.sh）
│   ├── qemu/               # QEMU 自动化测试脚本
│   ├── sysimage/           # 本地 IPSW 解包与文件筛选脚本
│   └── ...                 # 分区备份、HDB 调试桥、APFS 工具、CI 校验与单元测试
├── userland/
│   ├── metal/              # Adreno Metal 命令层与编译器桥接
│   └── ...                 # 开源用户态服务、注入库（eagl/HakiosMetalCA/anisette）与构建脚本
├── Makefile                # 顶层构建入口（make help 查看全部目标）
├── CHANGELOG.md            # 版本与里程碑变更日志
├── VERSION                 # 内核版本号定义
└── LICENSE                 # 顶层 MIT 许可（XNU 派生部分遵循 APSL 2.0）
```

### 致谢与协议

- **上游与参考**：基于 [`oosexgang/hakios-xnu-kernel`](https://github.com/oosexgang/hakios-xnu-kernel) 构建；UEFI 基于 [Project Silicium](https://github.com/Project-Silicium) 的 Mu-Silicium；零虚拟机 FairPlay 凭证方案参考了 [`GIT-LINCC/nx789j-hakios-ios26`](https://github.com/GIT-LINCC/nx789j-hakios-ios26)。
- **开源许可**：XNU 补丁及派生代码遵循 [APSL 2.0](docs/LICENSE.APSL)，其余原创代码遵循 [MIT](LICENSE)。详见 [NOTICE](docs/legal/NOTICE)、[第三方许可](docs/legal/THIRD_PARTY_LICENSES.md)、[合规清单](docs/legal/COMPLIANCE.md) 与 [法律声明](docs/legal/LEGAL.md)。

---

## 7. 免责声明

<details>

<summary>下载、构建、安装或使用本项目，即表示你已阅读并同意以下条款（点击展开）</summary>

- 本项目仍处于实验阶段，按现状提供，不附带任何明示或默示的担保，包括但不限于适销性、特定用途适用性与不侵权的担保。
- 解锁 Bootloader、修改分区表与刷入第三方引导镜像存在风险，可能导致数据丢失、设备无法启动或影响保修；操作前请自行完整备份并评估风险。
- 作者与贡献者不对因使用或误用本项目及其工具脚本而产生的任何直接或间接损失承担责任。
- 本项目为独立技术研究项目，**与 Apple Inc.、Xiaomi 及 Qualcomm 没有任何关联或背书关系**；仓库与 Release 不包含也不分发任何 iOS 系统文件与手机厂商固件，相关文件须由使用者自行合法获取并遵守对应许可协议。

</details>

---

## 8. Star History

[![Star History Chart](https://api.star-history.com/chart?repos=printlndarling/hakios-thyme&type=date&legend=top-left)](https://www.star-history.com/?repos=printlndarling%2Fhakios-thyme&type=date&legend=top-left)
