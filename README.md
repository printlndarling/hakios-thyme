# HakiOS on Xiaomi Mi 10S (`thyme`)

English · [中文](README.zh.md) · [Українська](README.uk.md)

**Device fork of [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) for the Xiaomi Mi 10S (`thyme`, Snapdragon 870 / SM8250-AC).**
Boots Apple's open-source Darwin/XNU kernel (`xnu-8796.121.2`) directly from RAM without modifying Android or user partitions, keeping verified `thyme` hardware drivers alongside selectively merged upstream improvements.

> Every `PASS` below is verified on a physical Xiaomi Mi 10S. Full checklist lives in [`devices/thyme/CHECKLIST.md`](devices/thyme/CHECKLIST.md).

## Hardware & Feature Status

| Subsystem | Status | Summary |
|---|---|---|
| Boot & SpringBoard | **PASS** | Detached daily RAM boot (`SCENE=daily`) to `launchd`, `backboardd`, SpringBoard, and Settings |
| CPU & Runtime DVFS | **PASS** | 7 cores active; 200 ms EPSS scaling (up to 1.80 / 2.42 / 3.19 GHz) + thermal cap |
| Display & Refresh | **PASS** | 1080 × 2340 OLED, hardware 90 Hz (`INTF_1` TE-synced, 0 missed scans), DCS brightness & lock blanking |
| GPU (OpenGL) & DVFS | **PASS** | Adreno 650 Mesa/Freedreno HW rendering + GMU HFI runtime DVFS (305–587 MHz) |
| Metal | **PARTIAL** | `hakios-metal` builds (`metal_apps=1` compositor fix); system `MTLDevice` stability pending |
| Touch & Buttons | **PASS** | FTS521 multi-touch, gestures, power & volume keys |
| Audio & Haptics | **PASS** | Dual CS35L41 L/R + earpiece, 0-short-read mics (VoiceMemos), 15 s retry recovery, AW8697 CoreHaptics |
| Camera & Torch | **PARTIAL** | Rear S5KHMX and front S5K3T2 produce real frames, with AK7377 AF and PM8150L flash. In a paired RAM run, average rear delivery gaps dropped from 86–90 ms to 62–69 ms. Long viewfinder pauses, full switching latency and front quality remain [under test](devices/thyme/CHECKLIST.md#camera-photos-and-display). |
| Cellular & VoLTE | **PASS** | SDX55M (`pcie2_mhi=2` native `AppleBaseband`/`CommCenter`), 4G LTE dual-stack + VoLTE (`Mav17`) |
| Dual-SIM | **PARTIAL** | Both SIMs are READY. In the 165 s repeat, both bound NAS clients returned registered and packet-domain attached. Independent line service and native line controls remain [under test](devices/thyme/CHECKLIST.md#cellular-phone-and-messages). |
| GPS / everyday location | **PASS** | The operator confirmed that the map location and refresh worked on thyme. Open-sky satellite-only acquisition has a separate [checklist item](devices/thyme/CHECKLIST.md#maps-and-positioning). |
| Wi-Fi (QCA6390) | **PASS** | 2.4/5 GHz WPA2, DHCP/TLS, locale (`CN`), 65 s lock/wake, AP deauth & power auto-rejoin |
| Bluetooth (QCA6390) | **PASS** | 3 Mbaud H4, discovery, pairing with other phones, headphone connection, A2DP audio & BlueTool deepsleep |
| Live device debugging | **PARTIAL** | P0. [LAN SSH](devices/thyme/docs/debug.md) verified on thyme from WSL2 and native Windows OpenSSH. WSL2 also passed kernel logs, telemetry, live screenshots and execution of an uploaded program. Windows OpenSSH bound to the authorized WLAN source and retrieved startup CPU accounting and a framebuffer. Windows passed a WinUSB bulk loopback and usbmux 1.0 wire negotiation with SSH available. WSL2 uses the isolated WinUSB bridge for read-only Lockdown queries. Native Windows HDB uses WinUSB directly. Both discover the live Wi-Fi address for pinned SSH after software USB reattachment. An explicitly approved RAM pairing record passed Pair and ValidatePair using libimobiledevice. A pinned TLS 1.2 client exchanged encrypted Lockdown queries on thyme. The probe reports the running image's compatibility version and build alongside actual thyme hardware fields. Unmodified WSL2 ideviceinfo also passed encrypted queries with explicit RAM approval and an enrolled local record. Unmodified idevicediagnostics read hardware and USB counters over its own authenticated service connection. A 1 MiB AFC transfer passed with independent Lockdown and diagnostics sockets active. The file hash matched after software USB reattachment. An unmodified libimobiledevice client also read 4 MiB in one authenticated AFC reply with Lockdown and diagnostics active. Unmodified ideviceinstaller listed all 176 registered applications through the bridge on the tested RAM image. Unmodified idevicescreenshot captured 1080×2340 PNGs through the bridge on an opted-in development boot. App installation, USB log streaming, and native Windows tool recognition remain pending. |
| Battery & Thermal | **PASS** | Fuel gauge, `bq25970` & `fsa4480` 10 s I2C telemetry, USB charging, thermal cap & `battery_stop` guard |
| Sensors (SLPI) | **PASS** | LSM6DSO, `mag_cal` 50 Hz AK0991x compass, front `TCS3701` + rear `TSL2540` ALS, `BMP285` baro, pedometer, orient |
| Hexagon CDSP / IR / RTC / WDT | **PASS** | `CDSP` TrustZone boot/shutdown, SMP2P ready, GLINK negotiation, a FastRPC capability query, guest-session attach/release, and stock compute-process create/release, an in-process ASID query and reverse-listener registration, `/dev/hakios-ir` (38 kHz NEC), SPMI RTC Unix sync, TRNG, active APSS WDT |
| NFC (`nq-nci`) & VPU (`venus`) | **PARTIAL** | `/dev/hakios-nfc` NCI 2.0 starts and stops NFC-A polling on thyme. Actual tags and CoreNFC remain under test. Venus firmware preparation, reversible clocks and a non-secure SMMU survey verified. Hardware decode remains pending |
| Localization & UI | **PASS** | Boots directly in Simplified Chinese with PingFang fonts and Pinyin keyboard |
| Baidu Maps compatibility | **PARTIAL** | Roads and labels verified with [app-only Metal](devices/thyme/docs/ram-boot.md#app-only-metal). Install the app separately to test compatibility. |
| Sileo & TrollStore | **PASS** | Sileo (11 CN/rootless repos, no Canister nag), TrollStore (`ldid` ready), TrollApps (6 CN sources) |
| Persistent Storage & Dual-Mode Delivery | **PARTIAL** | **RAM Edition** (`PASS`): zero-UFS-write RAM boot with optional host-archived `/private/var` save/restore (`var_store save/load FILE`, `var_store=1`). **Installed Edition** (`TODO` on device): standalone UFS `darwin` installation coexisting with stock Android (dual-boot). `modem_a` read-only VFAT, GPT-sized HFSX across two QEMU boots, and flash-root + cryptex QEMU boots verified. Physical provisioning remains gated by the [installation plan](docs/install-safe.md). |

## Supported Delivery Modes

HakiOS on `thyme` permanently maintains two official operating modes from a single unified codebase (shared kernel, drivers, frameworks, and `init`/`var_store`), selected by boot arguments, storage backend, and build configuration:

1. **RAM Edition (Computer-Assisted Temporary Boot)**
   - Boots HakiOS into RAM over USB without modifying phone partitions, the stock Android installation, or Android user data; restarting the phone returns cleanly to Android.
   - Supports optional host-backed `/private/var` data archive save and restore (`var_store save/load FILE` and `/redwood/share/var.store` with `var_store=1`) without requiring UFS writes.
   - Permanently retained alongside the Installed Edition for evaluation, development, debugging, testing, and safety verification.
2. **Installed Edition (Standalone UFS Persistent Dual-Boot)**
   - Installs HakiOS system volumes and full persistent user data (`Photos`, `Health`, `Reminders`, `Application Support`, containers, keychain, preferences) into an isolated internal storage partition (`darwin`), enabling standalone boot without a PC.
   - Coexists with the original Android system and its user data, with strict storage isolation, dual-boot selection/switching, and verified backup, uninstall, recovery, and rollback mechanisms ([`docs/install-safe.md`](docs/install-safe.md)).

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

- **Outdoor GNSS & Cellular Polish**: Verify open-sky 3D satellite fixes via `umi_gnssd` and SMS when needed.
- **Abnormal heat and power management (P0)**. Development RAM Boot requests a 60 °C chip return, plus battery and sustained-rise guards on the new kernel. The sustained-rise guard returned the phone to Android at 56.4 °C in a guarded startup. Startup heating and the cross-core interrupt burst shifted with the launchd handoff. Opt-in tracing attributes ordinary preemption by process and kernel thread and records CPU time for deferred deallocation batches. A same-kernel comparison found that opt-in turnstile batching grouped more work per notification. Both starts still triggered the sustained-rise guard, at 58.8 °C with batching and 59.6 °C with it off. Rapid startup heating also persisted in separate controls with the log migration helper omitted, both DSPs held out of early startup, the Bluetooth driver disabled, both WLAN and Bluetooth drivers disabled, or Adreno driver startup disabled. Batching console output reduced lock acquisitions in the loader log mirror and retained user-space diagnostics in a guarded boot. Stock Android startup, quiet desktop and locked standby now have separate temperature and CPU-load references. Battery traces distinguish loader updates from retained values. Thermal sampling during driver cleanup and the timer fallback have been verified on-device. The three EPSS request registers read back at the lowest row at thermal exit and a second later after serializing cap updates with DVFS. Startup cases that overlapped speaker setup previously spent 26.5 s in audio shutdown. A same-companion retest stopped pending speaker setup and handed off 3.169 s after thermal trigger. The staged power work verified WLAN association and a single power snapshot before launchd. The CPU governor now skips offline-core samples. A guarded retest observed the small-core EPSS request fall from 1804 to 614 MHz before those cores were online. An opt-in 60-second EPSS startup ceiling reached an SSH listener in a cooler-start trial. The rise guard fired 4.443 s after ordinary DVFS resumed, and a usable steady-state desktop is pending. Native HDB process profiling attributed about 65% of sampled pre-desktop task CPU time to LaunchServices and the container manager. A targeted follow-up found that most sampled LaunchServices paths were app bundles and most container-manager paths were in the RAM data volume's container directories. A paired 12-second HDB profile found no system-volume directory-scan fallback and 13 ms of aggregate APFS lock wait. With touch-latency tracing disabled, native HDB captured 32.082 s of startup CPU accounting before the sustained-rise protection returned the phone to Android. Steady-state work targets on-demand HDB measurements, metered input power and independent locked standby verification. [Power validation](devices/thyme/docs/power-validation.md).
- **Real-device debugging (P0)**. Establish key-only LAN debugging, then bring up the SM8250 DWC3 gadget, usbmux, lockdown and standard iOS services. [Debug roadmap](devices/thyme/docs/debug.md)
- **VPU Decode**. Complete `pil-venus` HFI hardware video decode.
- **Graphics & Persistence**: System `MTLDevice` support for third-party apps; safe, opt-in persistent storage.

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
