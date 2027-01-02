# Xiaomi Mi 10S (`thyme`) — P0–P2 Optimization Report & Audits

Date: 2026-12-29
Test configuration: UFS standalone `boot_b`, `bootcpu=0 cpus=8`, `fb_hz=60`, `usb_gadget=3`, USB powered/charging (`~3.94 V`, `-166` to `-170 mA` fuel-gauge readout).

All code changes were isolated on separate branches, measured independently, and pushed to `main`:
- Read-only probes: `df01d43d` (`kern.hakios.fb_probe`, `kern.hakios.soc_sleep`, `kern.hakios.adsp_state`, `sound_state` stage milestones)
- Intermittent no-sound fix: `43e6a2bc` (`hakios_scm_lock` + `EBUSY (-12)` retry across ADSP / SLPI / Adreno)
- Display `SwapWait` sync (default off): `e3a9e434` (`fb_swapwait=1`)
- Dynamic SLPI HID throttling (default off): `2a556586` (`sensor_dyn=1`)
- Thermal injection test hook: `9c1a927a` (`kern.hakios.thermal_inject_dc`)
- iOS thermal pressure bridge daemon: `f9e443de` (`/redwood/bin/thermald`)
- SM8250 `0x20`-byte `rpmh-stats` stride & PSCI 1.1 probe: `97d8070e` (`kern.hakios.psci_info`, `psci_test`)
- Default-off EL3 `PSCI_CPU_SUSPEND(0x1)` retention idle: `d57b0da5` (`psci_wfi=1`)
- Default-off QCA6390 PCIe0 ASPM L1 enable: `7eb1a394` (`wifi_aspm=1`)
- Default-off SDX55M PCIe2 ASPM L1 enable: `e718f9f8` (`pcie2_aspm=1`)

---

## P0.1 FrameInfo Probe Verdict (`df01d43d`)

Read-only probe `kern.hakios.fb_probe` on live iOS 16.5 (`20F66`):

```text
sel6=4797 sel73=0 sel74=1 ports=0x0 sel72=[0,0,0,0,0,0,0,0]
sels=3,4,5,6,8,12,15,17,22,27,28,29,33,50,55,57,68,74,79,84
```

- `backboardd` queried `SupportedFrameInfo` (`selector 74`) once, received `0`, and **never** called `ChangeFrameInfo` (`selector 73`), `Notifications` (`selector 72` type 3 or type 5), or `registerNotificationPort` (`ports=0x0`).
- `SwapWait` (`selector 6`) is called on every frame (`sel6=1667..7602`).
- **Conclusion**: iOS 16.5 `20F66` does **not** subscribe to VSync (`type 5`) or FrameInfo (`type 3`) when `sel 74` advertises `0`; QuartzCore paces itself via `SwapBegin`/`SwapEnd`/`SwapWait`.

### P0.1b Live `fb_frameinfo=1` Verification (iOS 16.5 `20F66`, default `0`)

Advertising `"Presentation_time"` on `selector 74` (`scIn=1, scOut=1, stOut=64`) immediately unlocked native Type 3 FrameInfo subscription in iOS 16.5 `backboardd` on the first boot (no Type 5 VSync subscription):

```text
PRE:  sel6=21  sel73=2 sel74=1 ports=0x8 sel72=[0,0,0,1,0,0,0,0] sw=0/0/0 fi=1/10/0/0x1/1:1:64
POST: sel6=386 sel73=2 sel74=1 ports=0x8 sel72=[0,0,0,1,0,0,0,0] sw=0/0/0 fi=1/192/0/0x1/1:1:64
```

- `sel74=1` (`1:1:64`), `sel73=2` (`mask=0x1`), `ports=0x8` (`1 << 3`), `sel72[3]=1`, **`192` TE-aligned Type 3 FrameInfo messages delivered / `0` errors**.
- Next step: pair `fb_frameinfo=1` with full `flags`-aware `SwapWait` (`bit 31` non-blocking, `bit 0` on-screen vs retired, `bit 1` drain) and evaluate SM8250 DPU zero-copy scanout (`fb_direct`).

### P0.1c Live `fb_frameinfo=1 + fb_swapwait=2` Verification (`flags`-Aware `SwapWait`)

```text
PRE:  sel6=301  sel73=2 sel74=1 ports=0x8 sel72=[0,0,0,1,0,0,0,0] sw=2/2/0/211/0x80000003 fi=1/73/0/0x1/1:1:64
POST: sel6=1171 sel73=2 sel74=1 ports=0x8 sel72=[0,0,0,1,0,0,0,0] sw=2/2/0/782/0x80000003 fi=1/273/0/0x1/1:1:64
```

- Confirmed iOS 16.5 actively uses all three `SwapWait` flag bits (`0x80000003`: `bit 31` non-blocking query, `bit 1` drain, `bit 0` on-screen vs retired).
- **`waits=2`, `timeouts=0`, `busy=782` (`kIOReturnBusy`)** across `1,171` calls; **`273` Type 3 FrameInfo deliveries / `0` errors**.
- Next major step: SM8250 DPU zero-copy scanout (`fb_direct`) to eliminate the `~10.1 MB`/frame CPU `blitPanel()` copy.

### P0.1d Live SM8250 DPU 6.0 Hardware Probe (`kern.hakios.dpu_probe`)

Read-only probe mapping `MDP 0x0ae01000` (upstream Linux `dpu_6_0_sm8250.h` offsets; zero register writes):

```text
kern.hakios.dpu_probe: hw=0x60000000 ctl0(intf=0x2,fetch=0,top=0x20000,act=0x1,fl=0,l0=0x1000005,l0e=0) vig0(addr=0x9c000000,src=0x9240438,img=0,out=0x9240438,str=0x10e0,fmt=0x237ff,unp=0x3020001,op=0x80000000) smmu(scr0=0x2d0406,n=87 [4]=0x84020820/0x4) cb4(pg=0x1000/128,cbar=0x1f000,cba2r=0x1,sctlr=0xe0,tcr2=0x40014073,tcr=0,ttbr0=0,fsr=0x400)
```

