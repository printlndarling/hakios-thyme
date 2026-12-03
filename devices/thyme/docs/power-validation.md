# Thyme heat and power validation

Abnormal temperature rise and idle power are P0 on thyme. The
2026-11-29 Windows USB audit received an initial 73.6 °C reading from
the hottest reported on-chip sensor before the host requested an
early reboot. Android boot completed. This reading does not identify
the sensor group, the casing temperature, or the amount of power
consumed by the device.

## Interactive desktop regression audit (2026-12-02)

The manual return to Android after about 90 seconds of desktop use
has no matching run identity or console in the retained evidence.
Recent timed runs count from XNU startup, so desktop time is shorter.

| Console under `logs/` | Timer | Observed cause |
|---|---:|---|
| `20261202-140038-run.log` | 1800 s | Timer expired during the historical eight-core soak at the 85 °C cutoff. No continuous manual workload was recorded. |
| `20261202-183746-run.log` and `20261202-190212-run.log` | 150 s | Timer expired, the loader returned the log and the host requested Android reboot. |
| `20261202-184924-run.log` | 150 s | Sustained-rise guard on `cpu-1-1` at 75.5 °C. Kernel `4e37d75cc8f5` ran fresh cellular root `bbc01ca87cd2`. The same kernel completed its timer with restored-state root `a009339c2f9b` at 19:02. Both the root and workload differ. |
| `20261202-185533-run.log` | 150 s | CPU0 data abort in the WLAN-off PCIe2 scene. See `pcie2_bhi_try` in the history. |
| `20261202-191150-run.log` | 60 s | Timer expired during the short NFC and TE run, followed by host-requested Android reboot. |
| Late USB handoff, including `soak.1uSQyj1q` and `soak.wzOi5V9M` | 110–150 s | Android reappeared. The kernel exit and hardware reset reasons are unknown. |

Timer and thermal paths can both use PSCI for cleanup and return.
An explicit recovery marker or hardware reset reason is required
to attribute an exit to a watchdog bite or PSCI reset.

The development profile restores the 60 °C chip cutoff and 55 °C
sustained-rise floor. Battery, watchdog and recovery protections stay
enabled. The daily launcher and `xl` with `XL_SECS=0` omit the test timer.
The default retains seven cores pending untimed CPU0 recovery validation.
The local build returned at QEMU XNU checkpoint 10, which covers
early boot and loader return on the virtual platform.

### First controlled eight-core retest

The retry started in Android at 100% charge and 26.0 °C battery.
Kernel `e75c1ffe403a` ran on all eight cores with restored-state
companion `a009339c2f9b`, 90 Hz requested, touch trace off, a 150 s
test timer and the conservative battery, thermal and watchdog
profile. The measured panel TE frequency was 89.226 Hz. The
companion restored 5,624 directories and 1,594 files in `/private/var`.

SpringBoard spawned, and the console contains no recorded presented
desktop frame before the guard. At device monotonic time 159.359 s,
`cpu-1-5` reached 56.1 °C on sustained rise with the battery at
27.0 °C. During shutdown the hottest reading was 45.5 °C after
1.004 s. Handoff took 2.173 s. The CPU1 recovery helper took over
after XNU returned, the APSS watchdog disarmed, and the host
requested an Android reboot and verified boot completion. This
was an early guard exit in the startup workload. It leaves the
separate interactive exit and display regression open.

The historical generation-2 restore run `soak.Hr1H4Ku1` and this
retest report the same archive generation and restored file counts.
The historical trace held a 1200 MHz startup ceiling for 60 s. The
retest used ordinary DVFS during startup and eight active CPUs.
That historical run establishes a quieter settled state with the
same archive and a different startup profile. It cannot isolate the
cause of the early trip in this run.

The SpringBoard constructor produced 143 lines enumerating snapshot
methods and ivars before the trip. That enumeration was removed
from startup, with the two snapshot hooks retained. The updated
arm64 dylib linked offline and has yet to run on hardware. The
relative cost of the dump, LaunchServices/container work and the
graphics handoff needs a matched startup profile.

Console `logs/soak.ycILsp4e/kernel.log`, SHA-256
`aad89ebbf0316da8afa5dcf3ff18d184bb31ab25d5343814239171ca149daf1f`.
The initial attempt staged the system image and returned through the
loader without starting XNU after the script changed during execution.
The retry ran from a frozen script.

### Seven-core framebuffer retest

With the updated framebuffer kernel `eed2a92b5b18`, the same
restored-state companion `a009339c2f9b` and the default seven-core
profile, Android started at 27.7 °C battery. The 240 s timed run
requested 90 Hz and measured a TE frequency of 89.103 Hz. The
captured framebuffer still showed the boot screen. The user
observed the return to Android before a usable desktop appeared.
The console records SpringBoard spawning, with no observed
package setup or `uicache` invocation before return. The new
framebuffer behavior remains unverified on the phone.

At device monotonic time 153.054 s, TSENS zone `cpu-1-5` triggered
sustained rise at 58.0 °C, with the battery reading 28.0 °C. The
maximum chip reading dropped to 45.9 °C after 1.003 s of protected
shutdown. Loader handoff took 1.883 s and Android boot completed.
The 58.0 °C sample was a chip hotspot. The outside of the phone
was not instrumented. Seven- and eight-core trials share the
early return, with different kernels and starting conditions.

The guard now logs the three samples and the two measured time
intervals that qualified the triggering zone. It emits the line
only on a rise-triggered return. Host tests cover the stored
values across cold start and sensor gaps. The decision thresholds
and sample cadence stay unchanged. The updated kernel
`6e8bb64ca9fc` compiled offline.

Console `logs/soak.UwAaOVIv/kernel.log`, SHA-256
`db8ef75ec19837ed7071722f0b4ff86dbbd595a00a10ae1aacc2a9f6677c482e`.
Framebuffer `logs/soak.UwAaOVIv/screen-35.png`, SHA-256
`0a627e1a9c4703f089fc78ab9b4f8abe9ba6e4e479b1abba4157212eb0e95432`.

### Display and input controls

- The framebuffer reads IOSurface data on the CPU, scales and blends
  into a shadow buffer, retains a copy of the bottom layer and copies
  and cleans cache lines into the UEFI scanout buffer. A full
  1080×2340 32-bit image is 10.1 MB. Each full-frame destination
  reaches about 0.91 GB/s in writes at 90 Hz before reads and cleaning.
- The TE check estimates the safe write window for an inherited scanout
  address. After a timeout, `show()` can still write there when no
  newer swap is queued. Correlate existing `tl:` input/present
  timestamps, TE misses, copy duration and panel video. A memory
  screenshot can miss optical tearing. Compare hashes with committed
  panel data after skipped swaps, blanking and layer changes.
