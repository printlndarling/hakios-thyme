# HakiOS on Xiaomi Mi 10S (`thyme`)

<p align="left">
  <img src="https://img.shields.io/badge/Device-Xiaomi%20Mi%2010S%20(thyme)-FF6900?style=flat-square" alt="Device: Xiaomi Mi 10S (thyme)" />
  <img src="https://img.shields.io/badge/SoC-Snapdragon%20870%20(SM8250--AC)-3253DC?style=flat-square" alt="SoC: Snapdragon 870" />
  <img src="https://img.shields.io/badge/Kernel-XNU%208796.121.2%20(Darwin%2022.5.0)-000000?style=flat-square" alt="Kernel: XNU 8796.121.2" />
  <img src="https://img.shields.io/badge/Boot-RAM%20Boot%20%7C%20UFS%20Dual--Boot-2EA44F?style=flat-square" alt="Boot Modes" />
  <img src="https://img.shields.io/badge/License-APSL--2.0%20%2F%20MIT-blue?style=flat-square" alt="License: APSL-2.0 / MIT" />
  <a href="https://hakios-developers.com/"><img src="https://img.shields.io/badge/Website-hakios--developers.com-0A66C2?style=flat-square" alt="Website: hakios-developers.com" /></a>
</p>

[中文](README.md) · English · [Українська](README.uk.md)

**A long-term maintained port of [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) running Apple's open-source Darwin/XNU kernel (`xnu-8796.121.2`) and unmodified iOS 16.5 userland on a physical Xiaomi Mi 10S (`thyme`, Snapdragon 870 / SM8250-AC).**  
Boots directly from RAM over USB by default without modifying Android partitions or user data — simply reboot to return to Android.

---

## Highlights

- **Comprehensive On-Device Hardware Bring-Up**: 60 Hz TE-synced OLED display, Adreno 650 hardware rendering with GMU DVFS, FTS521 multi-touch, dual CS35L41 stereo speakers + low-noise mono mic + AW8697 haptics, rear & front cameras with AF/flash, 2.4/5 GHz Wi-Fi, Bluetooth A2DP, full SLPI sensors, Hexagon CDSP, and IR blaster.
- **Zero-Risk RAM Boot**: Runs in memory without touching phone storage or Android data, with one-command USB launchers for Windows, Linux, and macOS plus optional `/private/var` archive save/restore.
- **Out-of-the-Box Rootless Ecosystem**: Boots directly into Simplified Chinese with PingFang fonts, **Sileo (11 CN/rootless repos)**, **TrollStore (`ldid` ready)**, and **TrollApps (6 CN sources)**.
- **Native Real-Device Debugging**: Verified LAN SSH, Windows WinUSB and native Linux `libusb-1.0` usbmux transport, `hdb --usb`, Lockdown TLS, AFC transfers, and live full-res screenshots.
- **Active Cellular & Cable-Free Dual-Boot**: SDX55M baseband supports LTE attach, VoLTE IMS/RTP, and native Dual-SIM (DSDS) / 5G NR bring-up; real-device UFS persistence (`darwin`), 10s OpenCore Boot Menu, and Stage 5 `boot_b` cable-free dual-boot with automatic return to Android `_a` are verified.

---

## Architecture & Boot Chain

```text
  Power On
     │
     ▼
  Qualcomm ABL (Unlocked Bootloader)
     │
     ▼
  Mu-Silicium UEFI (kona) + xnuloader (EFI Loader)
     │
     ▼
  Self-Built XNU Kernel (xnu-8796.121.2 + devices/thyme Drivers)
     │
     ├──► RAM Edition (Default)       : USB RAM boot, zero UFS writes, clean reboot to Android
     └──► Installed Edition (Verified)  : Isolated `darwin` partition + `boot_b` cable-free dual-boot (OpenCore menu auto-returns to Android)
     │
     ▼
  init ──► launchd ──► backboardd ──► SpringBoard (iOS 16.5 Userland + Sileo / TrollStore)
```