- **Active hardware path**: `DPU 6.0.0` (`hw=0x60000000`) → **`CTL_0`** (`intf=0x2` = `INTF_1`, `top=0x20000`, `act=0x1`, `l0=0x1000005`, `fl=0`) → **`SSPP_VIG0`** (`0x0ae05000`, QSEED3 v3.0 capable!) scanning **`0x9c000000`** (`1080×2340`, `str=0x10e0` = `4320 B/row`, `fmt=0x237ff`, `unp=0x3020001`, `op=0x80000000`).
- **`apps_smmu` (`0x15000000`, `scr0=0x2d0406`, `n=87`)**: **`SMR[4]=0x84020820` (`SID 0x0820`, mask `0x0402`) → `S2CR[4]=0x4` → `CB4` (`pg=0x1000/128`, `cbar=0x1f000`, `cba2r=0x1`, `sctlr=0xe0` [`M=0` translation disabled = raw PA bypass!], `tcr2=0x40014073`, `tcr=0`, `ttbr0=0`, `fsr=0x400`)**.
- **Unblocks zero-SMMU Stage 2 (`fb_direct=1`)**: because `CB4.SCTLR.M == 0`, `VIG0` `SRC0_ADDR` already accepts raw physical addresses directly.
- **Boot-arg length note (`BOOT_LINE_LENGTH=1024`)**: `loader-thyme.efi` prepends `~225 B` (`ufs_shared_pa`, `battery_shared_pa`, `slpi_heap_pa`, `hakios_kver`, etc.). Keeping the packed `boot_b` cmdline `<= 780 B` (trimming default-`0` args) fixed the `pcie2_*` ON boot bounce cleanly (booted to SSH in `26 s` with all flags intact at `99%` / `4.04 V`).

### P0.1e Live `fb_direct=1` Verification (SM8250 DPU 6.0 `VIG0` + `apps_smmu` `CB4` Stage-1 IOVA)

Initial attempt using `kmem_alloc_contig(..., max_pnum=0x40000)` returned `direct=1/0/2/0/0` (`gFBDirectErr=2`: no `10.1 MB` contiguous free DRAM below 4 GB on 6 GB `thyme`). Switched `fb_direct=1` to `apps_smmu` `CB4` 64-bit Stage-1 IOVA (reusing `hakios_smmu_lock`, identity-mapping boot FB `0x9c000000..0x9cffffff`, and mapping `0x9e000000`/`0x9f000000` to two non-contiguous `kmem_alloc` 64-bit framebuffers):

```text
kern.hakios.dpu_probe: hw=0x60000000 ctl0(intf=0x2,fetch=0,top=0x20000,act=0x1,fl=0,l0=0x1000005,l0e=0) vig0(addr=0x9f000000,src=0x9240438,img=0,out=0x9240438,str=0x10e0,fmt=0x237ff,unp=0x3020001,op=0x80000000) smmu(scr0=0x2d0406,n=87 [4]=0x84020820/0x4) cb4(pg=0x1000/128,cbar=0x1f000,cba2r=0x1,sctlr=0x127,tcr2=0x38073,tcr=0x803519,ttbr0=0x4000100924000,fsr=0x400) flip=1108/0x9e000000/0/70 smmu_fb=1/0
kern.hakios.fb_probe: sel6=2630 sel73=2 sel74=1 ports=0x8 sel72=[0,0,0,1,0,0,0,0] sw=2/2/0/1465/0x80000003 fi=1/906/0/0x1/1:1:64 direct=1/1/0/0x9e000000/0x9f000000
kern.hakios.display_blank: mode=2 blanked=0 off=1 on=1 errs=0
```

- **Verified live on `5290780a` (`fb_hz=90`, `pcie2_*` ON)**: `direct=1/1/0/0x9e000000/0x9f000000`, `smmu_fb=1/0`, **`1,108` hardware page-flips / `0` errors**, `dpu_flip_pending=70` (`~6.3%`), live `vig0` ping-ponging cleanly between `0x9e000000` and `0x9f000000` during SpringBoard swipes (`1082:0x9e000000 -> 1083:0x9f000000 -> 1090:0x9e000000 -> 1093:0x9f000000`).
- **Zero regressions**: `cb4(fsr=0x400)` unchanged (zero new SMMU translation faults), `sw=2/2/0/1465/0x80000003` (`0` timeouts), `fi=1/906/0/0x1/1:1:64` (`0` errors), survived `disp_blank=2` screen-off/on (`off=1 on=1 errs=0`) and `gpu_slumber=1` (`slumber=1/0/2/2/0/0/0`).

---

## P0.2 `SwapWait` Presentation Sync (`fb_swapwait=1`, default `0`, `e3a9e434`)

Implemented real `IOMobileFramebuffer::waitSwap(uint32_t swapID)` gated behind `fb_swapwait=1` (default `0`). When enabled, `selector 6` blocks until `presenter()` finishes `show()` for `swapID` (200 ms `THREAD_ABORTSAFE` timeout).

### A/B Results (`fb_hz=60`, UFS `boot_b`, USB charging)

| Metric | A: `fb_swapwait=0` | B: `fb_swapwait=1` | Delta (B vs A) |
|---|---:|---:|---:|
| Idle 15 s `sel6` delta | `+0` | `+494` (transition tail) | settled at 0 fps |
| Idle 15 s `gpu_dvfs_switches` delta | `+0` | `+6` | settled at `305 MHz` |
| Idle 15 s `backboardd` CPU% (CPU time) | `21.7%` (`+3.26 s`) | `23.3%` (cooling from `56.8 °C`) | comparable |
| Idle 15 s `SpringBoard` CPU% | `0.7%` | `0.5%` | `-0.2%` |
| Idle 15 s settled SoC temp | `42.8 °C` | `45.9 °C` (from `56.8 °C`) | — |
| Swipe 15 s (10×) `sel6` delta | `+1584` | `+1607` | `+1.5%` |
| Swipe 15 s `gpu_dvfs_switches` delta | `+20` | `+18` | `-2` |
| Swipe 15 s `backboardd` CPU% | `69.3%` | `64.8%` | **`-4.5%`** |
| Swipe 15 s `SpringBoard` CPU% | `17.7%` | `16.2%` | **`-1.5%`** |
| Swipe 15 s SoC temp rise | `43.6 → 51.8 °C` (`+8.2 °C`) | `45.9 → 52.6 °C` (`+6.7 °C`) | **`-1.5 °C`** |
| `SwapWait` waits / timeouts | `0 / 0` | **`1448 / 0`** | **0% timeout** |

`fb_swapwait` remains **default `0`** in `MiniIOMobileFramebuffer.cpp` until extended multi-hour swipe/video soak testing confirms zero regressions.

---

## P0 Intermittent No-Sound Root Cause & Fix (`43e6a2bc`)

- **Root cause**: On a silent boot, `kern.hakios.sound_state` stayed `"init"` and `kern.hakios.battery_from_dsp` was `0`. The new `kern.hakios.adsp_state` probe caught:
  ```text
  step=6/11 dsp_started=0 audio_up=0 keep=1 last=step 7 asked RPMh for the audio DSP's rails at level 0
  ```
  `adsp`, `slpi`, and `adreno` issue TrustZone `smc #0` (`SCM_PAS_*`) calls concurrently at boot without a shared mutex and without retrying `QCOM_SCM_V2_EBUSY (-12)`.