- Linux MSM DPU tracks frame start and ping-pong completion. Test
  two separately mapped scanout buffers and retain them through
  completion. IOSurface import also requires compatible layout and
  stride, DPU IOVA mapping, producer completion and cache handling.
  App-only Metal leaves the window server renderer in place.
  [Linux MSM DPU command-mode encoder](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/msm/disp/dpu1/dpu_encoder_phys_cmd.c)
  and [DMA buffer sharing and synchronization](https://docs.kernel.org/driver-api/dma-buf.html).
- The stock DT describes the ST FTS touch interrupt on GPIO 39.
  The current driver samples the pin every 8 ms during active input
  and every 25 ms after idle while the panel is lit. Measure the gap
  from IRQ assertion to the first FIFO read, and from HID dispatch to
  panel update. A GPIO interrupt-driven wake can remove the polling
  delay and idle wakeups independently of any DVFS boost.
- The stock DT exposes a non-secure DPU SMMU context under
  `qcom,mdss_mdp@ae00000` and display clocks under
  `qcom,dispcc@af00000`. The current blanking path gates DSI and
  autorefresh. Hardware scanout work needs the active SMMU context
  and explicit clock and power-domain ownership across blank/unblank.
  The mainline SM8250 DT also models CPU OPPs and CPU-to-memory
  interconnects separately. A display clock or DDR vote alone is
  insufficient to establish residency or input latency.
  [Mainline SM8250 device tree](https://raw.githubusercontent.com/torvalds/linux/master/arch/arm64/boot/dts/qcom/sm8250.dtsi).
- Match refresh rate, companion image, starting temperature and input
  in each comparison. Record fresh app setup and restored-state startup
  separately. Check 60 and 90 Hz independently. Measure electrical
  input and thermal slope alongside CPU time and PSCI residency.

### Superseded partial updates

A missed command-mode TE window can supersede a pending swap after
its draw has already changed the software shadow buffer. Invalidating
the next row hash only redraws the next swap's rectangles. If those
rectangles omit rows from the superseded swap, those rows can remain
stale in scanout. The presenter now carries the omitted span through
consecutive misses and submits it with the next copy, even when the
next swap has no changed rows of its own.

A host replay of the production submit block reproduced stale rows in
eight cases, including with row hashing disabled. All eight passed
with the pending span, covering consecutive misses, disjoint or empty
successor damage, and a successor with or without command-mode TE.
The arm64 candidate `eed2a92b5b18` built and returned at QEMU XNU
checkpoint 10. The replay simulates TE and separate shadow and
scanout memory. Panel timing, optical tearing and touch latency at
60 and 90 Hz remain hardware checks.

## Steady-state investigation

The user-reported symptom is sustained warmth after the system becomes
usable. A real-device stock Android cold boot recorded a 78.3 °C
chip peak before recovering to 36.2 °C. A guarded HakiOS startup
that ends before the desktop settles establishes an early thermal
trajectory and a protection result. Desktop temperature slope,
locked standby, and input power are separate measurements.

The retained controls reproduced rapid startup heating with the USB
Gadget and SDX55 startup skipped, with both DSPs held out of early
startup, and in separate runs with both radio drivers or Adreno
bring-up disabled. Delaying launchd moved the workload burst. The
turnstile and console changes reduced specific kinds of work without
a measured steady-state power benefit. Use the existing evidence
when evaluating these hypotheses.

### Historical long-run comparison

HakiOS has older long-run temperature evidence. The 2026-11-08 daily
scene recorded a startup sample at 67.0 °C and three consecutive minute
samples at 43.6 °C at console times 1136.654–1257.014 s
(`logs/230103-run.log`, SHA-256
`5c7cb7fb10f10a0877e24b18f57baba0da089e724f0867624fdf6fef3f2f52a8`).
On 2026-11-12, a scripted 30-minute daily scene recorded 58.8–60.3 °C at
console times 1443.096–1864.443 s while exercising Wi-Fi and system apps
(`logs/174520-run.log`, SHA-256
`b6f54637e3716fcc000709c6cced137479f5240d0f2c5cca49ae783a4f9518c9`).
Both ran older kernels and scenes with a 95 °C chip exit threshold.
They establish that earlier builds could complete startup and cool
during use. The logs lack matched input power and screen-state
intervals, and they cannot establish today's desktop or standby result.
Keep the current 60 °C, battery, and rise protections enabled.

### Telemetry audit

| Signal | Meaning and validation |
|---|---|
| TSENS and battery | Thyme reads valid signed TSENS samples in tenths of a degree. Record named CPU and GPU zones when comparing with stock, plus the hottest available zone and the sensor that tripped the rate guard. These can differ. Save battery temperature, its source, and a consistent case or ambient reading when available. Battery telemetry can be retained or rounded by its provider. |
| Clock and guard | `governor_ms` is the loop count times the nominal 250 ms cadence. Scheduling and work in the loop can extend it. The rise guard compares windows on a device monotonic clock. The absolute guard uses eight qualifying samples. Use device monotonic acquisition times for interval calculations, and align operating-system phases by observable milestones. |
| CPU time and idle | XNU `processor_cpu_load_info()` divides lifetime recount user, system and scheduler idle time by the tick interval. Calculate deltas from two snapshots and confirm logical CPU coverage against online CPU state in the same window before deriving a whole-device utilization percentage. The early snapshots returned seven rows, with three all-zero. In the corrected staging run the acquisition ended at 142.484 s and the kernel subsequently logged logical cores 4–6 online at 153.243–153.248 s. The snapshot now also reports the running flag and slot for each Mach processor. Validate on a settled boot, and use separate evidence for platform power-domain residency. Existing `cputop` per-process percentages use task CPU-time deltas, with 100% representing one core. Short-lived processes can exit between reads. |
| GPU and peripherals | A requested EPSS row or the Adreno frequency report indicates a frequency setting. Capture GPU activity or residency and active peripheral sessions separately when their counters are available. The existing WFI entry counters count entries. |
| Electrical power | Battery voltage and net battery current describe the battery. A USB input meter with voltage and current logging is the decision metric for connected whole-device input power. Record cable, charger, charge state, and measurement point on both systems. Record input power as unavailable when the meter is absent. |
| Observer cost | `power_trace=1` adds scheduler instrumentation and periodic log formatting. The process profiler also queries live tasks on each interval. Use sparse endpoint snapshots for the steady-state run. Quantify overhead with matched quiet intervals with endpoint-only collection and with the planned sampling cadence, using the meter when available. |

The one-shot HDB snapshot uses Mach CPU accounting and read-only
sysctls. It brackets acquisition with device monotonic timestamps,
then emits the results. The bracket measures counter acquisition
on the device. SSH setup, process launch and stdout transport add
separate cost. Refer to [the HDB snapshot format](debug.md#on-demand-power-snapshot).

### Staged startup and acceptance

1. Prepare a RAM-only scene that starts the existing authenticated
   HDB service when its LAN interface is ready. The current SSH
   scene waits 25 seconds before its development unlock action and
   runs network setup afterward. The staged scene should establish
   readiness without relying on that development UI sequence.
   Test HDB readiness independently from the desktop. Keep the standard 60 °C chip,
   40 °C battery and sustained-rise protection, watchdog, charge
   protection and timed return active.
2. Evaluate a scene that separates HakiOS-owned optional startup
   work from the desktop and essential platform services. Pace
   optional work from explicit readiness or idle milestones. Verify
   that deferred features become available before counting a usable
   desktop. Preserve stock platform executables, launch validation and
   required service registrations. Reuse normal CPU and device policy.
3. In a successful boot confirm SpringBoard is usable, then start a
   quiet desktop interval after at least one minute without input.
   Take matching boundary snapshots and meter readings. Match the
   stock launcher reference for brightness, refresh rate, radio/SIM
   state, USB charging and ambient conditions. Capture process CPU
   time and thread activity over the same interval if the workload
   needs attribution.
4. Measure locked standby separately. Confirm screen blanking, then
   let the device sit with active debugging disconnected. Use
   boundary checks and independent meter and residency evidence.
   Extend successful configurations to repeated everyday sessions
   and long-duration stability checks.

Record achieved milestones, temperature slope, CPU time, idle
residency, and measured input power per phase. A guarded exit or a
missing desktop marker yields a startup-only record. Close a branch
after three consecutive experiments without a new actionable
conclusion and re-evaluate the hypothesis. Prefer measurable CPU
time, residency or electrical power over scheduler event counts
when selecting follow-up changes.

### First staged-scene run

Kernel `43f73c473889` booted companion `0c89d833d374`
with the daily hardware profile, read-only SIM configuration,
automatic unlock suppressed and high-frequency scheduler tracing
off. Android started in Dozing at 29.2 °C CPU/GPU maximum and
26.2 °C battery. The 150-second RAM Boot timer and the 60 °C
chip, 40 °C battery, rate, charge and watchdog protections were
active.

The first WLAN association completed in 2.0 s before the native
launchd handoff. Launchd spawned SpringBoard. The sustained-rise
guard triggered at 57.6 °C, and configd was first logged as
spawned during the shutdown sequence. An HDB listener, an
authenticated snapshot, and a usable desktop were unobserved.
This establishes the WLAN association and startup ordering
milestones. The next change needs to address HDB's dependency
on network configuration or reduce the concurrent desktop
startup work. A longer pre-handoff sleep alone leaves the DHCP
dependency in place.

At the 1004 ms shutdown sample, the hottest sensor read 40.1 °C.
That reading was taken during protected shutdown. Handoff occurred
after 28.000 s, including the wait in ADSP cleanup. Android
boot completed and the logdump digests matched. Console
`logs/soak.jDu5EO99/kernel.log` has SHA-256
`677a2a070e1ea24d82ffe74611e6bc5d14d7746dfe2e277dcf9e46c4ae9a76d6`.
Starting readings and host evidence are under
`out/thyme-boot/staged-power-run.i2sz74sU/`.
This was one stage-readiness attempt.

### Native job staging and image permissions

A local staged variant used the same kernel and protection profile
with companion `9461b5169bfd`. It retained the original launch job
files for `bluetoothd`, `locationd`, and `logd_helper` in a
separate directory. The companion invoked its existing
`launchctl bootstrap` in `user/501`, `user/501`, and
`system`, respectively, with waits of 4, 2, and 2 seconds.
Launchd logged the first two services spawning after the guard
trip. The third command ran during protected shutdown, with
the job's spawn unobserved.

A single `cputop --snapshot` before the launchd handoff read
39.3 °C chip, 27 °C battery and seven Mach processor records.
Counter acquisition took about 0.50 ms. Three processor records
contained all-zero tick totals. More than one valid snapshot
per boot is required to interpret deltas. The raw pre-handoff
sample establishes device execution of the tool. HDB transport,
idle residency, and steady-state measurements remain open.

The host built the prototype with umask 077 to keep the image
private. This gave shared directories and the BlueTool responder
mode 0700 inside the image, and launchd logged a permissions
failure for a service account. The run reached the 57.6 °C rise
guard, completed handoff after 28.041 s and returned to Android
with matching logdump digests. Treat the thermal result as an
observation of this prototype with its permissions fault.
Console `logs/soak.HSTZPQaM/kernel.log` SHA-256 is
`fd53928f15e1ea4a0a07d54365b9c1a11c5d7b9cfabcd9f1da29294fc08bc50b`.
Starting measurements and runtime evidence are under
`out/thyme-boot/staged-launchctl-run.PFZyenca/`.

The canonical builder now uses runtime permissions when assembling
HDB scenes and owner-only permissions when packaging the APFS on the
host. Building again with caller umask 077 produced image
`2d61413af9eb`. APFS inspection confirmed mode 0755 for the
shared directories and both service executables checked, mode 0700
for the HDB credential directory, and mode 0600 for the host key
and WLAN configuration. The host APFS and its published copy both
had mode 0600. The checker rejected an inaccessible service directory
and an exposed fixture key.

The staged variant `37ff878d159c` reused the same kernel, original
job plists and 4/2/2-second bootstrap sequence with the corrected
permissions. Android Dozing started at 31.5 °C CPU/GPU maximum
and 28.2 °C battery. The pre-handoff snapshot measured 39.7 °C
and took 0.646 ms of counter acquisition. It again reported seven
processor rows with three all-zero totals. BlueTool launched from
the service domain and replied successfully to its initialization
request. Bluetoothd and locationd spawned after the guard, and
the logd_helper bootstrap command was observed during shutdown.
The rise guard triggered at 58.8 °C before the first configd spawn
marker. A usable desktop and HDB listener were unobserved.

The thermal worker reached handoff after 28.038 s. Android boot
and the logdump digest comparison passed. Console
`logs/soak.RxOylHEp/kernel.log` has SHA-256
`9620c78a2edca2de0d74e71b018a563392cfbdcad152eb10de1233ab571ea75c`.
The evidence directory is
`out/thyme-boot/staged-launchctl-fixed-run.cdnbqdHz/`.
The three-job sequence is a closed startup experiment. The
permission fix remains part of the canonical HDB builder.

### Audio shutdown during protected return

The two native job staging logs spent 26.523 s and 26.520 s
between the ADSP and SLPI shutdown markers. The sound thread
held its setup lock while loading and verifying the two CS35L41
amplifiers. The shutdown path waited for that work to finish.
The sound path now publishes its stop request before acquiring
the setup lock. CS35L41 firmware preparation checks for the
request before starting and between I²C write/readback pairs.
Interrupted preparation resets the amplifiers with the output
stages disabled. The audio stream, clock, pins and SMMU still
go through their orderly teardown before ADSP shutdown.

The RAM retest used kernel `834ccb52edfb` and the same corrected
companion `37ff878d159c`, loader and boot image. Android Dozing
started at 31.1 °C CPU/GPU maximum and 28.2 °C battery.
The absolute chip guard was 60 °C, the battery limit 40 °C
and the sustained-rise guard was enabled. The latter triggered at
59.2 °C. An in-flight audio stream setup finished, and the
amplifier firmware load was skipped. Stream teardown completed
and the ADSP acknowledged shutdown before TrustZone stopped it.
The ADSP stage took 1.667 s, and handoff occurred at 3.169 s.
The hottest sensor was 44.0 °C at 1.004 s and 43.6 °C at
3.011 s during shutdown. The phone returned to Android and
the logdump partition digest matched its pre-test value.

A host fixture using the driver routine exercised cancellation
before the first transaction, cancellation between pairs and
complete firmware readback. The RAM run covered cancellation
before firmware preparation. On-device cancellation partway
through firmware loading and normal speaker playback in the
updated build remain unverified. The clean XNU build linked
arm64 with the known kext symbol-set failures, and the 21 host
soak tests passed. This run supplies shutdown timings. Desktop
idle, input power and locked standby still need measured windows.

Console `logs/soak.vF4Cb9fC/kernel.log`, SHA-256
`15a629684c84168f4295956a7703871dc78e2321d8e87b85c111a2ad3314b05e`.
Host evidence and Android readings are under
`out/thyme-boot/sound-stop-run.ONHPDOSv/`.

### Deferred CPU accounting and EPSS requests

The XNU topology registers logical CPU slots before the cores
are online. Earlier snapshots showed zero cumulative ticks in
slots 4–6, and a trace at nominal governor second 1 showed those
slots as 100% busy. The trace is in
`logs/soak.1reHRuJu/kernel.log`, SHA-256
`3ca78897ad264ea39c362ed8bef20c7ba5e9ceeee17bea2b672e9b47f79838be`.
In the corrected staging comparison the same slots came online
about 10.76 s after the snapshot. All three belong to the small CPU
frequency domain. The shared idle helper used to report any
registered CPU as valid, including a deferred core whose idle
counter stayed at zero. For that core the governor calculated
all elapsed time as busy.

The helper now accepts schedulable processors. The EPSS governor
and the optional per-CPU logging use the first valid read as a
baseline and discard unavailable or backward deltas. Online
cores still use the same utilization thresholds and thermal caps.
A host fixture covered pre-registration, deferred startup,
the first valid interval, pending offline, restart, and counter
reset. Arm64 linked with the known kext symbol-set failures and
all 21 soak host tests passed.

Kernel `bf560edf3fe2` ran the same `37ff878d159c` companion,
loader and full hardware profile. Android Dozing started at
30.3 °C maximum CPU/GPU and 27.5 °C battery. The early live
log shows group 0 requested 1804 MHz during setup, then 1171
and 614 MHz as the governor ran before those CPUs came online.
These are EPSS requests. Actual clock residency and whole-device
power were unmeasured. WLAN joined and launchd logged platform
service startup. Android rebooted normally and the `logdump`
digest matched its pre-test value.

The host did not recover the final kernel log. The loader
announced 524767 bytes of kernel output, but the final upload
contained only its own log. A live snapshot coincided with
return. In the loader, `oem log` issued after return composes
a loader-only log over the staged final result. The exit
classification, temperature at exit and a settled desktop are
unverified for this run. The HDB observer captured no listener.

Live snapshot `logs/032913-run.log.live.3`, SHA-256
`d9cd161d26ac1004d36bcd2ee1e251626ce939767e1adf2c31a3d3e82453a1c5`.
Final loader-only output `logs/soak.hcyR2Xnt/kernel.log`, SHA-256
`d51a29c47e5bdac6108974c984c43dd7575375710448df5df61766a573b4d34f`.
Host evidence is under `out/thyme-boot/offline-dvfs-run.Rby6zf0m/`.

### Final log preserved at protected return

A loader change keeps an already staged final log when a live log
request reaches the loader just after return. Fixture checks covered
boot, live, completed and explicitly replaced staging.
The thyme and redwood EFI builds passed, and the thyme RAM image
passed its loader preflight.

A guarded RAM retest kept kernel `bf560edf3fe2` and companion
`37ff878d159c` and loaded EFI image `4e08e6434faf`.
Android Dozing started at 31.1 °C maximum CPU/GPU and 28.5 °C
battery. The host intercepted the terminal `getvar result` and
issued `oem log` before fetching the staged output. The full
529523-byte kernel payload was present. The old loader, in
the preceding run, transferred only its own log when a live
request landed at the same boundary.

The governor again requested 1171 MHz and then 614 MHz for group
0 during startup. SpringBoard spawned and the sustained-rise guard
triggered at 57.6 °C before a usable desktop or HDB listener. The
thermal worker reached handoff after 3.158 s. Android booted and
the `logdump` digest matched. This establishes repeatable EPSS
requests and a protected return with complete evidence. Desktop
temperature, idle residency and input power remain pending.

Console `logs/soak.ieCv5XQe/kernel.log`, SHA-256
`b84ffc64c6da9f51b0251ef8e531bfe1f3646ae942b6f07e9fde9ad794409ff7`.
The host transcript with the injected terminal log request and the
Android readings are under `out/thyme-boot/live-log-return-run.b5mgnxdJ/`.

### Temporary startup EPSS ceiling

The optional `SOAK_POWER_PROFILE=startup-ramp` retains the daily
hardware and protective arguments. EPSS requests use the highest
available row up to 1200 MHz for the first 60 seconds from CPU
frequency setup. The effective ceiling is always the lower of the
startup and thermal caps. At expiry ordinary DVFS resumes. A host
fixture checked expiry and thermal override, including the emergency
lowest-row request. Arm64 linked with the expected kext symbol-set
failures, and 22 host soak tests passed.

Kernel `8bf0ff20f827` used the same `37ff878d159c` companion and
`4e08e6434faf` loader. Android Dozing started at 26.8 °C maximum
CPU/GPU and 23.7 °C battery. This was cooler than the daily profile
comparison at 31.1 °C and 28.5 °C. The initial EPSS requests were
1171, 1171 and 1190 MHz. WLAN associated, SpringBoard and configd
started, and OpenSSH reported a listening socket. The host got
a route error on the first attempt and a closed SSH connection on
retry. No authenticated HDB metrics or desktop screenshot were
captured. The local pre-handoff snapshot reported 35.0 °C.

The startup limit expired at monotonic time 191.750645 s. The
minute sample read 44.8 °C at 193.436591 s. The sustained-rise
guard triggered at 58.4 °C at 196.193458 s, 4.443 s after expiry,
and handoff took 1.630 s. The battery read 25 °C at the trip.
Android boot and the `logdump` digest comparison passed.

The run reached the startup deadline and gave a short ordinary
DVFS window. The cooler start prevents a direct thermal comparison
between profiles. Service activity and a GPU frequency transition
also occurred between expiry and return. Capture matched CPU time,
idle residency, and power before drawing a causal conclusion from
the expiry. A usable screen-on desktop, locked standby and metered
input power remain open.

Console `logs/soak.23DlIXBj/kernel.log`, SHA-256
`a3c7b336ee172f2814780c07a173698a47e9a304c599178306dd0496b2137df7`.
Android and host evidence are under
`out/thyme-boot/startup-ramp-run.U3TyNUgE/`.

### Native HDB sampling during protected startup

The initial ramp image authorized the Windows WLAN address. Windows
default route selection for the phone preferred a tunnel interface.
Selecting the already authorized source WLAN address resolved an
on-link WLAN route. HDB now accepts `--bind-address` and forwards it
to OpenSSH. The nine client tests passed on both WSL2 and Windows.

The private companion `6b1b7565f7f1` used the same kernel
`8bf0ff20f827`, loader `4e08e6434faf` and startup ramp. It included
the latest CPU snapshot utility and the public key of the existing
native development client. The original device host pin and peer
restriction were verified before boot. Stock Android started at
28.4 °C CPU/GPU maximum and 25.7 °C battery.

Native Windows OpenSSH bound to the WLAN address, authenticated
with its Ed25519 key and executed commands. Two snapshots
10.491433 s apart reported all seven logical processors running.
XNU's 10 ms tick gives 38.14 core-seconds of accounted active
time and 34.58 core-seconds of scheduler idle. Active time was
52.45% of the accounted total. The snapshot brackets were 0.330
and 0.296 ms. Chip readings were 44.8 and 44.0 °C, and the
battery read 26 °C at both endpoints.

Both snapshots preceded release of the startup cap. The 1080×2340
PNG captured through the native SSH connection still showed the
boot logo, and the development unlock notification failed.
The sustained-rise guard triggered at 56.1 °C after ordinary DVFS
resumed. Handoff took 1.626 s, Android booted and the `logdump`
digest matched. This is measured startup CPU activity. Desktop
idle, standby, platform residency and input power still need
separate windows.

Console `logs/soak.mDb4SZk5/kernel.log`, SHA-256
`79230532351c5b6f0a6667eb466b2142c00b3551579bc9a7d5968b6dc0786b69`.
The snapshots and framebuffer are under
`out/thyme-boot/hdb-native-ramp-run.PTQDWUyM/`. Their SHA-256
digests are `53ee3a404d22c74eabd0797bd786cd7843f4fbe179f5c7a7acdadc876d1bac7f`,
`94b206699fd7a2263d2fc9536f7c32f60bcce582d6efbe866f77ac43e077846c`
and `efa56a30b5b78e50bb4be4173f67a932dc56d74fec60cf993a7a4bf048936913`.

### Process CPU attribution before the desktop

A RAM companion `49d2476ed3f4` differed from the source-bound
native image only in `cputop`. It kept kernel `8bf0ff20f827`,
loader `4e08e6434faf`, the startup ramp and the existing
guards. Android Dozing started at 30.3 °C CPU/GPU maximum and
27.2 °C battery. Windows authenticated over pinned SSH and ran
`cputop --profile 2 24`. Fifteen complete intervals were collected
before protected return interrupted the transport. Device-monotonic
sample start times span 158.569959–188.633242 s. The acquisition
calls covered 97–103 readable processes out of 98–104 listed.

| Process CPU result | Measured value |
|---|---:|
| Duration across complete intervals | 30.063282 s |
| Total CPU time of sampled tasks | 45.240480 core-s |
| LaunchServices daemon `lsd` | about 18.96 core-s |
| `containermanagerd` | about 10.48 core-s |
| `geod` | about 3.55 core-s |
| Median and maximum sampler acquisition wall time | 0.454 ms and 1.016 ms |
| Sampler task CPU time across the profile | 9.342 ms |

Individual entries are estimated from the profiler's rounded
per-task percentages. The table's aggregate is the direct sum of
sampled task-time deltas. It excludes unsampled or exited tasks.
The sampler CPU figure covers the observer process within the
bracket. It excludes SSH and independent kernel activity.

The two largest processes together account for about 65% of
sampled task CPU time. `geod` was briefly the top consumer
at the beginning. The last complete interval, crossing the
startup ceiling expiry at 187.329748 s, still had `lsd` and
`containermanagerd` among its main consumers. This is startup
CPU attribution and does not yet identify which operations in
either service take the time.

Backboardd declared Data Migration ready at 09:22:47.047 and
accepted the SpringBoard check-in at 09:23:33.813, about 46.8 s
later and 54.4 s after SpringBoard was spawned. The guard fired
at 60.3 °C and a battery temperature of 27 °C, 2.414 s after
expiry, and the loader handoff marker came 1.629 s after the
trip. Android boot and the `logdump` digest comparison passed.
No settled desktop was measured. Inspect the service workload
and readiness dependencies using the measured CPU distribution
before attributing it to Data Migration or changing job order.

The host fixture covered valid and unreadable tasks, observer time,
timebase conversion, argument handling and the older sampler and
snapshot formats. The arm64 companion build passed.

Console `logs/soak.PoktwFf2/kernel.log`, SHA-256
`505e323ff7345ff14ddc4926edd5c817adfa9c5cc552747612b14f76ca149160`.
Native profile `out/thyme-boot/startup-task-profile-run.lt3hGjHh/native-cpu-profile.txt`,
SHA-256
`b8a40c36f167ccecac7b79baa9e77b9a49d6328554fdf46cc14cf6776123b212`.

### BSD startup workload of LaunchServices and the container manager

The opt-in `SOAK_STARTUP_SYSCALLS=1` reads root-only cumulative BSD
call counters for `lsd` and `containermanagerd`. The disabled kernel
path skips collection. No per-call formatting, argument copying or
path logging runs during collection. Counts describe dispatches that
completed and provide no per-call CPU time.

Kernel `4c77e2404d33` ran companion `49d2476ed3f4` with the same
ramp, hardware and safety limits. Android Dozing began at 30.3 °C
CPU/GPU maximum and 27.5 °C battery. Authenticated Windows HDB
captured two counter endpoints around eight complete two-second
task intervals. Those intervals covered 16.042862 s and
32.642357 core-s of sampled task CPU. `lsd` contributed about
9.95 core-s and `containermanagerd` about 5.47 core-s. The
`cputop` task used 8.472 ms of CPU. This observer figure excludes
kernel accounting or SSH overhead.

| Process | Completed BSD calls | Errors | Missing paths or objects | Access denied |
|---|---:|---:|---:|---:|
| `lsd` | 113693 | 12798 | 8931 | 0 |
| `containermanagerd` | 50068 | 2618 | 2609 | 2 |

`lsd` completed 18793 `getattrlist`, 8916 `open_nocancel`,
7351 `open` and 5508 `getdirentries64` calls. The two open
variants contributed 6265 `ENOENT` returns. The container
manager completed 7740 `lstat64` calls, including 2601
`ENOENT` returns. It also completed 2284 calls to `mkdirat`
and 2284 to `chown`, with no errors in either group. These
associate the task CPU evidence with metadata queries, directory
enumeration and successful setup operations. Their specific paths
and the cause of repeated operations remain unverified. The RAM
boot mounts a fresh `/private/var` before applying the existing
skeleton. The staged template uses 6445 of the 16384 available
parser bytes and defines 114 directories, matching the number
reported by init. It includes the static container parents. This
excludes truncation of that template in this run. Keep the work on
a fresh data volume separate from recurring daily use.

Ordinary DVFS resumed at monotonic time 191.721047 s. The rise guard
triggered at 63.1 °C and 28 °C battery after 4.409 s. The handoff
marker came 1.601 s later. Android boot and the `logdump` digest
comparison passed. The 60 °C absolute guard uses consecutive
qualifying readings. The return message identifies the rise guard.
Desktop idle and input power remain open.

The host fixture covered feature gating, root-only access, process
matching, syscall bounds and error classes. Arm64 linked with
the established kext symbol-set failures. All 24 soak tests passed.

Console `logs/soak.WQzhPY2x/kernel.log`, SHA-256
`f60f298240bc9c8a2124c5bad8bc35c73424678442d9fd247853c2043674470e`.
Native output
`out/thyme-boot/startup-syscalls-run.iN4HAnll/native-startup-syscalls.txt`,
SHA-256
`17e664ee7bd0b14e901a9e06eda87aa2a4c263c151e63c4ec674a1ad3a5599b7`.

### Directory categories of the pre-desktop workload

The optional path probe keeps only category counters. It samples
one of every 127 selected calls per service and syscall, with a
512-sample cap for each pair. The host fixture checked path
boundaries, relative directory descriptors, sampling cadence,
root-only access and category-only output. Arm64 linked with
the expected kext symbol-set failures. All 25 soak host tests passed.

Kernel `4e3d697d9641` used companion `49d2476ed3f4` and the same
hardware profile. Android Dozing started at 30.7 °C maximum
CPU/GPU and 27.7 °C battery. The test timer was set to 55 s so
it could finish during the existing 60 s startup ramp. Over
paired native Windows HDB reads and a 12.031806 s task profile,
the sampled tasks accumulated 28.757679 core-s. `lsd` and
`containermanagerd` used about 7.28 and 4.27 core-s respectively.
The user-space sampler used 6.981 ms CPU. Kernel probe and SSH
CPU overhead were unmeasured.

| Process and sampled scope | Sample count | Outcome or detail |
|---|---:|---|
| `lsd` total | 209 | Selected lookup and open calls |
| `lsd` application bundles | 192 | 151 successes, 41 `ENOENT` |
| `containermanagerd` total | 83 | Selected lookup, create and ownership calls |
| `containermanagerd` container categories | 82 | 66 successes, 16 `ENOENT` |
| `containermanagerd` `mkdirat` in container-other | 13 | All successful |

The results tie the pre-desktop workload to application bundle
inspection and container setup. The directory categories include
the parent of a relative `mkdirat` when its directory descriptor
could be resolved. The samples do not identify individual app
files or the producer of each request. The optional separate
container inventory did not run because `/bin/sh` was unavailable.
The host listed 177 app bundles under `/Applications` in the
tested System image, with no BaiduMap entry.

The loader verified its 55 s timed return before the startup
ceiling expired. Android booted and the `logdump` digest matched.
This short diagnostic run leaves ordinary-DVFS, desktop idle,
standby and input-power measurements open.

Console `logs/soak.0PYhv3w6/kernel.log`, SHA-256
`78d4fef579744a4f9f11cea159c385290ceaac341ef6fd4bd684c0525be147de`.
Native output
`out/thyme-boot/startup-paths-run.iqh5yJ2M/native-startup-paths.txt`,
SHA-256
`c9287388967b2e75a87b3535a6d9b1c58e265ee9260f75938743b1c9812f9c3c`.

### System-volume APFS timing during application registration

Native Windows HDB collected two reads of the existing
`kern.apfs_stats` system-volume counters around six task-time
intervals. The path-sampling probe was disabled. The run reused
kernel `4e3d697d9641`, companion `49d2476ed3f4` and the startup
ceiling. Android Dozing started at 31.5 °C CPU/GPU maximum and
28.5 °C battery.

| Measurement | Change within the sampled window |
|---|---:|
| Sampled task CPU over 12.031 s | 19.251 core-s |
| `lsd` and `containermanagerd` task CPU | About 7.52 and 4.23 core-s |
| Task sampler CPU | 6.876 ms |
| APFS lookups by name hash and by directory scan | 7097 and 0 |
| APFS lock time waiting and held | 13 ms and 190 ms |
| APFS decompression | 666 calls, 124 ms |
| `lsd` system-volume lock wait recorded over 10 µs per acquisition | 2 ms |
| `lsd` system-volume `read(2)` | 7159 calls, 219 ms |

APFS timings accumulate elapsed time across calls. They can overlap
and do not account for APFS-independent VFS work, user-space CPU or
operations on the separate RAM data volume. The startup window
shows little system-volume lock wait and no directory-scan fallback.
Keep that lookup path at its current priority and investigate the
amount of application registration and container initialization
work performed each time the RAM data volume starts fresh.

After the second APFS read, the same HDB command counted 151
immediate application data directories, 16 shared app group
directories and 4 system data directories. The legacy
`/private/var/containers/Bundle/Application` directory was absent
at that time. These counts describe the partial startup state.

The phone returned on the 55 s RAM timer with thermal protections
enabled. Android completed boot and the `logdump` digest matched.
Desktop idle, locked standby, idle residency and metered input
power remain unmeasured.

Console `logs/soak.njpFhcaU/kernel.log`, SHA-256
`d606b77f0d1dfb47db04101f429ccdd020ed0202358253faa101c44a6e650a99`.
Native output
`out/thyme-boot/apfs-startup-profile-run.mfoiDtBq/native-apfs-startup.txt`,
SHA-256
`72b3cae7a1b63f56d40b1215b9eab6821ab42fc87ff7cbd1b84008430f0027f7`.

### Guarded startup without the touch-latency observer

The daily RAM arguments had `touch_lat=1` enabled during previous
power measurements. It starts a SpringBoard diagnostic worker that
wakes every 10 ms after the main loop starts. The same flag enables
trace messages on the display, GPU and input paths. Use
`SOAK_TOUCH_TRACE=0` for subsequent power measurements and record
any observer deliberately enabled for a comparison.

Kernel `4e3d697d9641`, companion `49d2476ed3f4` and loader
`4e08e6434faf` reused the staged hardware profile with a 150 s
ceiling on run time. The thermal, charge and watchdog protections
were active, with startup EPSS capping for 60 s. Android Dozing
started at 31.1 °C CPU/GPU maximum and 28.5 °C battery.

| Observation | Value |
|---|---:|
| Touch-latency log rows | 0, versus 9 in the previous 55 s run with the same kernel and companion |
| Collected native HDB task profile | 16 complete intervals over 32.082 s |
| Total sampled task CPU | 54.609 core-s |
| Sampled LaunchServices and container-manager CPU | About 20.29 and 10.95 core-s |
| User-space sampler CPU within those intervals | 12.904 ms |
| Data Migration ready to SpringBoard check-in | 45.778 s |
| EPSS ceiling expiry to rise-guard trip | 4.434 s |
| Rise-guard sensor, hottest zone, battery at trip | 61.5 °C, 61.9 °C, 29.0 °C |
| Rise-guard trip to loader handoff | 1.648 s |

SpringBoard checked in shortly before the guard stopped the run.
No HDB framebuffer was captured before return. Desktop readiness
was not established. Android completed boot and the
`logdump` digest matched. Windows HDB timed out after the
protected return with 16 complete intervals saved.

The observer-off run removes measurement activity and shows that
rapid startup heating still occurs. Duration and workload mix differ
from the shorter trace-enabled run. There is no paired electrical
or idle-residency estimate of the observer's cost, and no evidence
here for a steady-state temperature reduction. Carry the quiet
setup forward while pursuing a change in startup work.

Console `logs/soak.7YuVuAIF/kernel.log`, SHA-256
`11a110e849110dc5e4375ffaa53f07b880e3b95f03ab932433da480dd4a2fa56`.
Native output
`out/thyme-boot/quiet-touch-startup.iApdAglg/native-cpu-profile.txt`,
SHA-256
`32ea3846a2e5a824f3ec551c98c063600df0bc0bb506470db79ce3afd3514fb5`.

## Stock cooling policy and staged HakiOS response

### Stock policy measured on this Mi 10S

The archived cold boot peaked at 78.3 °C on `cpu-1-7-usr` at
34.76 s. At the same sample `cpu-1-5-usr` was 74.4 °C. CPU/GPU
maximum fell to 36.2 °C by 111.16 s, with the battery in the
28.7–29.5 °C range during the trace. These are chip measurements
and a battery measurement. They do not measure case temperature
or establish a safe HakiOS limit.

After Android returned to idle, a read-only sysfs audit on the
same phone found these enabled cooling policies.

| Stock zone | Governor | Relevant trip and cooling device |
|---|---|---|
| `cpu-1-5-step` and `cpu-1-7-step` | `step_wise` | 75 °C passive cooling through `cpufreq-hw-7`. `cpu-1-5-step` separately binds 110 °C to `cpu-isolate5`. |
| `cpu-1-5-usr` and `cpu-1-7-usr` | `user_space` | Separate notification zones with 115 and 125 °C entries. These are not HakiOS safety limits. |
| `gpuss-max-step` | `step_wise` | 95 °C passive trip bound to `thermal-devfreq-0`. |

The three CPU policies use Qualcomm hardware DVFS and `schedutil`.
Observed settled maximums were 1.805, 2.419 and 3.187 GHz for
CPU 0–3, 4–6 and 7 respectively. MIUI runs `mi_thermald` and
the QTI Thermal HAL. The vendor policy files were opaque in this
audit. Which cooling devices were active during the archived
78.3 °C peak was not captured. Evidence for the read-only audit
is under `out/thyme-boot/stock-thermal-policy/android-sysfs.txt`.
[Linux step-wise governor](https://raw.githubusercontent.com/torvalds/linux/master/drivers/thermal/gov_step_wise.c)
and [Linux CPUFreq and schedutil](https://docs.kernel.org/admin-guide/pm/cpufreq.html#schedutil).

Android also separates cooling and severity reporting from
workload management. The Thermal HAL reports severity to
framework clients, while init service triggers and task profiles
control when work starts and which resources it competes for.
For HakiOS, this supports separating required SpringBoard
dependencies from optional HakiOS-owned jobs and measuring both
before changing job ordering.
[Android thermal mitigation](https://source.android.com/docs/core/power/thermal-mitigation),
[Android init](https://android.googlesource.com/platform/system/core/+/refs/heads/main/init/README.md)
and [Android task profiles](https://source.android.com/docs/core/perf/cgroups).

The bundled thyme device tree identifies TSENS TM bases
`0x0c263000` and `0x0c265000`. HakiOS uses the documented
v2 status offset, validity bit and signed deci-Celsius value.
A settled Android sample read 30.7 °C from `cpu-1-5-usr`. This
is a reference for the named sensor, not calibration evidence
for HakiOS at the time of the trip.
[Linux TSENS v2 registers](https://raw.githubusercontent.com/torvalds/linux/master/drivers/thermal/qcom/tsens-v2.c).

### Proposed managed mode and workload controls

The strict profile skips directly from a 55 °C slope qualification
to orderly exit, often before the regular thermal governor gets
a chance to lower clocks. The 60 °C stop then uses eight samples.
The new **opt-in** `SOAK_THERMAL_RISE=staged` profile retains the
same rise detector and adds a passive response before shutdown.

| Condition in the staged trial | Action |
|---|---|
| A sensor qualifies for rapid rise at or above 55 °C | Apply a temporary cooling cap to its CPU cluster. Shared or non-CPU zones request cooling of all CPU clusters. |
| Any valid hotspot reaches 60 °C | Strengthen cooling. An excursion may settle. If the sample stays at or above 60 °C for 4 s, exit. |
| Rapid rise continues across 2 s of qualifying windows after mitigation | Exit early. |
| Any valid hotspot reaches 70 °C | Exit immediately through the independent chip ceiling. |
| Battery reaches 40 °C, or the active battery reading is missing | Preserve the battery return. Without a battery reading, use strict chip and rise conditions. |
| The trend ends and the chip cools below 60 °C | Release the temporary response after the rise hold. Restore normal DVFS with the governor's gradual cap release. |

This is a bounded engineering trial below the measured stock CPU
passive trip. Eight samples in the archived Android boot were at
or above the trial's 70 °C ceiling. The HakiOS candidate is a
conservative test of earlier cooling, and does not attempt to
reproduce the Android temperature curve. It keeps the existing
emergency cutoff, charge
protection and watchdog. It requires an active DVFS cooling driver
and the standard development chip and battery limits. Compare
strict and staged with the same eight-core setup, companion,
display mode and starting temperature. Record the mitigation
stage, TSENS windows, per-task CPU, whether the desktop presents a
frame, and whether the chip naturally cools. Keep staged opt-in
until both startup and interactive operation can be verified.
The first staged device run is recorded below.

Archived cold-data startup profiling attributes about 65% of
sampled task CPU to `lsd` and `containermanagerd` (18.96 and
10.48 core-s out of 45.24 core-s). Restored state greatly reduced
both services in the earlier controlled comparison. The two
recent guarded runs still exited with the archive restored.
The seven-core trace shows backboardd display setup before
the trip, with no completed frame or package-setup run observed.
Timing alone is insufficient to attribute that remaining burst.
Retain the existing authenticated task profiler and capture
the before-desktop interval to separate SpringBoard, backboardd,
LaunchServices, drivers and optional app setup. Avoid adding a
new blanket startup frequency ceiling.

### Lock-screen interaction and companion permissions

The later guarded display trial reached its 180 s timer despite an
unresponsive lock screen. FTS521 reported zero transfer errors, and
backboardd waited for a digitizer. The companion root was `0700` after
a local repack, which blocked access by the service accounts under
`/redwood`. At matched APFS geometry and volume UUID, restoring
`0755` made a pure repack byte-for-byte identical to the original.
QEMU reproduced the missing digitizer and then replayed a successful
swipe to dismiss the cover sheet with the corrected permissions.
The four earlier staged profile captures with the same missing
digitizer establish the measured CPU and thermal behavior of those
profiles. Interactive load, full graphics behavior and sustained
desktop thermals still require measurements with the corrected image.
[Run sequence](HISTORY-LOG.md#restore-the-lock-screen-touch-bridge-in-rebuilt-ram-images-2026-12-03)

### Command-mode copy budget at 90 Hz

The corrected-root trace calibrated the live panel at 89.169 Hz.
The 1,583-line counter with a 7.084 µs line period and an idle
start at line 1,197 gives a nominal 2.73 ms idle window. Before the
mode switch the measured 59.397 Hz period gave about 8.25 ms.
The longest shadow-to-scanout copy reported in the last eight
five-second intervals was 2.695 ms. These intervals report 123
superseded swaps and zero copies started outside an available
window by the presenter's fallback. A measured idle start and an
admission decision do not establish when each copy finished relative
to the next TE edge. Use separate visual and timing evidence at
both rates before changing the current TE margin.

A separate source review found a full-screen clear bypassing this
path. Removing the bottom layer with its set bit used to clear
scanout immediately. The presenter now clears its shadow first
and sends that clear and any remaining layers through the ordinary
copy. The direct path is used when the framebuffer has no shadow.

### First staged eight-core hardware run

A single 180 s RAM trial (`logs/soak.ZIwgB4rO/kernel.log`, SHA-256
`202b6d2f030251f28aa3ca4232a2f6f320fc3faf28d20d5679284362696ca5be`)
used the staged kernel `553f53449f22`, loader `c5d1e93600c8`,
the same restored-state scene `a009339c2f9b`, native UFS and
the 90 Hz profile. Android had a 26.5 °C battery and thermal
severity 0 before launch. The run used regular console diagnostics
with high-frequency touch and broad power tracing disabled.
The previous strict eight-core run was built from an earlier
kernel and loader. This is evidence of response within one run,
with a matched policy comparison still open.

- The first rise qualified at 59.2 °C on `cpu-1-5`. The Gold cap
  moved from row 17 to 11. The hotspot fell to 44.0 °C as the
  staged request cleared, and Gold then returned to row 17.
- A second rise started at 57.2 °C. At 61.5 °C the governor
  selected stage 2 and capped Gold to row 8. A brief 59.6 °C
  sample dropped the stage back to 1. At 62.3 °C it selected
  stage 2 again. The `cpu-1-3` hotspot remained over the
  60 °C floor for the configured four seconds and started
  an orderly return at 65.8 °C with a 27.0 °C battery. This
  was the staged sustained-hot path. The trace has no timed
  return, watchdog bite, or panic marker.
- The operator saw the lock screen and reported no touch
  response. SpringBoard finished the boot UI handoff at
  22:40:43.609. Backboardd sent the normal on-mode to the
  digitizer at 22:40:44.218, immediately before thermal
  teardown began. FTS521 initialized and logged hardware
  contacts, its first poll summary reported zero transfer
  errors, and backboardd created the touch service and read
  input. SpringBoard logged cover-sheet dismissal during
  teardown. These events establish that the controller and
  reader were alive earlier. They cannot establish reliable
  lock-screen input because the GPU was quiesced just as the
  UI became ready.
- One second into shutdown the on-chip hotspot had fallen to
  52.6 °C, then to 49.4 °C after two seconds. XNU returned to
  the loader after 2.694 s and Android completed boot. The
  drop measures shutdown, during which caps and drivers change
  together. It does not isolate the original heat source.

Frame logs confirm Adreno rendering in this window. One
SpringBoard transition frame refilled 26,305 KiB of textures
and took 169 ms end to end. Whole-process or kernel CPU
attribution was unavailable. Successful GPU command dumps
ran under the submit lock during startup and are now opt-in
via `gpu_log=1`. Fault snapshots and submit failure reports
remain enabled. The change compiled in the local worktree
and passed the QEMU checkpoint-10 smoke test. QEMU has no
thyme Adreno or display path. A future controlled boot can
run the existing
`cputop --profile 1 35` in the background just before the
launchd exec in the same scene's `etc/rc`. Correlate process
CPU times, stage markers and actual lock-screen availability.
The stock 78.3 °C trace does not identify the cause of the
remaining HakiOS rise or show that it would settle if allowed
to keep running. Leave staged mode opt-in pending evidence.

### Profiled eight-core startup (2026-12-03)

A separate 180 s timed run used the same staged kernel
`553f53449f22`, loader `c5d1e93600c8`, generation 2 RAM data
archive and 90 Hz settings as the first staged run. It added
`/redwood/bin/cputop --profile 1 35 &` immediately before
`exec /sbin/launchd.darwin` in the companion's `etc/rc`. The
companion `8979f0ef65f5` passed apfsck and the kernel APFS
reader's 971-entry census differed from `a009339c2f9b` only
on that file. QEMU verified the profiler launches and emits
samples concurrently with launchd. The phone started colder
this time, at 24.7 °C battery and 30.3 °C on the initial
HakiOS prime sensor, versus 26.5 °C and 31.9 °C respectively
in the first run. This is an attribution run, with a matched
starting temperature and interaction sequence still open.

- Three consecutive windows ending at Mach monotonic
  157.494, 158.500 and 159.515 s used **6.79, 6.86 and
  6.80 CPU cores' worth of sampled task time** respectively.
  The first of those windows included `locationd` at 181%,
  SpringBoard at 71%, `chronod` at 66% and launchd at 59%.
  Later windows included Weather, Stocks, Screen Time and
  other extensions, with no single process explaining the
  whole surge.
- Launchd recorded `CalendarWidgetExtension` spawning on
  demand under the `chronod` process domain. It held roughly
  one full core (96–104%) across all 23 recorded intervals
  from index 13 through 35. `locationd` and `geod` also did
  substantial work in parts of that interval. Task samples
  do not identify which code was executing or whether the
  widget's CPU use continued after sample 35.
- The rise detector selected stage 1 at 57.2 °C. The Gold
  cap dropped to row 11, the hotspot cooled to 49.0 °C at
  release, and the full cap resumed with a 45.9 °C reading.
  The one-minute logs settled to 40.1 °C and 37.4 °C.
  The reported battery was 25 °C. The 180 s timer completed
  and Android rebooted normally. The retained log confirms
  SpringBoard reached backboardd's boot UI handoff but does
  not verify display readiness or physical touch.
- The retained merged console has 29 complete CPU intervals
  and is missing samples 1–6. The sampler itself used 68 ms
  of CPU over the 35.9 s span. Kernel threads and interrupt
  time are outside the process ranking. Evidence is
  `logs/soak.kN1w1v4C/kernel.log`, SHA-256
  `071316d5c256b6d6741878646b97dfe886f10537554e345b860e19f16ccf5e72`.

The optional startup BSD counters now include
`CalendarWidgetExtension`. The QEMU fixture exercised the named
process with 130 failed file opens. The report included those
failures, emitted a sampled `mobile-library` category, excluded
the same fixture under another process name, and denied a non-root
read. This verifies the collection path. The phone still needs
a measurement of the real extension while it is CPU-bound.
[Capture and interpret counters](debug.md#targeted-startup-syscall-counts).

The newer graphics library handles changes
to IOSurface tail bytes in the software texture path. The
arm64 build linked and a host replay covered lengths 1–16.
That fix and the quieter GPU kernel were built separately
and were not used in this run.

### Calendar startup syscall results

An eight-core, 90 Hz staged run used kernel `14c5dcaec2f5`
and companion `a8bb75def77f` with `startup_syscalls=2`.
It restored the same generation 2 data archive. Startup began
with a 27.2 °C battery and an initial 32.3 °C prime sensor.
Stage 1 activated at 55.7 °C and cleared at 50.6 °C.
The ordinary governor reported full caps restored at 46.3 °C.
The following nominal readings were 42.0 °C and 39.7 °C,
with the battery at 27 °C in its telemetry. The timer completed
at 180 s and Android completed boot. Desktop interaction and
physical touch were outside the recorded evidence.

The restored-state load rose to 6.74–6.84 cores in three
consecutive task-profile windows. CalendarWidgetExtension was
at 99–102% of one core throughout the later displayed windows.
The console retained all five syscall snapshot pairs. Its late
counter deltas were:

| Sample indices | Mach elapsed | All BSD calls | Successful madvise | ENOENT |
|---|---:|---:|---:|---:|
| 10–20 | 10.055 s | 2593 | 2080 | 30 |
| 20–30 | 10.046 s | 3168 | 2855 | 50 |
| 30–35 | 5.032 s | 1757 | 1702 | 2 |

The repeatable late CPU use coincided with about 207 to 338
successful `madvise` calls per second. Failed file lookup
became sparse. The counters do not give the advice flavor,
memory range size, caller stack or per-call CPU cost. The
earlier system-wide burst remains distinct because its task
samples include location services and multiple extensions.
QEMU with the bundled generation 2 archive also started the
real Calendar extension and returned on its timer. Its final
report held 36 cumulative `madvise` calls and the visible
process samples reported 19–61% of one core. The emulator's
different scheduling and peripheral paths limit that comparison.

The VM probe now groups `madvise` by advice, requested range
size and elapsed handler time in the same CPU profile. A QEMU
fixture verified all five range buckets, invalid advice, and
root-only access. A CPU-bound fixture also verified the named
process's separate user and system CPU reporting. In a restored
QEMU boot, the real extension issued one successful
`MADV_FREE_REUSABLE` request in the up-to-16-KiB bucket during
the captured window. Its elapsed handler time was 0.38 ms.
The high call rate from thyme was absent from that QEMU window.
Compare the on-device handler timing with task CPU before
changing VM behavior or widget startup.
[VM probe format](debug.md#attribute-memory-advice-activity).

Evidence is `logs/soak.jc4zZpyh/kernel.log`, SHA-256
`80b62c2af16466bd6afbba15ebfc8e4c075f148ee8c379fb897a6fa38bdc009a`.
The graphics tail fix was packaged and its untimed payload
passed the offline size and loader checks. The timed run
above used the previous graphics library.

### Calendar memory advice versus task CPU

A guarded eight-core, 90 Hz run used kernel `48fad488dc08`
and companion `ce94e1bec053`, with the same restored generation
2 and `startup_syscalls=2`. There was no PID 1 smoke-test change
in this run. The preflight battery was 28.2 °C and the initial
HakiOS prime sensor was 33.1 °C. The hottest reported reading
at the stage 2 transition was 60.0 °C. It fell to 54.5 °C at
the next stage transition, and the nominal minute readings were
43.2 °C and 40.5 °C. The 180 s timer completed and Android
rebooted. This run did not verify manual lock-screen interaction.

For CalendarWidgetExtension PID 135, all 25 process samples
between VM snapshots 10 and 35 were retained. The delta was
23.950 s user CPU and 0.581 s system CPU over about 25.16 s.
The same interval had 5422 successful `madvise` calls and
0.141 s summed elapsed time in the syscall handler:

| Advice | Numeric value | Calls |
|---|---:|---:|
| `MADV_FREE_REUSABLE` | 7 | 4819 |
| `MADV_FREE_REUSE` | 8 | 533 |
| `MADV_WILLNEED` | 3 | 70 |

Of the `MADV_FREE_REUSABLE` calls, 4109 requested up to 16 KiB.
The userspace CPU share was about 98%, and even the summed
handler elapsed time was under 1% of the sampled task CPU time.
This points to repeated userspace work associated with reclaim
and reuse, with the caller and its exact work still unidentified.
Do not change the VM semantics based on frequency alone. The
earlier concurrent startup burst still has multiple contributors.

Evidence is `logs/soak.na4cETe2/kernel.log`, SHA-256
`36134aa4f50d5421e929f733bf298d50ff241f57d2550fce378cbe9cb849e630`.

### Hardware stack sample during Calendar rendering

A separate protected eight-core run used the same kernel and
generation 2 data archive, adding a single targeted
`spindump` 20 seconds after the CPU profiler started. The battery
was 26.2 °C in Android before boot. The last recorded nominal
minute reading was 38.9 °C. The 180 s timer completed and Android
returned normally. See `logs/soak.y8TcbZuU/kernel.log`, SHA-256
`05b5a1bdf7463c16678d8570e062f8363538e0802a94bcaf40dc7222da628829`.

The loader lost the beginning of the report when it trimmed the
middle of the console. Its retained call tree and binary images
identify SwiftUI, AttributeGraph and the CalendarWidget private
framework. The SwiftUI, Foundation, CoreFoundation and
AttributeGraph image UUIDs and base addresses agreed on the
shared-cache slide `0x47b9c000`. Symbol lookup resolved repeated
frames to `AG::Graph::update_attribute`,
`AG::Graph::UpdateStack::update`, Foundation's
`__PlistEncoder.box` and keyed encoding. Running leaves include
Swift and malloc's `tiny_free_list_add_ptr` and `szone_free`.
This is consistent with rendering and serialization of widget
content, with allocation churn accounting for the memory advice
seen earlier. A partial one-second report cannot determine the
total cost of every widget or whether all timelines were rebuilt.

The same local generation 2 archive contains 121
`.chrono-timeline` files. Their stored modification times are
from November 30. That establishes what the archive included.
It does not establish which timeline entries were accepted at
this boot or when the extension stopped. The earlier longer
profile observed the extension finish producing placeholders
and system load fall.
[Longer profile](#normal-dvfs-steady-state-validation-with-full-user-data-and-widget-archive).

### Remove synthetic work from a startup comparison

Process 1 normally walks the companion and devfs, creates and
removes 300 files, touches each page of a 64 MiB anonymous
mapping, starts test children, and sleeps for 200 ms to check
its wall clock. These bring-up checks precede launchd. The
optional `init_smoke=0` argument skips those checks while still
mounting the writable data volume, restoring data, loading the
injection configuration and handing off to launchd.

A QEMU comparison used the same kernel, companion and generation
2 data archive on both boots. The default completed 38 checks.
The opt-in boot logged five setup checks and reached launchd as
well. Its pre-handoff snapshot was about 0.34 s earlier in guest
time and the capture through launchd was about 61 kB shorter.
This was one pair. The result measures avoided diagnostic work
and console volume, with the effects on device power and startup
timing still to measure. The default retains the smoke tests.

## Development thermal protection

The historical daily RAM profile requested a 95 °C on-chip return
threshold. The driver allowed a nominal two-second confirmation
and reported the TSENS zone with the least margin to its own
passive trip. That choice could miss a hotter zone with a higher
trip. Tables using the older kernel retain the reported zone and
measured value. The current absolute guard and peak telemetry use
the highest valid raw TSENS reading. Regional DVFS decisions still
use each sensor's own limits. Early tests reached 60 °C long before
steady state. The current development RAM
profile therefore requests 60 °C, with the existing nominal two-second
confirmation. The regular launch preflight now requires Android's
battery reading below 40 °C and at least 40% charge.

The supplemental kernel guards enabled by this profile return to the
loader on a reported battery temperature of 40 °C or higher, or on a
sustained rapid on-chip rise. The rise guard tracks each sensor
separately. Once a sensor is at or above 55 °C, two adjacent measured
windows of 500–1,000 ms must each show at least 3 °C/s. Invalid samples
and gaps break the trend. The absolute guard, timed return, existing
25% charge protection, and emergency path provide additional layers.

These values are conservative project thresholds for current
development. Record chip, battery and device-surface evidence
separately. Use a compatible kernel build and confirm the
`thermal: supplemental guards` log before counting the battery or rate
protection as active. The build and host checks cover the logic and
argument boundaries. The real-device run below confirmed the
sustained-rise return. Battery and sensor fault paths can
be exercised through input fixtures without heating the physical
battery. [Android Thermal HAL guidance](https://source.android.com/docs/core/power/thermal-mitigation).

## Measurement conditions

Record the starting battery state and temperature, the same physical
phone and cable or meter, the connected charger and charging state,
and the radio and SIM configuration. Match display state, brightness
and refresh rate for both OSes in screen-on comparisons. Capture locked
standby separately. Wait for the phone to reach a comparable starting
temperature between boots and retain the startup trace independently
of the steady-state interval.

Use measured input voltage and current for device input power. When
USB is connected, the battery gauge reports signed net battery
current during charging and cannot establish device input power.
For deep sleep, detach active remote debugging and use an external
meter with before-and-after residency or wake-counter snapshots.
The connected, periodically sampled Android reference below is a
Dozing observation.

## Collected data

| Observation | Conditions | Result |
|---|---|---|
| Stock Android reference | USB-powered, 99% charge, Dozing, 12 samples at about 10 s intervals | CPU/GPU TSENS 27.8–32.7 °C, battery 27.2–27.5 °C. Net battery current reported 0.0–5.4 mA. |
| HakiOS Windows USB audit | Fresh guarded RAM Boot with the development USB Gadget | Hottest TSENS 73.6 °C at the first available HDB sample. Early reboot to Android verified. |
| HakiOS early trace | Fresh guarded RAM Boot with the XNU USB Gadget disabled, 65 °C diagnostic cutoff | Hottest sensor started at 37.7 °C. At nominal governor second 16, `cpu-1-3` reached 69.7 °C and the reported CPU busy counters were 1000‰ for all seven online CPUs. The guard returned control to the loader at 70.9 °C after two seconds at or above the cutoff. Android return and the logdump checksum passed. |

These observations use different display and boot states. The Android
reference is in
`out/thyme-boot/thermal-android.AIDHbXnF/android-idle.log`, SHA-256
`91fc24139e9f2824aba496f34c91c33fc88d3d057414c85423fe79710b26a649`.
The HakiOS audit evidence is recorded in the
[verification history](HISTORY-LOG.md).

Reproduce the Android sampling with the same power and display state.

```sh
devices/thyme/tools/sample-android-power.sh 12 10 > android-idle.log
```


To collect the stock kernel's CPU idle counters alongside the usual
temperature record, use the read-only idle-state option.

```sh
devices/thyme/tools/sample-android-power.sh --idle-states 6 10 > android-idle-states.log
```

The tab-separated `cpuidle` rows give the CPU, state directory, state
name, cumulative kernel-accounted time in microseconds, and entry
count. `cpuidle_uptime_seconds` provides the interval denominator.
Compare successive samples within one Android boot. A report of
`cpuidle unavailable` indicates the state attributes could not be
read. These counters describe the Linux CPUIdle driver's accounting.
Proving package-level power collapse takes hardware residency or
independent current evidence.
[Linux CPUIdle documentation](https://docs.kernel.org/admin-guide/pm/cpuidle.html).


## Separate Android phase references

Treat startup, screen-on desktop idle, and locked standby as
independent comparisons. For startup, record the pre-boot
temperature, the first visible kernel uptime, framework boot
completion, the temperature peak and the CPU-busy interval
trace. `sample-android-power.sh --boot` reads uptime, completion,
`/proc/stat` and sensor attributes without waiting for framework
services. Software restart from a cooled Android state supplies an
ADB-visible boot reference. Measuring before ADB needs a separate
capture path.

For desktop idle, wait until the launcher is foreground and input
has been quiet for at least one minute. Record brightness and the
refresh rate, where available, alongside the thermal and CPU
readings. For lock standby, record the wakefulness and display
state and collect a separate interval. CPU busy percentages use
changes in aggregate `/proc/stat` counters, treating idle and I/O
wait as idle. Align each HakiOS phase with its Android counterpart.

The stock desktop reference on 2026-11-29 used USB power and
confirmed the stock launcher before and after six samples over
59.3 seconds. CPU/GPU sensors reported 31.1–33.8 °C and the battery
30.2–30.5 °C. Aggregate CPU busy intervals were 3.6–5.3%, with a
weighted 4.1% across the window. The automatic-brightness setting
reported value 45 before and after. The panel refresh rate was
unavailable. The kernel accounted for 422.7 core-seconds in C1
and 32.3 in C0 across eight CPUs. This is a stock desktop
temperature and workload reference.

Evidence is in
`out/thyme-boot/android-home-reference.n8uB2Wg1/android-home-idle.log`,
SHA-256 `88970d93bd38e58f685fc4b57d01e72b07f12944e89fb747dad539f4afc8bae0`.

The stock locked reference on 2026-11-29 used the same USB-connected
phone in Dozing. Six samples over 57.1 seconds gave CPU/GPU
29.6–31.9 °C, battery 29.0 °C and 2.3% aggregate CPU busy.
The kernel accounted for 427.2 core-seconds in C1 and 17.1 in C0
across eight CPUs. Evidence is in
`out/thyme-boot/android-cold-reference.N74J55dJ/android-locked-idle.log`,
SHA-256 `16881febc46bbc1202f92c180257ec80147acf3c84a2b88ee3702e251bbe86d7`.

The stock startup reference used a normal Android restart from cooled
Dozing, at 31.9 °C maximum CPU/GPU and 28.7 °C battery before restart.
The 32 ADB-visible samples span kernel uptimes 14.12–111.16 seconds.
The first sample peaked at 72.4 °C across CPU/GPU. Framework boot
completion was first observed at 27.94 seconds. A CPU sensor peaked
at 78.3 °C at 34.76 seconds, and the hottest CPU/GPU reading fell to
36.2 °C at 111.16 seconds. GPU sensors peaked at 54.4 °C. Battery
temperature stayed at 28.7–29.5 °C. Aggregate CPU busy intervals
ranged from 5.0% to 98.9%, with a weighted 28.0% across the capture.

Evidence is in
`out/thyme-boot/android-cold-reference.y2qWHx2c/android-boot.log`,
SHA-256 `bbd7592975cbcac58eb4804c6c282fa70fd8226e32bfd12b034a2bf0b6edc111`.
The pre- and post-restart logdump digests matched.

ADB had no visibility before 14.12 seconds. The measured stock rise
and recovery establish a transient startup reference. HakiOS guarded
runs have ended before an equivalent settling window, and its shorter
governor traces use a different clock origin. Keep the 60 °C
development return while investigating the boot workload and
collecting matched HakiOS windows. Input power and package-level
deep sleep still require independent measurement.

## Sustained-rise return on the device

The protected 80-second run used kernel `a4e36fa8539f` and
companion `9ee09e91bfd4` with the isolated power profile, locked
startup, XNU USB Gadget disabled, and the optional cold app setup
omitted. Before switching to RAM Boot, Android was Dozing at
32.3 °C maximum CPU/GPU, 29.0 °C battery and 100% charge.

The kernel confirmed the 60 °C absolute chip threshold, 40 °C
battery threshold and sustained-rise guard. From nominal governor
seconds 9 to 11, the maximum TSENS reading rose from 36.6 to
43.2 to 56.4 °C. At the final sample, the hottest zone was
`cpu-1-3`. The same-sensor sustained-rise check returned to the
loader before the absolute threshold was reached. In that interval
the scheduler trace counted 6,327 immediate ordinary preemptions
and the estimated CPU busy time ranged from 62.4% to 100% across
the seven online CPUs. The console recorded the launchd handoff
between the nominal seconds 10 and 11 samples.

The loader reported an orderly return. Android boot completed and
the logdump digest matched. The reported battery guard was active.
The loader-fed temperature reported 29 °C through nominal second 10
and 25 °C at the final sample. Its source and freshness still need
verification for battery cutoff acceptance. The short run provides no
HakiOS desktop or locked standby baseline.

The final console is `logs/soak.fDbImRzx/kernel.log`, SHA-256
`6c574ab231d7689d9e6879033f602bfd620cbe1afcf82b8259d25c8e0d076073`.
The earliest retained guard snapshot is
`logs/soak.fDbImRzx/kernel-live.2.log`, SHA-256
`4d02603e9eab8e5f78304d3ff15b25d7dcac1dc33f67632976ab9792b4d25aaa`.
Starting conditions and the matching partition digest are in
`out/thyme-boot/thermal-safety-run.Qsxq4r6P/`.

A thermal return marker records the decision to leave XNU. The
final console still contains `cputop` samples through sampler
second 32 and a WLAN shutdown request that timed out. The thermal
thread was waiting in the ordered shutdown path and had stopped
producing the governor trace. These two clocks use different origins.
The temperature at the return decision does not bound the peak
during cleanup. Verify the decision-to-handoff interval and continue
temperature sampling through the slow shutdown stages.

## Thermal shutdown telemetry

A thermal trigger puts the CPU domains controlled by the governor
at their lowest allowed performance rows before orderly shutdown.
The cleanup runs in a separate kernel thread. The governor
continues reading TSENS and checking its critical-temperature
protection until the kernel leaves. This cap only applies after the
exit decision.

The `thermal-exit` lines use one monotonic clock starting at the
return decision. Stage markers indicate entry to state saving, GPU,
WLAN, audio DSP and sensor DSP cleanup, and the call to the final
loader handoff routine. Subtract adjacent timestamps to attribute
cleanup time. The governor prints the current maximum and the peak
over its 250 ms samples about once a second. The handoff marker
precedes the final quiesce code, so the last printed peak covers
the sampled interval only.

Kernel `8a5c5f1b5cca` with loader `28591ef0777a` and companion
`9ee09e91bfd4` used the guarded isolated, locked-startup scene with
a 45-second timer. Android Dozing started at 32.3 °C maximum
CPU/GPU and 29.5 °C battery. The rapid-rise guard fired at 57.2 °C
on `cpu-1-3`. The maximum chip reading was 44.4 °C at 1.004 s
after the decision and 38.5 °C at 29.104 s. The highest sampled
reading throughout that interval was the trigger reading. The
reported battery temperature stayed at 30 °C.

| Stage entry | Time since trigger |
|---|---:|
| Save and GPU | 0 ms |
| WLAN | 121 ms |
| Audio DSP | 11,924 ms |
| Sensor DSP | 29,868 ms |

The WLAN stage occupied 11.803 s and recorded a QMI mode-off
timeout. The span between audio DSP and sensor DSP stage markers
was 17.944 s, including the audio driver's waits before its stop
request. The scheduled timer expired during the orderly stop and
entered its own return path. The final handoff trace line was cut
short by the concurrent path. Use the complete stage markers for
latency attribution and coordinate exit ownership before treating
the handoff duration as measured.

The loader returned normally, Android boot completed and the
logdump digest matched. The WSL kernel build, rise fixture, 16
mocked soak cases and eight HDB host cases passed. The console is
`logs/soak.2Pr7OFMl/kernel.log`, SHA-256
`887845565eb0baad0d85afcb9680023db6fccfa983b9a3322a837bbb3e304c77`.
Starting measurements and digests are in
`out/thyme-boot/thermal-exit-monitor-run.fbBFS2LC/`.

## Coordinating thermal, timed and host-requested shutdowns

The thermal and low-battery guards, the run timer and the host's
`xl stop` request share one claim for the driver cleanup that can
sleep. A thermal trigger still caps frequency and monitors TSENS
when another request already owns cleanup. A timer or host stop
arriving during active cleanup allows up to two more seconds for
the existing request to finish. If it remains active, the first
such request enters the existing final quiesce path directly.
That path stops the other CPUs and quiesces the devices before
returning to the loader. The critical thermal emergency and the
explicit panic test continue to enter the panic path.

Kernel `465e180f5832` repeated the isolated locked-startup scene
with loader `28591ef0777a`, companion `9ee09e91bfd4` and the same
45-second timer. The Android start was 32.7 °C maximum CPU/GPU
and 29.7 °C battery. The rapid-rise guard fired on `cpu-1-1` at
55.3 °C. At 1.003 s the hottest reading was 41.3 °C. It was
39.7 °C at 33.110 s, the final governor sample.

The timer expired while the thermal worker was still in the audio
stage. It recorded the two-second grace period and then entered final
quiesce. The audio and sensor DSPs each acknowledged stop and their
firmware shutdown returned successfully. The loader returned, Android
boot completed and the logdump checksum matched. This run covers
the timer fallback when thermal cleanup owns the exit. Normal thermal
handoff latency and the causes of the remaining WLAN and audio delays
are still open.

Five mocked ownership cases passed, covering the regular timer and
host paths, a forced fallback, a redundant host stop, and the
explicit panic path. The kernel build, thermal guard fixture and
16 mocked soak cases also passed. Hardware evidence is
`logs/soak.ujBxJWYA/kernel.log`, SHA-256
`6d98f3445f0443741a1d7429466a11b0bf2d169123afe0e3b1dd73bf5e491914`.
Starting measurements and checksums are in
`out/thyme-boot/thermal-exit-ownership-run.JIYvFgbp/`.

## EPSS requests during thermal shutdown

The SM8250 runtime DVFS thread and thermal service share a mutex
for each cap update, row decision and EPSS request write. A device
barrier orders writes before the mutex is released. After the
thermal service sets a domain to its lowest row, the DVFS thread
can apply only a request within that cap.

With `SOAK_POWER_TRACE=1`, the thermal exit samples include
`epss_requested_rows` for the three EPSS domains. These values are
reads of the hardware request registers, in domain order. A domain
that did not initialize reports `-1`. Request readback verifies the
values submitted to EPSS. Physical frequency and residency need
their own measurement.

Kernel `c8a3d59b3097` (Mach-O UUID
`F81D82B4-8826-3AFC-B544-7F0625B5BEFF`) ran the 45-second
development profile with WLAN enabled, Bluetooth and SLPI startup
disabled, and ADSP startup delayed. Android Dozing started at
32.3 °C CPU/GPU maximum and 29.0 °C battery. The DVFS log showed
higher and lower requests for all three domains during normal startup.

| Relative to sustained-rise trigger | Hottest TSENS | Battery | EPSS requested rows |
|---|---:|---:|---|
| 0 ms | 56.8 °C | 29.0 °C | `0,0,0` |
| 1004 ms | 40.5 °C | 29.0 °C | `0,0,0` |

The orderly return reached handoff 1.330 s after the trigger.
Android boot completed, Dozing was restored, and the logdump
partition digests matched. The run verified lowest-row request
readback across two shutdown samples. Startup heating still
triggered protection before desktop steady state.

WSL2 linked the kernel with the project's expected kext symbol-set
failures. The host thermal-rise assertions and 20 soak tests passed.
Console `logs/soak.VB1TSNaf/kernel.log` has SHA-256
`b4f474829fb44c771d17ad65ef3e50425e35d747fb641da36fd6d25bd8b3ba4e`.
The Android samples and digest evidence are in
`out/thyme-boot/epss-cap-lock-run.N3V2UpxH/`.

## WLAN wait during thermal shutdown

In the timer-ownership run, the first WLAN mode-off warning
came from the send path. On thyme the QRTR transport sends
through MHI and waits for both transfer completion and the
matching QMI reply. Its normal limit was 10 seconds. A send
that begins after the WLAN service receives a stop request now
uses a one-second limit. The existing timeout path leaves
the transfer for endpoint reset and the normal PCIe/SMMU
cleanup. A transaction already in progress retains its own
deadline.

Kernel `7bf4b508ce5e` reused the isolated locked-startup companion,
loader and 45-second timer. Android Dozing started at 33.1 °C
CPU/GPU maximum and 30.0 °C battery. WLAN startup reached its
ready gate at 9.319 s, compared with 9.256 s in the preceding run.
At the thermal return, the mode-off request completed on the MHI
TX ring and the QMI reply was absent at the new limit. The console
recorded endpoint reset and WLAN service completion. The WLAN
stage took 1.158 s, compared with 11.377 s in the preceding run.
The audio and sensor stages completed and the thermal worker
called the final handoff routine 1.613 s after the trigger.
Android boot completed and the logdump digest matched.

The guard still fired during startup at 56.4 °C, with the highest
reading at 1.004 s after the trigger at 41.6 °C. The result measures
the shorter shutdown and leaves startup heating under investigation.
The WSL kernel build, 56,628 QMI assertions and 16 mocked soak
cases passed. Hardware evidence is `logs/soak.a4IVE0gv/kernel.log`,
SHA-256
`61a140769819ae72d1740708c9820a59116ed0511b0da8e2bf5a9ae4e9fbe1ad`.

## Loader battery temperature telemetry

With `power_trace=1`, `powerbattery` reports the provider, the
loader's poll counter and the temperature published by the provider.
Compare it with `powertrace battery_deci_C`, which is the kernel
value used by the governor and guards. The kernel cache and
loader query run independently at roughly five-second intervals.

A loader with temperature tracking reports `uefi-updated` when the
latest successful charger query wrote the temperature field.
`uefi-no-update` means the provider retained its previously published
value and the poll counter identifies the attempt. A reading the
firmware rewrites on subsequent polls can still come from a firmware
cache or fallback. The console reports an old loader as
`uefi-untracked`, an unavailable cache as `unavailable`, and the
separate ADSP path as `dsp`. The latter has no UEFI poll sequence.
The loader keeps the most recent value on a failed or unwritten
query. A value of -273 °C is the unavailable-temperature sentinel.

A 45-second guarded RAM Boot compiled with loader `28591ef0777a`
and kernel `1fa27834329b` started from Android Dozing at 32.3 °C
CPU/GPU maximum and 29.2 °C battery. The loader's first three
observed poll numbers each published 30 °C, and the kernel
cached 30 °C from its first valid sample. The prior 29-to-25 °C
change did not recur. These status flags confirm that the firmware
interface wrote its output, while actual battery sensor freshness
and the earlier discrepant reading remain open.

The rapid-rise guard fired again at 59.2 °C on `cpu-1-3`, after
nominal governor second 13. The console again retained `cputop`
activity through sampler second 32 during orderly shutdown.
Android boot completed and the logdump digest matched.

The XNU and UEFI builds, the guard fixture and 16 mocked soak cases
passed. Five host cases with simulated EFI responses exercised
missing, successful and failed temperature outputs and verified
that a failed response preserves the last temperature.
The hardware trace is `logs/soak.2aoZ76eb/kernel.log`, SHA-256
`c6da3be5ca93d44e6f5eae40689ebedb68994c19ee5cfdb5b00ed82e4a82d027`.
Starting measurements and digests are in
`out/thyme-boot/battery-observation-run.2E8gxEvf/`.

## Guarded HakiOS tracing

Enable a short, guarded RAM Boot using the checked companion and
kernel. Use the standard boot transport when capturing early
governor data. The development cutoff is 60 °C
on the hottest observed sensor.

```sh
SOAK_POWER_TRACE=1 SOAK_THERMAL_STOP_C=60 SOAK_USB_GADGET=0 \
  SOAK_UIM_READONLY=1 SOAK_SECS=120 devices/thyme/soak.sh
```

The governor reports `powertrace` every four governor ticks, with
nominal elapsed time, temperatures in tenths of a degree Celsius and
each CPU's measured busy time in parts per thousand. `-1` in the busy counters means no delta was available. CPU
busy time includes interrupt work. These counters measure busy time and
do not establish the power state entered during idle. The existing
battery and timer protections remain active. Stop on unexpectedly fast
heating and record the sensor, time and return outcome.

With the CPU idle instrumentation, the same opt-in trace emits
`poweridle` for each governor sample. Its columns are CPU indices 0–7.
`wfi` counts entries to the ARM wait-for-interrupt path. `irq` counts
entries to the ARM64 interrupt prologue. `ipi` and `timer` count the
corresponding handlers, which can run within an interrupt entry. Each
value is the delta since the previous sample. `-1` represents the
first sample or an unavailable CPU. WFI entry counts help verify the
scheduler's busy estimates. Measuring power-domain residency requires
separate platform counters.

`poweripi` reports send attempts by reason across all CPUs for the
same interval. `wake` and `deferred_wake` correspond to scheduler
idle wake requests. `ast` counts remote asynchronous system trap
checks, `xcall` counts regular and immediate cross-calls, and `timer`
counts requests for a remote decrementer service. `other` covers
the remaining signal types. Pending hardware interrupts can coalesce.
Compare these outgoing counts with the separately recorded `ipi`
handler calls in `poweridle`.

`powerast` classifies remote AST sends by kernel call site.
`dispatch` is the scheduler's immediate dispatch path. `stop_wait`,
`priority`, `eager`, `sfi`, and `thread_act` identify the corresponding
thread or scheduler operations. `other` includes unclassified senders.
`pending` is a subset of all AST sends. It counts sends for which the
target's AST signal bit was already set when the sender updated its signal
mask. Counters only run with `power_trace=1`.

`powersched` records the scheduler events for which `sched_ipi_action`
chose an immediate IPI. `equal_timeshare` counts ordinary preemption
decisions with a non-realtime timeshare candidate at the running
thread's effective scheduler priority. `already_urgent` counts
decisions for which the scheduler's pending urgent AST bit was
already set. These two counters are subsets of the event counts.
The scheduler mask and the target CPU signal bit in `powerast` are
separate state. The scheduler decision and outgoing send samples may
differ because they occur at different points in the path.

 and explicitly
keeps UTMI clocks awake. Compare with the gadget disabled to measure
its contribution. Correlate per-core activity with process CPU time,
interrupt and driver activity, GPU residency, and clocks and power
domains before changing frequency limits or gating policy.

The no-Gadget run reproduced the startup heating. Its retained trace
shows the sharp rise beginning near launchd service startup, after
initial GPU setup messages. This timing is a lead for attribution.
Three secondary CPU indices reported 1000‰ from the first available
delta, including the cooler part of the run. Confirm their scheduler
and hardware idle accounting before attributing individual workloads.


## Startup process and CPU pairing comparison

The two follow-up runs used kernel `af3f6eb997f4`, companion
`f2573e9c268f`, the standard loader transport, an 80 s timer and a
60 °C cutoff. The companion ran `cputop 1 75` before handing PID 1
to launchd. An `etc/quiet` marker was present in both runs. Thousands
of launchd entries still appeared, so this did not isolate log output.

| Observation | Default pairing | Independent CPUs with `small_cores=0` |
|---|---|---|
| Android starting CPU/GPU maximum and battery | 31.9 °C and 28.7 °C | 33.1 °C and 29.5 °C |
| HakiOS first hottest reading | 39.7 °C | 40.5 °C |
| CPU indices 4–6, reported busy time at nominal seconds 1–9 | 1000‰ each | 0‰ each |
| Hottest sensor at thermal return | `cpu-1-3`, 67.0 °C | `cpu-1-3`, 68.1 °C |

Suppressing the pairing removed the early full-utilization readings
for the slower CPU indices, and both configurations still overheated
during startup. The busy counters are scheduler estimates. Compare
them with hardware idle entry and wake counters before drawing
conclusions about actual residency. A sustained workload remained
visible in `lsd` and `containermanagerd`. In the independent case
`CommCenter` briefly used 140% of one CPU. These observations identify
workloads for further isolation. Neither run reached steady-state
idle or completed a full UI session.

Boot-time snapshots preserved the thermal return marker when the end
of the kernel log omitted it. With `SOAK_POWER_TRACE=1`, the script
copies those snapshots into the soak evidence directory and reports an
early power-guard exit as a failed timed soak. Both runs returned to
Android, and the complete logdump partition hash matched in each run.

See [verification history](HISTORY-LOG.md) for the two trace hashes.

## SDX55 startup isolation

The follow-up boot kept kernel `af3f6eb997f4` and companion
`f2573e9c268f` with independent CPUs (`small_cores=0`), the 80 s RAM
timer, the standard loader transport and the 60 °C thermal guard. The
only boot argument changes were `pcie2_test=0 pcie2_bhi=0 pcie2_mhi=0`.
This skips the PCIe2 initialization probe and omits the loader's
baseband device-tree node. The captured boot arguments confirm the
profile. The retained trace has no SDX55 initialization messages or
`CommCenter` CPU samples.

| Observation | SDX55 startup enabled | SDX55 startup skipped |
|---|---|---|
| Android starting CPU/GPU maximum and battery | 33.1 °C and 29.5 °C | 33.5 °C and 30.5 °C, Dozing |
| HakiOS first hottest reading | 40.5 °C | 40.9 °C |
| First retained sample above the 60 °C cutoff | 66.2 °C at nominal second 16 | 63.9 °C at nominal second 14 |
| Highest retained sample and guard return | 68.1 °C and 68.1 °C | 68.5 °C and 67.0 °C |
| Sustained startup workload | `lsd` and `containermanagerd` | `lsd` and `containermanagerd` |

The rapid temperature rise reproduced with the SDX55 startup path
skipped. Both runs hit the cutoff before the UI or steady-state idle.
The run-to-run variation includes a different starting battery
temperature. No power reduction is claimed from this comparison.

The no-modem run returned to Android with a matching logdump
partition checksum. It retained the Android starting sample in
`out/thyme-boot/thermal-no-modem.M7WBiIkn/android-before.log`, SHA-256
`8cb9cdae0e739ddce8851e2a83b06bde283621f7ea6e0484fda93c8f1b7f48e2`. The corresponding guard marker and trace are indexed
in the [verification history](HISTORY-LOG.md).

## CPU idle entry and interrupt counts

A guarded RAM Boot used kernel `dce9fb8a9d31` with the idle counters
enabled, companion `f2573e9c268f` and the same SDX55-disabled profile.
Stock Android Dozing started at a 34.2 °C CPU/GPU maximum and 30.5 °C
battery reading. HakiOS started at 41.3 °C. The kernel kept its default
DDR bandwidth request of 16,383 on MC0 and SH0.

| Nominal governor sample | Hottest TSENS | Busy CPU counters | WFI entries | Interrupt entries | IPI handler calls | Timer handler calls |
|---|---|---|---:|---:|---:|---:|
| 15 s | 65.8 °C | Seven at 1000‰ | 0 | 16,065 | 11,243 | 5,000 |
| 16 s | 69.3 °C | Seven at 1000‰ | 0 | 20,147 | 14,752 | 5,526 |

Counts are summed across the seven online CPUs for each sampling
interval. Handler counts and interrupt entries overlap. Earlier
samples showed WFI entries on the online CPUs. The two hottest
intervals had no WFI entries on any CPU, while IPI handling increased.
The trace narrows the investigation to active startup work and the
origin of the cross-core signals. The max DDR vote is another
independent variable that can be removed using `ddr=0` while keeping
the CPU frequency policy active.

The guard returned at 69.3 °C. Android boot and the logdump checksum
passed. See the [verification history](HISTORY-LOG.md) for the trace
hash.

## DDR bandwidth request isolation

The next boot added only `ddr=0` to the instrumented profile above.
That argument skips the kernel's MC0/SH0 bandwidth vote and retains
the firmware's requests. The trace confirmed the argument and
continued EPSS DVFS transitions with `cpufreq=1`. The kernel, companion,
standard loader transport, `small_cores=0`, disabled SDX55 startup,
80 s timer, 60 °C thermal cutoff and 25% battery guard were shared.

| Observation | Kernel request of 16,383 | Firmware request only |
|---|---|---|
| Starting Android CPU/GPU maximum | 34.2 °C | 33.5 °C |
| Starting Android battery | 30.5 °C | 30.5 °C |
| First hottest HakiOS reading | 41.3 °C | 40.5 °C |
| Hottest reading at nominal seconds 15 and 16 | 65.8 °C and 69.3 °C | 63.1 °C and 62.7 °C |
| Interrupt entries at nominal second 16 | 20,147 | 17,717 |
| IPI handler calls at nominal second 16 | 14,752 | 12,346 |
| WFI entries at nominal second 16 | 0 | 0 |
| Guard return | 69.3 °C, `cpu-1-3` | 64.2 °C, `cpu-1-1` |

The guard returned at a 5.1 °C lower reading with the firmware requests,
starting from a 0.7 °C lower Android CPU/GPU maximum. Both boots
still reached full measured CPU busy time with zero WFI entries
and ended at the thermal guard during startup. The results are a
single paired run. Repeating the comparison and measuring device input
power are required for a quantified power effect. The shipping DDR
policy is unchanged pending those checks. Android boot and the
logdump checksum passed. Early return limited these runs to loader
and kernel evidence. A simultaneous HDB, SSH or USB user-space trace
remains open.

The firmware-only run's Android sample is in
`out/thyme-boot/thermal-ddr-firmware.gm1xMZRq/android-before.log`,
SHA-256
`fa39439e2dd9ff0dd67c72b3955fc5bdb558cf72f6ac6cdb73a7b7c5db887db0`.
The guard snapshot is indexed in the [verification history](HISTORY-LOG.md).

## Cross-core signal attribution

Kernel `d2b311a42d5d` added opt-in outgoing IPI counters to the
same guarded `ddr=0` profile with companion `f2573e9c268f`. The
stock Android starting CPU/GPU maximum was 34.2 °C and battery
temperature 30.5 °C. The HakiOS first hottest sample was 36.6 °C.

| Nominal governor sample | Hottest TSENS | WFI entries | IPI handler calls | Remote AST send attempts | Deferred idle wake send attempts |
|---|---|---:|---:|---:|---:|
| 9 s | 37.4 °C | 3,093 | 428 | 0 | 429 |
| 15 s | 59.2 °C | 1,402 | 9,009 | 8,461 | 615 |
| 16 s | 69.3 °C | 0 | 9,848 | 9,933 | 0 |
| 17 s | 63.1 °C | 0 | 12,377 | 12,516 | 0 |

Cross-calls, remote decrementer requests and other send types were
zero in these intervals. Early IPIs were dominated by deferred wake
requests. The two hottest busy intervals were dominated by
`cause_ast_check()` signals. These counts identify the outgoing
signal path. Multiple kernel call sites use it, including scheduler
preemption, priority changes and thread suspension. Isolating the
call sites and measuring their CPU time remains open.

The guard returned at 61.9 °C. Android boot and the logdump checksum
passed. See the [verification history](HISTORY-LOG.md) for the trace.

## Launchd handoff timing control

The paired run kept the same `d2b311a42d5d` kernel and guarded
`ddr=0` profile. The companion changed from `f2573e9c268f` to
`4b0e4b5feddd`. Its file tree differed only by `sleep 18` inserted
between the start of `cputop` and `exec /sbin/launchd.darwin` in
`redwood/etc/rc`. The console recorded both commands. The delayed
run started from Android Dozing at a 33.5 °C CPU/GPU maximum and
30.5 °C battery temperature.

| Observation | Immediate handoff | Handoff with 18 s delay |
|---|---|---|
| Handoff seen between nominal governor samples | 10 s and 11 s | 28 s and 29 s |
| Highest HakiOS reading before handoff | 41.3 °C | 45.5 °C |
| First large remote AST burst | 5,404 attempts at 11 s | 4,845 attempts at 30 s |
| First sample above the 60 °C cutoff | 69.3 °C at 16 s | 66.6 °C at 35 s |
| Guard return | 61.9 °C after the 17 s sample | 63.5 °C at 36 s |

The beginning of the large AST burst and the first sample above
60 °C each moved 19 nominal governor seconds. Both runs still
recorded zero WFI entries on all seven online CPUs during their two
last sampling intervals. The result localizes the steep temperature
rise to the workload following the handoff. Individual launch jobs,
scheduler events, and the contribution of each driver still need
attribution. Both runs had `ddr=0` and exceeded 65 °C, so the prior
64.2 °C return reading is a single-run observation.

The delayed run completed the Android reboot and matched its logdump
checksum. Its starting sample is in
`out/thyme-boot/thermal-ipi-delay.9h8j9WKe/android-before.log`,
SHA-256
`3c309dfc2cd7a380acb032696056b9b70ca720fb215787eb146cc1397f3258c9`.
See [verification history](HISTORY-LOG.md) for the guard snapshot.

## Console log mirroring during startup

The ARM console drains the terminal output in transfers of up to
80 bytes. The loader log mirror used to acquire its global lock and
mask interrupts for every byte in a transfer. It now sends the
masked 7-bit output to the loader log in one call per transfer.
The mirror still drops carriage returns and handles embedded
NUL bytes by length. A host check with address and undefined
behavior sanitizers compared byte-by-byte and block writes across
the head and ring boundaries. It also checked lock counts and
restoration of interrupt state.

Kernel `43f73c473889` (Mach-O UUID
`9B55F5D5-39D1-3C5C-A5A9-F75E80170BCC`) reused the loader,
companion, and guarded profile of the EPSS request check, with
Adreno and WLAN enabled. Android Dozing started at 32.7 °C
CPU/GPU maximum and 29.2 °C battery. The previous boot started
at 32.3 °C CPU/GPU maximum and 29.0 °C battery. Both first
HakiOS governor samples read 36.2 °C.

The new run retained the launchd handoff and a 209-byte
`cputop` line spanning more than two terminal transfers.
It reached 47.5 °C at nominal governor second 10 and triggered
the sustained-rise guard at 55.7 °C, compared with 48.7 °C
and 56.8 °C in the earlier build. Both boots stopped before
desktop steady state. Measuring a thermal or input-power
effect from batching needs additional matched observations.

The thermal worker reached handoff in 1.301 s, Android boot
completed, and the logdump digests matched. WSL2 linked the
kernel with the project's expected kext symbol-set failures.
The host thermal-rise assertions and 20 soak tests passed.
Console `logs/soak.L7QwlqQK/kernel.log` has SHA-256
`986ccd13f923fa69b8ffc8198e1041773a11c204fdcb00b5c9598eaf01ff81a1`.
Start samples and the comparison are under
`out/thyme-boot/console-write-batch-run.BLtyeSM4/`.

## Early launch workload in recent guarded runs

Three recent guarded runs used companion `9ee09e91bfd4` with
automatic unlock suppressed, explicit development network setup
delayed and the optional cold app setup omitted. The most recent
scheduler window before the launchd handoff reported at most
five immediate ordinary preemptions. The first large post-handoff
burst and first complete user-space CPU report were nearby:

| Console | First large scheduler window | Immediate ordinary preemptions | First `cputop` aggregate |
|---|---:|---:|---:|
| Battery telemetry `soak.2aoZ76eb` | Nominal second 11 | 6,033 | 407% |
| Shutdown sampling `soak.2Pr7OFMl` | Nominal second 12 | 4,491 | 421% |
| Timer ownership `soak.ujBxJWYA` | Nominal second 11 | 5,171 | 414% |

The first user-space reports put SpringBoard at 65–82% of one core,
locationd at 54–59%, and logd_helper at 45–52%. Several other jobs
were already active, including wifid. The user-space and kernel
samplers have separate start times and different accounting.
These observations identify a multi-process launch window and do
not attribute the remote preemptions to individual processes.
The `powerproc` trace extends that measurement when `power_trace=1`.
It counts immediate ordinary preemption decisions with an available
candidate thread. Each interval reports up to four PIDs for each
role. The sender is the task on the CPU taking the scheduling
decision. The candidate is the task whose thread triggered that
decision. Counts describe scheduling activity, while CPU time
comes from the workload sampler. The last bucket counts unknown
PIDs and PIDs 256 or higher. The two columns are independent
distributions. They do not encode sender-to-candidate pairs.
Resolve PIDs with the launch and `cputop` logs from the same boot.

Kernel `4ac79d1a769e` kept the same companion and 45-second
guarded profile. Stock Android Dozing started at CPU/GPU 32.7 °C
maximum and battery 30.2 °C. At nominal governor second 11 the
independent scheduler counter and each PID distribution reported
2,122 preemptions, with no overflow. The launchd and `cputop`
logs from the same boot provided these names.

| Role | Highest counts in that interval |
|---|---|
| Sender | SpringBoard 243, wifid 226, locationd 179, kernel_task 172 |
| Candidate | kernel_task 588, wifid 239, usermanagerd 201, SpringBoard 149 |

The largest sending process accounted for 11.5% of the events.
Kernel candidates accounted for 27.7%. The independently timed
first `cputop` interval reported 409% total CPU time across the
active processes, including SpringBoard 74%, locationd 59%, and
logd_helper 46% of one core. The trace supports investigating
multiple participating processes and splitting `kernel_task`
by thread. It does not identify a single cause of the heat or
measure the overhead of instrumentation.

The sustained-rise guard fired at 55.3 °C and the worker entered
final handoff after 1.456 s. Android boot completed and the
logdump checksum matched. The kernel build and 16 mocked soak
cases passed. Evidence is `logs/soak.aT2DqIPB/kernel.log`, SHA-256
`cd9e15d8073b3b1e28c7f0f925a77d994ac030ae5e21d0b5bad3a81740513892`.
Starting measurements and checksums are in
`out/thyme-boot/startup-ipi-process-run.GoVJUA0E/`.

### Kernel thread candidates

When `power_trace=1`, `powerkthread` splits the PID 0
candidate count by XNU thread ID. It records the four most
frequent IDs in each sampled interval and a separate overflow
count for IDs 1024 and above. Each reported entry offset is
relative to the link-time `__TEXT` segment. Resolve it against
the symbols of the exact kernel used for the run. A zero offset
means the entry was unavailable. The entry names the thread's
initial routine. A worker may execute multiple callbacks, and a
preemption count does not measure CPU time.

Kernel `c7b370f654fe` used the original helper-enabled companion
`9ee09e91bfd4` and the same 45-second protected scene. Android
started at 33.1 °C CPU/GPU maximum and 30.5 °C battery. Kernel
thread totals matched the separate PID 0 totals in both hot
intervals, with no out-of-range IDs.

| Nominal sample | Maximum TSENS | All immediate ordinary preemptions | PID 0 candidates | Most frequent kernel thread entries |
|---|---:|---:|---:|---|
| 12 s | 53.3 °C | 3,993 | 1,215 | ADSP startup 342, SLPI startup 139, Wi-Fi LinuxKPI workers 102 and 97 |
| 15 s | 56.1 °C | 5,494 | 1,920 | XNU MPSC queue worker 501, Wi-Fi LinuxKPI workers 144 and 136, ADSP link worker 141 |

The ADSP and SLPI startup workers together accounted for
39.6% of PID 0 candidates in the first hot interval and 12.0%
of all immediate ordinary preemptions in that interval. The
second interval had a different distribution. The MPSC entry
is shared by multiple queues, and the LinuxKPI entry is shared
by multiple Wi-Fi workers. These counts narrow the next startup
controls. CPU time and the thermal effect of those controls remain
to be measured.

The rise guard fired at 60.7 °C. The orderly worker called
handoff after 29.149 s. Android boot completed and the logdump
digest matched. The kernel build and 16 mocked soak cases passed.
The kernel and DWARF matched UUID
`7339984A-9EB7-3628-85FF-6EAB94DF1834` and the symbol
resolution is in `out/thyme-boot/startup-kernel-worker.UVaBswPB/worker-symbols.txt`.
Console `logs/soak.va9jUzH8/kernel.log`, SHA-256
`88db931c9c641ecfd1d912913b2b38a9e8a4b1790f078359f613a66ab177cde6`.
Starting measurements and checksums are in
`out/thyme-boot/startup-kernel-worker-run.BBwvsWiK/`.

### Audio DSP startup offset

The trial added `SOAK_ADSP_DELAY_S=12` to the same 45-second
isolated, locked-startup scene. It used the same companion
`9ee09e91bfd4` and loader `28591ef0777a` as the thread-attribution
reference. The kernel `67625a2c7e8b` added the cancellable delay.
The reference kernel `c7b370f654fe` used immediate ADSP startup.
The Android start was 33.5 °C maximum CPU/GPU and 30.2 °C
battery, compared with 33.1 °C and 30.5 °C in the reference.

| Nominal governor second 12 | Immediate ADSP | ADSP held |
|---|---:|---:|
| Maximum TSENS | 53.3 °C | 49.0 °C |
| Immediate ordinary preemptions | 3,993 | 2,239 |
| PID 0 candidates | 1,215 | 603 |

The kernel logged the hold and cancelled the audio DSP worker
before firmware bring-up. The same sample had about 44% fewer
preemptions. Rapid heating persisted and the guard fired at
56.4 °C between nominal seconds 13 and 14. The reference
fired at 60.7 °C after nominal second 15. This pair samples
different points in a transient startup workload. The paired
comparison below holds the kernel image fixed.

The worker entered handoff 1.419 s after the trigger. Android
boot and logdump digest comparison passed. The kernel build and
17 mocked soak cases passed. The console is
`logs/soak.RwesCBvN/kernel.log`, SHA-256
`bdb474bf5e11d7ff6856a47fa02c5937eae702603d7d4278a56cc19e993ec861`.
Starting measurements and checksums are in
`out/thyme-boot/thermal-adsp-delay-run.Bx10Hmp3/`.

A follow-up with delay 0 repeated the same kernel `67625a2c7e8b`,
companion, loader, 45-second timer and thermal profile. Its
Android starting conditions were 33.8 °C maximum CPU/GPU and
30.5 °C battery.

| Observation | Same kernel, no hold | Same kernel, 12-second hold |
|---|---:|---:|
| Immediate ordinary preemptions in nominal seconds 11–12 combined | 7,166 | 3,823 |
| PID 0 candidates in those two windows | 1,884 | 1,055 |
| Highest sampled TSENS at nominal seconds 11–12 | 53.7 °C | 54.1 °C |
| First `cputop` aggregate | 417% | 389% |
| Sustained-rise trigger | 58.8 °C | 56.4 °C |

Holding ADSP reduced ordinary preemptions in this early pair of
windows by 46.7%. The maximum sampled chip temperatures in the
same window were close. Both profiles triggered the sustained-rise
guard during startup. This single pair supports a contribution to
early scheduler activity and leaves sustained thermal benefit
unverified. The earlier reference comparison remains above.

Normal ADSP startup reached the handoff call 29.561 s after the
trigger. Android boot and logdump digest comparison passed.
Console `logs/soak.phuPh4As/kernel.log`, SHA-256
`c47477f04ea34e8850c73dabe82069b4d82e6d35945908f62e2843833a7ce9eb`.
Starting conditions and checksums are in
`out/thyme-boot/thermal-adsp-immediate-run.XGuQG0jQ/`.

### Early boot with both DSPs held out

A separate cooler-start run used the same kernel `67625a2c7e8b`,
companion and 45-second profile. A temporary diagnostic wrapper
replaced `slpi=1` with `slpi=0` and kept the existing 12-second
ADSP hold. The kernel console confirmed both arguments and
recorded no audio or sensor DSP startup before the thermal
trigger. Its stock Android start was 28.8 °C CPU/GPU maximum
and 25.7 °C battery. This is an isolation run with a cooler
start than the pair above.

Hottest TSENS reached 53.7 °C at nominal second 11. At second
14 it reached 56.1 °C and triggered the rise guard. That window
recorded 8,690 immediate ordinary preemptions. `launchd`
accounted for 1,683 sender events, `backboardd` for 764 and
`cfprefsd` for 482. In the candidate role, PID 0 accounted
for 3,226 events. The XNU MPSC worker (TID 105) accounted for
1,225 of those. Its queue and callback are open. This confirms
the early heat burst also occurs with both DSPs inactive.

The worker called final handoff 1.364 s after the trigger.
Android boot completed and the logdump digest matched. The host
wrapper did not finish its checksum step, so the post-return
digest was collected separately from the booted Android before
any further boot test. Console `logs/soak.aFEJaPPS/kernel.log`,
SHA-256 `899726d50f5a05915d0e22163d724788ec19805cf3606e2571d77631a7771530`.
Starting conditions and checksums are in
`out/thyme-boot/thermal-sensor-dsp-control-run.cyQzrsm8/`.
The one-argument wrapper is in
`out/thyme-boot/thermal-sensor-dsp-control.4vljHUuM/`.

### Deferred deallocation queue work

With `power_trace=1`, `powermpsc` reports completed work batches
from queues registered with XNU's deferred deallocation daemon.
The report includes the owner thread ID, callback offset within
`__TEXT`, work item count, and CPU time counted on the worker.
Resolve the callback with the UUID-matched kernel and debug
symbols. The report measures completed batches from up to 12
registered queues, and time can be attributed to a later window
when a batch crosses a sample boundary. The scheduler's candidate
count remains an independent measure of those threads becoming
runnable.

Kernel `7317d638c96c` ran with companion `9ee09e91bfd4`, a
45-second guarded scene, `slpi=0` and the 12-second ADSP hold.
Android Dozing started at 30.0 °C maximum CPU/GPU and 27.0 °C
battery. This is a queue attribution run with its own starting
conditions.

The trace tied TID 105 to the deferred deallocation daemon. At
nominal second 14 it was the candidate in 984 of 7,945 immediate
ordinary preemptions. Its completed child batches in that window
were:

| Callback | Items | Measured worker CPU time |
|---|---:|---:|
| `turnstile_deallocate_queue_invoke` | 1,295 | 1.052 ms |
| `thread_terminate_queue_invoke` | 27 | 3.031 ms |
| `smr_deallocate_queue_invoke` | 19 | 0.166 ms |

The three completed batches total 4.249 ms of worker CPU time.
These figures separate the high rate of candidate events and
turnstile items from the time spent processing the recorded
batches. They exclude interrupt, dispatch and uncompleted-batch
cost. The earlier nominal second 11 sample recorded 22.230 ms
in the thread termination batches, so the activity varied by
phase. Total boot thermal attribution remains open.

The guard fired at 55.3 °C. Android boot and logdump digest
comparison passed. WSL kernel build and 17 mocked soak cases
passed. The matched kernel and DWARF UUID is
`1B7D9120-B228-3D4B-A516-8BCB11665430`. Callback evidence is
`out/thyme-boot/startup-mpsc-work.f3nIn2du/mpsc-work-report.txt`.
The console is `logs/soak.FDI1WIzj/kernel.log`, SHA-256
`dd4d8848d6d5b448d38e363d66f66240d70da036af6678f2f572db4c14415ff0`.
Starting conditions and checksums are in
`out/thyme-boot/startup-mpsc-work-run.UDUKsxLV/`.

### Turnstile wakeup batching trial

Setting `turnstile_batch=1` with `power_trace=1` delays the
turnstile deallocation queue's first notification of the shared
deferred deallocation daemon by a requested 2 ms. The MPSC
queue's existing pending-wakeup state prevents later arrivals
from moving the deadline. Other child queues can still notify
the shared daemon directly. `powermpsc wakeups` counts forwarded
child notifications. That count describes a different event from
CPU preemption candidates.

The timed host profile enables the trial with
`SOAK_TURNSTILE_BATCH=1` and requires `SOAK_POWER_TRACE=1`.
The default forwards notifications directly. Timer delivery and dispatch may
add latency after the requested deadline.

A guarded 45-second RAM Boot used kernel `6a1a7b7a9c5c` (Mach-O UUID
`60D9CF9A-7CB5-33C0-8D68-0216497F71B4`), with automatic unlock
suppressed, `slpi=0` and `adsp_start_delay=12`. The preceding
attribution run used the same profile on kernel `7317d638c96c`.

| Measurement | Earlier attribution run | Batching trial |
|---|---:|---:|
| Android before reboot, maximum CPU/GPU | 30.0 °C | 30.3 °C |
| Android before reboot, battery | 27.0 °C | 27.5 °C |
| Immediate ordinary preemptions at nominal governor second 14 | 7,945 | 4,703 |
| Deferred deallocation daemon candidates in that interval | 984 | 129 |
| Completed turnstile work items in that interval | 1,295 | 619 |
| Forwarded turnstile notifications in that interval | — | 139 |
| CPU time of completed turnstile callbacks | 1,052 µs | 274 µs |
| Sustained-rise guard trigger | 55.3 °C | 58.8 °C |

The trial recorded about 4.5 turnstile items per forwarded notification during
that interval. The builds, starting temperatures and observed workloads
differed. Rapid startup heating still triggered protection before desktop
steady state. The thermal worker reached handoff 1.371 s after the trigger.
Android completed boot and the pre- and post-run logdump digests matched.

The kernel built in WSL2 and all 18 host soak tests passed. Console
`logs/soak.WrmKyn2x/kernel.log` has SHA-256
`02702644de9aa81ffc90e2f32d68b5cc389f743087c576f421be046f9ba21e2b`.
The local run directory is
`out/thyme-boot/startup-turnstile-batch-run.4oCFqeXt/`.

#### Same-kernel control

The control reused the exact kernel, loader and companion artifacts, profile,
and guard settings. The boot command line omitted `turnstile_batch=1`.
Both Android starts were Dozing at 100% charge on USB. The major late
preemption bursts fell in different nominal sampling windows.

| Measurement | Batching off | Batching on |
|---|---:|---:|
| Android before reboot, maximum CPU/GPU | 30.7 °C | 30.3 °C |
| Android before reboot, battery | 27.7 °C | 27.5 °C |
| First HakiOS governor sample, maximum TSENS | 34.2 °C | 37.7 °C |
| Nominal governor window of the late burst | 13 s | 14 s |
| Immediate ordinary preemptions in that window | 6,390 | 4,703 |
| Deferred deallocation daemon candidates | 852 | 129 |
| Turnstile work items | 1,045 | 619 |
| Forwarded turnstile notifications | 1,008 | 139 |
| Turnstile work items per forwarded notification | 1.04 | 4.45 |
| Sustained-rise guard trigger | 59.6 °C | 58.8 °C |
| Battery reading at trigger | 28.0 °C | 28.0 °C |
| Guard trigger to handoff | 1.385 s | 1.371 s |

The forwarded notification ratio supports the batching mechanism. Workload
sizes and timing differed, and H4 framing failed during Bluetooth startup
in the control. Bluetooth reached its H4 endpoint in the batching run.
A thermal comparison that isolates batching would need matched hardware
initialization. Both boots hit sustained-rise protection before desktop
steady state.

In the batched late window the Bluetooth control worker and two threads
using the WLAN shim entry were among the leading kernel candidates. The
candidate counts describe scheduler activity. Measuring CPU time and power
would require separate evidence.

Android returned to Dozing and the logdump digests matched. Control
console `logs/soak.ZRbdTKdC/kernel.log` has SHA-256
`2674ff368ddd95e237a1212fbb802685281bb8837a0385b06cf7cd5f00179caf`.
Android measurements and the interval comparison are under
`out/thyme-boot/startup-turnstile-control-run.nI1KOX75/`.

### Same-kernel Bluetooth driver startup control

Kernel `6a1a7b7a9c5c` ran with `turnstile_batch=1`, `slpi=0`,
`adsp_start_delay=12`, automatic unlock suppressed, and the same loader,
companion and thermal settings. The control used the earlier run with a
registered H4 endpoint and connected client. That run provides a positive
Bluetooth baseline after the separate H4 framing error described above.
The new run changed the radio setting from `bt=1` to `bt=0`. The boot
metadata also carries the current time and checkout-derived version label.
The recorded kernel, loader and companion hashes matched.

| Measurement | Bluetooth driver active | Bluetooth driver disabled |
|---|---:|---:|
| Android before reboot, maximum CPU/GPU | 30.3 °C | 30.7 °C |
| Android before reboot, battery | 27.5 °C | 27.7 °C |
| First HakiOS governor sample, maximum TSENS | 37.7 °C | 35.0 °C |
| Nominal governor second 11, maximum TSENS | 54.5 °C | 43.2 °C |
| Nominal governor second 14, maximum TSENS | 54.1 °C | 56.4 °C |
| Immediate ordinary preemptions at nominal second 14 | 4,703 | 6,623 |
| Sustained-rise guard trigger | 58.8 °C | 56.4 °C |
| Battery reading at trigger | 28.0 °C | 28.0 °C |
| Guard trigger to handoff | 1.371 s | 1.356 s |

The disabled profile skipped the H4 endpoint and kept the WLAN startup
request. User-space Bluetooth jobs were still present. Rapid heating
reproduced without the Bluetooth driver and stopped the run before desktop
steady state. Starting kernel temperatures and workload intervals differed,
so quantifying the driver's thermal contribution requires additional
traces and measured input power. The WLAN driver remains a separate
isolation target.

Android boot completed, Dozing was restored, and the logdump partition
digests matched. The console `logs/soak.RGQLwlAS/kernel.log` has SHA-256
`ababd86eb0a861860a3c19112d4f87d5df6bedd2bd976dace8eabfe46968f5e5`.
Starting samples and interval comparison are in
`out/thyme-boot/startup-radio-bt-off-run.WThX8XV1/`. The corresponding
host option for radio isolation is `SOAK_RADIO_PROFILE=bluetooth-off`.

### Same-kernel WLAN driver startup control

The WLAN comparison reused kernel `6a1a7b7a9c5c`, loader, companion,
and guard settings from the Bluetooth-off run. Both boots used
`bt=0`, `slpi=0`, `adsp_start_delay=12`, and `turnstile_batch=1`.
The new run used `SOAK_RADIO_PROFILE=wlan-off` to pass `wifi=0`.
The control reached the WLAN station-ready marker. The new run
recorded neither the WLAN startup request nor station readiness.
Both runs kept the usual user-space service list, including `wifid`.

| Measurement | WLAN active, Bluetooth disabled | WLAN and Bluetooth drivers disabled |
|---|---:|---:|
| Android before reboot, maximum CPU/GPU | 30.7 °C | 31.1 °C |
| Android before reboot, battery | 27.7 °C | 28.0 °C |
| First HakiOS governor sample, maximum TSENS | 35.0 °C | 35.0 °C |
| Launchd handoff between nominal governor samples | 9–10 s | 0–1 s |
| First window with thousands of immediate ordinary preemptions | 4,406 at 11 s | 3,667 at 2 s |
| Mean busy time across seven CPUs in that window | 68.8% | 69.9% |
| Sustained-rise guard trigger | 56.4 °C | 57.6 °C |
| Battery reading at trigger | 28.0 °C | 28.0 °C |
| Guard trigger to handoff | 1.356 s | 0.138 s |

Skipping WLAN bring-up also skipped its startup wait. The earlier launchd
handoff shifted the hot workload toward the beginning of the governor trace.
Rapid heating before desktop steady state reproduced with both radio drivers
inactive. The experiment leaves power draw by active radios and the normal
desktop and standby behavior open.

Android boot completed, Dozing was restored, and the logdump partition
digests matched. Console `logs/soak.P1lMbjQe/kernel.log` has SHA-256
`d8493a5e91812988bbb3073547c93ee72d841580b2797bca5c4a88cef1e12035`.
Starting samples and interval comparison are in
`out/thyme-boot/startup-radio-wlan-off-run.ECvYJ014/`.

### Same-kernel Adreno startup control

Kernel `c8a3d59b3097` ran with the same companion, loader
and guarded profile as the EPSS request check. WLAN was active,
Bluetooth and SLPI startup were disabled, and ADSP initialization
was delayed. The trial replaced `gpu=1` with `gpu=0` in the
boot command line. The reference started the Adreno 650 driver
and recorded GPU DVFS. The trial had no Adreno startup marker.
Both retained the standard loader framebuffer path.

| Measurement | Adreno startup enabled | Adreno startup disabled |
|---|---:|---:|
| Android before reboot, maximum CPU/GPU | 32.3 °C | 32.3 °C |
| Android before reboot, battery | 29.0 °C | 29.2 °C |
| First HakiOS governor sample, maximum TSENS | 36.2 °C | 36.2 °C |
| Launchd handoff between nominal governor samples | 9–10 s | 9–10 s |
| Nominal governor second 10, maximum TSENS | 48.7 °C | 46.7 °C |
| Sustained-rise guard trigger | 56.8 °C | 56.1 °C |
| Battery reading at trigger | 29.0 °C | 30.0 °C |
| Guard trigger to handoff | 1.330 s | 1.191 s |

The rapid temperature rise reproduced following launchd
handoff with the Adreno driver out of early startup. Both
boots stopped before desktop steady state. Application rendering,
GPU residency and the power impact of the normal graphics stack
need separate measurements.

The lowest EPSS request row read back for all three domains
at the trigger and 1004 ms later. Android boot completed,
Dozing was restored, and the logdump digests matched.
Console `logs/soak.nbjscclG/kernel.log` has SHA-256
`fbbc122cca2ad8741d18225692b1892b2bd73f7c3d492b01ebe2a6747a760d9b`.
Start samples and comparisons are under
`out/thyme-boot/startup-gpu-off-run.kjiNORf0/`.

### Same-kernel trial without the log migration helper

The trial used kernel `4ac79d1a769e` and the same 45-second
isolated RAM Boot with automatic unlock suppressed. The
companion tree differed only by omission of
`LaunchDaemons/com.apple.logd_helper.plist`. The trial image was
`68db438f5ab9`, compared with `9ee09e91bfd4` for the control.
`logd` still started and its request for the omitted Mach service
returned no matching service. The helper did not spawn.

| Measurement | Control | Helper omitted |
|---|---:|---:|
| Android before reboot, maximum CPU/GPU | 32.7 °C | 33.1 °C |
| Android before reboot, battery | 30.2 °C | 30.5 °C |
| Nominal governor second 10, maximum TSENS | 44.0 °C | 44.0 °C |
| Nominal governor second 11, maximum TSENS | 54.9 °C | 49.4 °C |
| Immediate ordinary preemptions at nominal second 11 | 2,122 | 1,206 |
| Kernel candidates within that count | 588 | 426 |
| First complete `cputop` aggregate | 409% | 518% |
| Sustained-rise guard trigger | 55.3 °C | 58.4 °C |

Both runs triggered the rise guard before nominal governor
second 12. The omitted job changed the workload in the sampled
window. Substantial CPU activity and rapid heating persisted,
and the first process CPU report was higher in the trial. The
samplers have different origins and independently timed windows.
The missing service also affects the experiment. This pair gives
no basis for removing the helper from the daily image.

The thermal worker called handoff 1.706 s after the trial trigger.
Android boot completed and the logdump digest matched. Trial
console `logs/soak.VqZXQfFq/kernel.log`, SHA-256
`863ef6538e792c67258935e8b752f6cc343b31283a8c7a81a83e0754682cfb94`.
The trial image and verified one-file change are in
`out/thyme-boot/thermal-logd-helper-control.l3tmVBbT/`.
Starting measurements and checksums are in
`out/thyme-boot/thermal-logd-helper-run.6VuCFX6W/`.

## Remote AST call sites

Kernel `57f6768d8fee` used the immediate handoff companion
`f2573e9c268f` and its guarded `ddr=0` profile. Starting Android
Dozing temperatures were 33.5 °C maximum for the CPU/GPU and
30.5 °C for the battery.

| Nominal sample | Hottest TSENS | WFI entries | Remote AST sends | Scheduler dispatch | Priority changes | Target signal already pending |
|---|---|---:|---:|---:|---:|---:|
| 16 s | 61.5 °C | 0 | 10,536 | 10,240 | 293 | 95 |
| 17 s | 63.9 °C | 0 | 13,744 | 13,273 | 463 | 237 |
| 44 s | 64.2 °C | 0 | 12,374 | 11,732 | 638 | 84 |

Thread activation supplied the remaining three, eight, and four
sends in these intervals. The pending count overlaps the source
columns. At second 17, the scheduler's immediate dispatch path
accounted for about 96.6% of the sends. About 1.7% of the sends
found the target's interrupt signal already pending. The next
attribution step is the scheduler event that led to immediate
dispatch. The measurement supports prioritizing that path over
coalescing sends based on an already-pending hardware signal bit.

The first burst subsided after second 17. A later burst at
seconds 43–44 caused the thermal guard to return at 66.2 °C.
Android rebooted and the logdump checksum matched. See the
[verification history](HISTORY-LOG.md) for the retained snapshot.

## Scheduler events behind the immediate AST burst

Kernel `389a84769615` reused the immediate-handoff companion and
guarded `ddr=0` profile. Android Dozing started at 33.5 °C CPU/GPU
maximum and 30.5 °C battery. The new scheduler decision counters
recorded the following sample intervals.

| Nominal sample | Hottest TSENS | Immediate scheduler dispatch sends | Ordinary preemption decisions | Equal-priority timeshare subset | Already-urgent subset |
|---|---|---:|---:|---:|---:|
| 11 s | 54.1 °C | 3,442 | 3,442 | 212 | 392 |
| 15 s | 59.2 °C | 6,874 | 6,874 | 846 | 175 |
| 16 s | 62.3 °C | 11,358 | 11,358 | 1,933 | 164 |
| 17 s | 63.9 °C | 12,632 | 12,632 | 3,272 | 252 |

The bound-thread, SMT rebalancing, spill, cluster rebalance, and
real-time decision counters were zero in all four intervals.
Ordinary runnable preemption accounted for the immediate dispatch
burst. Equal-priority timeshare preemption represented 25.9% of
those decisions in the last interval. The already-urgent share was
2.0%. These subsets describe candidate work for a targeted trial.
Measure the target's quantum state and useful preemptions before
changing dispatch semantics. Varying the launch workload is another
way to compare the CPU work and thermal response.

The guard returned at 65.0 °C. Android rebooted and the logdump
checksum matched. See [verification history](HISTORY-LOG.md) for
the retained snapshot.

## Startup job trigger control

The same `389a84769615` kernel and guarded `ddr=0` profile ran
with test companion `c9c158c1f26a`. It differed from the control
only in three launch job files. The test removed `RunAtLoad`,
`KeepAlive`, `StartInterval`, and `LaunchEvents` from `locationd`,
`RunAtLoad` and `LaunchEvents` from `routined`, and `LaunchEvents`
from `analyticsd`. All 21 listed Mach service registrations were
retained. Both runs started from Android Dozing at 33.5 °C
CPU/GPU maximum and 30.5 °C battery temperature.

| Observation | Control | Mach demand triggers retained |
|---|---|---|
| Spawn reason for `locationd` and `routined` | Speculative | Mach IPC |
| Spawn reason for `analyticsd` | Mach IPC | Mach IPC |
| First sample above 60 °C | 62.3 °C at second 16 | 60.7 °C at second 15 |
| Ordinary preemption decisions at second 16 | 11,358 | 12,279 |
| Thermal guard return | 65.0 °C | 65.0 °C |

All three jobs still started during the boot through their registered
services. The first hot sample arrived earlier in this trial and
the guard returned at the same temperature. This profile did not
improve startup heating. The test kept the stock job files in the
normal companion recipe. Android rebooted and the logdump checksum
matched. See [verification history](HISTORY-LOG.md) for the logs.

## Equal-priority first-quantum trial

`sched_equal_quantum=1` enables a boot-only scheduler trial.
At a normal remote timeshare enqueue, an equal-priority candidate
can wait for the target's existing first quantum when the target
is a running recommended primary CPU and its queues have no
higher-priority, real-time, or pending urgent work. This reuses
the first-quantum priority rule in the scheduler's context-switch
check. `powersched equal_quantum_skips` records decisions suppressed
by the trial. The test keeps the existing CPU frequency controls
and thermal and battery guards.

The guarded run used kernel `7abc843cda83` and companion
`f2573e9c268f`, with `ddr=0`, independent CPUs and Gadget and SDX55
startup disabled. The trial started from stock Android Dozing at
28.4 °C CPU/GPU maximum and 25.5 °C battery.

| Nominal sample | Hottest TSENS | Ordinary preemption decisions sent | Equal-priority quantum skips |
|---|---|---:|---:|
| 16 s | 57.2 °C | 9,124 | 1,458 |
| 17 s | 60.0 °C | 11,018 | 2,489 |
| 43 s | 60.7 °C | 11,368 | 1,272 |
| 44 s | 62.3 °C | 7,876 | 2,955 |

The trial removed immediate requests within its eligibility rule
and the device still reached the thermal guard during the second
burst. Its HDB listener reported startup shortly after the
43 s sample. Authenticated telemetry and the whole-device power
effect remain open. The prior morning control started at a
5 °C higher Android battery temperature. See the
[verification history](HISTORY-LOG.md) for the retained trace.

### Same-kernel control

A second RAM Boot kept kernel `7abc843cda83`, companion
`f2573e9c268f`, the 80 s timer and the 60 °C guard, using
`sched_equal_quantum=0`. Both Android starts were in Dozing.
The first cooldown check with a 1.2 °C battery-temperature
tolerance expired without RAM Boot. The control used a 1.8 °C
tolerance, and began at 30.0 °C CPU/GPU maximum and 27.2 °C battery.
Those readings were 1.6 °C and 1.7 °C above the enabled run.

| Observation | Control | First-quantum trial |
|---|---:|---:|
| Ordinary preemption decisions, nominal seconds 11–17 | 32,739 | 30,421 |
| Eligible requests skipped in those intervals | 0 | 4,672 |
| Ordinary preemption decisions at second 17 | 12,854 | 11,018 |
| Ordinary preemption decisions at second 43 | 11,396 | 11,368 |
| Highest retained temperature sample | 64.6 °C | 62.3 °C |
| Temperature at thermal return | 61.9 °C | 62.3 °C |

The enabled run sent 7.1% fewer ordinary preemptions in the sampled
early window. Both boots measured a second burst and ended at the
guard. The different starting temperatures and single pair leave
the thermal effect unresolved. Whole-device input power and UI
responsiveness are unverified. Both logs showed the SSH listener
starting near the guard exit. Authenticated telemetry was outside
this pair. Both boots returned to Android and the logdump checksum
matched. The mode remains an opt-in test for further validation.

## Lock-screen startup control

The developer companion used in the first-quantum pair posts an
unlock at about nominal second 35–36 and then performs an up-swipe.
Its script then joins Wi-Fi, configures DHCP and starts the HDB
listener. To isolate the lock-screen state, companion `010cdd0ec073`
replaced the first scripted gesture with `rwtouch wait 27.2` and
reused the later Wi-Fi and HDB steps. `SOAK_DISABLE_AUTO_UNLOCK=1`
also suppressed SpringBoard's independent ten-second fallback.
The delayed gesture scheduled after 165 s was outside the 80 s
RAM Boot. The console confirmed `autounlock=0` and captured no
posted unlock or cover-sheet dismissal.

Both boots used kernel `7abc843cda83`, firmware DDR requests,
`sched_equal_quantum=0` and a 60 °C thermal stop. The lock-screen
trial started from Android Dozing at 30.7 °C CPU/GPU maximum and
27.7 °C battery. The previous control began at 30.0 °C and 27.2 °C.

| Nominal governor reading | Prior unlock scene | Locked startup |
|---|---:|---:|
| Ordinary preemptions at 43 s | 11,396 | 11,906 |
| Hottest sample at 43 s | 64.6 °C | 62.3 °C |
| Thermal guard return | 61.9 °C | 66.6 °C |

The second burst reproduced with the automatic unlock paths
suppressed. In the locked trace the explicit Wi-Fi join began
after sample 38 s, and HDB was invoked after sample 42 s.
The workload at the burst still included SpringBoard,
`intelligenceplatformd`, `suggestd` and icon services. The
HDB listener recorded startup. The authenticated probe waited
until the late comparison window had elapsed and skipped the
request when the guard returned. Locked steady-state,
authenticated HDB thermal sampling and input power remain open.
Android returned with the logdump checksum intact.

## Delayed development network stage

A second locked boot reused kernel `7abc843cda83`, the isolated
profile and `autounlock=0`. Companion `eeb203bf112c` changed the
wait before the development scene's Wi-Fi join, DHCP and HDB
launch from 27.2 s to 47.2 s. This was the only file-tree change
from `010cdd0ec073`. Android Dozing started at 31.9 °C CPU/GPU
maximum and 28.7 °C battery, respectively 1.2 °C and 1.0 °C
above the earlier locked boot.

| Nominal reading | Original locked scene | 20 s network-stage delay |
|---|---:|---:|
| Ordinary preemptions at 43 s | 11,906 | 11,061 |
| Ordinary preemptions at 44 s | 10,164 | 13,166 |
| Hottest sample at 44 s | 62.7 °C | 64.2 °C |
| Thermal guard return | 66.6 °C | 64.2 °C |

The delayed scene reached the late burst and thermal return before
executing the explicit join or launching HDB. Its timed trace still
showed the application-registration and SpringBoard workloads near
the burst. This isolates the heat from the scene's explicit network
step. Normal system Wi-Fi and the rest of the system startup were
still present. Cold application setup and related system jobs are
candidates for separate isolation. Android boot and the logdump
checksum passed. The [verification history](HISTORY-LOG.md) indexes
the guard snapshot.


## Optional cold application setup isolation

With the 60 °C guard, kernel `7abc843cda83` and the same delayed
network sequence, companion `9ee09e91bfd4` omitted only the
`com.hakios.pkgsetup` launch job. The first boot began at 32.3 °C
CPU/GPU maximum and 29.7 °C Android battery and returned at
63.1 °C. A cooler replay began at 31.5 °C and 28.7 °C and
returned at 61.5 °C. Both guards fired around nominal second 17.
The cold setup job is unnecessary for the early burst to occur.
Both runs ended before the second burst window, so the effect on
that later phase remains unmeasured. See the
[verification history](HISTORY-LOG.md) for both traces.

## Initialized RAM data-volume restore vs. empty RAM data volume

To test whether the first-boot `lsd` and `containermanagerd` storm is
caused by cold `/private/var` container and LaunchServices database
creation, `userland/src/var_store.c` and `userland/src/init.c` were
extended to support single-slot file-backed archives
(`var_store save/load/show FILE`) and automatic restore from
`/redwood/share/var.store` when `var_store=1` is passed on a phone
without `/dev/rufs_darwin`. `hakios.thyme_cpufreq.c` and `soak.sh`
also added `cpufreq_startup=<seconds>` (`SOAK_STARTUP_RAMP_S=150`) to
keep the 1200 MHz startup ceiling active across a 135 s guarded boot
while preserving `thermal=1 thermal_stop=60 thermal_battery_stop=40
thermal_rise_stop=1 battery_stop=25 wdt=1`.

In Group A (empty RAM data volume, companion `b67dda3e0e4f`), the
phone booted kernel `1132e3fe55ef` with ` loader-thyme.efi`
`4e08e6434faf` and resident image `2bd9d75bca94` from Android Dozing
(`31.9 °C` CPU/GPU max, `29.2 °C` battery). Over the first 50 s of
authenticated native HDB sampling, `lsd` and `containermanagerd`
populated 176 application data containers, 31 AppGroup containers,
9 system data containers, `containers.sqlite3`, and
`com.apple.LaunchServices-4035-v2.csstore`. At the end of that window,
`var_store save /private/var/tmp/var.store` wrote a real, verified
archive on device (`16,471` entries, `335,443,296` bytes, CRC
`0xd79f2f07`; SHA-256 `45975c7bc1650d2e5a3a94a7a5a31ed5b405665a2d209e697d56c2daf7c2369d`).
Pruning transient radio/map/poster/biome caches via `var_store`'s
`SKIP[]` list produced a `31,958,384`-byte archive (`12,209` entries,
CRC `0xeeadd09d`) retaining all 176 application containers, 31
AppGroup containers, 9 system containers, PluginKit containers,
LaunchServices `.csstore` databases, and `containers.sqlite3`.

In Group B (restored RAM data volume, `SOAK_VAR_STORE=1`, companion
`9db7a089056d`), `init` unpacked `/redwood/share/var.store` (`5,363`
directories, `1,288` files, `30,154,939` bytes, `9` symlinks) into
`/private/var` before `launchd` started, and verified `/private/var/hakios-stamp`
(`written by run of 1796016202`).

| Metric (50 s native HDB window) | Group A (Empty `/private/var`) | Group B (Restored `/private/var`) | Change |
|---|---:|---:|---:|
| `lsd` `getattrlist` calls | 50,258 | 38 | -99.92% |
| `lsd` `open` + `open_nocancel` calls | 34,290 | 296 | -99.14% |
| `lsd` `getdirentries64` calls | 11,089 | 31 | -99.72% |
| `lsd` `pread` calls | 12,503 | 89 | -99.29% |
| `containermanagerd` `mkdirat` calls | 5,075 | 63 | -98.76% |
| `containermanagerd` `setxattr` calls | 7,884 | 51 | -99.35% |
| `containermanagerd` `guarded_pwrite_np` calls | 5,050 | 70 | -98.61% |
| `containermanagerd` `lstat64` calls | 17,071 | 1,623 | -90.49% |
| `lsd` + `containermanagerd` CPU (0–30 s) | 98%–100% continuous | 0% (absent from top 10) | Eliminated |
| Total task CPU at 42–50 s (settle window) | 523%–673% | 107%–143% (`CalendarWidgetExtension` 100%, `backboardd` 4%) | -79% |
| Hottest thermal sensor at 50 s | 56.8 °C (`568`) | 45.1 °C (`451`) | -11.7 °C |
| Second-minute kernel thermal report | 54.5 °C (`cpu-1-5`) | 42.0 °C (`cpu-0-0`) | -12.5 °C |
| `ramfs` wired memory at 245 s | 508 MB (available 1321 MB) | 256 MB (available 1698 MB) | -252 MB |

Restoring the initialized `/private/var` archive completely eliminates
the 30 s `lsd` and `containermanagerd` first-boot storm and drops
settled lock-screen temperature to `42.0 °C` (`backboardd` at 4% CPU,
`SpringBoard` < 1% CPU). In the settled window of Group B, the only
remaining high-CPU background process is `CalendarWidgetExtension`
spinning a single core at 100% CPU. Whole-device input power remains
unavailable without an external power meter. Both runs returned to
Android cleanly with `logdump` SHA-256 unchanged.

## Normal-DVFS steady-state validation with full user-data and widget archive

An extended 70 s capture on Group B (`out/thyme-boot/ram-persist-group-b-deep.rGd0T8xa/native-group-b-profile.txt`,
console `logs/soak.FJvwbuRx/kernel.log`, SHA-256
`497d1b013c933bb829158d06494235e2fb302cb5f90608e90f77988620384da8`)
showed that `CalendarWidgetExtension` was not in an infinite loop: it
finished generating its remaining `.chrono-timeline` placeholders at
nominal second 64, after which total task CPU across all 183 processes
dropped from `106%–114%` to `7%–10%` (`backboardd` 5%) and hotspot
temperature fell to `41.3 °C` (`battery_current_ma` `335 mA`). That run
also verified the `hakios.thyme_bluetooth.c` fix draining any GENI RX
FIFO transition byte after switching QCA6390 to 3,000,000 baud (kernel
`6a6838ae7373`).

To verify that the thermal and CPU improvements hold under ordinary
full-range DVFS without extending the temporary 1200 MHz startup
ceiling, and without excluding user-data directories, `var_store.c`'s
production `SKIP[]` list was restored to its canonical runtime-only set
(`tmp`, `run`, `vm`, `log`, `logs`, `db/diagnostics`, `db/uuidtext`,
`jb`), and a generation-2 seed archive (`59,281,656` bytes, `13,040`
entries, CRC `0x74b2ccbe`) was assembled preserving all 121 rendered
`.chrono-timeline` files alongside `mobile/Library/Photos` (72 entries),
`mobile/Media/PhotoData` (58 entries), `mobile/Library/Health` (25
entries), `mobile/Library/Reminders` (29 entries),
`mobile/Library/Application Support` (33 entries),
`mobile/Library/Calendar` (13 entries), `mobile/Library/chronod` (5
entries), all 176 application containers, 35 AppGroup containers, 9
system containers, LaunchServices `.csstore` caches, and
`containers.sqlite3` (companion `c43fb00c9764`).

The phone booted a 160 s guarded run (`SOAK_SECS=160`, default
`cpufreq_startup=1` 60 s ceiling followed by 100 s of ordinary
full-range DVFS) from Android Dozing (`28.4 °C` CPU/GPU max, `25.7 °C`
battery).

| Window / Metric | Observed value |
|---|---|
| Restored user-data files verified on `/private/var` | `Photos` 10, `PhotoData` 16, `Health` 13, `Reminders` 9, `Application Support` 73, `Calendar` 11, `chronod` 3 |
| Widget extension completion time | 32 s after HDB attach (`CalendarWidgetExtension` drops to 0% CPU) |
| Total task CPU at 34–60 s (before ceiling expiry) | `2%–20%` (median `4.5%` across 13 two-second intervals) |
| Startup ceiling expiry (`cpufreq: startup ceiling expired`) | `[188.176800]` (60 s into kernel uptime); ordinary DVFS active for remaining 100 s |
| Total task CPU at 64–100 s under ordinary full-range DVFS | `1%–7%` (median `3.0%` across 19 two-second intervals; 159 processes) |
| Gold cluster (`CPU4..6`) idle residency at 60–100 s (ordinary DVFS) | `99.86%` idle (`+17` active ticks vs. `+12,025` idle ticks across 3 Gold cores) |
| Hottest sensor at 30 s / 60 s / 100 s (`kern.hakios.thermal_hottest`) | `51.0 °C` -> `41.6 °C` -> `40.9 °C` |
| Kernel minute thermal reports (`[189.84s]` -> `[250.04s]`) | `53.7 °C` (`cpu-1-3`) -> `41.3 °C` (`cpu-0-0`), `slowed 0 times` |
| Battery current at 30 s / 60 s / 100 s (`kern.hakios.battery_current_ma`) | `671 mA` -> `325 mA` -> `143 mA` (`4168 mV`) |
| Available memory at `[237.90s]` | `1894 MB` (`ramfs` `263 MB`, wired `3561 MB`) |

Console `logs/soak.Hr1H4Ku1/kernel.log`, SHA-256
`f11e5c1ef139460657e6279da7c273703c8a532c852118a2a66d9ae586801adf`.
Native profile `out/thyme-boot/ram-persist-gen2-dvfs.ldhlMpEz/native-gen2-dvfs-profile.txt`.
Whole-device input power remains unavailable without an external power
meter. The run completed all 160 s under ordinary DVFS without
triggering any thermal guard, returned to Android cleanly, and kept the
`logdump` SHA-256 unchanged.

## UEFI loader `CPU0` `WFE` clock-gating and XNU `WFI` residency audit

In the `bootcpu=7 cpus=7` architecture, physical Silver Core 0 (`CPU0` /
`cpu-0-0`) remains in `xnuloader`'s `run_on_other_cpu()` watch loop to
service UEFI `BlockIo` requests (`block_poll()`), 5 s Qualcomm PMIC
battery updates (`charger_poll()`) and kernel return. Thyme's APSS
watchdog runs in XNU. Previously, `run_on_other_cpu()`
spun in a 100% duty-cycle busy loop (`for (volatile int i = 0; i < 300; i++) {}`),
keeping `cpu-0-0` continuously active and making `cpu-0-0` the hottest
on-die sensor (`41.3 °C`) after the seven XNU cores went idle.

`xnuloader/loader.c` now enables the ARMv8 architectural virtual-counter
event stream on `CPU0` (`CNTKCTL_EL1.EVNTEN=1, EVNTI=10`) when entering
`watching_only` mode and replaces the busy-wait spin with `dsb sy; wfe`,
while `drivers/storage/hakios.ufs.c` (`ufs_request()`) issues `dsb sy; sev`
after publishing `ufs_page->ask.request` so `CPU0` wakes immediately on
every UFS request.

A 150 s hardware run (`SOAK_POWER_TRACE=1`, standard 60 s
`cpufreq_startup=1` followed by 90 s of ordinary full-range DVFS)
booted kernel `f773b05ff024`, loader `3a25dbfac8e8` (`xnu-usb.img`
`daeb86303d58`), and companion `c43fb00c9764` from Android Dozing
(`28.0 °C` CPU/GPU max, `25.2 °C` battery).

| Metric | Observed value |
|---|---|
| `CPU0` (`xnuloader`) hardware `WFE` sleeps | `2,372,224` (`core 0 watch: 2372224 WFE sleeps`) |
| Gold cluster (`CPU4..6`) `WFI` entries/s at 70–148 s (`power_trace=1`) | `0–27` WFI entries/s per core (continuous `40–1000 ms` WFI residencies) |
| Total task CPU at 60–100 s under ordinary DVFS | `5%–15%` (median `8.0%`; `backboardd` `4%–5%`) |
| Hottest sensor at 60 s and 100 s (`kern.hakios.thermal_hottest`) | `40.5 °C` (`405`) at both endpoints |
| Second-minute kernel thermal report (`[250.44s]`) | `40.5 °C` (`cpu-0-1`; `cpu-0-0` no longer the hottest sensor), `slowed 0 times` |
| Battery current at 60 s / 100 s (`kern.hakios.battery_current_ma`) | `313 mA` (`4078 mV`) / `316 mA` (`4081 mV`) |

Console `logs/soak.joVqkgdf/kernel.log`. Native profile
`out/thyme-boot/cpu0-wfe-dvfs.aUo4g3JI/native-gen2-dvfs-profile.txt`.
Both `CPU0` (via `CNTKCTL_EL1` event-stream `WFE`) and `CPU1..7` (via
XNU `cpu_idle()` `WFI`) now enter hardware clock-gated sleep when idle;
deeper EL3 `PSCI_CPU_SUSPEND` power-rail collapse remains a future item.

When XNU advertises mailbox `SEV`, CPU0 uses `EVNTI=15` and checks
USB, battery polling and deadlines once per wake. Older kernels keep
`EVNTI=10` and the existing mailbox polling cadence.

Two 110 s thyme RAM boots used the same kernel and companion with UEFI
BlockIo. CPU0 WFE calls fell from 1,638,528 to 51,531 (96.86%). Both
returned to Android with matching logdump hashes. Battery temperatures
at the start were 26.2 °C and 28.5 °C. See `logs/soak.fte0tZi8/kernel.log`
and `logs/soak.Q03WXBT1/kernel.log`.

## Stepwise DVFS ramp and unlocked home-screen desktop regression under normal DVFS

When waking the blanked 90 Hz OLED panel and swiping up to unlock into
SpringBoard (`logs/soak.NqSta15b/kernel.log`), a single 200 ms interval
above 65% load caused `cpufreq_dvfs_thread()` to jump `domain 1` (Gold)
and `domain 2` (Prime, 3.19 GHz) directly from `idle_r` to `cap` and
remain pinned at `cap` whenever load stayed between 15% and 64%, raising
`cpu-1-3` from `44 °C` to `56.1 °C` within 2 s and tripping the
`55.0 °C` `thermal_rise_stop` gradient guard.

`devices/thyme/drivers/power/hakios.thyme_cpufreq.c` was updated so
`cpufreq_dvfs_thread()` uses a symmetric stepwise state machine:
- `mid_r` is placed at `idle_r + (cap - idle_r) / 3` (`~1.05 GHz` Silver,
  `~1.28 GHz` Gold, `~1.53 GHz` Prime);
- bursts `>= 35%` step immediately to `mid_r`, while sustained heavy
  load (`>= 85%` for `>= 4` consecutive 200 ms windows) climbs `+1` row
  per window toward `cap`;
- moderate load (`35%–84%`) steps down `-1` row per window toward
  `mid_r` when above `mid_r`, and light load (`< 35%`) drops back to
  `mid_r` and then `idle_r`, preventing high-voltage top-row lock-in.

A 155 s hardware regression run (`logs/soak.vinWxGRV/kernel.log`, SHA-256
`5b848abd5bce8524678d8c45e2a590d96daae7558f305beac4cabc870c1629ca`,
kernel `be5e23bfbb1c`, loader `3a25dbfac8e8`, companion `c43fb00c9764`)
verified all five P0 regression checks under ordinary DVFS:

1. **Multi-restore data integrity, ownership, permissions, and SQLite headers**:
   `/private/var/hakios-stamp` retained both prior boot stamps
   (`1796016202`, `1796023287`); directory/file permissions and `uid:gid`
   matched (`mobile` `501:501` `0711`, `Keychains` `64:0` `0755`,
   `wireless` `25:25` `0755`, `containers.sqlite3` `0:0` `0644`); all
   six SQLite databases (`PhotoData/Photos.sqlite`, `Syndication.../Photos.sqlite`,
   `healthdb.sqlite`, `Reminders/.../Data-local.sqlite`,
   `Calendar.sqlitedb`, `chrono.sql`, `containers.sqlite3`) verified
   `SQLite format 3` headers.
2. **UFS communication & `CPU0` `WFE`/`SEV` wake**:
   `kern.hakios.ufs_requests` advanced `214 -> 218` on live
   `/dev/rufs_persist` reads (`16,384` B) with `kern.hakios.ufs_errors: 0`,
   and `CPU0` logged `2,465,664` `WFE` sleeps.
3. **Locked standby under ordinary DVFS**:
   First-minute report logged `45.1 °C` (`cpu-1-5`, `slowed 0 times`),
   and pre-unlock snapshot read `43.6 °C` (`436`), battery `26 °C`,
   GPU `305 MHz`.
4. **Screen wake, swipe-to-unlock, and home-screen desktop idle under ordinary DVFS**:
   `rwtouch tap 0.5 0.5 wait 1 swipe 0.5 0.985 0.5 0.2 300` woke the
   panel and unlocked into the SpringBoard home screen (verified by the
   1080×2340 framebuffer capture showing live Weather and Calendar
   widgets and all home-screen icons). After widget timeline completion,
   90 Hz active-display desktop idle settled at `48%–50%` total CPU
   (`backboardd` `44%–46%` for 90 Hz composition, `SpringBoard` `2%`,
   all other 153 processes `0%–2%`), and hotspot temperature stayed at
   `50.2–51.4 °C` (`slowed 0 times`).
5. **Generation-3 `var_store` round-trip save & verification**:
   Production `var_store` appended run stamp `1796031300`, packed all
   `16,453` entries (`224,549,784` B, CRC `0x548dc78e`), and verified
   `header right`. Clean return to Android with `logdump` SHA-256
   unchanged.

## `CPU0` UEFI decoupling and SM8250 `PSCI_CPU_SUSPEND` LPM requirements

- **Native UFS read decoupling (`ufs_native=1`)**: With `hakios.ufshc.c`
  serving all LUN 0..5 reads via XNU's 32-slot DMA list (`logs/soak.ZfyP0VMy/kernel.log`,
  `492` reads, `75.3 MB`, `0` errors, `100%` SHA-256 match vs. `BlockIo`,
  `40.1 °C` second-minute temperature), `CPU0` is no longer in the read
  path. CPU0 still handles USB, return and any UEFI BlockIo fallback.
  The UEFI charger polls only while it owns the UFS transfer list.
- **Native PM8150B sampling (`pmic_fg=1`)**: XNU reads FG Gen4 via SPMI.
  With USB attached, the run logged 3899–4397 mV, −118 to +1124 mA
  (positive on discharge), and RRADC 28–29 °C. Raw SOC held at 100%
  while the UEFI monitor logged 99%. The active charger phase persisted during
  net discharge.
- **Native battery temperature (`pmic_fg=2`)**: With native UFS holding
  the controller for 110 s, the thermal trace used 22 distinct RRADC polls
  at 25–26 °C. The protections use the warmer of the firmware reading
  and a fresh RRADC sample. A fresh net-discharge sample also clears
  the guard's charging hint. At this stage the guard took its charge
  estimate from firmware.
- **SM8250 `qcom,lpm-levels` hardware survey**: Stock thyme devicetree
  (`/sys/firmware/devicetree/base/soc/qcom,lpm-levels`) defines two core
  levels (`wfi`: `qcom,psci-cpu-mode=1`, latency `43 us`; `rail-pc`:
  `qcom,psci-cpu-mode=4`, entry/exit `360/531 us` Silver, `702/1061 us`
  Gold/Prime) and two cluster levels (`l3-wfi`: `qcom,psci-mode=1`;
  `llcc-off`: `qcom,psci-mode=0x240c`, `qcom,notify-rpm`). Because
  `rail-pc` and `llcc-off` assert `qcom,is-reset` and
  `qcom,use-broadcast-timer`, entering `PSCI_CPU_SUSPEND` mode `4`
  requires programming the SoC broadcast timer (`qcom,clstr-tmr-add`)
  and full EL1 context save/restore before enabling rail collapse.

### Native state of charge for the low-battery guard

`pmic_fg=2` samples the FG Gen4 SOC register and its shadow every five
seconds after checking gauge readiness and battery presence. The guard uses
the lower of the firmware and fresh native readings. Without a valid
firmware reading, it also requires a fresh native net-discharge reading.
The existing 15-second freshness limit applies. The same shadow check is
used for diagnostic mode. [MiCode FG Gen4 driver](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/alioth-r-oss/drivers/power/supply/qcom/fg-util.c)

On thyme, `ufs_native=1` recorded 220 native reads with zero errors and
restored the firmware transfer list. The native SOC was 100%, so the
battery guard retained the firmware's 99%. The chip rise guard ended the
run at 58.0 °C during app startup and returned to Android. `logdump` matched
before and after. See `logs/soak.XDHDcub6/kernel.log` (`2ac9fe1df23a`).
A 65 s repeat returned on schedule with the same SOC observations and
matching logdump hashes. See `logs/soak.cq7Fsot6/kernel.log` (`524f1ea8c77b`).
Host cases verified use of a lower native reading, fallback after expiry,
and rejection of unequal shadows. A trip driven by the native SOC still
needs a low-charge hardware run.

### CPU0 direct-entry experiment

The isolated thyme RAM run omitted `bootcpu` and requested `cpus=8`,
`ufs_native=1`, `pmic_fg=2` and a 45 s timed return. The existing Mu-Silicium
loader and read-only storage policy were used. The host got no current-run
kernel log or result. Windows still enumerated XNULOADER, but its USB
endpoint timed out. The `HHMMSS` live-log path reported by the host was
from an older run. `xl` now records the date in each new run's log name.
Keep the seven-core startup profile for thyme.

The generic QEMU control used OpenDuet, XNU 8796.121.2 and `cpus=8` on
`virt` with GICv3. XNU reported all eight processors running and the
25 s timer returned control to the loader (`f03428361257` console SHA-256
prefix). This exercises the shared SMP and timed return code. Thyme still
needs to distinguish early entry from failure to restore the EFI USB path.

After a manual reboot, Android completed startup and the `logdump` hash
matched the first probe. The stock RAM loader then passed its CPU0 return
self-test without entering XNU (`941321830f60`). On the old kernel, XNU
checkpoint 10 also lost USB on thyme. QEMU reproduced the checkpoint fault
while checkpoints 1, 5 and 11 returned. Checkpoint 10 precedes
`PE_init_platform`, and the GIC cleanup tried to parse uninitialized boot
arguments. Guarding that access made `qemu/run-checkpoint-test.sh` pass
(`9b3f9e1ba9a8`).

The loader now captures EL1 exceptions on CPU0 until XNU installs its own
vectors. QEMU returned the ESR and entry address for an injected undefined
instruction (`d11db00dfa53`). Eight-core direct and seven-core watched
boots both returned on their timers in QEMU. `xl` now requires a valid
fastboot product reply before attempting automatic recovery. The fixed
checkpoint 10 returned on thyme with the original RAM loader
(`6c7c6d51e74e`). Android started again and logdump matched.

A later full RAM probe with a first version of native-only UFS still lost
USB. Android recovered after a manual restart with the same logdump hash.
QEMU verified all eight processors with the [native UFS handoff](storage-layout.md#native-ufs-without-a-loader-watcher).
The complete direct path remains experimental on thyme.
The seven-core regression returned on schedule after 45 s with 220 native
reads and zero errors. Android booted and logdump matched
(`9ba13c9645b8`).

### APSS watchdog before CPU0 entry

The experimental `apss_wdt_boot=1` arms thyme's APSS watchdog before
the jump into XNU, using the firmware's 16 s bark and 32 s bite settings.
XNU can take over the pets for the timed run and leaves the watchdog
armed until the loader returns. QEMU rejected the option outside thyme.

On thyme, the counter advanced and reset on a pet. Checkpoint 10 returned
and the loader disarmed it. Android booted and `logdump` matched
(console `04e01e86bf75`). A later 38 s one-core RAM run lost USB and
did not return automatically in its observation window. The follow-up
limits XNU's pet window to the requested run time plus 10 s. The new pet
deadline and recovery after a hardware watchdog bite remain unverified on thyme.

### PSCI recovery core

`cpu0_reset_after=N` reserves an offline core for a read-only CPU0
checkpoint or timed run. The core stays out of XNU's topology, waits in
WFE and calls PSCI `SYSTEM_RESET` at the deadline. A normal return
cancels the deadline and checks that the core powered off. On thyme the
option is limited to USB-staged runs.

`qemu/run-cpu0-recovery-test.sh` verified release after checkpoint 10
and reset after a deliberate spin at kernel entry (console hash prefix
`5325d69f54ea`). QMP reported `guest-reset`.

Thyme started the recovery core at MPIDR `0x100` and powered it off on
return from checkpoints 10 and 21 (`d8cadd47f5d9`, `3fe38cef2eca`).
A deadline test kept CPU0 in EFI and let the six-second timer expire.
Android booted without a host reboot command (`1d1dbe517606`).
All three probes preserved the `logdump` hash.

QEMU passed 23 existing C checkpoints in both direct and watched
configurations. Use `qemu/run-checkpoint-test.sh 10 21` for a subset.
Set `BOOT_CPU=1` to exercise the watched configuration.

With the recovery core reserved, thyme booted XNU on CPU0 alone,
reached user space and returned at 15 s (`fbbe735c5a85`).
A second probe brought CPU2 online and reported both processors
running before its 15 s return (`f5114c81ea6f`). Android finished booting
and the `logdump` hash matched after both probes.

The first seven-core native-UFS probe reported `returned 30743 0` and
lost USB during log retrieval. Android preserved the `logdump` hash after
a manual restart.

QEMU ran seven XNU cores including CPU0, with core 1 reserved. Native
UFS read 4 KiB with zero errors. At the timed return, it restored the
firmware's transfer list and released core 1. The disk bytes matched
afterwards (console hash prefix `ff68a38b0bf2`).

For USB-staged runs, `cpu0_reset_after_return=1` keeps the original
`cpu0_reset_after=N` deadline armed after XNU returns. It allows log
retrieval and refuses another run before the reset. QMP confirmed
`guest-reset` with a stalled post-return loop (`4d63222c6bd2`).
On thyme the seven-core UFS probe reported `returned 30735 0`, then
automatically booted Android despite a failed log upload. The slot and
`logdump` matched (`4a978e8ece60` host log).

For timed CPU0 runs with this option, `xl` waits for the timer plus four
seconds before the first query. With `XL_LOG_TAIL=1`, thyme returned a
32,767-byte log that showed seven XNU cores including CPU0, 23 native
UFS reads (94,208 bytes, zero errors), and the transfer list restored
at the 30 s return (`7e6c623b789d`). CPU1 reset to Android at the 52 s
deadline. The Android slot and `logdump` hash matched.

### Eight-core RAM Boot

`cpu0_guard_on_return=1` gives all available cores to XNU. The APSS
watchdog protects the timed USB-staged run. After XNU powers off its
secondaries, the loader starts the recovery core for the time left
before the original deadline and then disarms APSS. The option requires
`apss_wdt_boot=1`, `wdt=1`, `cpu0_reset_after=N` and
`cpu0_reset_after_return=1`. The probe uses read-only native UFS.
[Linux Qualcomm watchdog driver](https://github.com/torvalds/linux/blob/master/drivers/watchdog/qcom-wdt.c)

An EFI-only APSS expiry probe booted Android before the 66 s PSCI
backup deadline, with the same slot and `logdump` hash
(`0b1ceacdea49` host log). QEMU with a simulated APSS watchdog verified
eight XNU cores and the PSCI reset after a simulated USB failure
(`55dfdec5f2bc`).

On thyme, `cpus=8 small_cores_after=0` brought up all eight XNU cores.
A 30 s run with `ufs=2 ufs_native=1` completed 23 reads (94,208 bytes,
zero errors), restored the firmware transfer list and handed recovery
to CPU1. Android booted after the 60 s deadline with the same slot and
`logdump` hash (`f3d2b43438b9`). Use `XL_LOG_TAIL=1` for the terminal
log.

A 120 s RAM probe with normal EPSS DVFS recorded all eight per-core
counters through 119 s of governor samples. The visible final samples
reached 36.2 °C. Android rebooted with the same slot and `logdump`
(`7a24e6d54a38`).

Eight-core desktop runs reproduced two guarded exits at 55.7 °C with
an empty data volume (`b052077523c9`) and 62.3 °C after archive restore
(`4ad94986d47c`). A restored run with telemetry completed 180 s, with
49.8 °C as the highest retained sample (`7c53a5f4b119`). All returned
to Android with the same slot and `logdump`. One desktop GPU window
executed 241 ms of work in 5,010 ms across 446 submissions. The current
governor can choose 587 MHz from four submissions in 250 ms.

With auto-unlock disabled, the eight-core run logged a locked, blank
display and passed 180 s. The second-minute report was 45.5 °C
(`7c25c5d1ffcf`). The older [Android phase references](#separate-android-phase-references)
and [seven-core desk and lock measurements](#stepwise-dvfs-ramp-and-unlocked-home-screen-desktop-regression-under-normal-dvfs)
used separate windows. The current USB-connected Android sample began
warm and gave 35.4–36.2 °C during four successive Dozing samples
(`d6346d5c4318`).

In an isolated pair of kernels, measured-work DVFS held 305 MHz at
9% busy despite 48–52 submissions per 250 ms. It completed 180 s
(`41cea2ecd6cf`). The submission-count kernel reached the 60 °C guard
with 7.6% GPU execution time and 55–60% median busy on the four big
cores just before exit (`24a4f8c72672`). Starting battery temperatures
were 31.7 and 34.2 °C. The trace associates `backboardd`, WLAN, FastRPC
and PCIe threads with scheduler events. The event counts do not
measure how much CPU time those threads consumed.

The eight-core work-timing build started with a 34.7 °C battery and
returned on the 60.7 °C CPU guard. The GPU reported 305 MHz and
1,565 ms of execution in a 5,026 ms window. The four big cores were
82–86% busy (median per core in the last five samples). Android
recovered on the same slot with matching `logdump` (`5aab2656aa0a`).

## Eight-core power and thermal investigation (2026-12)

### Development thermal wall adjustment (`60 °C -> 85 °C`)

Earlier development runs configured `thermal_stop=60` and
`THERMAL_RISE_FLOOR_DECI_C=550`. Under eight-core bring-up, legitimate cold-boot
bursts (`51–55 °C`) frequently collided with that ceiling or confused short-term
warm transients with runaway heating. The thermal wall in
[`devices/thyme/ram.args`](../../ram.args) and
[`xnu/files/bsd/sys/hakios.thermal.h`](../../../xnu/files/bsd/sys/hakios.thermal.h)
was raised to `thermal_stop=85` and `THERMAL_RISE_FLOOR_DECI_C=750`, keeping
hardware EPSS passive throttling (`95 °C`), emergency panic (`115 °C`),
`thermal_battery_stop=40`, `thermal_rise_stop=1`, `battery_stop=25`, and APSS
`wdt=1` intact (`test-soak.py` 44/44 OK, `test-thermal-rise.c` exit 0).

### Root causes isolated and fixed

1. **Dynamic DDR/SH0 BCM voting & Silver idle floor**:
   `hakios.thyme_cpufreq.c` and `hakios.thyme_adreno.c` moved from static high DDR
   bandwidth votes to dynamic `256 <-> 4096 <-> 16383` scaling and restored the
   300 MHz Silver EPSS idle floor (`powerspi:` / `powerdvfs:` telemetry added to
   `hakios.thyme_thermal.c`).
2. **QCA6390 `bus.umi` MSI vector offset storm (`logs/soak.nl4K9Ehe`)**:
   In `wifi/lx/src/lx_bus.c`, `irq_attach()` registered base vector `0` instead of
   `3` (CE) and `14` (DP) when `bus.umi` is active, and `irq_say()` stopped before
   vector 32. Fixing the offsets cut WLAN SPI interrupts by **50×–100×**
   (`1,035–2,415/s -> 19–36/s`).
3. **Full 8-core `PSCI_CPU_SUSPEND` `rail-pc` + CPU0 broadcast QTimer**:
   Fixed lock-free `recount.c` races (`powercputop:` accuracy), added
   `gic_v3_irq_cpu_resume()` and `arm_timer_migrate_to_master()` on secondary cores
   (`psci_idle=2`), then enabled CPU0 `rail-pc` (`psci_idle=3`) using SM8250 MMIO
   QTimer `frame@17c21000` (SPI 6 / INTID 38). Eight-core `rail-pc` ran with
   `pc_fail=0` (`cpu0_pc=9,416`, `pc_enter=68,218` in 90 s).
4. **Quantum-expire `powercputop` blind spot (`logs/soak.y8Ndjti7`, `soak.Dq4ZNpea`)**:
   Calling `hakios_cputime_trace_record_thread()` from `thread_quantum_expire()`
   aligned `powercputop:` totals with hardware `cpu_busy_permille` (99–100% match)
   and isolated three hidden consumers in settled 180 s runs:
   `CalendarWidgetExtension` (`~1,008 ms/s` until `t~106 s` post-boot),
   blanked 50 Hz HID sensor polling (`backboardd` `117–155 ms/s`), and nonstop
   48 kHz silence playback in `sound=4` (`ADSP link_thread` `29 ms/s`).
5. **Blanked sensor backoff, audio silence pause & `llcc-off` (`logs/soak.3CyLasSi`, `soak.djMBzJUz`)**:
   - `userland/src/inject.c`: `sensor_thread()` drops to `2 Hz` (`500 ms`) when
     `thyme_display_blanked` is set (`backboardd` `117–155 -> 1.7–2.2 ms/s`, **70×** reduction).
   - `devices/thyme/drivers/audio/hakios.thyme_sound.c`: `feeder_thread()` pauses
     the ADSP ASM/ADM stream after 15 s of silence (`ADSP link_thread` `29 -> 2.8 ms/s`).
   - `devices/thyme/drivers/audio/hakios.thyme_mic.c` &
     `devices/thyme/drivers/bluetooth/hakios.thyme_bluetooth.c`: increased idle loop
     backoff to `200 ms`.
   - `xnu/files/osfmk/arm64/psci_smp.{h,c}` (`psci_idle=4`): added SM8250 cluster
     `llcc-off` (`0x4000c244`, `>=10 ms` threshold); secondary cores entered
     `llcc=265–452/s` with `pc_fail=0`.

### Verified Mi 10S (`5290780a`) measurements

| Run / Mode | Conditions (`VAR_STORE=1`, 8 cores except stock) | Settled Window (`t=115–175 s`) / Screen-On Temp | Battery Temp | Total 8-Core CPU | Key Observation |
|---|---|---|---|---|---|
| Stock Android (baseline) | USB ADB idle, locked standby | `28.0–30.3 °C` (`cpu-0-1-usr`), `gpuss=28.0 °C` | `27.5 °C` | Idle | `+2.8 °C` max die elevation over battery |
| Pre-investigation baseline (`c5617f8`) | 8-core desktop / locked standby | `55–63 °C` (desktop thermal stop) / `45.5 °C` (locked) | `31–35 °C` | `~3,300 ms/s` big cores busy | No `rail-pc`, WLAN MSI storm, 50 Hz blank sensors |
| `logs/soak.nl4K9Ehe` | 90 s locked (`psci_idle=3`) | `39.x °C` end (`psci: pc_fail=0`, `cpu0_pc=9,416`) | `25–26 °C` | Post-MSI fix | WLAN SPI storm reduced 50×–100× |
| `logs/soak.3CyLasSi` | 180 s locked (`psci_idle=3`, `root-varstore-3j.apfs`) | `38.9–40.1 °C` (1-min avg `39.3 °C`, avg `ΔT +10.28 °C`) | `29.0 °C` | `59–648 ms/s` (avg `170`) | `backboardd` `1.7–2.2 ms/s`; `sound` paused after 15 s (`163 mA` FG) |
| `logs/soak.djMBzJUz` | 180 s locked (`psci_idle=4`, `llcc-off` + `mic`/`bt` backoff) | `36.6–37.4 °C` (1-min avg `37.0 °C`, avg `ΔT +10.94 °C`) | `26.0–27.0 °C` | `73–747 ms/s` (avg `196`) | `300/710/844 MHz`, `DDR=256`, `gpu=1`, `pc_fail=0`, `92–175 mA` FG |
| `logs/soak.FJj8tBn0` | 180 s unlocked 90 Hz screen-on (`t=55–105 s`) -> auto-lock (`t=107–175 s`) | Screen-on `44.0–48.3 °C` (1-min `46.7 °C`); locked `38.9–40.5 °C` (1-min `39.7 °C`) | `27.0–29.0 °C` | Locked avg `230 ms/s` (`min=67`) | Screen-on triggers `IOMobileFramebuffer` `1.35`-core CPU blit (`DDR=16383`) |

### Remaining bottlenecks identified

1. **Screen-on 90 Hz CPU software blitting (`IOMobileFramebuffer`)**:
   During `t=98–107 s` of `logs/soak.FJj8tBn0` (unlocked SpringBoard), `llvm-nm`
   resolution of `powercputop` PCs (`0xaf4cfc`, `0xaf4d08`) shows
   `IOMobileFramebuffer::presenterMain` (`tid 180`, `~440 ms/s`) and two
   `IOMobileFramebuffer::helperMain` workers (`tids 181, 182`, `~440 ms/s` each,
   total `~1,350 ms/s`) continuously blitting while `backboardd` uses `230–285 ms/s`
   and DDR holds `16383`. All three kernel threads drop to `0 ms/s` when the screen blanks.
2. **CPU0 ~300 Hz timer wakeups block all-CPU `llcc-off`**:
   In `logs/soak.djMBzJUz`, secondary cores entered `llcc-off` (`265–452/s`), while
   CPU0 had `llcc=0` and `qtmr=0` because ~300 Hz kernel/userland timers (`slpi`
   `link_thread` `132/s`, `ath11k` `lx_thread_runs` `91/s`, `pcie2_thread` `57–142/s`,
   `keys_thread` `48/s`, `umi_touch_thread` `39/s`, and `pid 14` `85/s`) wake CPU0
   before the `10 ms` `llcc-off` threshold, preventing Platform-Coordinated EL3
   from collapsing shared cluster/CX rails.
3. **Display / static rail draw while blanked**:
   Even at `< 1–2.4%` CPU busy (`300 MHz` Silver, `DDR=256`, `gpu=1`), die
   temperature settles at `+10.3 to +10.9 °C` over battery (`~143–175 mA` FG)
   versus `+2.8 °C` on stock Android, pointing to remaining static rail consumers
   (DPU/DSI powered when blanked rather than panel-sleep + clock-gating, PCIe/peripheral
   votes, and un-collapsed cluster/CX rails).

### Phases 5A–7A: Framebuffer dirty-skip, SLPI backoff, RPMh rails & DCS 0x28 (2026-12)

1. **Per-panel-row source hash skip & blanked input/VSync backoff (`logs/soak.TsKNSlXN`)**:
   - `MiniIOMobileFramebuffer.cpp` added lock-free `fPanelRowHash` + `fRowDirty`
     row skipping on single-layer swaps (`blitRange()` copies/DC-cleans only dirty
     spans, avoiding helper wakeups when `< 128` rows changed) plus `250 ms` VSync
     backoff while blanked (`hakios_display_is_blanked()`).
   - `hakios.thyme_touch.c` (`25 -> 200 ms`) and `hakios.thyme_keys.c`
     (`20 -> 100 ms`) backed off while blanked.
   - Screen-on 90 Hz unlocked desktop (`t=55–105 s`, both starting at `27.2 °C`
     battery): `IOMobileFramebuffer::presenterMain`+`helperMain` dropped **4.3×**
     (`1,188–1,288 -> 275–307 ms/s`), cutting screen-on die temp `-2.19 °C` avg
     (`45.61 -> 43.42 °C`) and `-3.2 °C` max (`48.7 -> 45.5 °C`). Blanked `keys`
     dropped `48 -> 10/s` and `umi_touch` `39 -> 5/s`.
2. **`slpi link_thread` blanked backoff & `4 ms` CPU0 `llcc-off` (`logs/soak.OcLTQIKg`)**:
   - `hakios.thyme_slpi.c` backs off blanked `link_thread` polling to `25–50 ms`
     (unblanked `4 ms`), cutting wait timers `134 -> 38/s` (`25–27 -> 11–12 ms/s`)
     with 0 GLINK errors.
   - `psci_smp.c` lowered CPU0 `llcc-off` threshold to `4 ms` (`c0_llcc=70–116/s`,
     avg `92.0/s`, `pc_fail=0`, end FG `97 mA`).
3. **UEFI TCS inspection & dynamic RPMh rail scaling (`logs/soak.CNRVrTL2`, `g5oTalSm`, `mmIZZSBr`)**:
   - `ddr_slots()` showed UEFI left empty `sleep` (slots 2–4) and `wake`
     (slots 5–7) TCS sets, while holding active votes including `cx.lvl=5`
     (`0x30000`), `mx.lvl=5` (`0x30010`), `SN0` (`0x50028`), and `CN0` (`0x50074`,
     `0x60003fff`).
   - Fixed `cmd_db_address()` in `hakios.thyme_cpufreq.c` (`slave->id != 0`) to
     resolve ARC rails (`cx.lvl`, `mx.lvl`) alongside BCMs (`MC0`, `SH0`, `SN0`,
     `CN0`, `ACV`), releasing idle bus votes (`BCM_COMMIT`), clearing blanked `ACV`,
     and dropping `cx.lvl`/`mx.lvl` to `2` (`MIN_SVS`/`LOW_SVS`) with `mx.lvl`-before-`cx.lvl`
     ordering on raise (`hakios_ddr_quiesce()` restores NOMINAL before loader return).
   - Settled 8-core locked `avg_delta` stepped down `+10.94 -> +10.34 -> +10.25 -> +10.03 °C`
     (`42.03 °C` on `32.0 °C` battery, min CPU `43 ms/s`, 0 RPMh errors).
4. **Software `PSCI_CPU_SUSPEND` residency, 27-zone heatmap & `DCS 0x28` (`logs/soak.l56IF6Cj`, `UyPrPgFp`)**:
   - Measured actual residency (`powerpsci_res:`): all 8 cores spend
     **`75,159–81,554 ms / 10 s` (`97–99%`)** inside `PSCI_CPU_SUSPEND`, and CPU0
     spends **`8,674–8,919 ms / 10 s` (`87–89%`)**.
   - Full 27-zone TSENS `thermalmap:` (`t=160 s`) revealed a uniform whole-die
     elevation (`39.3–42.4 °C`, only `3.1 °C` spread across `cpu`, `cpuss`, `gpuss`,
     `ddr`, `video`, `mdmss`, `nspss`, `aoss`), proving the remaining `+10 °C` over
     battery is static non-CPU rail draw rather than CPU scheduling.
   - Adding `DCS 0x28` (Display OFF) / `DCS 0x29` (Display ON) on blank/unblank in
     `hakios.thyme_display.c` (`logs/soak.UyPrPgFp`, `32.2 °C` battery) lowered
     settled `avg_delta` to **`+9.97 °C`** (`41.97 °C` vs `42.21 °C` in `l56IF6Cj`,
     cooling `gpuss-1` `40.5 -> 39.7 °C`, `video` `39.7 -> 39.3 °C`, `ddr` `40.1 -> 39.7 °C`).

| Run | Mode / Change | Die Settled (or Screen-On) | Battery | Avg ΔT | CPU Busy / Residency | Notes |
|---|---|---|---|---|---|---|
| `logs/soak.TsKNSlXN` | Phase 5A unlocked 90 Hz | `43.42 °C` avg (`44.8` 1-min) / `39.32 °C` locked | `27.2->29 °C` | `+15.67` on / `+10.84` off | Blit `275–307 ms/s` (-4.3×) | `-2.19 °C` avg screen-on vs `FJj8tBn0` |
| `logs/soak.OcLTQIKg` | Phase 5B unlocked 90 Hz + SLPI backoff | `45.43 °C` avg / `40.88 °C` locked | `29.5->30 °C` | `+16.08` on / `+10.88` off | `slpi` `134 -> 38/s`; `c0_llcc=92/s` | Min CPU `55 ms/s`; poll-36 FG `97 mA` |
| `logs/soak.mmIZZSBr` | Phase 6C locked (`MC0/SH0/SN0/CN0/ACV=0`, `cx/mx=2`) | `42.03 °C` avg (`41.6–42.4`) | `32.2->32 °C` | `+10.03 °C` | `174.8 ms/s` avg (min `43`) | 0 RPMh errors; clean quiesce |
| `logs/soak.l56IF6Cj` | Phase 6D locked residency + 27-zone map | `42.21 °C` avg (`39.3–42.4` all zones) | `32.2->32 °C` | `+10.21 °C` | `97–99%` all-core / `87–89%` CPU0 PSCI | Uniform whole-SoC heatmap (`3.1 °C` spread) |
| `logs/soak.UyPrPgFp` | Phase 7A locked + `DCS 0x28` panel off | `41.97 °C` avg (`39.0–42.0` all zones) | `32.2->32 °C` | **`+9.97 °C`** | `193.6 ms/s` avg; `97–99%` PSCI | First run `< +10 °C` ΔT; `DCS 0x28 (ok)` |

### Phases 7B–7D: Blanked RSC SLEEP/WAKE TCS, DSP/Misc Bisection, Adreno GMU Slumber & `DCS 0x10` (2026-12)

1. **Blanked APPS RSC SLEEP/WAKE TCS & `cmd-db` BCM decode (`logs/soak.wU9rqOn9`)**:
   - `cmd_db_name()` decoded UEFI's remaining active System NoC entries as `SN7`
     (`0x50044`) and `SN11` (`0x500a4`). Attempting to zero `SN7`/`SN11`
     (`gQFVjZWM`) stalled System NoC and triggered a reset, so `SN7`/`SN11` are
     left untouched.
   - Added `hakios_rsc_lock` serialization in `hakios.thyme_cpufreq.c` and armed
     7-command APPS RSC SLEEP TCS 2 (`MC0`, `SH0`, `SN0`, `CN0`, `ACV`, `cx.lvl=0`,
     `mx.lvl=0`) + WAKE TCS 5 exclusively during blanked idle (`want_acv_clear`,
     disarmed when active or in `hakios_ddr_quiesce()`).
   - Apples-to-apples (`31.0 -> 32.00 °C` battery, `var_store=1`): settled
     `[120-174s]` `avg_delta` moved from `+9.92 °C` (`UyPrPgFp`) to **`+9.81 °C`**
     (`41.81 °C`, min `41.3 °C`, min CPU `38.1 ms/s`), `pmic_fg` polls 24/36
     dropped `+141/+156 -> +122/+114 mA`, `pc_fail=0`.
2. **Peripheral static-power bisection (`no-dsp-misc` with `var_store=1`)**:
   - Bootarg-disabling `pcie2_test=0`, `gpu=0`, or `wifi=0` breaks normal idle
     (prevented display blanking, caused 8-core software render thermal trip at
     `78.3 °C`, or hit CPU 5 SError panic at boot), proving real runtime power
     collapse is required for those subsystems.
   - Disabling `{adsp, slpi, bt, cam, sound, mic, haptic, umi_haptic, torch}`
     together (`logs/bisect.no-dsp-misc.20261202-131959`) dropped `[120-174s]`
     `avg_delta` by `-1.06 °C` (`+8.75 °C`, `41.68 °C` on `32.93 °C` battery) and
     `pmic_fg` polls 24/36 by `-74..-85 mA` (`+37/+40 mA`), proving `~+6.0 °C`
     above stock Android (`+2.8 °C`) remained from GPU/GMU, DPU/DSI, SDX55M PCIe2,
     and QCA6390 PCIe0.
3. **Adreno 650 Blanked GMU Slumber + RSCC Sleep + `DCS 0x28+0x10` (`logs/soak.TGZYTwbZ`, `WI52yFrX`)**:
   - `hakios.thyme_adreno.c` enters true `HFI_PREPARE_SLUMBER` + `CM3_SYSRESET` +
     `gx_off()` + RSCC sleep (`sptprac=0xc0`, `gx_gdscr=0x222801`, `rscc=0x1010006`)
     after 3 s of blanked idle and resumes cleanly via re-entrant `step_gmu_firmware()`
     (`adreno: slumber: resumed`, 0 SMMU faults, 0 resume failures).
   - `hakios.thyme_display.c` sends MIPI `DCS 0x28+0x10` (Display OFF + Sleep IN)
     on blank and `DCS 0x11+0x29` (Sleep OUT + Display ON) on unblank (`ok/ok`).
   - On matched `31.0 -> 32.00 °C` battery, `TGZYTwbZ` (`slumber`) hit
     `+8.97 °C` `[120-174s]` (`40.97 °C`, FG `+47/+46 mA`), and `WI52yFrX`
     (working resume + `DCS 0x28+0x10`) settled at **`+9.22 °C`** (`41.22 °C`,
     min `40.9 °C`, FG polls 24/36 = **`+62/+20 mA`**, `-94..-136 mA` vs
     `UyPrPgFp`, `thermalmap 38.2–40.9 °C`, `pc_fail=0`).

| Run | Mode / Change | Settled `[120-174s]` Die | Battery | Avg ΔT | FG Polls 24/36 | Notes |
|---|---|---|---|---|---|---|
| `logs/soak.UyPrPgFp` | Phase 7A (`DCS 0x28`) | `41.92 °C` (`39.0–42.0`) | `31->32.0 °C` | `+9.92 °C` | `+141 / +156 mA` | `164.7 ms/s` CPU (`[90-174s] +10.55 °C`) |
| `logs/soak.wU9rqOn9` | Phase 7C-4 (RSC SLEEP/WAKE TCS) | `41.81 °C` (`39.0–41.6`) | `31->32.0 °C` | `+9.81 °C` | `+122 / +114 mA` | `pc_fail=0`; min CPU `38.1 ms/s` |
| `logs/bisect.no-dsp-misc.*` | `adsp..torch=0` (`var_store=1`) | `41.68 °C` (`38.6–41.6`) | `32->32.9 °C` | `+8.75 °C` | `+37 / +40 mA` | Isolates DSP/BT/Cam `-1.06 °C` / `-80 mA` |
| `logs/soak.TGZYTwbZ` | Phase 7D-2 (GMU slumber) | `40.97 °C` (`37.8–40.9`) | `31->32.0 °C` | `+8.97 °C` | `+47 / +46 mA` | Resume failed w/o `step_gmu_firmware()` |
| `logs/soak.WI52yFrX` | Phase 7D-3 (Resume + `DCS 0x10`) | `41.22 °C` (`38.2–40.9`) | `31->32.0 °C` | **`+9.22 °C`** | **`+62 / +20 mA`** | Clean resume (0 SMMU faults); `DCS 0x28+0x10` |

### Phase 7E-1 & Phase 8: DPU Autorefresh Pause & 30-Minute 8-Core Acceptance (2026-12)

1. **Blanked DPU `INTF_TEAR_AUTOREFRESH` + `TEAR_CHECK` + `DSI_CTRL` pause (`logs/soak.Mxc99wGU`)**:
   - `hakios.thyme_display.c` saves and disables `INTF_TEAR_AUTOREFRESH_CFG`
     (`0x80000001 -> 0`), waits 15 ms for any in-flight scan to finish, clears
     `INTF_TEAR_TEAR_CHECK_EN` (`0x1 -> 0`), and clears `DSI_CTRL_ENABLE`
     (`0x1f5 -> 0x1f4`) after `DCS 0x28+0x10`, restoring in reverse order before
     `DCS 0x11+0x29` (`THYME unblank restore: dsi=0x1f5 ten=0x1 auto=0x80000001`).
   - Settled `[120-174s]` 8-core locked standby dropped another `-0.56 °C` below
     `WI52yFrX` (`-1.26 °C` vs `UyPrPgFp` baseline): **`avg_die = 39.66 °C`**
     (min `39.3 °C`, max `40.5 °C`, `avg_batt = 31.00 °C`, **`avg_delta = +8.66 °C`**;
     `[90-174s]` `39.93 °C` / `+8.93 °C`), `psci_res` `95.8%` all-core / `85.6%` CPU0,
     `pc_fail=0`, `pmic_fg` poll 36 dropped to **`+11 mA`**, and `thermalmap`
     at `t=290.2 s` cooled to **`36.3–39.3 °C`** (`gpuss-0=36.6`, `mdmss-0=36.6`,
     `video=36.6`, `ddr=37.0`, `nspss-0=37.0`). Both pre-UI and post-blank Adreno
     GMU slumber/resume transitions succeeded with 0 SMMU faults.
2. **30-Minute (`1800 s`) 8-Core Real-Device Acceptance Soak (`logs/soak.UpOmNRdt`)**:
   - Config: `SOAK_CPU_PROFILE=eight-core`, `SOAK_SECS=1800`, `SOAK_DISABLE_AUTO_UNLOCK=0`
     (`autounlock=1`), `SOAK_VAR_STORE=1`, `SOAK_PMIC_FG=2`, `SOAK_POWER_TRACE=1`,
     `thermal_stop=85`, `THERMAL_RISE_FLOOR_DECI_C=750` (95 °C EPSS throttle /
     115 °C panic / 40 °C battery stop / `wdt=1` intact).
   - Outcome: **`soak: timed return verified for 1800s`**, `0` panics, `0` thermal
     throttles (`slowed 0 times so far` across all minutes), `0` power-guard exits,
     `pc_fail=0`, clean Android return (`5290780a`).
   - Last 10 minutes (`1200–1794 s`, `n=526`): plateaued flat at **`45.13 °C` avg**
     (`44.8–51.0 °C`, `avg_batt = 35.00 °C`, `avg_delta = +10.13 °C`; tail
     `1500–1794 s` `45.17 °C`, CPU `113.3 ms/s` avg / `41.5 ms/s` min, `psci_res`
     **`98.7%` all-core / `90.2%` CPU0**, `c0_llcc = 88/s`, `ddr=0`). Battery
     SOC moved `100% -> 98%` over 30 minutes (`pmic_fg` steady `+164..+166 mA`).
3. **Staged P0 Exit & Non-Blocking Remaining Optimizations**:
   - With full 8-core boot, dynamic EPSS/DDR/GMU DVFS, screen-on desktop, locked
     standby, and 30-minute sustained operation verified free of thermal runaways
     or throttling, the timed workload passed under that profile. The interactive P0
     remains open; see the regression audit above.
   - Non-blocking remaining floor optimizations (`+8.66 °C` locked vs `+2.8 °C`
     stock Android) recorded in `CHECKLIST.md` for unified follow-up: `SDX55M` MHI
     `M3` + PCIe2 L1ss, `dispcc` `MDSS_CORE_GDSC`/`MM0` gate, `gpu_cx_gdsc` off
     during slumber, `ADSP`/`SLPI` deeper sleep, `QCA6390 PCIe0` ASPM, and
     unplugged 8 h standby test.