---

## Hardware & Feature Status

> Statuses below reflect **physical Xiaomi Mi 10S hardware verification**. For granular acceptance items and logs, see [`devices/thyme/CHECKLIST.md`](devices/thyme/CHECKLIST.md).

### ✅ Verified on Mi 10S

| Subsystem | Verified Details |
|---|---|
| **Boot & SpringBoard** | Detached daily RAM boot (`SCENE=daily` via `devices/thyme/ram-boot.bat` / `ram-boot.sh`) to `launchd`, `backboardd`, SpringBoard, and Settings |
| **Display & Refresh** | 1080 × 2340 OLED, 60 Hz TE-synced (`fb_hz=60`), auto-lock, DCS brightness, and minimum-brightness non-blackout floor |
| **GPU (OpenGL) & DVFS** | Adreno 650 Mesa/Freedreno HW rendering + GMU HFI runtime DVFS (305–587 MHz) |
| **Touch & Buttons** | FTS521 multi-touch, system gestures, power & volume keys |
| **Audio & Haptics** | Dual CS35L41 speakers, Bluetooth A2DP playback, AW8697 haptics, mono ADC1 mic recording (`-47.9 dBFS` quiet room), and live VoLTE `Baseband Voice` / `Built-In Receiver` earpiece-vs-speakerphone switching |
| **Camera & Torch** | Rear S5KHMX & front S5K3T2 switching, PM8150L torch, rear AE deadlock fix, AK7377 AF sweep (zero dropped frames), atomic `MD_ZOOM` sharpness boost, and `mediaserverd` `BWMultiFilterThumbnailNode` crash fix (0 crashes under `metal_apps=2`) |
| **Wi-Fi (QCA6390)** | 2.4/5 GHz WPA2, DHCP/TLS, locale (`CN`), 65 s lock/wake, AP deauth & power auto-rejoin |
| **Sensors (SLPI)** | Tightened `fastrpc_early` (with one-shot auto-retry on missed FastRPC registry window) & post-delay `SNS_SERVICE` lookup retry bring up `200 Hz` LSM6DSO accel/gyro (`5 ms` HID) + continuous mag AP fusion (1:1 Compass & Level), front/rear ALS, `BMP285` baro & orientation |
| **CDSP / IR / RTC / WDT** | `CDSP` TZ boot & FastRPC session, `/dev/hakios-ir` (38 kHz NEC), SPMI RTC sync, TRNG, APSS WDT & CPU0 PSCI fallback |
| **Sileo & TrollStore** | Sileo (11 CN/rootless repos), TrollStore (`ldid` ready), TrollApps (6 CN sources) out of the box |
| **Live Device Debugging** | LAN SSH, WinUSB & native Linux `libusb-1.0` usbmux, `hdb --usb`, `usb_gadget=3` Apple `05ac:12a8` emulation & i4Tools recognition (live battery/diagnostics, streaming-TLS USB IPA & directory install/uninstall), Lockdown TLS, AFC & live screenshots ([details](devices/thyme/docs/debug.md)) |

### 🟡 Working / In Progress

