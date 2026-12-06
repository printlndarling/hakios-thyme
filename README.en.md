# HakiOS on Xiaomi Mi 10S (`thyme`)

[中文](README.md) · English · [Українська](README.uk.md)

**Device fork of [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) for the Xiaomi Mi 10S (`thyme`, Snapdragon 870 / SM8250-AC).**
Boots Apple's open-source Darwin/XNU kernel (`xnu-8796.121.2`) directly from RAM without modifying Android or user partitions, keeping verified `thyme` hardware drivers alongside selectively merged upstream improvements.

> `PASS` means verified end-to-end on physical Xiaomi Mi 10S hardware; `PARTIAL` marks modules where the driver or bring-up path works but thermal, stability, or daily-driver acceptance items remain open. Full checklist lives in [`devices/thyme/CHECKLIST.md`](devices/thyme/CHECKLIST.md).

## Hardware & Feature Status

| Subsystem | Status | Summary |
|---|---|---|
| Boot & SpringBoard | **PASS** | Detached daily RAM boot (`SCENE=daily` via `devices/thyme/ram-boot.bat` / `ram-boot.sh`) to `launchd`, `backboardd`, SpringBoard, and Settings |
| CPU & Runtime DVFS | **PARTIAL** | 7 cores active with EPSS scaling and thermal cap; 8-core/UFS probes verified, but desktop load stays elevated and `CPU0` is held back by default |
| Display & Refresh | **PASS** | 1080 × 2340 OLED, 60 Hz TE-synced (`fb_hz=60`), touch/display, auto-lock, DCS brightness, and minimum-brightness non-blackout floor verified on device |
| GPU (OpenGL) & DVFS | **PASS** | Adreno 650 Mesa/Freedreno HW rendering + GMU HFI runtime DVFS (305–587 MHz) |
| Metal | **PARTIAL** | `hakios-metal` builds (`metal_apps=1` compositor fix); system `MTLDevice` stability pending |
| Touch & Buttons | **PASS** | FTS521 multi-touch, gestures, power & volume keys |
| Audio & Haptics | **PASS** | Dual CS35L41 speakers, Bluetooth A2DP playback, AW8697 haptics & mono ADC1 mic recording verified (eliminated SoundWire 4687.5 Hz slot-collision static; quiet-room `-47.9 dBFS`) |
| Camera & Torch | **PASS** | Rear S5KHMX & front S5K3T2 switching, PM8150L torch, rear AE `frame_lines_max` deadlock fix & AK7377 AF sweep early-stop verified with zero dropped frames |
| Cellular & VoLTE | **PARTIAL** | SDX55M (`pcie2_mhi=2` native `AppleBaseband`/`CommCenter`) LTE attach & China Broadnet (`460-15`) SIM recognition work; `460-15` outbound voice (`10099`) currently fails (`vops=0`/IMS provisioning, `err 0x30`) |
| Dual-SIM | **PARTIAL** | Slot-2 physical SIM maps cleanly to logical slot 1 for carrier detection & PS attach; independent line switching [under test](devices/thyme/CHECKLIST.md#cellular-phone-and-messages) |
| GPS / everyday location | **PARTIAL** | Wi-Fi-assisted positioning & map refresh verified; open-sky 3D satellite fix [pending](devices/thyme/CHECKLIST.md#maps-and-positioning) |
| Wi-Fi (QCA6390) | **PASS** | 2.4/5 GHz WPA2, DHCP/TLS, locale (`CN`), 65 s lock/wake, AP deauth & power auto-rejoin |
| Bluetooth (QCA6390) | **PARTIAL** | 3 Mbaud H4, scan, headphone pairing & A2DP playback verified; HFP/SCO calls, AVRCP & HID [pending](devices/thyme/CHECKLIST.md#3-existing-subsystem-daily-driver-completeness) |
| Live device debugging | **PASS** | LAN SSH, WinUSB & native Linux `libusb-1.0` usbmux transport, `hdb --usb`, Lockdown TLS, AFC & screenshot verified ([details](devices/thyme/docs/debug.md)) |
| Battery & Thermal | **PARTIAL** | Fuel gauge, PM8150B/TSENS/`bq25970` telemetry & guards active; 60 Hz pacing + higher DVFS thresholds keep idle at `~495 mA`, battery `36–37 °C`, SoC `49.0 °C` (`backboardd` ~`19%`), deep sleep & fast/wireless charge pending |
| Sensors (SLPI) | **PASS** | Tightened `fastrpc_early` (`+138.5 ms` / `flags=0x17b`) brings up LSM6DSO accel/gyro, bias-zeroed mag compass, front/rear ALS, `BMP285` baro & orientation |
| Hexagon CDSP / IR / RTC / WDT | **PASS** | `CDSP` TZ boot & FastRPC session, `/dev/hakios-ir` (38 kHz NEC), SPMI RTC sync, TRNG, APSS WDT |
| NFC (`nq-nci`) & VPU (`venus`) | **PARTIAL** | `/dev/hakios-nfc` NCI 2.0 polling & Venus clock/power prep verified; physical tags & HFI decode pending |
| Localization & UI | **PARTIAL** | Simplified Chinese UI & PingFang fonts load; Pinyin switching, Settings/CC sync, notifications/alarms & daily app acceptance [pending](devices/thyme/CHECKLIST.md#audio-input-voice-memos-and-system-controls) |
| Baidu Maps compatibility | **PARTIAL** | Roads and labels verified with [app-only Metal](devices/thyme/docs/ram-boot.md#app-only-metal) |
| Sileo & TrollStore | **PASS** | Sileo (11 CN/rootless repos, no Canister nag), TrollStore (`ldid` ready), TrollApps (6 CN sources) |
| Storage & Dual-Mode Boot | **PARTIAL** | RAM boot and archive restore verified on thyme. UFS installation has booted in QEMU and awaits device testing. |

## Supported Delivery Modes

Both official modes share one unified codebase (kernel, drivers, frameworks, `init`, and `var_store`):

- **RAM Edition (Temporary USB Boot)**: Runs in RAM without modifying phone partitions or Android data; reboots cleanly to Android and supports optional host-archived `/private/var` save/restore (`var_store=1`).
- **Installed Edition (in development)** targets persistent data and standalone boot from an isolated `darwin` partition alongside stock Android. See [installation status](docs/install-safe.md).

## Quick Start

Start HakiOS over USB from Windows, Linux, or macOS. **HakiOS runs in RAM. Restart the phone to return to Android.**

You need an unlocked Xiaomi Mi 10S (`thyme`) running Android with USB debugging enabled and authorized, a data cable, at least 40% charge, and a battery temperature below 40 °C. Install Python 3.8 or later and [download and extract the repository ZIP](https://github.com/printlndarling/hakios-thyme/archive/refs/heads/main.zip) or clone the repository.

Put the four images from the same build in a directory named `thyme-bundle` inside the repository. The required files are `xnu-usb.img`, `hakios-kernel`, `root.apfs`, and `system.apfs`. Build the loader with the current `devices/thyme/build-loader.sh` so diagnostics stay in RAM. The launcher downloads [Google Android Platform-Tools](https://developer.android.com/tools/releases/platform-tools) to a local cache if they are missing.

### Windows

Double-click `devices\thyme\ram-boot.bat` or run it from PowerShell. Install [Python for Windows](https://www.python.org/downloads/windows/) if needed.

```powershell
.\devices\thyme\ram-boot.bat
```

If Android is visible but bootloader fastboot disappears, check the Windows USB driver and cable.

### Linux

```sh
sh devices/thyme/ram-boot.sh
```

If USB access is denied, install your distribution's Android/Fastboot udev rules.

### macOS

```sh
sh devices/thyme/ram-boot.sh
```

The launcher uses native macOS Platform-Tools. Keep the cable connected during upload.

### Download the images on first use

Add `--bundle-url https://your-host/thyme-ram-boot.json` to the launch command to download the images from a trusted manifest. The launcher verifies every download against its SHA-256 and reuses verified cached files. See the [manifest format](devices/thyme/docs/ram-boot.md).

A public full-image bundle is currently unavailable. Build the images from your own IPSW and device firmware, or use a private HTTPS bundle you are authorized to access.

### Prepare images on Linux

Set up the build dependencies and collect the local firmware and UEFI inputs in the [device documentation](devices/thyme/README.md). Native Linux, a Linux VM, or WSL2 can build the bundle. The launchers use the resulting images on any of the three hosts.

```sh
make doctor
make thyme_defconfig
make unpack IPSW=/path/to/iPhone10,3_16.5_Restore.ipsw
make kernel JOBS=8
SYSTEM=1 SCENE=daily devices/thyme/build-root.sh
devices/thyme/build-loader.sh
```

Add `--check` to validate the loader and payload size before connecting the phone. The development [soak script](devices/thyme/docs/ram-boot.md#timed-daily-scene-on-a-development-host) records timed return and Android recovery. For build output paths, manifest details, and recovery from an interrupted boot, see the [cross-platform launcher guide](devices/thyme/docs/ram-boot.md).

## Current Priorities

- **Storage & Dual-Boot (P0)**: Native UFS (`ufs_native=1`), full `/private/var` persistence, and safe dual-boot installation ([`docs/install-safe.md`](docs/install-safe.md)).
- **8-Core & Deep Sleep (P0/P1)**: Decouple `CPU0` UEFI services for 8-core XNU SMP and implement `PSCI_CPU_SUSPEND` deep sleep ([`power-validation.md`](devices/thyme/docs/power-validation.md)).
- **Real-Device Debugging (P0)**: Complete USB log streaming, app install, and native host discovery ([`debug.md`](devices/thyme/docs/debug.md)).
- **Subsystems**: `pil-venus` VPU decode, system `MTLDevice`, Dual-SIM/5G/SMS, camera polish, and open-sky 3D GNSS.

## Upstream & Related Repositories

This fork tracks [`oosexgang/hakios-xnu-kernel`](https://github.com/oosexgang/hakios-xnu-kernel) for shared kernel, loader, userland, and tooling changes while isolating Mi 10S work under `devices/thyme/`.

| Repository | Description |
|---|---|
| [hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) | Upstream common kernel port, drivers, loader, userland, and tools |
| [`hakios-metal/`](hakios-metal) | Metal command layer on Adreno via the kernel GPU driver |
| [hakios-sm7325](https://github.com/oosexgang/hakios-sm7325) | POCO X5 Pro 5G (SC7280) device port |
| [hakios-uefi](https://github.com/oosexgang/hakios-uefi) | Mu-Silicium UEFI and U-Boot bootloaders for HakiOS |
| [hackios-web](https://github.com/oosexgang/hackios-web) | Project website |

## Legal & Credits

- **No Apple or vendor blobs** are distributed in this repository; users supply their own IPSW and extract firmware from their own device. See the [Apple services compatibility review](devices/thyme/UPSTREAM.md#apple-services-compatibility-review) for the published upstream experiments and their verification status on thyme.
- **Licenses**: XNU patches and derivatives are licensed under [APSL 2.0](LICENSE.APSL); original code is [MIT](LICENSE). See [NOTICE](NOTICE), [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md), [COMPLIANCE.md](COMPLIANCE.md), and [LEGAL.md](LEGAL.md).
- **Disclaimer**: Independent research project, **not affiliated with or endorsed by Apple**.
- **Thanks**: Upstream HakiOS maintainers and the open-source Qualcomm/SLPI/QMI reverse-engineering community.