- **Fix**: Added global `hakios_scm_lock` in `devices/thyme/drivers/power/hakios.thyme_board.c` and serialized `scm()` / `scm6()` across `hakios.thyme_adsp.c`, `hakios.thyme_slpi.c`, and `hakios.thyme_adreno.c` with up to 30×10 ms retries on `-12` (`EBUSY`). Also added `err=...` reporting to `kern.hakios.adsp_state`.
- **Verification**: 2 consecutive cold boots brought ADSP and speaker amps up cleanly:
  ```text
  kern.hakios.adsp_state: step=11/11 dsp_started=1 audio_up=1 keep=1 err=none last=step 9 took up GLINK
  kern.hakios.sound_state: on=1 given_up=0 muted=0 starts=1..2 fails=0
  kern.hakios.sound_err: ok
  ```

---

## P1.1 Metal Memoryless & `760eb55d` Serialization Audit

- `userland/src/HakiosMetalCA.m:4917` allocates `MTLStorageModeMemoryless` textures as ordinary shared `sysmem` (no tile-memory or UBWC backing) because Adreno renders into system memory in this driver path. Each full-screen `1125×2436` RGBA8 intermediate attachment occupies ~`10.5 MiB` in RAM and incurs full memory bandwidth on load/store.
- `760eb55d` (`devices/thyme/drivers/gpu/hakios.thyme_gpu.cpp`) enforces:
  - `MiniIOSurfaceBeginRead()`: waits up to 4 retries for `surface->drawn` fence, then calls `hakios_gpu_from_memory(surface->kpixels, surface->info.allocSize)` (full-surface cache invalidate).
  - `HakiosGPUUserClient::submit()`: waits up to 50 ms while `surface->display_readers > 0` for any BO marked `MSM_SUBMIT_BO_WRITE`.
- This eliminated Douyin black bars/tearing and keeps `SystemCheck` Metal Check at **58–60 PASS / 0 CRASH**. Narrowing the cache invalidate/wait to dirty regions or HW fences is deferred until tile/UBWC support is added.

---

## P1.2 SM8250 DPU Dual-Layer HW Composition Feasibility

- `devices/thyme/drivers/display/hakios.thyme_display.c` currently maps only `GCC` (`0x00100000`), `DISPCC` (`0x0af00000`), `DSI0` (`0x0ae94000`), and `INTF1` (`0x0ae6b800`) for DCS backlight (`0x51`) and `INTF_TEAR_*` command-mode TE scanline reads.
- It does **not** program SDE/DPU SSPP pipes, Layer Mixer (LM), CTL flush/kickoff, or DMA writeback.
- **Verdict**: Dual-layer HW scanout (like SM8750 DPU direct read) is **not incremental** on `thyme`; it requires full SM8250 SDE SSPP/LM/CTL bring-up and command-mode TE frame-kick coordination. Deferred.

---

## P1.3 GPU DVFS Residency & Software Video

- 1 Hz swipe trace (`kern.hakios.gpu_freq_mhz` / `gpu_perf_level` / `gpu_dvfs_switches`):
  ```text
  305(1) -> 305(1) -> 441(3) -> 400(2) -> 441(3) -> 441(3) -> 441(3) -> 441(3) -> 400(2) -> 400(2)
  ```
- At desktop idle, GMU reliably drops to `305 MHz` (`perf_level=1`, `0` DVFS switches over 15 s).
- Video playback currently uses `@apps` VideoToolbox software fallback (`54c5dce5`); `venus` hardware decode (`venus=1..5`) has not yet completed PAS execution / HFI decode.

---

## P1.4 Power Measurement Methodology & 3-Tier Baseline

Measurement rules: fuel-gauge reports (`kern.hakios.battery_current_ma` / `battery_voltage_mv`) and external USB input wattage must **never** be mixed.

| Scenario | Conditions | Fuel-Gauge / CPU / Temp | External Wattmeter (W) |
|---|---|---|---|
| Screen-on idle (settled) | `fb_hz=60`, UFS `boot_b`, USB connected, Wi-Fi on | `-166..-170 mA @ 3.94 V` (USB charging), `backboardd ~21.7%`, `42.8–45.9 °C` | Pending (requires inline USB/battery meter) |
| Desktop swipe (10× / 15 s) | `fb_hz=60`, UFS `boot_b`, USB connected, Wi-Fi on | `backboardd 64.8%` (`fb_swapwait=1`) vs `69.3%` (`0`), `51.8–52.6 °C` | Pending |
| Screen-off standby | Prior baseline (`CHECKLIST.md`) | `~143 mA`, `40.5–40.9 °C` | Pending |

---

## P1.5 SM8250 AOP Deep Sleep (`0x0c3f0000`) & EL3 `PSCI_CPU_SUSPEND` (`97d8070e`, `d57b0da5`)

Read-only `kern.hakios.soc_sleep` maps SM8250 `qcom,rpmh-stats` at `0x0c3f0000` with the hardware-verified **`0x20`-byte stride** (`0x48 + 3 × 0x20 = 0xa8`):

```text
kern.hakios.soc_sleep: h=[000f0040,000f0048,000f00a8,80860000] @48:aosd(c=0,ms=0) @68:cxsd(c=0,ms=0) @88:ddr(c=0,ms=0)
kern.hakios.psci_info: ver=1.1 cpu_suspend=3(0x3) set_mode=-1 stat_count=-1
kern.hakios.psci_test_result: state=0x1 ret=0 us=282
kern.hakios.psci_wfi_stats: enabled=1 calls=113972 errs=0
```

