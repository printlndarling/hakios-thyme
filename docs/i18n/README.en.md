<div align="center">

# HakiOS — Xiaomi Mi 10S (`thyme`)

**Apple's open-source Darwin/XNU kernel and unmodified iOS 16.5 userland on a physical Xiaomi Mi 10S (Snapdragon 870 / SM8250-AC)**

[![Release](https://img.shields.io/github/v/release/printlndarling/hakios-thyme?include_prereleases&style=flat-square&label=release)](https://github.com/printlndarling/hakios-thyme/releases/latest)
[![CI](https://img.shields.io/github/actions/workflow/status/printlndarling/hakios-thyme/ci.yml?branch=main&style=flat-square&label=CI)](https://github.com/printlndarling/hakios-thyme/actions/workflows/ci.yml)
![Device](https://img.shields.io/badge/Device-Xiaomi%20Mi%2010S%20(thyme)-FF6900?style=flat-square)
![SoC](https://img.shields.io/badge/SoC-SM8250--AC%20(SD870)-3253DC?style=flat-square)
![Kernel](https://img.shields.io/badge/XNU-8796.121.2%20(iOS%2016.5)-000000?style=flat-square)
[![License](https://img.shields.io/badge/License-APSL--2.0%20%2F%20MIT-blue?style=flat-square)](../../LICENSE)

[中文](../../README.md) · English · [Українська](README.uk.md)

[Highlights](#1-highlights) · [Status](#2-support-status) · [Quick Start](#3-quick-start) · [FAQ](#4-faq) · [Layout](#5-repository-layout) · [Legal](#6-legal--credits)

</div>

> **Experimental**: Long-term maintained Xiaomi Mi 10S (`thyme`) port based on [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel). Default **RAM Edition** makes zero UFS writes (reboot returns to Android). Installed dual-boot uses only an isolated `darwin` partition and `boot_b` — always back up your partitions first.

---

## 1. Highlights

- **Comprehensive On-Device Bring-Up**: 60 Hz TE-synced OLED, Adreno 650 HW rendering + GMU DVFS, FTS521 multi-touch, dual CS35L41 stereo + low-noise mono mic + AW8697 haptics, rear/front cameras (AF/AE/flash), 2.4/5 GHz Wi-Fi, Bluetooth A2DP, 200 Hz SLPI sensors & Compass/Level, CDSP, and IR blaster.
- **App-Level OpenGL ES 3.2, Metal & Media**: `EAGLContext` runs directly on Adreno FD650 Mesa Freedreno (`SystemCheck` GPU Check **60+ PASS**, including `es2/es3.screen` at 33–34 fps, 4× MSAA, GLKit, and ETC2/ASTC/DXT textures); `userland/metal` with `metal_apps=2` hits **58–60 PASS / 0 CRASH** on Metal Check, with serialized GPU-display surface reads/writes (fixing Douyin black bars/tearing), in-flight `IOSurfaceIncrementUseCount` holds, and `@apps` VideoToolbox software fallback.
- **Passcode, Keychain & Zero-VM App Store**: Persistent `HKS2` keybag + PBKDF2-HMAC-SHA256 + RFC 3394 AES-256 Key Wrap keychain, boot BFU lockscreen, and power-button re-lock are verified on hardware (`bfa95d69`). On-device zero-VM FairPlay `.cred` self-enrollment downloads, decrypts, re-signs, and launches owned App Store apps directly from SpringBoard (Douyin verified).
- **Dual Delivery Modes**: Zero-risk USB **RAM Edition** and verified **UFS Installed Edition** (`boot_b` + 10 s OpenCore Boot Menu + `ab_switch_back()` / `bBootLunEn` auto-return to Android `_a` + zero-touch `boot-hakios.sh --auto`).
- **Ready-to-Use Ecosystem & Tooling**: Simplified Chinese UI with all 6 `PingFangSC` weights & Pinyin input, **Sileo (11 CN repos)**, **TrollStore (`ldid`)**, **TrollApps**; LAN SSH, native Linux `libusb-1.0` / Windows WinUSB `hdb --usb`, and `usb_gadget=3` i4Tools recognition.

---

## 2. Support Status

✅ Verified on Mi 10S　🟡 Working / In Progress　❌ Not yet supported

> Granular acceptance items and logs live in [`devices/thyme/CHECKLIST.md`](../../devices/thyme/CHECKLIST.md); P0–P2 optimization, thermal, and deep-sleep measurements live in [`devices/thyme/docs/p0-p2-optimization.md`](../../devices/thyme/docs/p0-p2-optimization.md); recent milestones are tracked in [`CHANGELOG.md`](../../CHANGELOG.md).

| Status | Subsystem | Details |
| :---: | --- | --- |
| ✅ | **Boot & SpringBoard** | Both RAM boot and persistent UFS dual-boot reach `launchd`, `backboardd`, and SpringBoard; denying `coreduetd`/`biomed` drops idle load to ~1.2 |
| ✅ | **Display & Touch** | 1080×2340 OLED, 60/90 Hz (`89.08–89.33 Hz` measured) TE-synced, DCS brightness with non-blackout floor, default-off `disp_blank=1|2` (DCS `0x28+0x10`/`0x11+0x29`), `dl_scroll_max=1` (slow-drag 90 Hz), `fb_swapwait=1|2`, `fb_frameinfo=1` (iOS 16.5 Type 3 TE pacing), `fb_direct=1` (SM8250 DPU 6.0 `VIG0` + `apps_smmu` `CB4` zero-copy page-flip, 1,108 flips / 0 errs), and `fb_direct=2` (4-slot `IOSurface` zero-copy + `QSEED3` v3.0 HW downscale `1125×2436 → 1080×2340` + DPU fingerprint self-check guard, 99.79% cache hit, `fl=0`, 0 faults); recommended daily profile in [`devices/thyme/daily.args`](../../devices/thyme/daily.args); FTS521 multi-touch with tunable `touch_i2c_us` (`2` verified, 0 errors), default-off `touch_raw=1`, and physical keys |
| ✅ | **GPU OpenGL ES 3.2** | Adreno 650 Mesa/Freedreno + GMU DVFS (305–587 MHz); app `EAGLContext` + `CAEAGLLayer` presentation passes **60 PASS / 8 FAIL (ES1/sharegroup) / 5 SKIP / 1 CRASH** on GPU Check, with serialized GPU-display surface reads/writes (`760eb55d`), `kern.hakios.gmu_pm`, and default-off `gpu_oob_idle=1|2`, `gpu_slumber=1` (screen-blank GX collapse, `3/3` resumes / 0 errs), and `gpu_boost=1` (0 ms touch/submit boost to `525 MHz`) |
| 🟡 | **Metal & Video** | `userland/metal` + `HakiosMetalCA` covers `/var/jb/Applications` & `/var/hakios/jb/Applications` (Baidu Maps verified), in-flight `IOSurfaceIncrementUseCount` hold (`d181db49`), and `@apps` VideoToolbox software fallback (`54c5dce5`); **58–60 PASS / 0 CRASH** on Metal Check, `metal.mps`/`cvtexture`/`spritekit` remain |
| ✅ | **Audio & Haptics** | Dual CS35L41 speakers (global `hakios_scm_lock` + `EBUSY (-12)` retry fixing intermittent silent boots, transient I2C reset fix, volume retry, and HALO restart cleanup), Bluetooth A2DP, AW8697 haptics, mono ADC1 mic (`-47.9 dBFS`), live VoLTE earpiece/speakerphone switching |
| ✅ | **Camera & Torch** | Rear/front preview & switch, PM8150L flash, rear AE/AF fixes, `MD_ZOOM` sharpening, and `mediaserverd` `BWMultiFilterThumbnailNode` crash fix |
| ✅ | **Wi-Fi (QCA6390)** | 2.4/5 GHz WPA2, DHCP/TLS, `CN` locale, 65 s lock/wake, AP deauth & power auto-rejoin; default-off `wifi_aspm=1` PCIe0 ASPM L1 |
| ✅ | **Sensors (SLPI)** | `fastrpc_early` auto-retry & delayed `SNS_SERVICE` lookup; `200 Hz` IMU + `50 Hz` mag AP fusion (1:1 Compass & Level), ALS & baro; default-off `sensor_dyn=1` ReportInterval throttling (idle `backboardd` `21.7% → 0.0%`, `-93.2%`) |
| ✅ | **CDSP / IR / RTC / WDT** | CDSP TZ boot & FastRPC, 38 kHz NEC IR, SPMI RTC sync, TRNG, APSS watchdog |
| ✅ | **Ecosystem & Debug** | Sileo (Add Source modal fix), TrollStore (persistent UFS `ldid` auto-setup fix), TrollApps; LAN SSH, standalone `boot_b` `usb_gadget=3` (`05ac:12a8` + `lockdown-usb` + auto-pair) shared between i4Tools / system `usbmuxd` and `hdb --usb` (queries `usbmuxd` first, with `libusb-1.0`/WinUSB fallback for `usb_gadget=2` + `hdb_ssh` auto-retry), streaming-TLS IPA install, `tools/hakios-diag.py` sanitized diagnostic collector, and `tools/extract-thyme-fw.py` (`make firmware`) on-device firmware extraction & panel preflight |
| 🟡 | **CPU & Thermal** | 7 cores active + EPSS scaling (8-core verified), `cpu_boost=1|2`, `pmic_fg=2` (`kern.hakios.pmic_fg_live`), `thermald` (`com.apple.system.thermalpressurelevel`), default-off `thermal_hid=1` virtual HID temperature sensors (SoC/battery), `psci_wfi=1` EL3 retention idle, `psci_pc=1` (`CPU1..7` `rail-pc` `0x40000004`, 4 h screen-off soak: `859,979` warm-reset wakes / 0 errs, `38.9 °C`, `+53 mA`), `qtimer_probe` (SM8250 QTimer Frame 0 / SPI 40 routed to `CPU0`), and `kern.hakios.soc_sleep` (SM8250 `0x20`-byte rpmh-stats) verified; `CPU0` `rail-pc` / `llcc-off` (`0x4000c244`, `aosd > 0`) and fast charge pending |
| 🟡 | **Cellular & Dual-SIM** | SDX55M dual-SIM LTE attach (`460-02` / `460-15`), outgoing VoLTE verified (`1008611` / `10099`), default-off `pcie2_aspm=1` PCIe2 ASPM L1; single-RF DSDS gaps & incoming ring in progress |
| ✅ | **Bluetooth & GNSS** | 3 Mbaud H4, pairing & A2DP verified, everyday location & map refresh working; HFP/SCO calls, AVRCP & open-sky 3D GNSS ongoing |
| ✅ | **Passcode & Keychain** | Persistent `HKS2` keybag (`/private/var/keybags/systembag.kb`), PBKDF2-HMAC-SHA256 + RFC 3394 AES-256 Key Wrap keychain, boot BFU lockscreen, power-button re-lock, and Settings -> Passcode management verified (`bfa95d69`); Goodix FOD Stage 1 `fp=1` probe confirmed `GPIO 10/23` TZ/XPU-guarded, BiometricKit HAL pending ([design](../../devices/thyme/docs/goodix-fod-design.md)) |
| 🟡 | **App Store & FairPlay** | On-device zero-VM FairPlay `.cred` self-enrollment + `redwood_anisetted` + `sapd` (`STOREFRONT=1`, CN) supports catalog browsing, persistent Apple ID sign-in, and **zero-VM owned-app download, decrypt, re-sign, and SpringBoard launch** (Douyin verified); first-time "Get" on unpurchased free apps hits Apple GSA `ec=-20970` under clean-room `apple-auth v0.1.3`. iCloud/Apple Pay/APNs/iMessage/FaceTime unsupported |
| ✅ | **Localization & UI** | zh-Hans UI, all 6 `PingFangSC` weights, Pinyin candidate input verified; notifications/alarms/Control Center acceptance ongoing |
| ✅ | **Storage & Dual-Boot** | **RAM Edition** (zero writes), **Installed Edition** (`darwin` UFS APFS `/` + `24 GiB` HFSX `/private/var`, `boot_b` 10 s OpenCore auto-return to Android `_a`, `boot-hakios.sh --auto`), and stock `Files.app` ("On My iPhone" & subfolder browsing on HFS) verified |
| 🟡 | **NFC & VPU** | `/dev/hakios-nfc` NCI 2.0 polling verified; Venus `venus=6` verified SMMU `CB8`/`SMR6` (`fsr=0`), `PAS_AUTH_AND_RESET(9)`, `SET_REMOTE_STATE(1,0)`, IRIS2 `hw=0x6010000a`, and clean AXI halt/shutdown; HFI `SYS_INIT` pending `200 MHz` PLL / `mmcx` / NOC vote |

---

## 3. Quick Start

For the complete step-by-step guide (backup, RAM boot, UFS dual-boot, source builds, USB modes, and troubleshooting), see **[`docs/user-guide.md`](../user-guide.md)** (Chinese).

### Launch RAM Edition

1. Enable USB debugging on an unlocked Xiaomi Mi 10S (`thyme`), with Python 3.8+ on your host.
2. Place `xnu-usb.img`, `hakios-kernel`, `root.apfs`, and `system.apfs` from the same build into `thyme-bundle/`.
3. Run the launcher (downloads Platform-Tools automatically on first run):
   ```sh
   # Linux / macOS
   sh devices/thyme/ram-boot.sh
   # Windows PowerShell
   .\devices\thyme\ram-boot.bat
   ```

> Open-source prebuilt artifacts (kernel & `xnuloader`) are published under [Releases](https://github.com/printlndarling/hakios-thyme/releases). Proprietary Apple IPSW files and vendor firmware are never distributed here.

---

## 4. FAQ

- **Does it wipe Android?** Default RAM Edition makes zero UFS writes — reboot to return to Android. Installed Edition uses only an isolated `darwin` partition and `boot_b` without modifying `boot_a` or Android data (always run `tools/backup-partitions.py` first).
- **How do I reboot straight from Android into HakiOS?** Run `adb shell su -c "sh /data/local/tmp/boot-hakios.sh --auto"` once installed.
- **Why are no full IPSW/firmware bundles hosted?** See [`docs/legal/LEGAL.md`](../legal/LEGAL.md) and [`docs/legal/COMPLIANCE.md`](../legal/COMPLIANCE.md).

---

## 5. Repository Layout

The repository root is consolidated into **7 top-level directories**:

```text
.
├── .github/                # CI checks (lint, docs, provenance, unit tests, XNU patch) & Release workflow
├── devices/
│   ├── thyme/              # Mi 10S drivers, launchers, CHECKLIST, and device docs
│   ├── qemu/               # QEMU virtual device config
│   └── socs/               # Shared SoC layer configs
├── docs/
│   ├── user-guide.md       # Quick start & full user guide
│   ├── legal/              # NOTICE, compliance, legal notices, third-party licenses, community
│   ├── i18n/               # Localized README translations (English / Ukrainian)
│   └── ...                 # Architecture, boot-args, install safety, porting guides
├── kernel/
│   ├── xnu/                # XNU 8796.121.2 patches & driver sync scripts
│   ├── xnu-deps/           # Cross-compilation dependencies & toolchain wrappers
│   ├── drivers/            # Shared peripheral drivers by subsystem
│   ├── wifi/               # Linux Wi-Fi compat layer (ath11k)
│   ├── configs/            # Kernel defconfigs, fragments, boot-args table
│   └── xnuloader/          # UEFI loader, OpenCore menu, payload packer
├── prebuilt/               # Open-source prebuilt kernel, loader, and userland components
├── tools/
│   ├── scripts/            # Top-level run/build scripts (xl, mkxnuimg.py, xnu-build.sh, xnu-env.sh)
│   ├── qemu/               # QEMU automated test scripts
│   ├── sysimage/           # Local IPSW unpack and file selection scripts
│   └── ...                 # Partition backup, HDB bridge, APFS tools, CI checks & unit tests
├── userland/
│   ├── metal/              # Adreno Metal command layer & compiler bridge
│   └── ...                 # Open-source userland services, injectors & build scripts
├── Makefile                # Top-level build entrypoint
├── CHANGELOG.md            # Release changelog
├── VERSION                 # Kernel version definition
└── LICENSE                 # Top-level MIT license (XNU derivatives under APSL 2.0)
```

---

## 6. Legal & Credits

- **Licenses**: XNU patches and derivatives are under [APSL 2.0](../LICENSE.APSL); original code is [MIT](../../LICENSE). See [NOTICE](../legal/NOTICE), [THIRD_PARTY_LICENSES.md](../legal/THIRD_PARTY_LICENSES.md), [COMPLIANCE.md](../legal/COMPLIANCE.md), and [LEGAL.md](../legal/LEGAL.md).
- **Upstream & References**: Built on [`oosexgang/hakios-xnu-kernel`](https://github.com/oosexgang/hakios-xnu-kernel); UEFI based on Mu-Silicium from [Project Silicium](https://github.com/Project-Silicium); zero-VM FairPlay enrollment references [`GIT-LINCC/nx789j-hakios-ios26`](https://github.com/GIT-LINCC/nx789j-hakios-ios26).
- **Disclaimer**: Independent technical research project, **not affiliated with or endorsed by Apple**.
