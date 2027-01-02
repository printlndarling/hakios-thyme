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
| CPU Clusters (7/8 cores) + DVFS | `SM8250-AC` Silver / Gold / Prime (EPSS) | P1 | ✅ | 7 cores active (`bootcpu=7 cpus=7`), 200 ms EPSS scaling (up to 1.80 / 2.42 / 3.19 GHz), thermal cap and staged startup-cap release; default-off `cpu_boost=1|2` (`75%/100%` touch-boost + faster burst ramp, live-verified `[1804 2419 2841 MHz]` on swipe) |
| CPU0 (8th Core) | Silver core 0 | P1 | 🚧 | The default keeps CPU0 in UEFI. A protected RAM Boot ran XNU on CPU0 and the seven secondary cores. After XNU returned, CPU1 took over recovery from the APSS watchdog. [Probe](docs/power-validation.md#psci-recovery-core). |
| GPU (OpenGL ES) + DVFS | Adreno 650 (`0x06050002`) + GMU HFI | P0 | ✅ | Mesa/Freedreno HW rendering + 250 ms GMU DVFS (`305–587 MHz`); app `EAGLContext` + `CAEAGLLayer` presentation verified (**60 PASS / 8 FAIL [ES1/sharegroup] / 5 SKIP / 1 CRASH** on `SystemCheck` GPU Check, incl. `es2/es3.screen` 33–34 fps, 4× MSAA, GLKit, ETC2/ASTC/DXT); GPU-display surface write/read serialization (`760eb55d`) eliminates Douyin black bars/tearing; `kern.hakios.gmu_pm` (`b5df5d43`), default-off `gpu_oob_idle=1|2` (`ce08bf54`, `ifpc=0x9c40401`, `oob=2/1/3/3/0`), default-off `gpu_slumber=1` (`85e4d34a`, GX collapse `gx_gdsc=0x222801 sptprac=0xc0 rpmh_pwr=0xf`, 3-cycle resume `slumber=1/0/3/3/0/0/0`, settled screen-off `+167 mA` / `46.3 °C` with `pcie2` off), and default-off `gpu_boost=1` (0 ms touch/submit boost to `525 MHz` at `t=100 ms`, returns to `305 MHz` idle) |
| GPU (System Metal) | `userland/metal` + `HakiosMetalCA` | P0 | 🚧 | Compiles & initializes in probes; `metal_apps=2` includes `/var/jb/Applications` & `/var/hakios/jb/Applications` (Baidu Maps verified), in-flight `IOSurfaceIncrementUseCount` hold (`d181db49`), and `@apps` VideoToolbox software fallback (`54c5dce5`); `SystemCheck` Metal Check **58–60 PASS / 0 CRASH** (`metal.event`, `metal.lod.clamp`, `metal.depth.clamp`, `metal.swizzle`, `metal.enqueue` fixed); `mps`/`cvtexture`/`spritekit` remain |
| Display & 90 Hz Refresh | 6.67" 1080×2340 OLED (`j2s_mp_42_02_0a_dsc_cmd`) | P0 | ✅ | `89.08 Hz` TE-synced (`INTF_1`, 0 missed scans), DCS brightness & lock blanking; read-only `fb_probe` (`df01d43d`), default-off `fb_swapwait=1|2` (`e3a9e434`, `fb_swapwait=2` flags-aware `0x80000003`: `2` waits / `0` timeouts / `782` `kIOReturnBusy` across `1171` calls), default-off `fb_frameinfo=1` (iOS 16.5 `sel74=1` `1:1:64`, `sel73=2` `0x1`, `ports=0x8`, `sel72[3]=1`, live `fi=1/273/0`), default-off `dl_scroll_max=1` (`c191966f`: 24–89 fps DisplayLink → 90 Hz, slow-drag `+447` swaps / `~4.2 s`), default-off `disp_blank=1|2` (`aec4edb2` `0x28`/`0x29`, `9db8fe18` `0x28+0x10`/`0x11+0x29` `mode=2 off=2 on=2 errs=0`), read-only `kern.hakios.dpu_probe` (`hw=0x60000000`, `ctl0 intf=0x2 act=0x1`, `vig0 addr=0x9c000000 1080×2340 str=0x10e0 fmt=0x237ff unp=0x3020001`), default-off `fb_direct=1` (SM8250 DPU 6.0 `VIG0` zero-copy double-buffered page-flip via `apps_smmu` `CB4` 64-bit Stage-1 IOVA `0x9e000000`/`0x9f000000`, live-verified `1,108` flips / `0` errs, `smmu_fb=1/0`, `cb4 fsr=0x400`, survives `disp_blank=2` + `gpu_slumber=1`), and default-off `fb_direct=2` (4-slot `CB4` `IOSurface` zero-copy `0xa0000000..0xa3000000` + `QSEED3` v3.0 HW bilinear downscale `1125×2436 → 1080×2340` + `SSPP_SW_PIX_EXT_*`: live `fb_probe zc=2455/0/0`, `dpu_probe zc=2452/3/0` 99.88% hit, `fl=0`, `cb4 fsr=0x400`, `backboardd` `3.8%`; dual-layer DPU feasibility assessed — `2455/2455` single-layer swaps on iOS 16.5, deferred until `venus` video overlay). See [P0–P2 report](docs/p0-p2-optimization.md). |
| Touchscreen | FocalTech `FTS521` | P0 | ✅ | Multi-touch, edge/home gestures, coordinate latency logging; tunable `touch_i2c_us` (`3b8e5264`) & default-off `touch_raw=1` (`c37f0cd1`: bypasses discontinuous `adx+ady>=8` IIR/snap filter; live-verified `i2c_us=2 raw=1 errors=0`, `kern.hakios.touch_stats`) |
| Physical Buttons | Power, Vol+ / Vol- (`PM8150 PON` / `GPIO6`) | P0 | ✅ | Press/release, screenshot chord, reboot/wake |
| Stereo Speakers & Earpiece | Dual `CS35L41` (`0x40` bottom + `0x42` top RCV) | P0 | ✅ | Stereo L/R, ADSP `0x1004`, VoLTE, 15 s keepalive, transient I2C reset guard (`227eadf2`), volume I2C retry + HALO restart cleanup (`7c9527de`), and global `hakios_scm_lock` + `EBUSY (-12)` retry fixing intermittent silent-boot ADSP failure (`43e6a2bc`) |
| Microphones | Dual onboard mics (`mic=4`) | P0 | ✅ | Dual-mic capture, VoLTE uplink, VoiceMemos 0-short-read capture |
| Linear Haptics | `AW8697` LRA | P1 | ✅ | CoreHaptics transient & continuous waveforms |
| Rear Main Camera + AF | 108 MP `S5KHMX` + `AK7377` VCM | P1 | 🚧 | Real 1080p RAW10 frames, AF/AWB and native Camera output; `mediaserverd` `BWMultiFilterThumbnailNode` `SIGSEGV` fixed (`454aea32`, 0 crashes under `metal_apps=2`); CCI `0x6f12` burst writes + `delay(2)` + `ums(40)` switch speedup, `_ispAppliedZoomFactor...` pinch-zoom hook, tighter AF (`AF_STEP=128`, `AF_FINE=20`, `AF_STEADY=4`), and low-ISO preview sharpening (`lift=9`) live-verified (`Camera.app` + `mediaserverd` 0 crashes on launch/focus/switch). |
| Front Camera | 20 MP `S5K3T2` | P1 | 🚧 | Real 720p RAW10 frames and native Camera switching verified. The 42.7 fps sensor-mode setting is separate from the delivered preview rate. Front preview quality remains open. |
| Camera Flash / Torch | `PM8150L` WLED | P1 | ✅ | Torch & shutter flash (`torch=3`) |
| Camera OIS | `qcom,ois@1` (`umi_ois` @ CCI `0x1c`) | P1 | 🚧 | CCI `0x1c` HW readback verified (`ok=1`, `0xf0`); active servo control pending |
| Aux Cameras (Ultra-wide / Macro / Depth) | `OV13B10` / `GC02M1` | P2 | 🚧 | Stock UMI module tables can be parsed. The real UMI capture backend and Camera expose rear main and front only. |
| Cellular Modem (4G / VoLTE) | External `SDX55M` (`PCIe2 / MHI / pcie2_mhi=2`) | P0 | ✅ | `AppleBaseband` + `CommCenter`, 4G LTE dual-stack + dual-SIM VoLTE (`1008611` / `10099`, `volte_rtp` jitter buffer + AMR PLC/CNG); default-off `pcie2_aspm=1` (`e718f9f8`) enables PCIe2 ASPM L1 + Clock PM after Mission Mode (`rc=0xb023000a ep=0x10230002`) |
| 5G NR (SA/NSA) & Dual-SIM | `SDX55M` | P1 | 🚧 | HakiOS UIM and CommCenter report two READY SIMs with separate GW indices. The 165 s repeat reached registered and PS attached on both bound NAS clients, with both replies reporting NR. Android reported NR SA and LTE. Verify independent line service and 5G operation. |
| GPS / everyday location | `SDX55M QMI LOC` + `umi_gnssd` | P0 | ✅ | Operator-confirmed position and map refresh on thyme. Indoor QMI satellite reports verified. Outdoor satellite-only acquisition is tracked separately. |
| Wi-Fi | `QCA6390` (`PCIe0 / ath11k`) | P0 | ✅ | 2.4/5 GHz WPA2, DHCP/TLS, `CN` locale, 65 s lock/wake, auto-rejoin; default-off `wifi_aspm=1` (`7eb1a394`) enables PCIe0 ASPM L1 + Clock PM after Mission Mode (`rc=0x3012000a ep=0x10120002`, 10/10 pings 0% loss) |
| Bluetooth | `QCA6390` (`3 Mbaud H4`, `BlueTool`) | P0 | ✅ | Verified headphone connection, A2DP playback, and cross-phone pairing |
| SLPI Core Sensors | `LSM6DSO` (accel/gyro), `AK0991x` (mag), `BMP285` (baro) | P1 | ✅ | FastRPC live stream + `200 Hz` accel/gyro (`5 ms` HID) + `50 Hz` continuous mag AP fusion (1:1 Compass & Level) + post-delay `QRTR_NEW_LOOKUP` link health fix + pedometer + orient; default-off `sensor_dyn=1` (`2a556586`) cuts idle `backboardd` from `21.7%` to `0.0%` (`+0.22 s`/15 s, `-93.2%`) |
| Front & Rear Ambient Light | `TCS3701` (under-OLED) & `TSL2540` (rear) | P1 | ✅ | Both streaming over SLPI QRTR -> `backboardd` HID |
| Proximity (Ultrasonic) | ADSP `Xiaomi Proximity` | P1 | ❌ | Uses ADSP ultrasonic (not SLPI IR); unintegrated |
| Hall Sensor | `hall_key` (`TLMM SOUTH GPIO14`) | P2 | ❌ | RAZ/XPU-guarded at `0x0f50e000`; polling disabled |
| NFC Controller | `qcom,nq-nci` (`0x28` QUP1 `gpio4/5`) | P1 | 🚧 | `/dev/hakios-nfc` NCI 2.0 initialization and NFC-A polling start/stop verified with [the RAM scene](docs/ram-boot.md#nfc-a-passive-polling). Physical tag activation, NDEF and CoreNFC remain open. |
| IR Blaster | `ir-spi@0` (`gpio116`) | P2 | ✅ | `/dev/hakios-ir` 38 kHz NEC TX ready |
| Under-Display Fingerprint (FOD) | `goodix,fingerprint` | P1 | ❌ | Default-off `fp=1` Stage 1 GPIO/reset probe (`5ae768af`) verified `pwr=0/0 irq=0/0 rst=0x1/0 pulse_irq=0->0->0` (needs PMIC power rail before SPI ID); BiometricKit HAL pending. See [iOS 16.5 design & no-SEP boundary](docs/goodix-fod-design.md). |
| USB Charging & Fuel Gauge | `PM8150B` + gauge | P0 | ✅ | UEFI battery monitor and guard. [Native FG Gen4 charge, temperature and discharge inputs](docs/power-validation.md#cpu0-uefi-decoupling-and-sm8250-psci_cpu_suspend-lpm-requirements) verified on USB |
| 33W Wired Fast Charge | `bq25970@0x66` (`QUP15`) + `fsa4480@0x42` | P1 | 🚧 | Live 10 s I2C ADC & USB-C audio switch telemetry; active QC/PD pump control pending |
| 30W Wireless / 10W Reverse Charge | `idt,p9415@0x3b` / `ln8282@0x55` (`QUP16`) | P1 | ❌ | QUP16 bus probed idle-high; active WLC power/pad bring-up pending |
| Real-device debug bridge | Wi-Fi / OpenSSH, then USB | P0 | 🚧 | Key-only LAN shell and SFTP verified from native Windows and WSL2. Kernel logs and a deployed arm64 command verified from WSL2. See the [debug checklist](docs/debug.md). |
| USB Data Gadget (PC Connect) | `dwc3@a600000` (`snps,dwc3` `id=0x33313130`) | P0 | ✅ | Standalone `boot_b` `usb_gadget=3` (`05ac:12a8` + `lockdown-usb` + auto-pair) coexists with i4Tools / system `usbmuxd` and `tools/hdb.py --usb` (`usbmux-winusb.py` queries `usbmuxd` first, with `libusb-1.0`/WinUSB fallback for `usb_gadget=2`). See the USB acceptance table below. |
| USB OTG Host Mode | `dwc3@a600000` / `a800000` | P1 | ❌ | External USB drives / HID / USB-C audio host unsupported |
| UFS Internal Storage | `ufshc@1d84000` | P0 | ✅ | Persistent `darwin` UFS APFS `/` + HFSX `/private/var` (`24 GiB`), persistent `/var/jb -> /private/var/hakios/jb`, and Stage 5 `boot_b` cable-free dual-boot with 10s OpenCore Boot Menu + automatic Android `_a` return (`ab_switch_back()` + `bBootLunEn`) verified on thyme. |
| Real-Time Clock (RTC) | `qcom,pm8150_rtc` (`SPMI PPID 0x60`) | P1 | ✅ | SPMI RTC tick + `epoch=` Unix sync (`kern.hakios.umi_rtc_unix_time`) |

---

## 2. SoC Low-Level Capabilities

| Capability | Priority | Status | Current Notes |
|---|---|---|---|
| All 8 CPU Cores Online | P1 | 🚧 | Protected RAM Boot confirmed 8 of 8 cores, native UFS reads and automatic return to Android. Daily use and installed boot remain to verify. [Probe](docs/power-validation.md#eight-core-ram-boot) |
| CPU Idle / Deep Sleep | P0 | 🚧 | All 7 XNU cores enter `WFI` (`99.86%` Gold idle residency, `0–27` WFI/s) and `CPU0` enters event-stream `WFE`; `kern.hakios.soc_sleep` (`97d8070e`) parses SM8250 `0x20`-byte records (`@48:aosd`, `@68:cxsd`, `@88:ddr`, all `0`); EL3 `PSCI 1.1` `psci_wfi=1` retention idle (`d57b0da5`) live-verified (`104,121,699` calls, `0` errs); default-off `gpu_slumber=1` (`85e4d34a`) collapses GPU GX (`gx_gdsc=0x222801`, `sptprac=0xc0`, `rpmh_pwr=0xf`, `3/3` resumes, settled screen-off `+48..54 mA` / `40.9 °C` with `pcie2_*` ON); default-off `psci_pc=1` (`rail-pc` `0x40000004` on `CPU1..7` during screen-off: 4 h soak, `859,979` warm-reset wakes / `0` errs, `38.9 °C`, `+53 mA`, `29 °C` battery); SM8250 QTimer Frame 0 (`0x17c21000`, SPI 40 → `CPU0`, `arms=1 irqs=1 last_cpu=0`) verified; `CPU0` `rail-pc` / `llcc-off` (`0x4000c244`) blocked pending `.live` console trace. See [P0–P2 report](docs/p0-p2-optimization.md). |
| GPU Dynamic Frequency Scaling | P1 | ✅ | GMU HFI `305 / 400 / 441.6 / 525 / 587 MHz` runtime scaling verified |
| VPU Hardware Video Decode | P0 | ✅ | `venus=1..5` probe/SMMU survey; `venus=6` completes IRIS2 `HFI_MSG_SYS_INIT`; `venus=7` completes H.264 session lifecycle; `venus=8` (`/dev/hakios-venus`) live-verified H.264 & HEVC hardware decode (warm lazy HW boot, **64 MB** SMMU pool, V6 `UNCOMPRESSED_PLANE_ACTUAL_CONSTRAINTS_INFO`, `VB2_MAX_FRAME=32`, `SEQ_CHANGED` unconditional `SCRATCH` realloc + `HFI_CMD_SESSION_CONTINUE`); **Stage 3 live-verified `libhakios.vtfix.dylib` VideoToolbox → `/dev/hakios-venus` bridge** (`VTIsHardwareDecodeSupported`, `VTDecompressionSessionCreate/DecodeFrame/Invalidate` outputting `'420v'`/`'420f'` `CVPixelBuffer`s with clean `-12906` fallback): direct 720p H.264 5/5 frames (`1280×720 len=1413120 y_avg=125.2`), `vt_venus_test` 320×240 5/5 `'420v'` frames (`y_avg=126.0`), `vt_venus_test` 720p 5/5 `'420v'` frames (`y_avg=125.2`), `fsr=0`, `dpu_probe fl=0`. |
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
| Voice Calls | Outgoing VoLTE (`1008611` / `10099`), earpiece/speaker, mid-call earpiece/speakerphone switch (`Baseband Voice` + `Built-In Receiver`), dual mic, `volte_rtp` earpiece `-12 dB` attenuation added | Incoming call ring/wake, earpiece attenuation call-test, ANC tuning |
| Wi-Fi | 2.4/5 GHz WPA2, DHCP/TLS, `CN`, 65 s wake, auto-rejoin | WPA3-SAE, hidden SSID, Personal Hotspot, 8 h standby |
| Bluetooth | 3 Mbaud H4, headphones A2DP playback, phone pairing | HFP/SCO call verification, AVRCP keys, HID keyboards/mice |
| GNSS | Settings toggle, Wi-Fi CL (`BaiduMap`), QMI SV stream | Outdoor 3D GPS+BeiDou fix, A-GPS XTRA, navigation |
| Camera | 27 MP rear, front switch, AF/AWB and flash | Native preview pacing, front image quality, switch latency, auxiliary lenses, OIS servo, 108 MP, video, slow-mo, HDR and QR |
| Display / Touch | 89.08 Hz OLED TE, DCS brightness, multi-touch | 60/90 Hz dynamic switch, auto-brightness curve, DT2W |
| Audio | Stereo L/R `CS35L41` + earpiece, dual mic, USB-C switch probe | USB-C headset routing, automatic BT HFP/A2DP switch |
| Battery / Charging | Fuel gauge, USB charge (steady external-power status prevents chime flapping), `bq25970` telemetry, thermal cap | Active QC/PD/33W & 30W wireless control, off-mode charge UI |
| Sensors | `200 Hz` accel/gyro, SLPI FastRPC missed-window auto-retry, continuous mag AP-fusion Compass & Level, front+rear ALS, baro, orient, pedo | Step walk-test, ADSP proximity call screen-off, raise-to-wake |

---

## 4. OS-Level Readiness & Boundaries

| Layer | Status | Scope & Notes |
|---|---|---|
| Security & Privacy | 🚧 | TCC permission prompts, persistent `HKS2` keybag (`/private/var/keybags/systembag.kb`), PBKDF2-HMAC-SHA256 + RFC 3394 AES-256 Key Wrap keychain, boot BFU lockscreen, power-button re-lock, and Settings -> Passcode management verified on device (`bfa95d69`); Goodix FOD BiometricKit pending |
| Install, Storage & Dual-Boot | ✅ | RAM boot, large xattr restore and archive export CRC verified on thyme. Persistent `darwin` UFS APFS `/` + `24 GiB` HFSX `/private/var`, persistent `/var/jb -> /private/var/hakios/jb`, Stage 5 `boot_b` cable-free dual-boot with 10 s OpenCore Boot Menu, `ab_switch_back()` / `bBootLunEn` auto-return to Android `_a`, zero-touch `boot-hakios.sh --auto`, and stock `Files.app` ("On My iPhone" `LocalStorageFileProvider` HFS + subfolder `fpfs_pkg_dirstat` fix) verified on device. See [install status](../../docs/install-safe.md). |
| Background Services | 🚧 | `launchd`, `locationd`, `wifid`, `CommCenter`, `backboardd`, `/redwood/bin/thermald` (`f9e443de`: bridges `kern.hakios.thermal_pressure` → `com.apple.system.thermalpressurelevel`, verified `0→2 / 0→20`), default-off `thermal_hid=1` (`4e2ca22d`: virtual HID `HakiOS SoC Thermal` & `HakiOS Battery Thermal` sensors verified live `57.6→82.0→59.2 C` / `34.0 C`) live; `coreduetd`/`biomed` denied to drop idle load from `14.82` to `~1.2`; deep-sleep alarm/notifications pending |
| Networking | 🚧 | IPv4/IPv6, DNS, HTTPS TLS work; VPN (`utun`), proxy UI, Personal Hotspot pending |
| System Interaction | ✅ | zh-Hans UI, all 6 `PingFangSC` weights retained (fixing thin-weight tofu boxes such as FaceTime), `zh-Hans LinguisticData` (`RequiredAssets_zh-Hans.bundle` / `RequiredAssets_zh.bundle`) for Chinese Pinyin candidate input, keyboard configuration, Control Center, Notification Center and switcher available. Input, notifications and functional controls have separate acceptance in section 6. |
| App Ecosystem | ✅ | `Sileo` (11 CN repos, Add Source modal auto-dismiss fix), `TrollStore` (`ldid`, persistent UFS auto-setup fix in `hk-pkgsetup.sh`), `TrollApps` (6 CN sources), `WebKit` |
| Apple services | 🚧 | On-device zero-VM FairPlay `.cred` self-enrollment (`redwood_fp_enroll`) + `redwood_anisetted` (`apple-auth v0.1.7`, native iOS ADI `ProfilePlatform::iphone` + synthetic `X-Apple-I-SRL-NO`) + `sapd` (`STOREFRONT=1`, CN Simplified Chinese `143465-19,29`) + zero-VM NAC signer `redwood_nacd` (`127.0.0.1:19836`, Unicorn 2.1.1 arm64 strict W^X `mprotect` + WindySha/iOSStore) + `AAAbsintheSigner` loopback bridge in `libhakios.anisette.dylib` verified: **Settings -> Apple ID (iCloud) sign-in with automatic App Store account sync**, zero-VM 365-day APNs push certificate minting (`Apple iPhone Device CA`), App Store catalog loading, owned-app cloud icon recognition, **zero-VM owned-app download (Douyin `com.ss.iphone.ugc.Aweme`) AND first-time "Get" of unowned free apps (Doubao `6459478672`, 951 MB: Variant B FairPlay decryption + `.sinf` injection, `ldid` re-sign install, SpringBoard container trust launch, and login)** with zero Mac/LAN/VM, plus crash-free full-scroll stock `Weather.app` (Mica `.heic` + `RenderBox`/`WeatherMaps`/`CoreImage` `.metallib` + Metal scope). Apple Pay, iMessage and FaceTime remain unsupported. See [upstream review](UPSTREAM.md#apple-services-compatibility-review). |

---

## 5. Long-Term Stability & Soak Gates

On 2026-11-27 the updated RAM Boot workflow reached SpringBoard, returned on
its 150 s timer and recovered to Android. A second daily-image run returned
on its 300 s timer with the updated GNSS helper. Both runs preserved the
`logdump` partition hash. See the [test record](docs/HISTORY-LOG.md#timed-daily-ram-boot-with-ram-only-diagnostics-2026-11-27).

| Gate | Target | Status |
|---|---|---|
| Continuous Uptime | 168 h zero panic/WDT reset | 🚧 (longest: **4+ h** @ 90 Hz + `psci_pc=1` + `fb_direct=1` + `gpu_slumber=1`) |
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
| EFI USB handoff | ✅ Hardware | EFI fastboot detach, XNU gadget takeover (`DSTS.DEVCTRLHLT=1`), standalone `boot_b` (`from_usb == 0`) `usb_gadget=2` handoff (`1209:0001` + `lockdown-usb` + `hdb --usb` shell), and timed return to Android verified. |
| USB Gadget enumeration and endpoints | 🚧 Hardware | Native WinUSB passed 1,536 bulk round trips and interleaved Lockdown/diagnostics/AFC across software reattach; physical cable replug pending. |
| usbmux, lockdown and trust | 🚧 Hardware | `libimobiledevice` QueryType/GetValue, Pair/ValidatePair, and mutual TLS 1.2 verified with RAM approval; interactive trust alert pending. |
| Standard iOS device services | 🚧 Hardware | `diagnostics_relay` (live battery/charging/GasGauge telemetry), `installation_proxy` (USB IPA & unpacked `.app` directory install/uninstall/browse), `notification_proxy`, `springboardservices`, 4 MiB AFC transfer, `ideviceinstaller -l`, and `idevicescreenshot` verified; USB syslog pending. |
| Vendor device tools | ✅ Hardware | `usb_gadget=3` Apple `05ac:12a8` + `lockdown-usb` + `hakios-lockdown-autopair` verified i4Tools discovery/connection, system `usbmuxd` coexistence with `tools/hdb.py --usb`, live battery/charging/telemetry, and decrypted IPA / `.app` directory installation (FairPlay-encrypted store IPAs unsupported). |
| USB OTG and external storage | ❌ Hardware | Verify host role detection, safe connect/disconnect and filesystem access with a test drive. |
| USB keyboard and mouse | ❌ Hardware | Check USB HID enumeration and input in OTG mode. |
| USB-C audio | ❌ Hardware | Test analog routing and digital USB audio separately. Check playback, microphone and unplug recovery. |

### P0 Heat and power

| Feature | Status | Acceptance on thyme |
|---|---|---|
| Abnormal temperature rise | 🚧 Hardware | First-boot `lsd`/`containermanagerd` storm was eliminated via `/private/var` archive restore (`var_store=1`) with stepwise EPSS DVFS + `CPU0` `WFE` ([details](docs/power-validation.md)), but abnormal heat during sustained/persistent use is still present and under active investigation. |
| Development thermal return | ✅ Hardware | 60 °C chip stop, 40 °C battery stop, and sustained-rise guard verified with orderly subsystem teardown (< 3.2 s handoff) and intact `logdump` SHA-256. |
| Startup temperature and CPU load | ✅ Hardware | With `/private/var` restore (`var_store=1`), `lsd`/`containermanagerd` startup calls dropped > 98% and startup peak cooled from > 60 °C to `51.0–53.7 °C` (`slowed 0 times`). |
| Screen-on idle power | 🚧 Hardware | Unlocked 90 Hz home-screen desktop settled at `48%–50%` total CPU (`backboardd` `44%–46%`, `SpringBoard` `2%`) and `50.2–51.4 °C`; external power-meter W/mW unmeasured. |
| Locked standby | ✅ Hardware | Locked standby under ordinary DVFS settled at `1%–7%` total CPU (median `3.0%`), `99.86%` Gold WFI residency, `CPU0` event-stream `WFE`, and `40.5–40.9 °C` (`143 mA`). |
| Deep sleep and wake | ❌ Hardware | `WFI`/`WFE` clock gating verified; EL3 `PSCI_CPU_SUSPEND` rail collapse and cable-disconnected standby current remain pending. |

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
| Pinyin and keyboard switching | 🚧 Manual | Operator verified Simplified Chinese Pinyin candidate input on physical thyme after retaining `zh-Hans LinguisticData`; full mixed-text relaunch and globe-key switching acceptance remains tracked. Type real pinyin into Notes and Messages, select a non-first candidate, correct and commit mixed Chinese/Latin text. Switch among Pinyin, Latin and emoji using the globe key and verify the committed text survives app relaunch within the RAM session. |
| Native Voice Memos | 🚧 Manual | Record spoken phrases with leading/trailing quiet, stop and name the memo, reopen Voice Memos, then play the entire recording and seek near both ends. Confirm duration, full audible content, gain and save/reopen. Reboot persistence is tracked under Install & Storage. |
| Settings and Control Center | 🚧 Manual | Cross-check tile and Settings state after toggling Wi-Fi, Bluetooth, data, Airplane Mode, brightness, volume and Focus. Verify actual radio/panel/audio effects, flashlight switching and state after lock/wake. Test accessible labels and permitted lock-screen controls. |
| Notifications, alarms and timers | ❌ Manual | Fire a Clock timer and alarm and a real app notification while unlocked, locked and in Focus. Verify sound/haptics, dismissal, correct app launch from Notification Center, and localized text. Deep-sleep and reboot behavior have separate gates. |
| Native apps and peripheral integration | 🚧 Manual | Exercise Safari page load/download, Files open/share, Photos playback/share, Maps location permissions, Calculator, Notes, and app switching with real state. Test A2DP/HFP and reconnect with a Bluetooth device, OTG with a supported USB device, and wireless charging with a pad. Record each result independently. |