- EL3 **PSCI 1.1** supports `CPU_SUSPEND_64` with Extended StateID + OS-Initiated mode (`cpu_suspend=3`).
- Default-off **`psci_wfi=1`** (`d57b0da5`) calls `PSCI_CPU_SUSPEND(0x1)` retention directly from `cpu_idle()` via a weak hook in `osfmk/arm64/cpu.c`, live-verified with **`113,972` calls and `0` errors** (zero hangs/panics).
- `aosd=0`, `cxsd=0`, `ddr=0` confirms retention state `0x1` alone does not rail-collapse the SoC. Remaining blockers for `aosd > 0`:
  1. `qcom,psci-cpu-mode=4` (`rail-pc` with `qcom,is-reset`, EL1 save/restore + broadcast timer `qcom,clstr-tmr-add`).
  2. Active peripheral votes: display command-mode TE (DCS `0x28`/`0x29` panel blanking now implemented behind default-off **`disp_blank=1`** `aec4edb2`, live-verified `enabled=1 blanked=0 off=2 on=2 errs=0`), PCIe0 (`QCA6390` L1.2/M2 — ASPM L1 + Clock PM now implemented behind default-off **`wifi_aspm=1`** `7eb1a394`, live-verified `rc=0x3012000a ep=0x10120002`, 10/10 pings 0% loss), PCIe2 (`SDX55M` — ASPM L1 + Clock PM now implemented behind default-off **`pcie2_aspm=1`** `e718f9f8`, live-verified `rc=0xb023000a ep=0x10230002`), and GPU/GMU (read-only **`kern.hakios.gmu_pm`** `b5df5d43`; default-off **`gpu_oob_idle=1`** `ce08bf54` live-verified `oob=1/1/4/4/0` with `ifpc=0x9c40400`; default-off **`gpu_oob_idle=2`** live-verified `ifpc=0x9c40401` [bit 0 latched] and `oob=2/1/3/3/0` [0 errs, zero hangs], while `gx_gdsc=0xf8222800 sptprac=0 rpmh_pwr=0 cx_busy=0x30000000` still stay active — proving explicit `HFI_PREPARE_SLUMBER` on screen-off is needed to collapse GX/RPMh).
  - **90 Hz `fb_swapwait` A/B (`boot_b`, `millihz=89157..89215`, 6×180 ms swipes)**: with `fb_swapwait=1`, `sel6` jumped `+530` with `+186` blocking waits (`thermal_hottest` `45.9 → 54.5 °C`, GPU `305 → 400 MHz`); with `fb_swapwait=0`, `sel6` jumped `+270` with `0` blocking waits (`sw=0/0/0`, `thermal_hottest` `57.2 → 59.2 °C`, GPU steady `305 MHz`). Keep `fb_swapwait=0` when running `fb_hz=90`.
  - **90 Hz Slow-Drag Fix (`dl_scroll_max=1`, default `0`, `c191966f`)**: lowered `inject_sb.c` `CADisplayLink` full-rate promotion floor from `48 fps` to `24 fps` when `dl_scroll_max=1`. Live slow-drag test (`3×1200 ms`, `boot_b`, `millihz=89203`, `fb_swapwait=0`): `sel6` `61 → 508` (`+447` swaps over `~4.2 s`), GPU steady `305 MHz`, `sw=0/0/0`; note right after boot `cpufreq_startup=120` holds CPUs at `1171/1171/1190 MHz` (`63.1 °C`, `SpringBoard 21.1%`, `backboardd 3.7%`, `thermald 0.0%`).
  - **Touch I2C Speed & Boot-Cap Release (`touch_i2c_us=2`, `3b8e5264`, `touch_raw=1`, `c37f0cd1`, `cpufreq_startup=30` on `boot_b`)**: replaced hardcoded `delay(5)` (`~100 kHz`) in `hakios.thyme_touch.c` with tunable `touch_i2c_us` (default `5`, clamped `1..10`), added default-off `touch_raw=1` to bypass the discontinuous `adx + ady >= 8` IIR/snap filter during gentle drags, and exposed read-only `kern.hakios.touch_stats`. Live-verified on `boot_b`: `i2c_us=2 raw=1 events=7 errors=0 active=0` (~250 kHz, 2.5× faster FIFO polling) and `cpufreq_startup=30` released full caps (`1804 / 2419 / 3187 MHz`, active `1420 / 1478 / 1516 MHz`) before SSH login.
  - **SM8250 DPU Dual-Layer Hardware Scanout Feasibility**: at `fb_hz=90`, command-mode TE idle window is only **`2.72 ms`** (`idle_us=2726` vs `8.24 ms` at 60 Hz), while CPU `blitPanel()` copies `1080×2340×4 B` (`~10.1 MB`) per frame from shadow to panel memory — explaining faint fast-scroll ghosting on high-contrast lists. Eliminating that copy permanently requires programming SM8250 SDE/DPU SSPP/LM multi-plane scanout directly from `IOSurface` physical/SMMU buffers with command-mode TE kickoff sync (do **not** copy SM8750 DPU register layouts).

---

## P0.3 Idle CPU Root Cause & Dynamic SLPI HID Throttling (`sensor_dyn=1`, default `0`, `2a556586`)

- **Root cause**: Per-thread profiling of `backboardd` at 0 fps desktop idle showed `PRI 63R` / `PRI 31T` threads burning `21.4–21.7%` CPU continuously. `userland/src/inject.c` `sensor_thread()` already tracked `ReportInterval` in `sensor_meta[0..2]->report_interval_us` but ignored it, unconditionally polling `kern.hakios.sensor_state` every `4 ms` and dispatching `450` HID Mach IPC events/s (`200 Hz` accel + `200 Hz` gyro + `50 Hz` mag).
- **Fix**: Added default-off `sensor_dyn=1` throttling polling and HID dispatch to each sensor's active `ReportInterval` (5 Hz accel fallback when screen on, suspended when screen off; `poll_us` clamped to `4–100 ms`).
- **A/B Results (`fb_hz=60`, UFS `boot_b`, 15 s settled desktop idle)**:
  - **`sensor_dyn=0`**: `backboardd` **`21.7%`** (`+3.26 s` / 15 s), `SpringBoard` `0.7%`.
  - **`sensor_dyn=1`**: `backboardd` **`0.0%`** (**`+0.22 s` / 15 s = `1.47%`**, **`-93.2%`** reduction; every thread `0.0%`), `SpringBoard` **`0.0%`** (`+0.33 s`), CPUs pinned at `300 / 710 / 844 MHz`, GPU at `305 MHz`, temp dropped `51.0 → 45.5 °C` (`-5.5 °C`) in 15 s. `Compass.app` launched and remained alive.

---

## P2 Audits & Productization Summary

- **P2.1 Thermal CLPC Layering & Live Throttle Verification (`9c1a927a`)**: Added root-only `kern.hakios.thermal_inject_dc` (capped at `100.0 °C`, default `0`) to `devices/thyme/drivers/power/hakios.thyme_thermal.c`. Live test injecting `820` (`82.0 °C` on `cpu-1-0`, limit `75.0 °C`):
  - Before (`0`): `pressure nominal (0)`, `big cores row 17 of 17 (2419 MHz)`, `throttles=0`.
  - During (`820`): **`pressure heavy (2)`**, **`big cores row 0 of 17 (710 MHz of 2419)`**, **`throttles=6`**, `cpu_freq_mhz: 1171 710 1190`.
  - After (`0`): stepped smoothly back up (`row 0 → row 5 [1286 MHz] → row 12 [1958 MHz]`).
  - **iOS Thermal Pressure Bridge (`f9e443de`)**: Added `/redwood/bin/thermald` (`userland/src/thermald.c`, launched from `rc.jobs.ssh`) polling `kern.hakios.thermal_pressure` (`0..4`) every 2 s and publishing `com.apple.system.thermalpressurelevel` (`0/10/20/30/40`) via `notify_set_state`/`notify_post`. Live verification: `kernel=0 darwin=0` → (`thermal_inject_dc=820`) **`kernel=2 darwin=20`** (`0.0%` daemon CPU).
  - **Virtual HID Thermal Sensors (`thermal_hid=1`, default `0`, `4e2ca22d`)**: Exposed `"HakiOS SoC Thermal"` (`0xff00/0x0005`, `kern.hakios.thermal_hottest`) and `"HakiOS Battery Thermal"` (`0xff00/0x0005`, `kern.hakios.thermal` battery line) via virtual `IOHIDServiceClient` `copyEvent` (`type=15`) in `userland/src/inject.c`, plus `/redwood/bin/thermald --check-hid`. Live verification on `boot_b`:
    - Idle: `hid[HakiOS Battery Thermal]=34.0C`, `hid[HakiOS SoC Thermal]=57.6C`, `kernel=0 darwin=0`.
    - Inject `820` (`82.0 °C`): `hid[HakiOS Battery Thermal]=34.0C`, **`hid[HakiOS SoC Thermal]=82.0C`**, **`kernel=2 darwin=20`**.
    - Reset `0`: `hid[HakiOS Battery Thermal]=34.0C`, `hid[HakiOS SoC Thermal]=59.2C` (`thermald` `0.0%` CPU).
  Local safety limits remain authoritative and uncalibrated power caps stay reported as unsupported.
