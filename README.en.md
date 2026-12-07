# HakiOS on Xiaomi Mi 10S (`thyme`)

<p align="center">
  <img src="https://img.shields.io/badge/Device-Xiaomi%20Mi%2010S%20(thyme)-orange?style=flat-square" alt="Device" />
  <img src="https://img.shields.io/badge/SoC-Snapdragon%20870%20(SM8250--AC)-blue?style=flat-square" alt="SoC" />
  <img src="https://img.shields.io/badge/Kernel-XNU%208796.121.2%20(iOS%2016.5)-black?style=flat-square" alt="Kernel" />
  <img src="https://img.shields.io/badge/License-APSL%202.0%20%2F%20MIT-green?style=flat-square" alt="License" />
</p>

<p align="center">
  <a href="README.md">中文</a> · <b>English</b> · <a href="README.uk.md">Українська</a>
</p>

<p align="center">
  <a href="#highlights">Highlights</a> ·
  <a href="#hardware--feature-status">Status</a> ·
  <a href="#architecture--delivery-modes">Architecture</a> ·
  <a href="#quick-start">Quick Start</a> ·
  <a href="#building-from-source">Build</a> ·
  <a href="#roadmap">Roadmap</a> ·
  <a href="#legal--credits">Legal</a>
</p>

**Long-term device port of [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) for the Xiaomi Mi 10S (`thyme`, Snapdragon 870 / SM8250-AC).**
Boots Apple's open-source Darwin/XNU kernel (`xnu-8796.121.2`) with unmodified iOS 16.5 userland directly from RAM — leaving stock Android and user partitions completely untouched. Reboot at any time to return to Android.

<!-- Optional: add 2-3 real-device photos or screenshots (SpringBoard / Sileo / Camera) here -->

---

## Highlights

- **Comprehensive Hardware Bring-Up Verified on Device**: 1080 × 2340 OLED (60 Hz TE-synced + DCS brightness), Adreno 650 hardware rendering with GMU DVFS, FTS521 multi-touch, dual CS35L41 stereo speakers + mono ADC1 microphone recording, AW8697 haptics, rear/front cameras with flash, QCA6390 Wi-Fi & Bluetooth A2DP, full SLPI sensor suite (accel/gyro/compass/ALS/baro), Hexagon CDSP, and IR blaster.
- **Rootless Jailbreak & Sideloading Ready**: Ships with **Sileo (11 CN/rootless repos)**, **TrollStore (`ldid` ready)**, and **TrollApps (6 CN sources)** out of the box, plus Simplified Chinese localization and PingFang fonts.
- **Zero-Risk Cross-Platform RAM Boot**: One-command USB boot from Windows, Linux, or macOS without writing to phone storage, with optional host-side `/private/var` archive save/restore (`var_store=1`).
- **Active Cellular & Live Debugging Stack**: Native SDX55M `AppleBaseband`/`CommCenter` LTE attach with VoLTE IMS/RTP and Dual-SIM (DSDS)/5G NR work underway, alongside LAN SSH, Windows WinUSB + native Linux `libusb-1.0` usbmux, `hdb --usb`, Lockdown TLS, AFC, and live screenshots.

---

## Hardware & Feature Status

> ✅ **Verified (`PASS`)** means verified end-to-end on physical Xiaomi Mi 10S hardware. 🟡 **In Progress (`PARTIAL`)** marks subsystems where the driver or bring-up path works while thermal, stability, or daily-driver items remain open. Full checklist lives in [`devices/thyme/CHECKLIST.md`](devices/thyme/CHECKLIST.md).

### ✅ Verified End-to-End on Hardware

| Subsystem | Verification Summary |
|---|---|
| **Boot & SpringBoard** | Detached daily RAM boot (`SCENE=daily` via `devices/thyme/ram-boot.bat` / `ram-boot.sh`) to `launchd` → `backboardd` → SpringBoard |
| **Display & Refresh** | 1080 × 2340 OLED, 60 Hz TE-synced (`fb_hz=60`), touch/display, auto-lock, DCS brightness, and minimum-brightness non-blackout floor |
| **GPU (OpenGL) & DVFS** | Adreno 650 Mesa/Freedreno hardware rendering + GMU HFI runtime DVFS (305–587 MHz) |
| **Touch & Buttons** | FTS521 multi-touch, gestures, power & volume keys |
| **Audio & Haptics** | Dual CS35L41 speakers, Bluetooth A2DP playback, AW8697 haptics & mono ADC1 mic recording (eliminated SoundWire 4687.5 Hz slot-collision static; quiet-room `-47.9 dBFS`) |
| **Camera & Torch** | Rear S5KHMX & front S5K3T2 switching, PM8150L torch, rear AE `frame_lines_max` deadlock fix, AK7377 AF sweep early-stop & preview sharpness boost (zero dropped frames) |
| **Wi-Fi (QCA6390)** | 2.4/5 GHz WPA2, DHCP/TLS, locale (`CN`), 65 s lock/wake, AP deauth & power auto-rejoin |
| **Sensors (SLPI)** | Tightened `fastrpc_early` (`+138.5 ms` / `flags=0x17b`) brings up LSM6DSO accel/gyro, bias-zeroed compass, front/rear ALS, `BMP285` baro & orientation |
| **Hexagon CDSP / IR / RTC / WDT** | `CDSP` TZ boot & FastRPC session, `/dev/hakios-ir` (38 kHz NEC), SPMI RTC sync, TRNG, APSS WDT & CPU0 PSCI handback |
| **Live Device Debugging** | LAN SSH, WinUSB & native Linux `libusb-1.0` usbmux transport, `hdb --usb`, Lockdown TLS, AFC & live screenshots ([details](devices/thyme/docs/debug.md)) |
| **Sileo & TrollStore** | Sileo (11 CN/rootless repos, no Canister nag), TrollStore (`ldid` ready), TrollApps (6 CN sources) |