| Subsystem | Current State & Next Steps |
|---|---|
| **CPU, Battery & Thermal** | 7 cores active with EPSS scaling (8-core verified); steady external-power charging flag eliminates chime/vibration flapping; 60 Hz pacing + DVFS tuning holds idle at `~495 mA`, battery `36–37 °C`, SoC `49.0 °C` (`backboardd` ~`19%`). Deep sleep, fast/wireless charge & default `CPU0` release pending |
| **Cellular & Dual-SIM** | SDX55M (`AppleBaseband`/`CommCenter`) dual-SIM LTE attach (`460-02` / `460-15`) and VoLTE IMS/RTP outgoing calls verified on China Mobile (`1008611`) and China Broadnet (`10099`, `volte_rtp` jitter buffer/PLC & earpiece/speakerphone toggle); single-RF DSDS secondary-SIM RF gaps and incoming ring acceptance in progress |
| **Bluetooth (QCA6390)** | 3 Mbaud H4, scan, headphone pairing & A2DP playback verified; HFP/SCO calls, AVRCP & HID pending |
| **GPS / Location** | Wi-Fi-assisted positioning & map refresh verified; open-sky 3D satellite fix pending |
| **Metal** | `hakios-metal` builds with `/var/jb/Applications` and persistent `/var/hakios/jb/Applications` scope and Baidu Maps roads/labels verified ([guide](devices/thyme/docs/ram-boot.md#app-only-metal)); system `MTLDevice` stability pending |
| **Apple Services & Weather** | On-device `sapd` (`STOREFRONT=1`, CN Simplified Chinese `143465-19,29`), retained `WeatherUI` Mica `.heic` assets, and `RenderBox`/`WeatherMaps`/`CoreImage` `.metallib` shaders (with `Weather` in Metal scope) verified for Chinese App Store catalog loading and crash-free full-scroll stock Weather; FairPlay-encrypted downloads and Apple ID/iCloud remain unsupported |
| **Localization & UI** | Simplified Chinese UI, all 6 `PingFangSC` weights (fixing thin-weight tofu boxes in FaceTime & UI controls), and `System/Library/LinguisticData` (`RequiredAssets_zh-Hans.bundle` + `RequiredAssets_zh.bundle`) retained by default with Simplified Chinese Pinyin candidate input verified on device; keyboard switching edge cases, Control Center sync & notifications/alarms acceptance in progress |
| **NFC & VPU** | `/dev/hakios-nfc` NCI 2.0 polling & Venus clock/power prep verified; physical tags & HFI decode pending |
| **Storage & Dual-Boot** | **RAM Edition** verified on device (with archive restore); **Installed Edition** verified on device (`darwin` UFS APFS `/` + HFSX `24 GiB` `/private/var`, persistent `/var/jb -> /private/var/hakios/jb`, `boot-hakios.sh` + Stage 5 `boot_b` cable-free dual-boot, and 10s OpenCore Boot Menu auto-return to Android `_a` via `ab_switch_back()` + `bBootLunEn`) |

---

## Supported Delivery Modes

Both official modes share one unified codebase (kernel, drivers, frameworks, `init`, and `var_store`):

| Mode | Mechanism | Stock Android Impact | Primary Use | Status |
|---|---|---|---|---|
| **RAM Edition** | USB Fastboot RAM boot; reboots cleanly to Android | **Zero partition writes**; optional host-archived `/private/var` save/restore (`var_store=1`) | Daily evaluation, development, debugging, CI | ✅ Verified on device |
| **Installed Edition** | Persistent install into isolated `darwin` UFS partition | Coexists with Android via dual-boot, backup & rollback ([plan](docs/install-safe.md)) | Standalone boot without a PC | ✅ Verified on device (UFS persistence + `boot_b` dual-boot + OpenCore auto-return) |

---

## Quick Start (RAM Edition)

Start HakiOS over USB from Windows, Linux, or macOS. **HakiOS runs in RAM — restart the phone to return to Android.**

### Prerequisites

1. An unlocked Xiaomi Mi 10S (`thyme`) running Android with **USB debugging** enabled and authorized, a reliable data cable, ≥ 40% battery, and battery temperature < 40 °C.
2. **Python 3.8+** ([Python for Windows](https://www.python.org/downloads/windows/) or your OS package manager).
3. [Download and extract the ZIP](https://github.com/printlndarling/hakios-thyme/archive/refs/heads/main.zip) (or `git clone`), and place the four images from the same build into `thyme-bundle/` inside the repository:
   `xnu-usb.img`, `hakios-kernel`, `root.apfs`, `system.apfs`
   > The launcher automatically downloads [Google Android Platform-Tools](https://developer.android.com/tools/releases/platform-tools) to a local cache if missing.

### Launch

**Windows** (double-click `devices\thyme\ram-boot.bat` or run in PowerShell):

```powershell
.\devices\thyme\ram-boot.bat
```

> If Android is detected but bootloader fastboot disappears, check your Windows USB driver and cable.

**Linux / macOS**:

```sh
sh devices/thyme/ram-boot.sh
```

> On Linux, install Android/Fastboot udev rules if USB access is denied. On macOS, keep the cable connected during upload.

### Download from a Private Manifest (Optional)

Pass `--bundle-url` to download and SHA-256-verify images from an authorized manifest (see [manifest format](devices/thyme/docs/ram-boot.md)):

```sh
sh devices/thyme/ram-boot.sh --bundle-url https://your-host/thyme-ram-boot.json
```

> No public full-image bundle is distributed here. Build images locally from your own IPSW and device firmware.

<details>
<summary><b>Build Images from Source on Linux / WSL2 (click to expand)</b></summary>

Install dependencies and collect local firmware/UEFI inputs per the [device guide](devices/thyme/README.md), then run:

```sh
make doctor
make thyme_defconfig
make unpack IPSW=/path/to/iPhone10,3_16.5_Restore.ipsw
make kernel JOBS=8
SYSTEM=1 SCENE=daily devices/thyme/build-root.sh
devices/thyme/build-loader.sh
```

Add `--check` to validate loader and payload size before connecting the phone. For output paths, manifests, and recovery steps, see the [cross-platform launcher guide](devices/thyme/docs/ram-boot.md).

</details>

---

## Current Priorities

- **Storage & Dual-Boot (P0)**: Native UFS (`ufs_native=1`), full `/private/var` persistence, and safe dual-boot installation ([`docs/install-safe.md`](docs/install-safe.md)).
- **8-Core & Deep Sleep (P0/P1)**: Decouple `CPU0` UEFI services for 8-core XNU SMP and implement `PSCI_CPU_SUSPEND` deep sleep ([`power-validation.md`](devices/thyme/docs/power-validation.md)).
- **Video Decode & Graphics**: `pil-venus` VPU hardware decode and system-wide `MTLDevice` stability.
- **Cellular, GNSS & Tooling**: Complete Dual-SIM / 5G NR / VoLTE voice acceptance, open-sky 3D GNSS, and native host discovery ([`debug.md`](devices/thyme/docs/debug.md)).

---

## Upstream & Related Repositories

This repository tracks [`oosexgang/hakios-xnu-kernel`](https://github.com/oosexgang/hakios-xnu-kernel) for shared kernel, loader, userland, and tooling updates while isolating Mi 10S work under `devices/thyme/`.

| Repository / Site | Description |
|---|---|
| [hakios-developers.com](https://hakios-developers.com/) | Official HakiOS project website |
| [hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) | Upstream common kernel port, drivers, loader, userland, and tools |
| [`hakios-metal/`](hakios-metal) | Metal command layer on Adreno via the kernel GPU driver |
| [hakios-sm7325](https://github.com/oosexgang/hakios-sm7325) | POCO X5 Pro 5G (SC7280) device port |
| [hakios-uefi](https://github.com/oosexgang/hakios-uefi) | Mu-Silicium UEFI and U-Boot bootloaders for HakiOS |

---

## Legal & Credits

- **No Apple or vendor blobs** are distributed in this repository; users supply their own IPSW and extract firmware from their own device. See the [Apple services compatibility review](devices/thyme/UPSTREAM.md#apple-services-compatibility-review) for verification status on `thyme`.
- **Licenses**: XNU patches and derivatives are licensed under [APSL 2.0](docs/LICENSE.APSL); original code is [MIT](LICENSE). See [NOTICE](NOTICE), [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md), [COMPLIANCE.md](COMPLIANCE.md), and [LEGAL.md](LEGAL.md).
- **Disclaimer**: Independent research project, **not affiliated with or endorsed by Apple**.
- **Thanks**: Upstream HakiOS maintainers and the open-source Qualcomm/SLPI/QMI reverse-engineering community.