- **P2.2 Goodix FOD / BiometricKit (iOS 16.5 Static Audit & No-SEP Boundary)**: Persistent `HKS2` keybag + RFC 3394 keychain and BFU lockscreen are operational. `goodix,fingerprint` GPIOs (`10/23/24`) are surveyed only; full 5-stage bring-up architecture and no-SEP trust boundary documented in [`goodix-fod-design.md`](goodix-fod-design.md).
- **P2.3 Productization**:
  - Publish SHA-256 checksums alongside every release artifact.
  - Keep `README.md`, `docs/i18n/README.en.md`, and `devices/thyme/CHECKLIST.md` strictly aligned with live hardware state (leading with zero-VM FairPlay App Store owned-app downloads and cable-free UFS dual-boot).
  - Recommended GitHub topics: `arm64`, `ios`, `xnu`, `qualcomm`, `sm8250`, `xiaomi-mi-10s`, `device-porting`, `hakios`.
  - 2-minute one-take demo script: cold boot OpenCore menu → SpringBoard unlock → Wi-Fi/5G/VoLTE call → Baidu Maps Metal rendering → Camera rear/front switch → App Store owned-app launch → USB `05ac:12a8` i4Tools detection.

---

## P1.1 Three-Tier Live Baseline (`boot_b`, `fb_hz=90`, 2026-12-29)

Conditions: Xiaomi Mi 10S (`thyme`), standalone UFS `boot_b` (`941194a1`), `fb_hz=90` (`millihz=89003`), `brightness=319`, Wi-Fi ON, SIM absent, USB attached (`sensor_dyn=1 psci_wfi=1 wifi_aspm=1 pcie2_aspm=1 disp_blank=1 gpu_oob_idle=2 thermal_hid=1 dl_scroll_max=1 touch_i2c_us=2 touch_raw=1 cpufreq_startup=30`).

