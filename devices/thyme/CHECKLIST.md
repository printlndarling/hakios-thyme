# Xiaomi Mi 10S (`thyme`) — HakiOS Hardware & Daily-Driver Checklist

Status legend:
- `✅` Passed — verified on physical Xiaomi Mi 10S (`SM8250-AC`)
- `🚧` Partial — hardware/driver partially working or sub-features remaining
- `❌` Todo — not implemented or not yet verified
- `⛔` Blocked — external prerequisite or compatibility boundary prevents end-to-end verification

> Historical bring-up logs, SHA-256 checksums, and per-run records are archived in [`devices/thyme/docs/HISTORY-LOG.md`](docs/HISTORY-LOG.md).

---

## 1. Hardware & Peripheral Inventory

| Component | Silicon / Device Tree | Priority | Status | Current Notes |
|---|---|---|---|---|
| CPU Clusters (7/8 cores) + DVFS | `SM8250-AC` Silver / Gold / Prime (EPSS) | P1 | ✅ | 7 cores active (`bootcpu=7 cpus=7`), 200 ms runtime EPSS scaling (up to 1.80 / 2.42 / 3.19 GHz) + `thermal=1` cap |
| CPU0 (8th Core) | Silver core 0 | P1 | 🚧 | Retains UEFI Boot Services (`BlockIo`, PMIC charger, Haven WDT) while sleeping in `CNTKCTL_EL1` event-stream `WFE` (`2,372,224` sleeps / 150 s, woken by kernel `SEV`); moving `CPU0` into XNU SMP requires native UFS write + PMIC drivers |
| GPU (OpenGL ES) + DVFS | Adreno 650 (`0x06050002`) + GMU HFI | P0 | ✅ | Mesa/Freedreno HW rendering + 250 ms GMU DVFS (`305–587 MHz`) |
| GPU (System Metal) | `hakios-metal` + `HakiosMetalCA` | P0 | 🚧 | Compiles & initializes in probes (`metal_apps=1` `backboardd` fix); system `MTLDevice` stability pending |
| Display & 90 Hz Refresh | 6.67" 1080×2340 OLED (`j2s_mp_42_02_0a_dsc_cmd`) | P0 | ✅ | `89.08 Hz` TE-synced (`INTF_1`, 0 missed scans), DCS brightness & lock blanking |
| Touchscreen | FocalTech `FTS521` | P0 | ✅ | Multi-touch, edge/home gestures, coordinate latency logging |
| Physical Buttons | Power, Vol+ / Vol- (`PM8150 PON` / `GPIO6`) | P0 | ✅ | Press/release, screenshot chord, reboot/wake |
| Stereo Speakers & Earpiece | Dual `CS35L41` (`0x40` bottom + `0x42` top RCV) | P0 | ✅ | Stereo L/R, ADSP `0x1004`, VoLTE, 15 s keepalive & 5×500 ms retry recovery |
| Microphones | Dual onboard mics (`mic=4`) | P0 | ✅ | Dual-mic capture, VoLTE uplink, VoiceMemos 0-short-read capture |
| Linear Haptics | `AW8697` LRA | P1 | ✅ | CoreHaptics transient & continuous waveforms |
| Rear Main Camera + AF | 108 MP `S5KHMX` + `AK7377` VCM | P1 | 🚧 | Real 1080p RAW10 frames, AF/AWB and native Camera output. Viewfinder pacing and rear switch latency remain under test. |
| Front Camera | 20 MP `S5K3T2` | P1 | 🚧 | Real 720p RAW10 frames and native Camera switching verified. The 42.7 fps sensor-mode setting is separate from the delivered preview rate. Front preview quality remains open. |
| Camera Flash / Torch | `PM8150L` WLED | P1 | ✅ | Torch & shutter flash (`torch=3`) |
| Camera OIS | `qcom,ois@1` (`umi_ois` @ CCI `0x1c`) | P1 | 🚧 | CCI `0x1c` HW readback verified (`ok=1`, `0xf0`); active servo control pending |
| Aux Cameras (Ultra-wide / Macro / Depth) | `OV13B10` / `GC02M1` | P2 | 🚧 | Stock UMI module tables can be parsed. The real UMI capture backend and Camera expose rear main and front only. |
| Cellular Modem (4G / VoLTE) | External `SDX55M` (`PCIe2 / MHI / pcie2_mhi=2`) | P0 | ✅ | `AppleBaseband` + `CommCenter`, 4G LTE dual-stack + VoLTE (`10099`) |
| 5G NR (SA/NSA) & Dual-SIM | `SDX55M` | P1 | 🚧 | HakiOS UIM and CommCenter report two READY SIMs with separate GW indices. The 165 s repeat reached registered and PS attached on both bound NAS clients, with both replies reporting NR. Android reported NR SA and LTE. Verify independent line service and 5G operation. |
| GPS / everyday location | `SDX55M QMI LOC` + `umi_gnssd` | P0 | ✅ | Operator-confirmed position and map refresh on thyme. Indoor QMI satellite reports verified. Outdoor satellite-only acquisition is tracked separately. |
| Wi-Fi | `QCA6390` (`PCIe0 / ath11k`) | P0 | ✅ | 2.4/5 GHz WPA2, DHCP/TLS, `CN` locale, 65 s lock/wake, auto-rejoin |
| Bluetooth | `QCA6390` (`3 Mbaud H4`, `BlueTool`) | P0 | ✅ | Verified headphone connection, A2DP playback, and cross-phone pairing |
| SLPI Core Sensors | `LSM6DSO` (accel/gyro), `AK0991x` (mag), `BMP285` (baro) | P1 | ✅ | FastRPC live stream + `mag_cal` 50 Hz Compass HID + pedometer + orient |
| Front & Rear Ambient Light | `TCS3701` (under-OLED) & `TSL2540` (rear) | P1 | ✅ | Both streaming over SLPI QRTR -> `backboardd` HID |
| Proximity (Ultrasonic) | ADSP `Xiaomi Proximity` | P1 | ❌ | Uses ADSP ultrasonic (not SLPI IR); unintegrated |
| Hall Sensor | `hall_key` (`TLMM SOUTH GPIO14`) | P2 | ❌ | RAZ/XPU-guarded at `0x0f50e000`; polling disabled |
| NFC Controller | `qcom,nq-nci` (`0x28` QUP1 `gpio4/5`) | P1 | 🚧 | `/dev/hakios-nfc` NCI 2.0 initialization and NFC-A polling start/stop verified with [the RAM scene](docs/ram-boot.md#nfc-a-passive-polling). Physical tag activation, NDEF and CoreNFC remain open. |
| IR Blaster | `ir-spi@0` (`gpio116`) | P2 | ✅ | `/dev/hakios-ir` 38 kHz NEC TX ready |
| Under-Display Fingerprint (FOD) | `goodix,fingerprint` | P1 | ❌ | GPIOs surveyed (`10/23/24`); SPI/BiometricKit HAL pending |
| USB Charging & Fuel Gauge | `PM8150B` + gauge | P0 | ✅ | Live mV/mA/`%`, USB charging, `battery_stop` guard |
| 33W Wired Fast Charge | `bq25970@0x66` (`QUP15`) + `fsa4480@0x42` | P1 | 🚧 | Live 10 s I2C ADC & USB-C audio switch telemetry; active QC/PD pump control pending |
| 30W Wireless / 10W Reverse Charge | `idt,p9415@0x3b` / `ln8282@0x55` (`QUP16`) | P1 | ❌ | QUP16 bus probed idle-high; active WLC power/pad bring-up pending |
| Real-device debug bridge | Wi-Fi / OpenSSH, then USB | P0 | 🚧 | Key-only LAN shell and SFTP verified from native Windows and WSL2. Kernel logs and a deployed arm64 command verified from WSL2. See the [debug checklist](docs/debug.md). |
| USB Data Gadget (PC Connect) | `dwc3@a600000` (`snps,dwc3` `id=0x33313130`) | P0 | 🚧 | Windows native WinUSB enumeration, bulk transfers, and usbmux v1 verified in the explicit development profile. See the USB acceptance table below. |
| USB OTG Host Mode | `dwc3@a600000` / `a800000` | P1 | ❌ | External USB drives / HID / USB-C audio host unsupported |
| UFS Internal Storage | `ufshc@1d84000` (`hakios.ufs.c`) | P0 | 🚧 | Read-only partition & `modem_a` VFAT LFN reader working; guarded writable RW persistence pending |
| Real-Time Clock (RTC) | `qcom,pm8150_rtc` (`SPMI PPID 0x60`) | P1 | ✅ | SPMI RTC tick + `epoch=` Unix sync (`kern.hakios.umi_rtc_unix_time`) |

---

## 2. SoC Low-Level Capabilities

| Capability | Priority | Status | Current Notes |
|---|---|---|---|
| All 8 CPU Cores Online | P1 | 🚧 | 7 cores in XNU (`bootcpu=7 cpus=7`); `CPU0` services UEFI `BlockIo`/PMIC/WDT in event-stream `WFE` low-power sleep (`logs/soak.joVqkgdf/kernel.log`) |
| CPU Idle / Deep Sleep | P0 | 🚧 | All 7 XNU cores enter `WFI` (`99.86%` Gold idle residency, `0–27` WFI/s) and `CPU0` enters event-stream `WFE` (`40.5 °C` steady state); EL3 `PSCI_CPU_SUSPEND` rail collapse pending |
| GPU Dynamic Frequency Scaling | P1 | ✅ | GMU HFI `305 / 400 / 441.6 / 525 / 587 MHz` runtime scaling verified |
| VPU Hardware Video Decode | P0 | 🚧 | `venus=1` prepares firmware, `venus=2` cycles GCC/MVS0C power, `venus=3` verifies the reversible MVS0C XO clock path, and `venus=4` also verifies the AXI0 gate. `venus=5` surveyed the non-secure DMA stream on thyme. PAS execution, an owned SMMU mapping and HFI decode remain pending. |
| VPU Hardware Video Encode | P0 | ❌ | Depends on `pil-venus` HFI encode pipeline |
| ISP Pipeline (`Spectra 480` vs SW) | P1 | 🚧 | SW 5×5 Malvar-He-Cutler + sharpen + AE/AF; HW IFE/IPE/HDR pending |
| Hexagon DSPs (`ADSP`, `SLPI`, `CDSP`) | P1 | ✅ | `ADSP` and `SLPI` operational; `cdsp=2` verified TZ startup, fresh SMP2P ready and clean shutdown |
| NPU / AI Acceleration (`CDSP`) | P2 | 🚧 | `cdsp=7` verifies a capability RPC and isolated DMA, `cdsp=8` verifies guest attach/release, and `cdsp=10` verifies stock compute-process creation and release. `cdsp=11` verifies opening, invoking and closing the built-in current-process module in that address space. `cdsp=12` verifies listener initialization and registration in the user process. An uncommitted `cdsp=13` experiment served module file reads and timed out during module open. External module execution, HVX and Core ML remain open. |
| Hardware Crypto & PRNG | P0 | 🚧 | `qrng@793000` TRNG -> `mc_prng` (`✅`); `GCC_CE1` read (`qcedev@1de0000` crypto pending) |
| IOMMU / SMMU DMA Isolation | P0 | ✅ | Active SMMU contexts zero-fault across Wi-Fi, SDX55M, ADSP, GPU, SLPI |
| Hardware Watchdog | P1 | ✅ | `wdt=1` APSS WDT (`0x17c10000`, 16 s/32 s) 4 s keepalive & panic-safe quiesce |

---

## 3. Existing Subsystem Daily-Driver Completeness

| Subsystem | Working (`✅`) | Remaining (`❌` / `🚧`) |
|---|---|---|
| Cellular | 4G LTE dual-stack, VoLTE, native `CommCenter` | 5G SA/NSA (`Mav20`), Dual-SIM DSDS, SMS/OTP, USSD |
| Voice Calls | Outgoing VoLTE (`10099`), earpiece/speaker, dual mic | Incoming call ring/wake, mid-call route switch, ANC tuning |
| Wi-Fi | 2.4/5 GHz WPA2, DHCP/TLS, `CN`, 65 s wake, auto-rejoin | WPA3-SAE, hidden SSID, Personal Hotspot, 8 h standby |
| Bluetooth | 3 Mbaud H4, headphones A2DP playback, phone pairing | HFP/SCO call verification, AVRCP keys, HID keyboards/mice |
| GNSS | Settings toggle, Wi-Fi CL (`BaiduMap`), QMI SV stream | Outdoor 3D GPS+BeiDou fix, A-GPS XTRA, navigation |
| Camera | 27 MP rear, front switch, AF/AWB and flash | Native preview pacing, front image quality, switch latency, auxiliary lenses, OIS servo, 108 MP, video, slow-mo, HDR and QR |
| Display / Touch | 89.08 Hz OLED TE, DCS brightness, multi-touch | 60/90 Hz dynamic switch, auto-brightness curve, DT2W |
| Audio | Stereo L/R `CS35L41` + earpiece, dual mic, USB-C switch probe | USB-C headset routing, automatic BT HFP/A2DP switch |
| Battery / Charging | Fuel gauge, USB charge, `bq25970` telemetry, thermal cap | Active QC/PD/33W & 30W wireless control, off-mode charge UI |
| Sensors | Accel, gyro, `mag_cal` compass, front+rear ALS, baro, orient, pedo | Step walk-test, ADSP proximity call screen-off, raise-to-wake |

---

## 4. OS-Level Readiness & Boundaries

| Layer | Status | Scope & Notes |
|---|---|---|
| Security & Privacy | 🚧 | TCC permission prompts work; Keychain persistence, passcode/FOD BiometricKit pending |
| Install, Storage & Dual-Boot Modes | 🚧 | Unified codebase permanently supports two official modes: **(1) RAM Edition** (`✅` zero-UFS-write computer-assisted RAM boot, clean reboot to Android, and optional file-backed `/private/var` archive save/restore via `var_store save/load FILE` and `/redwood/share/var.store`) and **(2) Installed Edition** (`🚧` standalone UFS `darwin` installation coexisting with stock Android, strict data isolation, full user-data preservation including `Photos`/`Health`/`Reminders`/`Application Support`, dual-boot switching, and verified backup/rollback). Host GPT planner, F2FS non-wipe verifier, HFSX persistence across two QEMU boots, and flash-root + cryptex QEMU boots passed; physical UFS provisioning and standalone dual-boot remain gated on explicit owner authorization ([`docs/install-safe.md`](../../docs/install-safe.md)). |
| Background Services | 🚧 | `launchd`, `locationd`, `wifid`, `CommCenter`, `backboardd` live; deep-sleep alarm/notifications pending |
| Networking | 🚧 | IPv4/IPv6, DNS, HTTPS TLS work; VPN (`utun`), proxy UI, Personal Hotspot pending |
| System Interaction | 🚧 | zh-Hans UI, PingFang, keyboard configuration, Control Center, Notification Center and switcher available. Input, notifications and functional controls have separate acceptance in section 6. |
| App Ecosystem | ✅ | `Sileo` (11 CN repos), `TrollStore` (`ldid`), `TrollApps` (6 CN sources), `WebKit` |
| Apple services | ⛔ | Apple ID, App Store, FairPlay and stock WeatherKit lack end-to-end thyme verification. See [upstream review](UPSTREAM.md#apple-services-compatibility-review). iCloud, Apple Pay, APNs, iMessage and FaceTime remain unsupported. |

---

## 5. Long-Term Stability & Soak Gates

On 2026-11-27 the updated RAM Boot workflow reached SpringBoard, returned on
its 150 s timer and recovered to Android. A second daily-image run returned
on its 300 s timer with the updated GNSS helper. Both runs preserved the
`logdump` partition hash. See the [test record](docs/HISTORY-LOG.md#timed-daily-ram-boot-with-ram-only-diagnostics-2026-11-27).

| Gate | Target | Status |
|---|---|---|
| Continuous Uptime | 168 h zero panic/WDT reset | ❌ (longest: 32 min @ 60 Hz, 21 min @ 90 Hz) |
| Screen-Off Standby | 8 h drain measurement | ❌ (65 s blank wake verified) |
| Lock / Wake Cycles | 500 consecutive cycles | ❌ |
| Cold Boots | 50 consecutive RAM boots | ❌ |
| Multi-App / Video / Handoff | 2 h video, app switch, Wi-Fi↔LTE | ❌ |
| Thermal / Memory / fsck | 30 min load, RSS leak, power-loss fsck | ❌ |

---

## 6. Native App and Daily-Use Acceptance

A PASS in this section requires completing the operation through the native
app or control on a physical thyme and observing its real effect. Keep the
build ID, operation, observed outcome and available log or capture. A
hardware, driver or UI milestone belongs in the earlier sections.
**Manual** marks interaction or equipment still needed. The acceptance status
remains open until that test passes.

### Real-device debugging and USB

| Feature | Status | Acceptance on thyme |
|---|---|---|
| LAN OpenSSH | 🚧 Hardware | WSL2 verified host pin, key rejection, reconnect, bidirectional transfer and execution of a RAM-only arm64 test binary. Native Windows OpenSSH verified the pinned host, shell and SFTP round trip using its own key. The WSL2 bridge and native Windows HDB both used USB to discover the current DHCP address and authenticated over pinned SSH after a software USB reattach. The native HDB SFTP hash comparison passed. Source-bound Windows OpenSSH also authenticated during the guarded startup ramp and read CPU snapshots and a framebuffer. Native macOS and other Linux hosts remain pending. |
| Live diagnostics | 🚧 | Kernel logs, DWC3 telemetry and 1080×2340 live PNG screenshots passed over pinned SSH, including during USB gadget ownership and after software reattachment. The root-only screen query denied UID 501. Unmodified idevicescreenshot also captured and decoded two different 1080×2340 frames over authenticated USB before sleep and after an HDB wake. Unified user-space logs, screen power state, app controls, crash reports and service restart remain pending. |
| EFI USB handoff | 🚧 Hardware | Windows observed the EFI fastboot interface detach. The pinned LAN client retained shell access and read `DSTS.DEVCTRLHLT=1`. Timed RAM Boot with XNU gadget ownership returned to Android. |
| USB Gadget enumeration and endpoints | 🚧 Hardware | Native WinUSB verified 1,536 bulk round trips across a software detach and reattach. The private WinUSB bridge kept Lockdown, diagnostics and AFC connected while it interleaved their requests. Verify physical cable reconnect, native macOS/Linux enumeration and device-initiated streaming. |
| usbmux, lockdown and trust | 🚧 Hardware | Unmodified WSL2 libimobiledevice verified QueryType and GetValue over WinUSB with the user-space probe. The device reported Xiaomi Mi 10S, thyme, SM8250-AC and HakiOS. The compatibility version 16.5 and build 20F66 matched the live system plist. The original library passed Pair and ValidatePair with an explicitly approved RAM record, including validation after a software USB reattach. An explicitly approved client passed mutual TLS 1.2 and an encrypted hardware query. The device refused a missing certificate and an unapproved leaf from the same CA. Revoking RAM approval closed the active session. Unmodified OpenSSL-based ideviceinfo 1.3.0 read the board over TLS when the enrolled RAM policy explicitly selected the pinned pairing root. Default approval rejected that identity. The standard trust UI and physical cable reattachment remain open. |
| Standard iOS device services | 🚧 Hardware | Unmodified idevicediagnostics read live device identity and DWC3 counters using StartService and an independent authenticated TLS connection. The diagnostics relay supports read-only All and Goodbye in the development profile. Unmodified libimobiledevice transferred a 1 MiB file through the RAM AFC directory while diagnostics and Lockdown remained active. Closing diagnostics preserved both other connections. The old socket and file handle were invalid after USB reattachment, and a new AFC session read back the same SHA-256. Two follow-up runs read 4 MiB in a single stock AFC request, matched the SHA-256 and received replies on independent Lockdown and diagnostics connections before the file read finished. An unmodified installation proxy client passed Browse, Lookup and filtering. Unmodified ideviceinstaller matched 176 bundle IDs and paths against the live device registry in two runs. The service refused install requests. The USB screenshot service requires explicit framebuffer opt-in and mutual TLS. The stock client captured live full-resolution PNGs. Full AFC coverage, application installation and launch, and USB log streaming remain open. |
| Vendor device tools | ❌ Manual | i4Tools 9.22.032.0 in the operator screenshot and 9.23.010.0 during the follow-up RAM Boot both stayed on the connection help page. Windows bound the 1209:0001 development interface to WINUSB. The installed Apple USB driver listed VID_05AC. A Windows-native read-only audit found i4Tools connected to Apple Mobile Device Service on loopback. The service returned zero devices while Windows PnP reported the HakiOS WinUSB interface. Native recognition is blocked at discovery before Lockdown. Verify native host discovery, then test i4Tools, 3uTools, iMazing, iTunes/Finder and legally acquired device-check apps separately. |
| USB OTG and external storage | ❌ Hardware | Verify host role detection, safe connect/disconnect and filesystem access with a test drive. |
| USB keyboard and mouse | ❌ Hardware | Check USB HID enumeration and input in OTG mode. |
| USB-C audio | ❌ Hardware | Test analog routing and digital USB audio separately. Check playback, microphone and unplug recovery. |

### P0 Heat and power

| Feature | Status | Acceptance on thyme |
|---|---|---|
| Abnormal temperature rise | 🚧 Hardware | The guard stopped the startup heat spike with Gadget and SDX55 startup disabled, across both CPU pairing profiles and with the maximum DDR vote skipped. An 18 s delay before launchd moved the first large remote AST burst and the first sample above 60 °C by 19 nominal governor seconds. Immediate scheduler dispatch produced 96.6% of remote AST sends in one hot interval. A follow-up attributed the dispatch burst to ordinary preemption, with equal-priority timeshare work making up 25.9% in the last interval. An opt-in first-quantum trial recorded 7.1% fewer ordinary preemptions in one early window. Both policies still hit the 60 °C guard. The late burst also reproduced with automatic unlock suppressed and before the development scene's explicit Wi-Fi and HDB steps. Opt-in PID attribution accounted for 2,122 immediate ordinary preemptions in one startup interval. SpringBoard, wifid and locationd led sender counts, and kernel threads accounted for 27.7% of candidates. An otherwise identical companion without the log migration helper still hit the rapid-rise guard. Thread attribution identified the ADSP and SLPI startup workers in 481 of 1,215 kernel candidates in the first hot interval; a same-kernel ADSP hold reduced ordinary preemptions by 46.7% across nominal seconds 11–12. Early chip temperatures were close and both profiles triggered the guard. A run with neither DSP active still triggered the guard during the launchd-era scheduler burst. The deferred deallocation worker was the candidate for 984 of 7,945 preemptions in one window, with 4.249 ms of measured CPU time across its completed child batches. A same-kernel turnstile trial recorded about 4.45 items per forwarded notification with batching and 1.04 with it off in the late startup bursts. The rise guard triggered at 58.8 °C and 59.6 °C respectively. A same-kernel run with Bluetooth driver startup disabled and WLAN still requested triggered the rise guard at 56.4 °C. Disabling the WLAN driver as well moved launchd earlier and still triggered the rise guard at 57.6 °C. A same-kernel test with Adreno startup disabled and WLAN active reached the rise guard at 56.1 °C. Console mirroring now batches output blocks under one lock. The guarded run preserved startup diagnostics and still reached the rise guard at 55.7 °C. The governor now excludes offline cores, and the small-core EPSS request decreased from 1804 to 614 MHz before those cores came online in the guarded RAM retest. Measured input power and matched screen-on and locked tests remain open. |
| Development thermal return | 🚧 Hardware | The 60 °C absolute guard and the new sustained-rise guard have each returned a guarded RAM Boot to Android. The latter fired at 56.4 °C, with the 40 °C battery guard enabled. Battery trip logic has host coverage. The serialized EPSS requests read back as the lowest row for all three domains at the 56.8 °C rise trigger and 1004 ms later. The new paired loader and kernel report provider poll sequence and temperature update status. The latest run cooled from 57.2 °C at the trigger to 38.5 °C after 29.104 s. Single-owner thermal cleanup and the two-second timer fallback were verified together on hardware. A follow-up shortened the WLAN stop stage from 11.377 s to 1.158 s, with the orderly worker calling handoff 1.613 s after the trigger. With the corrected staging companion, audio shutdown shortened from 26.520 s to 1.667 s after cancelling pending speaker setup. Handoff took 3.169 s after the guard at 59.2 °C. Android boot and logdump digests passed. A live-log request issued after the 57.6 °C guarded return preserved the complete staged kernel log over USB. Battery cutoff, measurement freshness and startup heating remain open. |
| Startup temperature and CPU load | ✅ Hardware | Stock Android CPU/GPU, battery and CPU load sampled at ADB-visible kernel uptimes 14.12–111.16 s (peaked at 78.3 °C and fell to 36.2 °C). On HakiOS, controlled A/B runs (`logs/soak.fMJ1OFDU/kernel.log` vs. `logs/soak.xBrPvkqa/kernel.log` and `logs/soak.Hr1H4Ku1/kernel.log`) proved that restoring an initialized `/private/var` archive (`var_store=1`) eliminates the 30 s first-boot `lsd` (`getattrlist` `-99.92%`, `open` `-99.14%`) and `containermanagerd` (`mkdirat` `-98.76%`, `setxattr` `-99.35%`) storm, and that `CalendarWidgetExtension` completes `.chrono-timeline` generation at 32–64 s. Under standard 60 s `cpufreq_startup=1` followed by 100 s of ordinary full-range DVFS (`logs/soak.Hr1H4Ku1/kernel.log`), hotspot temperature peaked at `53.7 °C` during startup and cooled to `40.9–41.3 °C` (`slowed 0 times`). |
| Screen-on idle power | 🚧 Hardware | With initialized `/private/var` (preserving `Photos`, `PhotoData`, `Health`, `Reminders`, `Application Support`, `Calendar`, `chronod`, 121 `.chrono-timeline` files, and all containers) under ordinary full-range DVFS: locked standby settled at `1%–7%` total CPU (median `3.0%`), `99.86%` Gold idle residency, `40.5–40.9 °C` (`logs/soak.Hr1H4Ku1/kernel.log`, `logs/soak.joVqkgdf/kernel.log`); unlocked 90 Hz SpringBoard home-screen desktop settled at `48%–50%` total CPU (`backboardd` `44%–46%`, `SpringBoard` `2%`) and `50.2–51.4 °C` (`logs/soak.vinWxGRV/kernel.log`). Whole-device input power (W/mW) remains unavailable without an external power meter. |
| Locked standby | 🚧 Hardware | Stock Android USB-connected Dozing reference captured CPU/GPU 29.6–31.9 °C over 57.1 s. A guarded HakiOS lock-screen startup reproduced the late thermal spike with automatic unlock suppressed. Stable locked standby, display blanking, wake sources and idle residency are pending. |
| Deep sleep and wake | ❌ Hardware | Measure application-processor low-power residency and current with USB and active debug channels disconnected. Verify wake, networking and charging afterward. |

[Power validation and evidence](docs/power-validation.md)

### Camera, Photos, and Display

| Feature | Status | Acceptance on thyme |
|---|---|---|
| Rear ultra-wide live output | ❌ Manual | Select ultra-wide in Camera. Confirm the physical lens by occluding it and comparing field of view with the main sensor. Capture a real still, open it in Photos, and confirm the saved image came from that lens. |
| Auxiliary camera switching | ❌ Manual | Identify each independently exposed imager and its supported modes. Repeat main/ultra-wide/front and supported auxiliary switches. Verify real frames resume, the active sensor matches the selection, focus/exposure recover, and Camera works after reopen. |
| Zoom gestures, readout and dial | 🚧 Manual | Pinch in and out, tap available presets and drag the zoom dial in both directions. Confirm the displayed ratio follows the gesture, live framing changes, supported lens boundaries behave consistently and the saved photo matches preview framing. |
| Rear and front motion preview | 🚧 Manual | Pan and rotate the phone while viewing a high-contrast subject. Check frame pacing, flashes, repeated frames and tracking on both lenses. In a paired RAM test, vectorized preview conversion lowered the mean rear graph delivery gap from 86–90 ms to 62–69 ms and the mean front gap from 76–90 ms to 49–50 ms. The longest observed rear gap reached 350 ms. Motion tracking and viewfinder flashes still require a manual retest. |
| Camera switch latency | 🚧 Manual | Time each switch from the tap to the first new live preview frame, in both directions. Confirm the viewfinder keeps updating after each switch. Switches back to the rear delivered the first graph picture 1.76–1.78 s after worker startup, down from 3.10–3.35 s in the paired run. The full tap-to-viewfinder delay remains a manual check. |
| Front preview quality | 🚧 Manual | Compare sharpness and noise in good light and low light at the same distance. Check the live preview and the saved image independently. Front blur and noise were reported. A corrected NV12 row boundary passed the host slice test; intermittent colour blocks and viewfinder flashes remain pending manual retest. |
| Camera modes and Photos | ❌ Manual | Capture photo and video, verify playback, orientation and synced audio in Photos, then check recent thumbnail, edit/delete, permission prompts, and return to Camera. Test Portrait, slow-motion and QR separately where supported. |
| Manual brightness range | 🚧 Manual | Start from the minimum nonzero slider setting in Settings and Control Center, sweep to maximum and back, and check slider state across both surfaces. Measure or visibly confirm the panel responds across the range, especially at the low end. Verify the minimum stays nonzero. |
| Low-brightness stability | ❌ Manual | Hold the minimum visible setting in a dark room, change content, lock/wake repeatedly, and check for black frames, flicker or jumps. Use a photometer or fixed-exposure recording where available to corroborate panel output. |
| Auto-brightness | 🚧 Manual | Enable in Settings and move between controlled dark and bright conditions. Observe ambient readings and actual panel changes with plausible latency and hysteresis. Repeat with the setting disabled and after lock/wake. |

### Maps and positioning

| Feature | Status | Acceptance on thyme |
|---|---|---|
| Baidu Maps base layers and refresh | ✅ Operator | The operator confirmed roads, labels and refresh with the app-only Metal profile. The test bundle was removed from current system images. Repeated relaunch and long-term stability have separate coverage. |
| Everyday location and map refresh | ✅ Operator | Confirmed the position and map refresh on physical thyme on 2026-11-28. |
| Outdoor satellite-only GNSS fix | 🚧 Manual (clear sky) | Verify a fresh satellite position and app updates with Wi-Fi positioning isolated. Record accuracy and time to fix without retaining coordinates. |

### Cellular, Phone, and Messages

| Feature | Status | Acceptance on thyme |
|---|---|---|
| Dual-SIM card recognition | ✅ Hardware | Both slots were present with READY SIMs. The modem and CommCenter reported primary GW index `0x0000` and secondary GW index `0x0100` in the read-only UIM test. |
| Dual-SIM registration and management | 🚧 Hardware and manual (two active SIMs) | Each bound NAS client progressed from unregistered through searching to registered with PS attached and NR in a 165 s read-only run. Both replies reported the same fields. Verify independent line service, Settings controls and incoming calls on both lines. |
| Default data and voice lines | ❌ Manual (two active SIMs and peer phone) | Change default data and voice lines independently. Confirm carrier/line on an outbound call and real cellular traffic on the selected data line with Wi-Fi off. Test switching back and incoming calls on the non-default line. |
| Cellular data switch | 🚧 Manual (active SIM) | Turn data off in Settings and Control Center. With Wi-Fi off, confirm fresh network requests stop and the cellular route is removed. Re-enable and verify address, DNS and HTTPS recovery while the voice line remains usable. |
| Airplane mode and recovery | ❌ Manual (active SIM and peer phone) | Toggle from Settings and Control Center. Verify cellular registration and call/data behavior, independent Wi-Fi/Bluetooth toggles, and automatic cellular recovery without reboot. Repeat across lock/wake. |
| Native cellular SMS in both directions | ❌ Manual (active SIM and peer phone) | Send plain Latin and Chinese text from Messages to a real peer and receive replies. Verify correct sender/line, timestamps, delivery, thread placement and reply. Exercise while locked and on each line when dual SIM is available. |
| SMS OTP, tone, and lock-screen notification | ❌ Manual (approved OTP sender and peer phone) | Receive a real test OTP over SMS and verify the Messages thread, keyboard suggestion, SMS alert tone, banner, notification-center item, lock-screen preview/privacy and opening the correct thread. Check audible alerts with silent mode disabled and the silent path separately. Store redacted evidence only. |
| Phone integration | 🚧 Manual (peer phone) | Verify incoming/declined/missed calls, lock-screen answering, recent calls, earpiece/speaker switch and microphone mute during a real call. Verify resumed media and Bluetooth HFP when headphones are available. |

### Audio, Input, Voice Memos and System Controls

| Feature | Status | Acceptance on thyme |
|---|---|---|
| System volume and volume HUD | 🚧 Manual | Press both side buttons and drag the Control Center slider during media playback. Confirm HUD and sliders match the audible level, including min/max and mute. Check ringtone/alert volume independently, plus route changes to earpiece and headphones. |
| System sounds | ❌ Manual | Toggle keyboard clicks and lock sound individually and verify audible output on real typing and locking. Capture a real photo in the applicable region/mode and check shutter behavior. Preview and use a stock ringtone on an incoming call and a selected SMS tone on real delivery. |
| Silent mode and Focus | ❌ Manual | Toggle the native supported mute path, confirm its UI state, then verify ring, SMS, keyboard, lock and shutter behavior under the device's region rules. Verify media-volume independence, haptic policy, Focus notification handling and restoring audible alerts. |
| Pinyin and keyboard switching | 🚧 Manual | Type real pinyin into Notes and Messages, select a non-first candidate, correct and commit mixed Chinese/Latin text. Switch among Pinyin, Latin and emoji using the globe key and verify the committed text survives app relaunch within the RAM session. |
| Native Voice Memos | 🚧 Manual | Record spoken phrases with leading/trailing quiet, stop and name the memo, reopen Voice Memos, then play the entire recording and seek near both ends. Confirm duration, full audible content, gain and save/reopen. Reboot persistence is tracked under Install & Storage. |
| Settings and Control Center | 🚧 Manual | Cross-check tile and Settings state after toggling Wi-Fi, Bluetooth, data, Airplane Mode, brightness, volume and Focus. Verify actual radio/panel/audio effects, flashlight switching and state after lock/wake. Test accessible labels and permitted lock-screen controls. |
| Notifications, alarms and timers | ❌ Manual | Fire a Clock timer and alarm and a real app notification while unlocked, locked and in Focus. Verify sound/haptics, dismissal, correct app launch from Notification Center, and localized text. Deep-sleep and reboot behavior have separate gates. |
| Native apps and peripheral integration | 🚧 Manual | Exercise Safari page load/download, Files open/share, Photos playback/share, Maps location permissions, Calculator, Notes, and app switching with real state. Test A2DP/HFP and reconnect with a Bluetooth device, OTG with a supported USB device, and wireless charging with a pad. Record each result independently. |