### 🟡 Working Bring-Up / In Progress

| Subsystem | Current State & Open Items |
|---|---|
| **Cellular, VoLTE & Dual-SIM** | SDX55M (`pcie2_mhi=2` native `AppleBaseband`/`CommCenter`) LTE attach, slot mapping, VoLTE IMS/RTP & native DSDS/5G NR support added; carrier voice (`460-15`), SMS & line switching [under test](devices/thyme/CHECKLIST.md#cellular-phone-and-messages) |
| **Bluetooth (QCA6390)** | 3 Mbaud H4, scan, headphone pairing & A2DP playback verified; HFP/SCO calls, AVRCP & HID [pending](devices/thyme/CHECKLIST.md#3-existing-subsystem-daily-driver-completeness) |
| **Battery & Thermal** | Fuel gauge, PM8150B/TSENS/`bq25970` telemetry & guards active; 60 Hz pacing + higher DVFS thresholds keep idle at `~495 mA`, battery `36–37 °C`, SoC `49.0 °C` (`backboardd` ~`19%`); deep sleep & fast/wireless charge pending |
| **CPU & Runtime DVFS** | 7 cores active with EPSS scaling and thermal cap; 8-core/UFS probes verified; desktop load tuning & default `CPU0` release in progress |
| **Metal** | `hakios-metal` builds (`metal_apps=1` compositor fix + `/var/jb/Applications` scope); system `MTLDevice` stability pending |
| **Localization & Daily Apps** | Simplified Chinese UI & PingFang fonts load; Baidu Maps roads/labels verified with [app-only Metal](devices/thyme/docs/ram-boot.md#app-only-metal); Pinyin switching, CC sync & notifications [pending](devices/thyme/CHECKLIST.md#audio-input-voice-memos-and-system-controls) |
| **GPS / Location** | Wi-Fi-assisted positioning & map refresh verified; open-sky 3D satellite fix [pending](devices/thyme/CHECKLIST.md#maps-and-positioning) |
| **NFC (`nq-nci`) & VPU (`venus`)** | `/dev/hakios-nfc` NCI 2.0 polling & Venus clock/power prep verified; physical tags & HFI decode pending |
| **Storage & Dual-Mode Boot** | **RAM Edition (✅)**: zero-UFS-write RAM boot & `/private/var` archive restore verified on device. **Installed Edition (🚧)**: native UFS boot + HFSX replay & SQLite recovery verified in QEMU; physical provisioning gated by [`docs/install-safe.md`](docs/install-safe.md) |

---

## Architecture & Delivery Modes

### Boot Chain

```text
ABL (Unlocked Bootloader)
  └─► UEFI (Mu-Silicium, kona) + BootShim
        └─► xnuloader (USB RAM staging / UFS loader)
              └─► XNU 8796.121.2 (Darwin 22.5.0 + thyme drivers)
                    └─► launchd ─► backboardd ─► SpringBoard (iOS 16.5 userland)
```

### Supported Delivery Modes

Both official modes share one unified codebase (kernel, drivers, frameworks, `init`, and `var_store`):

| Mode | Status | Summary |
|---|---|---|
| **RAM Edition** | ✅ Verified on Device | Temporary USB boot with **zero partition writes**; reboots cleanly to Android and supports optional host-archived `/private/var` save/restore (`var_store=1`) |
| **Installed Edition** | 🚧 QEMU Verified | Standalone UFS `darwin` partition coexisting with stock Android, full user-data persistence, dual-boot switching & verified backup/rollback ([`docs/install-safe.md`](docs/install-safe.md)) |

---

## Quick Start

Start HakiOS over USB from Windows, Linux, or macOS. **HakiOS runs in RAM — restart the phone to return to Android.**

### Prerequisites

1. An unlocked Xiaomi Mi 10S (`thyme`) running Android with USB debugging enabled and authorized, a reliable data cable, ≥ 40% battery, and battery temperature < 45 °C.
2. **Python 3.8+** ([Python for Windows](https://www.python.org/downloads/windows/) or your OS package manager).
3. [Download and extract the repository ZIP](https://github.com/printlndarling/hakios-thyme/archive/refs/heads/main.zip) (or `git clone`), and place the four images from the same build into `thyme-bundle/` at the repository root:
   - `xnu-usb.img`, `hakios-kernel`, `root.apfs`, `system.apfs`
   - Missing [Google Android Platform-Tools](https://developer.android.com/tools/releases/platform-tools) are downloaded automatically to a local cache on first run.

### Launch

**Windows** (double-click `devices\thyme\ram-boot.bat` or run from PowerShell):

```powershell
.\devices\thyme\ram-boot.bat
```

> If Android is visible but bootloader fastboot disappears, check the Windows USB driver and cable.

**Linux / macOS**:

```sh
sh devices/thyme/ram-boot.sh
```

> On Linux, install Android/Fastboot udev rules if USB access is denied. On macOS, native Platform-Tools are used automatically; keep the cable connected during upload.

### Optional Private Bundle Manifest

Add `--bundle-url` to download and SHA-256-verify images from a private manifest you are authorized to access (see [manifest format](devices/thyme/docs/ram-boot.md)):

```sh
sh devices/thyme/ram-boot.sh --bundle-url https://your-host/thyme-ram-boot.json
```

> No public full-image bundle is distributed. Build images from your own IPSW and device firmware.

---

## Building from Source

Set up dependencies and local firmware/UEFI inputs on Linux (native Linux, VM, or WSL2) following the [device documentation](devices/thyme/README.md), then run:

```sh
make doctor
make thyme_defconfig
make unpack IPSW=/path/to/iPhone10,3_16.5_Restore.ipsw
make kernel JOBS=8
SYSTEM=1 SCENE=daily devices/thyme/build-root.sh
devices/thyme/build-loader.sh
```

Add `--check` before connecting the phone to validate inputs and payload size. For build output paths, soak testing, and recovery instructions, see the [cross-platform launcher guide](devices/thyme/docs/ram-boot.md).

---

## Roadmap

- **Storage & Dual-Boot (P0)**: Complete physical UFS `darwin` provisioning, standalone boot, and safe dual-boot switching ([`docs/install-safe.md`](docs/install-safe.md)).
- **8-Core & Deep Sleep (P0/P1)**: Release default `CPU0` scheduling and implement `PSCI_CPU_SUSPEND` deep sleep plus active fast/wireless charging ([`power-validation.md`](devices/thyme/docs/power-validation.md)).
- **Cellular & GNSS**: Finish on-device VoLTE / DSDS / 5G NR acceptance, SMS, and open-sky 3D GNSS via `umi_gnssd`.
- **Media & Graphics**: Complete `pil-venus` VPU hardware decode, system `MTLDevice` stability, and physical NFC tag I/O.
- **Host Tooling**: Complete USB log streaming, app install, and native host discovery for iTunes / device managers ([`debug.md`](devices/thyme/docs/debug.md)).

---

## Upstream & Related Repositories

This repository tracks [`oosexgang/hakios-xnu-kernel`](https://github.com/oosexgang/hakios-xnu-kernel) for shared kernel, loader, userland, and tooling changes while isolating Mi 10S work under `devices/thyme/`.

| Repository | Description |
|---|---|
| [hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) | Upstream common kernel port, drivers, loader, userland, and tools |
| [`hakios-metal/`](hakios-metal) | Metal command layer on Adreno via the kernel GPU driver |
| [hakios-sm7325](https://github.com/oosexgang/hakios-sm7325) | POCO X5 Pro 5G (SC7280) device port |
| [hakios-uefi](https://github.com/oosexgang/hakios-uefi) | Mu-Silicium UEFI and U-Boot bootloaders for HakiOS |
| [hackios-web](https://github.com/oosexgang/hackios-web) | Project website |

---

## Legal & Credits

- **No Apple or vendor blobs** are distributed in this repository; users supply their own IPSW and extract firmware from their own device. See the [Apple services compatibility review](devices/thyme/UPSTREAM.md#apple-services-compatibility-review) for verification status on thyme.
- **Licenses**: XNU patches and derivatives are licensed under [APSL 2.0](LICENSE.APSL); original code is [MIT](LICENSE). See [NOTICE](NOTICE), [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md), [COMPLIANCE.md](COMPLIANCE.md), and [LEGAL.md](LEGAL.md).
- **Disclaimer**: Independent research project, **not affiliated with or endorsed by Apple**.
- **Thanks**: Upstream HakiOS maintainers and the open-source Qualcomm/SLPI/QMI reverse-engineering community.
