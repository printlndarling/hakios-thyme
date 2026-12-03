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
| CPU Clusters (7/8 cores) + DVFS | `SM8250-AC` Silver / Gold / Prime (EPSS) | P1 | ✅ | 7 cores active (`bootcpu=7 cpus=7`), 200 ms EPSS scaling (up to 1.80 / 2.42 / 3.19 GHz), thermal cap and staged startup-cap release |
| CPU0 (8th Core) | Silver core 0 | P0 | 🚧 | The daily RAM launcher selects CPU0 and all seven secondaries. Timed return and native UFS passed on hardware. Matching untimed images pass host checks. Verify watchdog takeover, protected return and sustained desktop use on the phone. |
| GPU (OpenGL ES) + DVFS | Adreno 650 (`0x06050002`) + GMU HFI | P0 | ✅ | Mesa/Freedreno HW rendering + 250 ms GMU DVFS (`305–587 MHz`) |
| GPU (System Metal) | `hakios-metal` + `HakiosMetalCA` | P0 | 🚧 | Compiles & initializes in probes (`metal_apps=1` `backboardd` fix); system `MTLDevice` stability pending |
| Display & 90 Hz Refresh | 1080×2340 OLED | P0 | 🚧 | Hardware TE and DCS brightness/blanking verified. Swipe, animation and app switching need visual checks at 60 and 90 Hz after reports of tearing and stale pixels. |
| Touchscreen | ST `FTS521` | P0 | 🚧 | Earlier hardware runs verified multi-touch and edge/home gestures. A repacked RAM companion left the root at `0700`, blocking the digitizer bridge. QEMU registered touch and replayed swipe-to-unlock after restoring `0755`. The corrected image ran the hardware compositor for 180 seconds. The frame trace displaced swipe evidence, so manual unlock and input latency remain open. |
| Physical Buttons | Power, Vol+ / Vol- (`PM8150 PON` / `GPIO6`) | P0 | ✅ | Press/release, screenshot chord, reboot/wake |
| Stereo Speakers & Earpiece | Dual `CS35L41` (`0x40` bottom + `0x42` top RCV) | P0 | ✅ | Stereo L/R, ADSP `0x1004`, VoLTE, 15 s keepalive & 5×500 ms retry recovery |
| Microphones | Dual onboard mics (`mic=4`) | P0 | ✅ | Dual-mic capture (`ADC1` offset 0 + `ADC4` offset 1 on SWR Lane 1), Bolero 1.2 `SWR_AMIC0/1_CTL=0`, `ADC4 MUX=INP5`; quiet-room noise floor fixed `-12.3 -> -81.0 dBFS` (`rms 7920 -> 3-4`, haptic SNR `+10.5..+16.5 dB`, `logs/mic.82ljyy9u`), VoLTE uplink & VoiceMemos |
| Linear Haptics | `AW8697` LRA | P1 | ✅ | CoreHaptics transient & continuous waveforms |
| Rear Main Camera + AF | 108 MP `S5KHMX` + `AK7377` VCM | P1 | 🚧 | Real 1080p RAW10 frames, AF/AWB and native Camera output. Viewfinder pacing and rear switch latency remain under test. |
| Front Camera | 20 MP `S5K3T2` | P1 | 🚧 | Real 720p RAW10 frames and native Camera switching verified. The 42.7 fps sensor-mode setting is separate from the delivered preview rate. Front preview quality remains open. |
| Camera Flash / Torch | `PM8150L` WLED | P1 | ✅ | Torch & shutter flash (`torch=3`) |
| Camera OIS | `qcom,ois@1` (`umi_ois` @ CCI `0x1c`) | P1 | 🚧 | CCI `0x1c` HW readback verified (`ok=1`, `0xf0`); active servo control pending |
| Aux Cameras (Ultra-wide / Macro / Depth) | `OV13B10` / `GC02M1` | P2 | 🚧 | Stock UMI module tables can be parsed. The real UMI capture backend and Camera expose rear main and front only. |
| Cellular Modem (4G / VoLTE) | External `SDX55M` (`PCIe2 / MHI / pcie2_mhi=2`) | P0 | ✅ | `AppleBaseband` + `CommCenter`, default AP IMS/VoLTE (`umi_vops=1 umi_rtpok=1 umi_ims=1`), 4G LTE `pdp_ip0` dual-stack data + live two-way VoLTE (`10099`, `soak.IixSS7WC`, `soak.t8GiI2cQ`) |
| 5G NR (SA/NSA) & Dual-SIM | `SDX55M` | P1 | 🚧 | `SOAK_PCIE2_NR=1` wired into `pcie2_mhi=2` bridge (`soak.3mdV0uz6`, `soak.C1gfEWzu`): `NAS 0x0127` (`deprioritize_nr5g=0`) succeeded (`0/0`), `NAS 0x0033` NR5G-first returned `1/25`; `Mav17` (`iPhone10,3`) + `CommCenter` camped LTE (`rat=8 lte_svc=2 vops=1 nr5g_svc=-1 dcnr=0`) with `10099` VoLTE (`dur=19.4 s`) + `pdp_ip0` HTTPS working. `SOAK_PCIE2_NR=0` kept default; 5G NR SA/NSA camping and DSDS line service remain open. |
| GPS / everyday location | `SDX55M QMI LOC` + `umi_gnssd` | P0 | ✅ | Operator-confirmed position and map refresh on thyme. Indoor QMI satellite reports verified. Outdoor satellite-only acquisition is tracked separately. |
| Wi-Fi | `QCA6390` (`PCIe0 / ath11k`) | P0 | ✅ | 2.4/5 GHz WPA2, DHCP/TLS, `CN` locale, 65 s lock/wake, auto-rejoin |
| Bluetooth | `QCA6390` (`3 Mbaud H4`, `BlueTool`) | P0 | ✅ | Verified headphone connection, A2DP playback, and cross-phone pairing |
| SLPI Core Sensors | `LSM6DSO` (accel/gyro), `AK0991x` (mag), `BMP285` (baro) | P1 | ✅ | FastRPC live stream + `mag_cal` 50 Hz Compass HID + pedometer + orient |
| Front & Rear Ambient Light | `TCS3701` (under-OLED) & `TSL2540` (rear) | P1 | ✅ | Both streaming over SLPI QRTR -> `backboardd` HID |
| Proximity (Ultrasonic) | ADSP `Xiaomi Proximity` | P1 | ❌ | Uses ADSP ultrasonic (not SLPI IR); unintegrated |
| Hall Sensor | `hall_key` (`TLMM SOUTH GPIO14`) | P2 | ❌ | RAZ/XPU-guarded at `0x0f50e000`; polling disabled |
| NFC Controller | `qcom,nq-nci` (`0x28` QUP1 `gpio4/5`) | P1 | 🚧 | `/dev/hakios-nfc` NCI 2.0 (`ver=0x20`) init and NFC-A polling start/stop (`CORE_RESET`/`CORE_INIT`/`RF_DISCOVER_MAP`/`RF_DISCOVER`/`RF_DEACTIVATE`) verified on 8-core daily kernel (`soak.mvWTQKJY`, `42.40 °C`, 0 throttles; see [the RAM scene](docs/ram-boot.md#nfc-a-passive-polling)). Physical tag activation, NDEF and CoreNFC remain open. |
| IR Blaster | `ir-spi@0` (`gpio116`) | P2 | ✅ | `/dev/hakios-ir` 38 kHz NEC TX ready |
| Under-Display Fingerprint (FOD) | `goodix,fingerprint` | P1 | ❌ | GPIOs surveyed (`10/23/24`); SPI/BiometricKit HAL pending |
| USB Charging & Fuel Gauge | `PM8150B` + gauge | P0 | ✅ | UEFI battery monitor and guard. [Native FG Gen4 charge, temperature and discharge inputs](docs/power-validation.md#cpu0-uefi-decoupling-and-sm8250-psci_cpu_suspend-lpm-requirements) verified on USB |
| 33W Wired Fast Charge | `bq25970@0x66` (`QUP15`) + `fsa4480@0x42` | P1 | 🚧 | Live 10 s I2C ADC & USB-C audio switch telemetry; active QC/PD pump control pending |
| 30W Wireless / 10W Reverse Charge | `idt,p9415@0x3b` / `ln8282@0x55` (`QUP16`) | P1 | ❌ | QUP16 bus probed idle-high; active WLC power/pad bring-up pending |
| Real-device debug bridge | Wi-Fi / OpenSSH, then USB | P0 | 🚧 | Key-only LAN shell and SFTP verified from native Windows and WSL2. Kernel logs and a deployed arm64 command verified from WSL2. See the [debug checklist](docs/debug.md). |
| USB Data Gadget (PC Connect) | `dwc3@a600000` (`snps,dwc3` `id=0x33313130`) | P0 | 🚧 | Native WinUSB (`usb_gadget=2`) bulk/Lockdown/AFC/screenshots verified; Windows Apple `AMDS` mode (`usb_gadget=3`, `05ac:12a8`, `oem91.inf`, pure `TCP_ACK`, XML Lockdown `QueryType`/`GetValue`) verified live on Mi 10S (`soak.MlkSs3tF`, `soak.JIyV1dnM`). See the USB acceptance table below. |
| USB OTG Host Mode | `dwc3@a600000` / `a800000` | P1 | ❌ | External USB drives / HID / USB-C audio host unsupported |
| UFS Internal Storage | `ufshc@1d84000` | P0 | 🚧 | Native reads verified on thyme (492 reads, 0 errors, SHA-256 matches UEFI). Native DMA write and cache-sync code builds; device write and readback pending. |
| Real-Time Clock (RTC) | `qcom,pm8150_rtc` (`SPMI PPID 0x60`) | P1 | ✅ | SPMI RTC tick + `epoch=` Unix sync (`kern.hakios.umi_rtc_unix_time`) |

---

## 2. SoC Low-Level Capabilities

| Capability | Priority | Status | Current Notes |
|---|---|---|---|
| All 8 CPU Cores Online | P1 | 🚧 | Protected RAM Boot confirmed 8 of 8 cores, native UFS reads and automatic return to Android. Daily use and installed boot remain to verify. [Probe](docs/power-validation.md#eight-core-ram-boot) |
| CPU Idle / Deep Sleep | P0 | ✅ | All 8 CPUs reach `95.8–98.7%` PSCI `rail-pc`/`llcc-off` residency (CPU0 `85.6–90.2%`, `c0_llcc=88/s`, `pc_fail=0`), plus blanked APPS RSC SLEEP/WAKE TCS, Adreno GMU slumber + RSCC sleep, `DCS 0x28+0x10`, and DPU autorefresh/DSI pause; 30-min 8-core soak passed (`soak.UpOmNRdt`, `45.13 °C` on `35.0 °C` battery, 0 throttles). Remaining non-blocking deep-floor work tracked below. [Validation](docs/power-validation.md#phase-7e-1--phase-8-dpu-autorefresh-pause--30-minute-8-core-acceptance-2026-12) |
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
| Install, Storage & Dual-Boot | 🚧 | RAM boot, large xattr restore and archive export CRC verified on thyme. QEMU verified interrupted exports and two-slot recovery. QEMU booted SpringBoard from native UFS. HFSX replay restored file data, metadata and SQLite WAL after SIGKILL. Offline F2FS shrink and GPT rollback preserved test data. System restore after an interrupted update booted SpringBoard with HFSX intact. Device installation and dual-boot pending. See [install status](../../docs/install-safe.md). |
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
| Continuous Uptime | 168 h zero panic/WDT reset | ❌ (longest: 32 min @ 60 Hz, 30 min @ 90 Hz 8-core `soak.UpOmNRdt`) |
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
| LAN OpenSSH | 🚧 Hardware | Pinned SSH & SFTP verified from WSL2 and native Windows OpenSSH (with USB DHCP discovery); macOS/Linux hosts pending. |
| Live diagnostics | 🚧 | Kernel logs, DWC3 telemetry, and 1080×2340 PNG screenshots verified over SSH and authenticated USB; unified syslog & service control pending. |
| EFI USB handoff | 🚧 Hardware | EFI fastboot detach, XNU gadget takeover (`DSTS.DEVCTRLHLT=1`), and timed return to Android verified. |
| USB Gadget enumeration and endpoints | 🚧 Hardware | Native WinUSB passed 1,536 bulk round trips and interleaved Lockdown/diagnostics/AFC across software reattach; physical cable replug pending. |
| usbmux, lockdown and trust | 🚧 Hardware | `libimobiledevice` QueryType/GetValue, Pair/ValidatePair, and mutual TLS 1.2 verified with RAM approval; interactive trust alert pending. |
| Standard iOS device services | 🚧 Hardware | `idevicediagnostics`, 4 MiB AFC transfer, `ideviceinstaller -l` (176 apps), and `idevicescreenshot` verified; app install & USB syslog pending. |
| Vendor device tools | 🚧 Manual | `usb_gadget=3` binds Windows Apple `oem91.inf` (`05ac:12a8`), registers `DeviceCount=1` in `Apple Mobile Device Service`, completes XML `QueryType`/`GetValue`/`Goodbye` (`soak.MlkSs3tF`, `soak.JIyV1dnM`), and exchanges 13 Lockdown replies with `i4Tools 9.23` (`mux_connections=5`, `mux_replies=16`); interactive SpringBoard "Trust This Computer" `Pair` flow and `>512 B` RX `Pair` frames remain open. |
| USB OTG and external storage | ❌ Hardware | Verify host role detection, safe connect/disconnect and filesystem access with a test drive. |
| USB keyboard and mouse | ❌ Hardware | Check USB HID enumeration and input in OTG mode. |
| USB-C audio | ❌ Hardware | Test analog routing and digital USB audio separately. Check playback, microphone and unplug recovery. |

### P0 Heat and power

| Feature | Status | Acceptance on thyme |
|---|---|---|
| Abnormal temperature rise | 🚧 Hardware and manual | Historical 30-minute 8-core soak averaged 45.13 °C in its final 10 minutes at the old guard settings. Current guarded manual and automated workload pending. The reported manual Android return remains unclassified. [Evidence](docs/power-validation.md#interactive-desktop-regression-audit-2026-12-02) |
| Development thermal return | ✅ Hardware | Conservative 60 °C chip cutoff and 55 °C sustained-rise floor active. Retest reached a controlled rise-guard exit at 56.1 °C and completed Android boot. Preserve the battery, low-charge and watchdog safeguards. |
| Startup temperature and CPU load | 🚧 Hardware | Strict runs returned during SpringBoard startup at 56.1 °C with 8 CPUs and 58.0 °C with 7 CPUs. The first staged 8-core trial cooled its initial rise and reached the lock screen, then returned at 65.8 °C under sustained-hot protection. A colder profiled run completed 180 s and measured roughly 6.8 cores of startup load, followed by about one core continuously used by CalendarWidgetExtension within its 35-interval capture. A follow-up measured 98% of the Calendar extension's CPU time in userspace, with 5422 `madvise` calls accounting for just 0.14 s of elapsed handler time. The captured stack included SwiftUI updates and Foundation plist encoding. Verify usable input and guarded mixed use. [Stack](docs/power-validation.md#hardware-stack-sample-during-calendar-rendering) |
| Screen-on idle power | 🚧 Hardware | Historical 90 Hz hashing cut framebuffer CPU use 4.3× in the unlock interval. Recheck idle and interaction after display correctness is confirmed. |
| Locked standby | 🚧 Hardware | Settled 8-core locked standby reaches `42–172 ms/s` CPU (`~0.5–2.1%`), `95.8%` PSCI residency, APPS RSC SLEEP TCS 2 + `DDR=0`/`cx=2`/`mx=2`, Adreno GMU slumber + GX collapse, `DCS 0x28+0x10` + DPU/DSI autorefresh pause (`auto=0`, `dsi=0x1f4`), `39.66 °C` avg on `31.0 °C` battery (`ΔT +8.66 °C`, `36.3–39.3 °C` across die, FG `+11 mA`, `soak.Mxc99wGU`). Non-blocking follow-up to close gap toward stock Android `+2.8 °C`: `SDX55M` MHI M3 + PCIe2 L1ss, `dispcc` GDSC/MM0, `gpu_cx_gdsc`, ADSP/SLPI runtime sleep, `QCA6390` PCIe0 ASPM, and unplugged 8 h drain test. |
| Deep sleep and wake | 🚧 Hardware | Full 8-core `PSCI_CPU_SUSPEND` `rail-pc` + `llcc-off` (`95.8–98.7%` all-core, `85.6–90.2%` CPU0, `pc_fail=0`), blanked APPS RSC SLEEP/WAKE TCS (`7` cmds), Adreno GMU slumber + clean resume, and `DCS 0x28+0x10` + DPU/DSI pause/restore verified across 180 s (`soak.Mxc99wGU`) and 30-min (`soak.UpOmNRdt`) soaks. Remaining non-blocking items: `SDX55M` M3/L1ss, `gpu_cx_gdsc`, `dispcc` GDSC, ADSP/SLPI sleep, `QCA6390` PCIe0 ASPM, and cable-disconnected drain. |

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
