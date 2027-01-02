# 小米 10S（`thyme`）HakiOS 快速开始与体验指南

本指南覆盖 **RAM 临时启动版（推荐新手）** 与 **UFS 持久化免线双启动版** 的完整准备、备份、启动、源码构建与调试流程。

> [!WARNING]
> 本项目仍处于实验阶段。涉及分区或 `boot_b` 写入前，**请务必先完整备份关键分区与个人数据**。严禁修改 `boot_a` 或基带校准分区（`modemst1/2`、`fsg`、`persist`）。

---

## 1. 环境与前置条件

- **手机**：已解锁 Bootloader 的小米 10S（`thyme`，SM8250-AC），处于 Android 系统并已开启、授权 **USB 调试**（持久化双系统另需 root）。
- **电量与线缆**：建议电量 ≥ 40%、电池温度 < 40 °C，使用可靠数据线直连主板 USB 口。
- **电脑**：Windows / Linux / macOS，安装 **Python 3.8+**。首次运行启动脚本时会自动下载 [Google Platform-Tools](https://developer.android.com/tools/releases/platform-tools) 至本地缓存。
- **合规输入**（需自行准备，本仓库与 Release **均不分发**）：
  - `iPhone10,3_16.5_Restore.ipsw`（用于本地解包未修改的 iOS 16.5 用户态，以及提取 `Firmware/Mav17-*.Release.bbfw` 作为 `fw-baseband/Mav17/`）
  - 从自己手机提取的硬件固件（`fw-gpu`、`fw-wifi`、`fw-bluetooth`、`fw-audio`、`fw-camera`、`fw-haptic`、`fw-slpi`、`fw-sensors`、`fw-modem-sdx55m`、`fw-modem/image` 等）：
    - `fw-wifi/qca6390/` 至少包含 `amss20.bin`、`m3.bin`（`0x411bc` 字节）、`bd_j2s.elf`、`regdb.bin`、`Data.msc`、`WCNSS_qcom_cfg.ini`
    - `fw-wifi/network`：两行纯文本（第一行 Wi-Fi 名称，第二行密码），权限 `0600`，已在 `.gitignore` 中，**切勿提交或分享**
    - `fw-modem-sdx55m/` 需包含 `sbl1.mbn`、`apps.mbn`、`qdsp6sw.mbn`、`aop.mbn`、`tz.mbn`、`acdb.mbn`、`hyp.mbn`、`mdmddr.mbn`、`multi_image.mbn`、`multi_image_qti.mbn`、`apdp.mbn`、`devcfg.mbn`、`efs1.bin`、`efs2.bin`、`efs3.bin`、`sec.elf`
    - `fw-modem/image/modem_pr/` 来自手机 `/vendor/firmware_mnt/image/modem_pr`（含 `mcfg` 与 `so`）
    - `fw-baseband/Mav17/` 从你自己的 `iPhone10,3_16.5_Restore.ipsw` 中 `Firmware/Mav17-*.Release.bbfw` 解出

---

## 2. 必做：备份关键分区

在任何 UFS 或 `boot_b` 写入之前，先使用只读备份工具保存原厂分区与校验值：

```sh
python3 tools/backup-partitions.py
```

备份目录会包含 SHA-256 校验清单与人工恢复说明 `restore.txt`。该脚本默认只读取、不向手机写入任何数据。

---

## 3. 模式 A：RAM 临时启动（零风险，推荐）

RAM 版完全运行在内存中，**不修改手机 UFS 分区与 Android 用户数据**，重启即可回到 Android。

1. 将同一次构建产出的 4 个文件放入仓库根目录下的 `thyme-bundle/`：
   - `xnu-usb.img`
   - `hakios-kernel`
   - `root.apfs`
   - `system.apfs`
2. 按宿主机系统执行一键启动：
   - **Windows**（双击或 PowerShell 运行）：
     ```powershell
     .\devices\thyme\ram-boot.bat
     ```
   - **Linux / macOS**：
     ```sh
     sh devices/thyme/ram-boot.sh
     ```
3. 若有获授权的私有 HTTPS 清单，可附加 `--bundle-url` 自动下载并校验 SHA-256：
   ```sh
   sh devices/thyme/ram-boot.sh --bundle-url https://your-host/thyme-ram-boot.json
   ```

> 详细参数与异常排查见 [`devices/thyme/docs/ram-boot.md`](../devices/thyme/docs/ram-boot.md)。

---

## 4. 模式 B：UFS 持久化免线双启动

UFS 持久化版将 iOS 系统与 `/private/var`（`24 GiB` HFSX）存放在独立 `darwin` 分区，Android 保留在 `_a` 槽位，HakiOS 引导镜像写入闲置 `_b` 槽位（`boot_b`）。

- **开机菜单**：进入 `boot_b` 后显示 10 秒 OpenCore 引导菜单；超时或选择返回时自动调用 `ab_switch_back()` 恢复 `_a` 槽位、同步 `vbmeta_system` 并切回 UFS `bBootLunEn=1`，免电脑回到 Android。
- **从 Android 一键重启进入 HakiOS**：
  ```sh
  adb shell su -c "sh /data/local/tmp/boot-hakios.sh"
  # 零触控直进 HakiOS（写入一次性 HAKIOS_AUTO_ONCE 标记，跳过菜单倒计时）
  adb shell su -c "sh /data/local/tmp/boot-hakios.sh --auto"
  ```
- **安全与回滚**：
  - 始终通过 `fastboot flash boot_b <image>` 更新 HakiOS 引导，**不要覆盖 `boot_a`**。
  - 若需彻底卸载并回收空间，按 [`docs/install-safe.md`](install-safe.md) 写回备份的 GPT 与原厂分区表。
  - 分区规划与校验脚本：`python3 tools/userdata-carve.py`（仅打印手工命令，默认不写手机）。

---

## 5. 从源码构建（Linux / WSL2）

1. 检查构建环境并选择 `thyme` 配置：
   ```sh
   make doctor
   make thyme_defconfig
   ```
   然后从**你自己的小米 10S** 提取本机厂商固件并校验面板批次（不会读取或覆盖 `fw-wifi/network`）：
   ```sh
   # 只读预检：检查设备代号、底包/基带与屏幕批次（0A/0B/未知屏）
   python3 tools/extract-thyme-fw.py --preflight
   # 一键提取手机固件（fw-gpu/fw-wifi qca6390/fw-audio/fw-modem-sdx55m/fw-modem/image 等）并校验
   python3 tools/extract-thyme-fw.py --pull
   # 仅离线校验本地 fw-* 目录完整性
   python3 tools/extract-thyme-fw.py --check
   ```
   脚本自动拉取手机端固件，但以下两项需要手动准备，否则 `--check` 会报告 `MISSING`：
   - `fw-wifi/network`（两行：Wi-Fi 名称、密码；`chmod 600 fw-wifi/network`；不提交）
     ```sh
     printf '%s\n%s\n' '你的Wi-Fi名称' '你的Wi-Fi密码' > fw-wifi/network
     chmod 600 fw-wifi/network
     ```
   - `fw-baseband/Mav17/`（Apple 基带固件，来自你自己的 iOS 16.5 IPSW）
     ```sh
     unzip -p /path/to/iPhone10,3_16.5_Restore.ipsw 'Firmware/Mav17-*.Release.bbfw' > /tmp/Mav17.zip
     mkdir -p fw-baseband/Mav17
     unzip -o /tmp/Mav17.zip -d fw-baseband/Mav17
     ```
2. 本地解包你自备的 iOS 16.5 IPSW：
   ```sh
   make unpack IPSW=/path/to/iPhone10,3_16.5_Restore.ipsw
   ```
3. 构建 XNU 内核（修改 `devices/thyme/drivers/` 后自动同步并更新 `./hakios-kernel`）：
   ```sh
   # 先生成 QCA6390 Wi-Fi 驱动的内核对象 kernel/xnu-deps/build/ath11k/out/ath11k.o；
   # 缺少它时内核仍能编译，但运行时 Wi-Fi 驱动会提示 "lx: THE DRIVER IS NOT BUILT IN" 且无 Wi-Fi。
   tools/mk-ath11k.sh
   # 若首次构建提示缺 libpthread_kext.a，先执行 kernel/xnu-deps/setup.sh --stage2
   tools/make-kernel.sh -j8
   ```
4. 构建用户态、Metal 插件与镜像：
   ```sh
   # 源码构建前置依赖：Mesa（GL/Metal 编译器）、AMR（VoLTE volte_rtp）与 /var/jb（RAM 版 HDB SSH）
   tools/mk-mesa.sh
   tools/mk-amr.sh
   tools/mk-jb.sh

   # 可选：启用第三方 App Metal（metal_apps=2）
   ninja -C kernel/xnu-deps/build/mesa/build-softpipe-freedreno src/compiler/air/libair.a
   source ./tools/scripts/xnu-env.sh && make -C userland/metal ios MESA=1

   # 可选但 App Store / 天气需要：构建 sapd 与 SAP 缓存（详见 tools/sapd/README.md）
   export SDK="$THEOS/sdks/iPhoneOS16.5.sdk"
   export LD64="$THEOS/toolchain/linux/iphone/bin/ld"
   export SAPD_DIR="$HOME/hakios-build/sapd"
   tools/sapd/build-ios.sh "$SAPD_DIR"

   # RAM 版：同时生成 root.apfs 与 system.apfs（userland/root.apfs、userland/system.apfs）
   SYSTEM=1 SDX55=1 STOREFRONT=1 SCENE=ssh METAL_PLUGIN=ca \
     SAPD_DIR="$HOME/hakios-build/sapd" ./devices/thyme/build-root.sh

   # UFS 持久化版（需保持 standalone-payload.bin <= 66,060,288 字节）
   # SLIM_VAR_LIBS=1 将 libOSMesa.8.dylib / HakiosMetal / ldid 与 adsp.* / slpi.* 移至 /private/var/hakios/{lib,fw}/（由 tools/ufs-seed-var.sh 同步，boot_b 未压缩体积可压至 ~40 MB）
   cd userland
   env -u SHARE SLIM_VAR_LIBS=1 REST=1 BLUETOOTH=1 ADSP=1 GL=1 STOREFRONT=1 DEVICE=thyme \
     METAL_PLUGIN=ca NO_JB=1 FLASHBOOT=1 CRYPTEXES=flash SLPI=1 RC_JOBS=rc.jobs.ssh ./build.sh
   ```
   RAM 构建参数说明：
   - `SYSTEM=1` 同时构建 `system.apfs`；若存在 `fw-modem-sdx55m/qdsp6sw.mbn`，`build-root.sh` 会自动补 `SDX55=1`，把 SDX55M 基带启动镜像（`fw-modem-sdx55m/`）放进 system.apfs 的 `/fw/modem`，把 `fw-modem/image/` 放进 `/fw/image`，把 `fw-baseband/Mav17/` 放进 `/usr/local/standalone/firmware/Baseband/Mav17` 及 preboot 路径。缺少这些输入时基带不会启动，蜂窝不可用。
   - `STOREFRONT=1` 向 root.apfs 安装 store/mescal/fairplay/mad/installd 等 shim 并启用 App Store / 天气注入；`SAPD_DIR` 将 `sapd-ios` 与 `sap-cache` 放进 system.apfs 的 `/usr/local/sapd` 与 `/usr/local/sapd-home/...`。两者都不会被 `build-root.sh` 自动补上；缺少 `STOREFRONT=1` 或 `SAPD_DIR` 时 App Store 会显示“无法连接 App Store”、天气显示“无天气数据”。可选环境变量 `ANI_DEPS`（默认 `$HOME/hakios-build/anisette-deps`）用于编入纯机内 `redwood_anisetted` 与 `libhakios.anisette.dylib`（无 Mac 登录/下载 App Store）。
   - **UFS 持久化卷 `/private/var` 的首次准备**：UFS 版的 `/private/var` 在 `darwin` 分区的 HFSX 数据卷上，不会被每次刷写的 `root.apfs` 覆盖。首次进入 UFS 后（HDB SSH 可达时），推荐一键同步运行资产（支持 `--dry-run` 预演）：
     ```sh
     tools/ufs-seed-var.sh --host <手机IP> --sapd-dir "$HOME/hakios-build/sapd"
     ```
     脚本会同步以下目录（`devices/thyme/tools/boot-hakios.sh` 亦已自动兼容 KernelSU / Magisk / APatch 的 `bootctl` 路径）：
     - UFS 启动后挂载在 `/private/var` 下的 `/private/var/hakios/fw/modem/`：`fw-modem-sdx55m/` 全部文件（须含 `qdsp6sw.mbn`、`*.mbn`、`efs*.bin`、`sec.elf`）
     - `/private/var/hakios/fw/image/`：`fw-modem/image/` 全部文件
     - `/private/var/hakios/usr_local/sapd`：构建出的 `sapd-ios`（`0755`）
     - `/private/var/hakios/usr_local/sapd-home/Library/Caches/ipatool/sap/apple-assets-v2/`：`CommerceCore`、`CommerceKit`、`CoreFP`、`CoreFP.icxs`
     - `/private/var/hakios/usr_local/standalone/firmware/Baseband/Mav17/`：`fw-baseband/Mav17/` 全部文件（10 个）
     - `/private/var/hakios-store.conf`、`/private/var/hakios/bin/redwood_anisetted`（`0755`）、`/private/var/hakios_sapd/anisette_url.txt`（内容 `http://127.0.0.1:6969`）会由 `var.skel` 在首次启动时创建；若旧镜像曾留下不可执行的 anisetted 副本，先删除它让下次启动重建。
   - UFS 独立版 `pcie2` 驱动会在启动基带前等待 `/fw/modem/qdsp6sw.mbn` 出现（最多 120 秒），因此持久卷中的 modem 固件必须先准备好；`root.apfs` 的 `/etc/inject.conf` 中已把 `libhakios.store.dylib` 注入 `appstored`、`amsaccountsd`、`AppStore`，无需在运行中用 `kern.exec_inject` 手工改写。
   - 若 RAM 启动使用 `thyme-bundle/`，重建后把新的 4 个文件（`hakios-kernel`、`root.apfs`、`system.apfs`、`xnu-usb.img`）重新复制进去，并确保 payload ≤ `66,060,288` 字节。
5. 准备独立引导前置文件并打包 `xnu-standalone.img`（用于 `boot_b`，默认使用经真机验证的 [`devices/thyme/daily.args`](../devices/thyme/daily.args)；若屏幕出现异常闪烁或需保守排错，可改用 [`devices/thyme/ram.args`](../devices/thyme/ram.args) 并将 `fb_hz=60`）：
   - `kernel/xnuloader/loader-thyme.efi`：运行 `make loader`（或 `kernel/xnuloader/build.sh`）生成，或从 Release 包提取。
   - `devices/thyme/prebuilt/SILICIUM_UEFI.fd`：运行 `devices/thyme/uefi/apply.sh` + `devices/thyme/uefi/build.sh` 构建（需 `THYME_DTB`、`THYME_XBL`），或从 Release 包提取。
   - `out/thyme-boot/shim.bin`：从 `devices/thyme/tools/bootshim.S` 编译（`aarch64-linux-gnu-as -defsym FD_BASE=0x9fc00000 -defsym FD_SIZE=0x300000 devices/thyme/tools/bootshim.S -o out/thyme-boot/shim.o && aarch64-linux-gnu-objcopy -O binary out/thyme-boot/shim.o out/thyme-boot/shim.bin`）。
   ```sh
   mkdir -p out/thyme-darwin
   cp userland/root.apfs out/thyme-darwin/root-flash-nojb.apfs
   cp userland/flashboot.apfs out/thyme-darwin/flashboot-nojb.apfs
   ARGS=$(sed -E 's/(^| )bootcpu=7( |$)/\1bootcpu=0\2/; s/(^| )cpus=7( |$)/\1cpus=8\2/' devices/thyme/daily.args)
   python3 kernel/xnuloader/mkpayload.py \
     -o out/thyme-darwin/standalone-payload.bin \
     loader.efi=kernel/xnuloader/loader-thyme.efi \
     kernel=./hakios-kernel \
     ramdisk=out/thyme-darwin/root-flash-nojb.apfs \
     resident=out/thyme-darwin/flashboot-nojb.apfs \
     --cmdline "$ARGS ufs=2 ufs_native=1 ufs_write=1 ufs_native_write=1 root_apfs=ufs_darwin var_hfs=ufs_darwin_data pcie2_test=1 pcie2_bhi=2 pcie2_msi=1 pcie2_sid=5 pcie2_mhi=2 pcie2_nr=1 pcie2_no_sms=1 metal=1 metal_apps=2"
   python3 tools/scripts/mkxnuimg.py -d thyme --fd-base 0x9fc00000 --fd-size 0x300000 --payload-base 0xf0000000 \
     --shim out/thyme-boot/shim.bin -p out/thyme-darwin/standalone-payload.bin \
     -o out/thyme-darwin/xnu-standalone.img
   ```
   > 说明：`devices/thyme/daily.args` 已内置 `usb_gadget=3`（无需重复追加）。`metal=1 metal_apps=2` 用于启用第三方 App Metal 渲染（已实机验证百度地图 / 王者荣耀）；如需保守排错可先移除。

> **已知问题、面板批次与构建混搭警示**：
> - **屏幕批次与异常闪烁**：小米 10S 存在原厂 `42_02_0a` / `42_02_0b` 与售后替换屏；未知/第三方屏强开 `fb_hz=90` 可能引发闪烁或色偏，请先跑预检确认并保底使用 `fb_hz=60`。`fb_direct=2` 已内置 DPU 6.0 硬件指纹自检守卫，若底包 `abl` 初始状态不符会自动回退到标准兼容路径。
> - **严禁混搭产物与跨版本固件**：`prebuilt/` 仅包含内核、`loader.efi` 与基础 dylib，**不含**完整 `root.apfs`/`system.apfs` 或厂商固件。混用旧版用户态镜像或他机提取的 `fw-*` 可能导致卡顿、无声或 PIL 鉴权失败；请始终使用同一提交构建产物与本机提取的固件。
> - **一键脱敏诊断**：反馈卡顿、闪烁或启动问题前，请运行：
>   ```sh
>   python3 tools/hakios-diag.py
>   ```
>   脚本会自动从 ADB/SSH 采集面板批次、启动参数、`dpu_probe`/`fb_probe`/`gmu_pm` 并自动脱敏（隐藏 MAC/IMEI/邮箱/序列号/密码），可直接粘贴至 GitHub Bug Report。

> **OpenCore 选 iOS 卡住 / 无法进系统的常见原因**：
> 1. `xnu-standalone.img` 未压缩体积超过 `66,030,000 B`（须控制在限制内）。
> 2. `--cmdline` 超过 `780 B`（`loader-thyme.efi` 会前置约 `225 B` 参数，总长度超过 `BOOT_LINE_LENGTH=1024` 会导致引导失败退回 Android）。
> 3. 未提前创建/灌入 `ufs_darwin`（APFS `/`）与 `ufs_darwin_data`（HFSX `/private/var`）分区，或独立版误用 `bootcpu=7 cpus=7`（独立版需 `bootcpu=0 cpus=8`）。
> 4. 刷入 `boot_b` 后忘记执行 `fastboot set_active a`（清除 `slot-unbootable:a`）。
> 5. **菜单选 Android 循环回到菜单**（日志见 `ab: no unit with boot_a and boot_b in a sound GPT`）：这通常不是 GPT 损坏，而是外部精简 UEFI FD 缺少内置 UFS Block I/O；`loader.c` 现已支持在菜单与 A/B 切槽前自动拉起 payload 内置的 `ufsdriver=`（`UFSDxe`），并在 `ab_switch_back()` 失败时显式弹窗报错（USB 连接下直接停留在 `xnuloader` 供 `oem log` 抓日志），不再静默重启循环。

> 预编译开源产物（内核与 `xnuloader`）可从 [Releases](https://github.com/printlndarling/hakios-thyme/releases) 获取，用于跳过内核编译步骤。

---

## 6. 调试、USB 模式与常见问题

### Wi-Fi HDB SSH（默认推荐，保留内核实时日志）

```sh
python3 tools/hdb.py --host <手机IP> shell -- /var/jb/bin/sh -c 'uname -a; uptime'
```

- 启动应用：`/var/jb/usr/bin/uiopen -b <bundle_id>`
- 触控自动化：`/redwood/bin/rwtouch tap <0..1> <0..1>`、`swipe`
- 实时截图（`xnuloader` USB 模式下）：`./tools/scripts/xl screenshot out.png`

### USB 模式切换

| 启动参数 | 模式 | 用途 |
|---|---|---|
| 默认 | `xnuloader` USB 日志通道 | 查看 `.live` 内核实时日志与 `./tools/scripts/xl screenshot`，用户态走 Wi-Fi SSH |
| `XL_USB_HANDOFF=1 usb_gadget=2` | 纯 USB HDB (`1209:0001`) | `tools/hdb.py --usb` 直连（Linux 原生 `libusb-1.0` / Windows WinUSB） |
| `usb_gadget=3` | Apple 设备模拟 (`05ac:12a8`) | PC 端爱思助手识别、电池/诊断读取、流式 TLS 安装 IPA |

### 大体积 IPA 安装

RAM 环境下 `/private/var` 容量有限，建议用单份流式解包方式直接写入 `/var/jb/Applications`（或持久化 `/var/hakios/jb/Applications`），再用 `/var/jb/Applications/TrollStore.app/ldid -s` 签名并执行 `/var/jb/usr/bin/uicache -a`。

### 可选流畅度与省电参数（全部默认关闭）

以下参数在真机上已通过验证，**默认均为 `0`（不改变默认启动行为）**，可按需追加到 `--cmdline` 中进行体验或 A/B 对比：

- **显示与流畅度**：`fb_direct=1`（SM8250 DPU 6.0 `VIG0` 零拷贝翻页）、`fb_frameinfo=1`（iOS 16.5 Type 3 TE 同步）、`fb_swapwait=2`（带 flags 的 `SwapWait`）、`dl_scroll_max=1`（慢拖 90 Hz）、`gpu_boost=1`（0 ms 触控/提交 GPU 升频）
- **息屏省电与散热**：`disp_blank=2`（OLED DCS 关显与睡眠）、`gpu_slumber=1`（息屏 GPU GX 断电）、`sensor_dyn=1`（SLPI 按 `ReportInterval` 动态节流）、`psci_wfi=1`（EL3 保持态空闲）、`psci_pc=1`（息屏期间 `CPU1..7` `rail-pc` 断电，4 h 浸泡 `859,979` 次唤醒零错误）、`wifi_aspm=1` / `pcie2_aspm=1`（PCIe0/2 ASPM L1）
- **注意长度上限**：同时开启较多参数时，请确保 `--cmdline` 总长度 `<= 780 B`（可省略默认 `0` 的 `thermal_stop=0 thermal_rise_stop=0 touch_lat=0 battery_stop_poll=30` 等），否则加上 `loader-thyme.efi` 前置的 ~225 B 会超过 `BOOT_LINE_LENGTH=1024`。

### 常见问题

- **进入 Fastboot 后电脑识别不到手机？** 检查数据线是否直连主板 USB 口；Windows 请安装 Android Bootloader / WinUSB 驱动；Linux 请配置 `udev` 规则。
- **为什么不提供完整刷机包下载？** 本项目严格遵守合规边界，不包含 Apple IPSW/dyld/闭源框架与高通/小米闭源固件，详见 [`docs/legal/LEGAL.md`](legal/LEGAL.md) 与 [`docs/legal/COMPLIANCE.md`](legal/COMPLIANCE.md)。
- **需要更多排错细节？** 查看 [`devices/thyme/docs/debug.md`](../devices/thyme/docs/debug.md) 与 [`devices/thyme/CHECKLIST.md`](../devices/thyme/CHECKLIST.md)。