> **Measurement caveat**: Fuel-gauge `battery_current_ma = -168 mA` (`3820 mV`, `31%` SOC) above was a **stale boot-time UEFI snapshot** (without `pmic_fg=2`). Enabling **`pmic_fg=2`** with read-only **`kern.hakios.pmic_fg_live`** (`1ac81402`, live PM8150B Fuel Gauge Gen4, **positive `ma` = net battery DISCHARGE**) revealed real net discharge even with PC USB attached:
> - **Screen-ON 90 Hz (post-boot active, `1075/1056/1862 MHz`)**: `soc=28% mv=3357 ma=+1162 mA` (`~3.90 W` net drain), `63.1 °C`.
> - **Active swipe (`300/1171/1516 MHz`, GPU `587 MHz`)**: `soc=28% mv=3387 ma=+1117 mA` (`~3.78 W` net drain), `64.2 °C`.
> - **Screen-OFF blanked standby (20 s, `300/710/844 MHz`, GPU `305 MHz`, `oob=2/0/7/6/0`, `disp_blank=1`)**: `soc=28% mv=3620 ma=+278 mA` (`~1.01 W` net drain), `48.7 °C`.
>
> **Why drain felt fast**: PC USB supplies only `~500 mA` (confirmed with `pmic_charge=1`: host port advertises SDP `500 mA`, `fastchg_vbus_mv=5054`, live net discharge remained `+735..+899 mA` during boot and `+742 mA` screen-on at `26%` SOC), so active use (`+1.1–1.3 A` net) and even screen-off standby (`+278 mA` net under `disp_blank=1`, **`+310 mA` / `3646 mV` / `48.3 °C`** under `disp_blank=2` `DCS 0x28+0x10` `mode=2 off=2 on=2 errs=0` `9db8fe18`) continuously drain the battery even while plugged in. Because `DCS SLEEP_IN` does **not** reduce the `~280–310 mA` floor, the remaining standby drain is dominated by the **SoC staying awake (`aosd=0`), GPU `gx_gdsc` staying powered, and active PCIe peripherals** — not the OLED DDIC.
>
> **GPU GX Slumber Verification (`gpu_slumber=1`, default `0`, `85e4d34a`)**:
> - Screen-blank triggers `core_bus_halt(false)` → OOB release → `HFI_PREPARE_SLUMBER` → `GMU_CM3_SYSRESET=1` → `gx_off()` → `RSCC` sleep (leaving `CX_GDSCR` / SMMU alive). Unblank or any GPU submit reloads GMU ITCM/DTCM (`step_gmu_firmware()`) and runs `step_gmu_start..step_core_commands` (`GDSC_SW_COLLAPSE` cleared before `step_core_power()`).
> - **Live registers** (`boot_b`, `battery_stop=15`, `pcie2_*` OFF, `disp_blank=2`, `gpu_oob_idle=2`, `pmic_fg=2`, `pmic_charge=1`):
>   - **Slumbered (`BLANK_2`)**: `gx_gdsc=0x222801` (`SW_COLLAPSE=1`, `POWER_ON=0`), `sptprac=0xc0`, `rpmh_pwr=0xf`, `cx_busy=0x71000000`, `slumber=1/1/3/2/0/0/0`.
>   - **Resumed (`UNBLANK_2`)**: `gx_gdsc=0xf8222800`, `sptprac=0`, `rpmh_pwr=0`, `cx_busy=0x30000000`, `sw=4`, `oob=2/0/6/5/0`, **`slumber=1/0/3/3/0/0/0`** (`3` full cycles, **`0` errors**); swipe verified (`oob=2/1/5/5/0`).
> - **Settled screen-off net drain (`45 s`, GX collapsed + `pcie2` OFF, 500 mA PC USB SDP)**: **`+167 mA`** (`3682 mV`, **`46.3 °C`**) vs `+258..310 mA` (`3620–3646 mV`, `48.3–48.7 °C`) baseline — a **`~90–140 mA`** drop. Note: the earlier `pcie2_*` ON cold-boot bounce was later traced to `BOOT_LINE_LENGTH=1024` cmdline overflow (`CMDLINE_LEN <= 780 B` fixed it cleanly).
> - **Settled screen-off net drain WITH `pcie2_*` ON (`45 s`, GX collapsed + `fb_direct=1` + `wifi_aspm=1` + `pcie2_aspm=1`, 500 mA PC USB SDP)**: `t=0s` `+52 mA` (`4186 mV`, `41.3 °C`) → `t=15s` `+54 mA` (`4184 mV`, `41.3 °C`) → `t=30s` **`+48 mA`** (`4185 mV`, **`40.9 °C`**) → `t=45s` `+158 mA` (`4171 mV`, `40.9 °C`, transient radio burst).
>
> **P1.5b `psci_pc=1` — SM8250 EL3 `rail-pc` (`0x40000004`) on Secondary Cores (`CPU1..7`, 4 h Soak Verified)**:
> - Hooked `cpu_idle()` (`osfmk/arm64/cpu.c`) and `arm_init_idle_cpu()` (`osfmk/arm/arm_init.c`) plus `gic_v3_irq_cpu_resume()` (`osfmk/arm64/gic_v3_irq.c`, re-enabling `ICC_SRE_EL1`, waking `GICR_WAKER`, restoring PPI/SGI without clearing pending/active SGIs, restoring `ICC_PMR_EL1`/`ICC_IGRPEN1_EL1`). Behind default-off `psci_pc=1` (screen-off only; `2`=always) in `hakios.thyme_board.c`.
> - **4-hour continuous screen-off soak (`5290780a`, `pcie2_*` ON, `fb_hz=90`, `fb_direct=1`, `gpu_slumber=1`, `disp_blank=2`, `psci_wfi=1`, `wifi_aspm=1`, `pcie2_aspm=1`, 500 mA PC USB SDP)**:
>   ```text
>   kern.hakios.display_blank: mode=2 blanked=1 off=2 on=1 errs=0
>   kern.hakios.psci_pc_stats: enabled=1 attempts=859982 wakes=859979 ret_zero=0 errs=0 last_err=0
>   kern.hakios.psci_wfi_stats: enabled=1 calls=104121699 errs=0
>   kern.hakios.soc_sleep: h=[000f0040,000f0048,000f00a8,80860000] @48:aosd(c=0,ms=0) @68:cxsd(c=0,ms=0) @88:ddr(c=0,ms=0)
>   kern.hakios.pmic_fg_live: mode=2 soc=79 mv=4093 ma=53 temp_c=29 poll=2995
>   kern.hakios.gmu_pm: freq=587 opp=5 sw=72 cx_on=1 cx_gdsc=0xf8222000 gx_gdsc=0x222801 cx_gmu=0x4ff1 rpmh_pwr=0xf rpmh_ctrl=0xf11 sptprac=0xc0 ifpc=0x9c40401 cx_busy=0x71000000 oob=2/0/9/9/0 slumber=1/1/4/3/0/0/0 boost=1/0/20
>   kern.hakios.thermal_hottest: 389
>   kern.hakios.dpu_probe: ... flip=1325/0x9f000000/0/63 smmu_fb=1/0
>   ```
> - **`859,979` warm-reset wakes / `0` errors**, **`38.9 °C` SoC**, **`29 °C` battery**, **`+53 mA` net drain** (`4093 mV`, `79%` SOC), `104,121,699` retention WFI calls / `0` errs. `soc_sleep` remains `aosd=0` because `CPU0` stays in retention `psci_wfi` pending SM8250 broadcast timer (`qcom,clstr-tmr-add`).
> - **SM8250 QTimer Frame 0 (`0x17c21000`, SPI 40) Verified & `CPU0` `rail-pc` Blocker**:
>   - Added `kern.hakios.qtimer_probe`, `kern.hakios.qtimer_test`, and `gic_v3_spi_route_mpidr(40, 0)`. Live check (`qtimer_test=20`): `inited=1 cnt=704245875 ctl=0x2 mach=704245885 arms=1 irqs=1 last_cpu=0` (exact 19.2 MHz hardware counter, SPI 40 routed to `CPU0`).
>   - Exact SM8250 DTB `llcc-off` state ID from `device-tree.dtb`: `0x4000c244` (`qcom,psci-mode=0xc24 << 4 | 0x4 | (1 << 30)`).
>   - Two live attempts enabling `rail-pc` (`0x40000004`) on `CPU0` (first with default SPI routing, second with SPI 40 explicitly routed to `CPU0` and `qtimer_ensure_init()` moved out of `cpu_idle()`) both timed out and WDT-recovered cleanly to Android. Stopped per hard-stop rule; `CPU0` `rail-pc` requires a RAM-boot `.live` console trace + `BootCpuData` / `ResetHandlerData` inspection before retrying.
>
> **GPU Instant Touch/Submit Boost (`gpu_boost=1`, default `0`)**:
> - Replaced `sleep_ms(250)` in `gpu_dvfs_thread()` with `assert_wait_timeout(&gpu_boost_until, 250 ms)` woken immediately by `hakios_gpu_touch_boost()` (600 ms hold) from `touch_report()` or idle-to-active `hakios_gpu_submit()` (`gpu_perf_level <= 1`), raising floor to `525 MHz` (level 4; `587 MHz` for `gpu_boost=2`).
> - **100 ms A/B ramp (`OPEN_SETTINGS_1` / `FAST_HOME_SWIPE`, `boot_b`)**:
>   - `gpu_boost=0`: `t=100ms 305 MHz` → `t=200ms 400 MHz` → `t=300ms 441 MHz` → `t=500ms 587 MHz` (after animation ended).
>   - `gpu_boost=1`: **`t=100ms 525 MHz`** (`OPEN_SETTINGS_1`) and **`t=100ms 587 MHz`** (`FAST_HOME_SWIPE`), cleanly returning to **`305 MHz` (`opp=1`)** at idle (`boost=1/0/10`, `slumber=1/0/2/2/0/0/0`, `errs=0`).
>
> **DPU `VIG0` `IOSurface` Zero-Copy + `QSEED3` v3.0 Scaling (`fb_direct=2`, default `0`)**:
> - Every `backboardd` frame on `thyme` is a single `layer 0` 64 KB-aligned `'BGRA'` (`0x42475241`) `IOSurface` of iPhone X native size `1125×2436` (stride `4544`/`4608 B/row`, `10.56–10.71 MB` < `DPU_MAX_BYTES = 12 MB`), which CPU `drawRows()` previously software-downscaled to `1080×2340` every frame.
> - Added a 4-slot `apps_smmu` `CB4` L3 cache (`0xa0000000..0xa3000000`, 24×4 KB tables) and `SSPP_VIG0` `QSEED3` v3.0 hardware bilinear downscale (`+0xa00`, `DPU_SCALE_BIL = 3`, `PHASE_STEP_SHIFT = 21`, `DPU_QSEED4_PRELOAD_V = 0x2`) in `devices/thyme/drivers/display/hakios.thyme_display.c`, plus `fb_direct=2` single-layer `IOSurface` fast path with 2-frame `MiniIOSurfaceCopy`/`HoldUse`/`DropUse`/`Drop` retention in `kernel/xnu/files/iokit/Kernel/MiniIOMobileFramebuffer.cpp`.
> - **Stuck-flush root cause & fix**: ABL leaves `SSPP_SRC_OP_MODE = 0x80000000` (`MDSS_MDP_OP_PE_OVERRIDE`, `BIT(31)`), so `SSPP_VIG0` fetches the pixel count in `SSPP_SW_PIX_EXT_*_REQ_PIXELS` (`1080×2340`) instead of `SSPP_SRC_SIZE` (`1125×2436`), stalling `QSEED3` and latching `CTL_FLUSH` (`fl=0x1`) from flip #3 onward. Programming all 9 `SSPP_SW_PIX_EXT_*` registers (`C0`/`C1C2`/`C3` `LR=0`, `TB=0`, `REQ_PIXELS=ssz`), `SSPP_SRC_IMG_SIZE = ssz`, unshifted `QSEED3_HW_VERSION >= 0x3000`, and `BIT(14)` (`!DX`) in `QSEED3_OP_MODE` cleared the latch cleanly.
> - **Live verification (`boot_b`, 4 × SpringBoard swipe + 2 s idle, `fb_hz=90`)**:
>   - `BEFORE`: `ctl0(intf=0x2,act=0x1,fl=0)`, `vig0(addr=0xa1000000,src=0x9840465,img=0x9840465,out=0x9240438,str=0x1200,op=0x80000000)`, `qs=0x3000/0x34001`, `cb4(fsr=0x400)`, `flip=348/0xa1000000/0/15`, `zc=338/3/0`.
>   - `AFTER SWIPE`: `flip=546/0xa2000000/0/29`, `zc=534/3/0`, `fb_probe zc=537/0/0` (100% zero-copy, 0 fallbacks).
>   - `AFTER 2S IDLE`: **`fl=0`**, `flip=683/0x9f000000/0/34` (`34/683 = 4.98%` normal in-flight TE latch, cleanly transitions back to 1:1 bypass `qs=0x3000/0`), `zc=669/3/0` (**99.55% SMMU cache hit rate, 0 errs**), `cb4(fsr=0x400)` (zero new faults), `sw=2/2/0/1227/0x80000003` (0 timeouts), `fi=1/678/0/0x1/1:1:64` (0 errs), **`backboardd` `9.0%`**, `SpringBoard` `4.6%`.
>
> **SM8250 Venus VPU IRIS2 Stage 1 (`venus=6`, default `0`)**:
> - Implemented owned APSS SMMU Stage-1 bank attach (`SID 0x2100`, mask `0x400`, IOVA `0x25800000`, `1 MB` queue/SFR buffer), RPMh ARC (`mmcx.lvl`/`mx.lvl` >= 256) and BCM (`MM1`/`MC0`) votes (`umi_rpmh_arc_vote()`/`umi_rpmh_bcm_vote()` in `devices/thyme/drivers/input/hakios.thyme_rpmh.c`), `VIDEO_CC_PLL0` Lucid PLL lock at `720 MHz`, `MVS0`/`MVS0C` GDSCs + clocks, `PAS_AUTH_AND_RESET(9)`, `QCOM_SCM_BOOT_SET_REMOTE_STATE(1,0)`/`(0,0)` (`0x01/0x0a`), `HFI_CMD_SYS_INIT` (`0x10001`), clean AXI halt (`MVP_NOC_LPI` + `DEBUG_BRIDGE_LPI`), `PAS_SHUTDOWN(9)`, and full SMMU/clock/BCM restore in `devices/thyme/drivers/input/hakios.thyme_keys.c` (plus `hakios_scm_lock` + `-12` retry in `thyme_scm_call()` and `kern.hakios.venus_state`).
> - **Live result (`boot_b`, `buttons=1 venus=6`)**:
>   ```text
>   kern.hakios.venus_fw_size: 8220
>   kern.hakios.venus_segments: 14
>   kern.hakios.venus_state: mode=6 segs=14 pas=1 rs=0/0 hw=0x6010000a ctrl=0x40000001 init_ok=1 msg=0x20001/0/77 intr=0x4 cb=8 smr=6 fsr=0 far=0xad03c4153396 halt=1 sd=0 pll=1 rpmh=1/1
>   ```
> - **Verified PASS**: `modem_a/image/venus.mdt` + 14 ELF segments loaded under `ufs_native=1`, RPMh ARC/BCM (`rpmh=1/1`), `VIDEO_CC_PLL0` locked at `720 MHz` (`pll=1`), `PAS_AUTH_AND_RESET(9)` (`pas=1`), `SET_REMOTE_STATE(1,0)` (`rs=0/0`), IRIS2 `WRAPPER_HW_VERSION = 0x6010000a`, **`HFI_MSG_SYS_INIT` (`ctrl=0x40000001`, `init_ok=1`, `msg=0x20001/0/77`, `intr=0x4`)**, zero-fault SMMU `CB8`/`SMR6` (`fsr=0`), AXI halt (`halt=1`), `PAS_SHUTDOWN(9)` (`sd=0`), zero DPU impact (`fl=0`, `cb4 fsr=0x400`).
> - **Stage 2A H.264 decoder session lifecycle (`venus=7`, default `0`)**:
>   - Expanded Venus `CB8` IOVA pool to `16 MB` (`0x25800000..0x26800000`, 8 × 4 KB L3 tables), enabled `DBGQ`, configured SM8250 V6 mandatory `OUTPUT=NV12_UBWC` (`0x8002`) + `OUTPUT2=NV12` (`MULTI_STREAM`) + `BUFFER_MODE_DYNAMIC`, parsed `BUFFER_REQUIREMENTS` (`0x202001`), registered all 3 internal scratch/persist buffers (`ibuf=3/0xee/5652480`), and executed `LOAD_RESOURCES` → `START` → `STOP` → `RELEASE_RESOURCES` → `SESSION_END`.
>   - **Live result (`boot_b`, `buttons=1 venus=7`)**:
>     ```text
>     kern.hakios.venus_state: mode=7 init=1 sinit=1/0 sprop=1/1 ibuf=3/0xee/5652480 sload=1/0 sstart=1/0 send=1/0 q=153/153:882/882:4512 fsr=0
>     ```
>
> **CPU Touch/Burst Boost (`cpu_boost=1|2`, default `0`)**:
> - Raises touch-boost floor from 50% to 75% (`cpu_boost=1`, `800 ms` hold) or 100% (`cpu_boost=2`, `600 ms` hold) and escalates burst rows by `+2` at `max_busy >= 75%` instead of waiting 6 ticks (1.2 s) at `>= 90%`.
> - Live fast-swipe check (`boot_b`): CPU jumped from `[787 1286 1516] MHz` (`cpu_boost=0`) to **`[1804 2419 2841] MHz`** (`cpu_boost=1`), eliminating mid-swipe CPU ceiling starvation (`SWIPE_RIGHT` steady `d_sel6=18..27` per 50 ms). Trade-off: post-boot burst peak reached `74.0 °C` / `3.24 V` (`+1488 mA`) at `soc=20%` — keep `cpu_boost` default `0` for thermal/battery headroom.

| Tier | Duration | SoC / Batt Temp | `backboardd` / `SpringBoard` / `thermald` | CPU / GPU MHz | Key Counters |
| --- | --- | --- | --- | --- | --- |
| **Screen-ON Idle (`fb_direct=2`)** | 30 s settled (`fb_hz=90`, `pcie2_*` ON, PC USB 500 mA SDP) | `52.6 °C` / `30 °C` (`+520 mA`, `3818 mV`) | `11.1%` / `21.9%` *(post-boot)* / `0.0%` | — / **`305`** (`opp=1`) | `fl=0`, `zc=1248/3/0` (`99.76%`), `fb_probe zc=1251/0/0`, `cb4 fsr=0x400`, `wdt_pets=12` |
| **Desktop Swipe (`fb_direct=2`)** | 4 × 220 ms | `55.3 °C` / `30 °C` | — | — / **`400`** (`opp=2`) | `fl=0`, `flip=+169` (`pending=+16`), `zc=1415/3/0` (`99.79%`), `sw=2/2/0`, `fi=1/1424/0` |
| **Screen-OFF Standby (`fb_direct=2` + `psci_pc=1`)** | 45 s settled (`backlight_factor=0`) | **`42.4 °C`** / `31 °C` (**`+61 mA`**, `3980 mV`) | — | — / **`305`** (GX collapsed) | `gx_gdsc=0x222801`, `slumber=1/1/4/3/0`, `psci_pc=5207/5204/0`, `psci_wfi=486,191/0`, `aosd=0` |

> **P1 Metal `memoryless` & `IOSurface` Serialization Audit**:
> - `userland/src/HakiosMetalCA.m:4917` explicitly notes Adreno draws in sysmem and backs `MTLStorageModeMemoryless` textures with shared memory (preventing nil-texture crashes on CoreAnimation blur/backdrop passes).
> - `metal_gmem=1` (opt-in tiled GMEM rendering) remains default-off because CoreAnimation passes (~23 draws) ran **5.0 ms in GMEM vs 0.13 ms in sysmem** (`7.1 ms` tour regression; texture sampling from GMEM runs at ¼ rate).
> - In-flight GPU safety is enforced by `IOSurfaceIncrementUseCount` / `DecrementUseCount` (`d181db49`, `HakiosMetalCA.m:7930-7948`) and GPU-write/display-read serialization (`760eb55d`), fixing Douyin black bars/tearing without introducing DPU `fb_direct=2` stalls (`cb4 fsr=0x400`, `sw=2/2/0`).

### P1 Step 2: SM8250 DPU 6.0 Dual-Layer Hardware Composition Feasibility Assessment
- **Hardware capability**: DPU 6.0 (`hw=0x60000000`) exposes 4 `VIG` planes (`SSPP_VIG0..3`, `QSEED3` v3.0 scaling + YUV/RGB) and 4 `DMA` planes (`SSPP_DMA0..3`, RGB only, no scaling), blended in `LM_0` (`STAGE_0..7`, premultiplied alpha) and latched atomically via `CTL_0` (`CTL_LAYER0` + `CTL_FLUSH`) synchronized to `INTF_1` CMD-mode TE.
- **Constraints & costs**: Each active plane requires programming all 9 `SSPP_SW_PIX_EXT_*` registers (because ABL leaves `MDSS_MDP_OP_PE_OVERRIDE` set) and sharing the `apps_smmu` `CB4` Stage-1 IOVA cache (`0xa0000000..0xa3000000`, currently 4 slots for 1 layer; 2 layers need ≥6–8 slots or per-plane IOVA windows), plus `MiniIOMobileFramebuffer` multi-layer `IOSurface` retention and fallback to CPU/GPU blend whenever >2 layers, unsupported blend/transform, or non-BGRA/NV12 format occurs.
- **Empirical iOS 16.5 measurement (`5290780a`, `93f3af8b`, `daily.args`, 2+ h live soak)**:
  ```text
  kern.hakios.fb_probe: ... zc=2455/0/0/0x42475241/1125x2436/4544/0x4000 ...
  kern.hakios.dpu_probe: ... fl=0 ... cb4(... fsr=0x400) flip=2480/0xa2000000/0/110 smmu_fb=1/0 zc=2452/3/0 qs=0x3000/0x34001
  kern.hakios.psci_pc_stats: enabled=1 attempts=353739 wakes=353739 ret_zero=0 errs=0 last_err=0
  kern.hakios.thermal_hottest: 416
  ```
  `100.00%` of swaps (`2455/2455`) were single-layer `BGRA` (`0` multi-layer swaps); `dpu_probe` hit `99.88%` (`2452/2455`) in the 4-slot SMMU cache with `fl=0` and `cb4 fsr=0x400` (`41.6 °C`, `backboardd` `3.8%`). Unlike iOS 26.6.2 (K90), iOS 16.5 `backboardd` composites wallpaper + UI into a single `1125×2436` `BGRA` surface on Adreno 650.
- **Conclusion**: Dual-layer DPU scanout is feasible in hardware, but yields near-zero ROI for normal iOS 16.5 UI (`0/2455` multi-layer swaps). Keep single-layer `fb_direct=2` (`VIG0` + `QSEED3`) as the active path and defer dual-layer DPU scanout until hardware video overlay (`venus` NV12/P010) is ready.

### Remaining Engineering Items (External / Long-Cycle)
1. **P1.5c Deep Sleep (`aosd > 0`)**: `CPU1..7` `rail-pc` (`0x40000004`, `psci_pc=1`) and GPU GX slumber (`gpu_slumber=1`) are done; remaining blocker for `aosd > 0` is `CPU0` `rail-pc` with SM8250 broadcast timer (`qcom,clstr-tmr-add`) + `llcc-off` (`0x4000c244`).
2. **P2.2 Goodix FOD**: requires QTEE TA / TZ power-enable path (`GPIO 10/23` are TZ/XPU-guarded) and staging `biometrickitd` / `BiometricKit*.framework` from the iOS 16.5 `20F66` IPSW.
3. **HW/FW & Instrumentation**: `venus` `200 MHz` `MVS0` PLL / `mmcx` / `video-mem` NOC vote & XTSS reset (to clear `CPU_CS_SCIACMDARG0 == 0` under `venus=6`), and unplugged / external USB wattmeter W baseline (SM8250 DPU dual-layer UI scanout evaluated above and deferred until `venus` video overlay).
