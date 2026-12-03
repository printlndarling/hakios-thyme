# Cross-platform RAM boot

The Windows batch file and the Linux/macOS shell script use the same Python
launcher. The phone starts in Android with USB debugging authorized. The
launcher checks the device and battery, checks the unlocked state in fastboot,
and sends the loader and system images to RAM. Restarting the phone returns
to Android. The daily RAM kernel uses the existing low-battery, thermal, and
watchdog settings from [ram.args](../ram.args). The daily launcher omits
test return timers. On development hosts, use `XL_SECS=0` with the same
RAM arguments to omit the timer in `xl`. The daily launcher selects
CPU0, all eight cores and native UFS, and checks that the loader and
kernel both support the untimed watchdog mode. Its watchdog monitors
progress while XNU runs. The 55-second reset fallback begins only
after XNU returns to EFI. The timed engineering tools can still use
the seven-core watcher or the explicit `SOAK_CPU_PROFILE=eight-core`
profile. Rebuild both the kernel and the USB boot image before using
the new daily profile.

## Optional staged startup cooling

For a guarded manual test without a time limit, use
`--staged-thermal` with a matched eight-core kernel and loader.
Pair it with `--check` to assemble the payload offline first.

```sh
python3 devices/thyme/ram-boot.py --bundle-dir PATH --staged-thermal --check
```

This selects the staged response used in the timed startup tests.
The launcher checks the normal battery protection and watchdog
arguments before enabling it. The strict policy remains the
default. Staged startup has been observed in timed hardware
runs. Untimed watchdog behavior and interactive use still need
verification together on the phone.
[Timed evidence](power-validation.md#calendar-memory-advice-versus-task-cpu).

## Manual lock-screen check

Add `--manual-unlock` to keep the lock screen visible until a swipe
from the bottom edge. If the display is asleep, wake it with the side
button before swiping. Use a regular daily companion without scripted
gestures. The untimed launcher's recovery and battery guards apply
with either thermal policy.

```sh
python3 devices/thyme/ram-boot.py --bundle-dir PATH --staged-thermal --manual-unlock --check
```

## Where the images go

The launcher uses `thyme-bundle/` beside the README when it exists. Use
`--bundle-dir /path/to/images` for a different directory. Otherwise, after
building in the current checkout, the launcher uses these output paths.

| Bundle file | Build output |
|---|---|
| `xnu-usb.img` | `devices/thyme/prebuilt/xnu-usb.img` |
| `hakios-kernel` | `hakios-kernel` |
| `root.apfs` | `userland/root.apfs` |
| `system.apfs` | `userland/system.apfs` |

Keep the four files from one build. Rebuild `xnu-usb.img` using the current
`devices/thyme/build-loader.sh`. The launcher checks the embedded loader
before contacting the phone, and accepts the thyme loader that keeps logs in
RAM for USB retrieval. The older thyme loader wrote diagnostics to `logdump`. The loader and APFS images are built
locally with licensed IPSW and firmware inputs. Optional `fw-wifi/mac` is
read from the checkout. Keep it and any private network configuration local.

## First-run downloads

Use `--bundle-url` with an HTTPS link to a version 1 manifest. For a persistent
launcher shortcut, set `HAKIOS_THYME_BUNDLE_URL` to that link. An explicit
`--bundle-dir` takes precedence over the environment variable. Each image
URL can be relative to the manifest or an absolute HTTPS URL. Use a
trusted manifest URL, since it supplies the expected hashes.

```json
{
  "version": 1,
  "device": "thyme",
  "files": {
    "xnu-usb.img": {"url": "xnu-usb.img", "sha256": "<64 hex characters>"},
    "hakios-kernel": {"url": "hakios-kernel", "sha256": "<64 hex characters>"},
    "root.apfs": {"url": "root.apfs", "sha256": "<64 hex characters>"},
    "system.apfs": {"url": "system.apfs", "sha256": "<64 hex characters>"}
  }
}
```

Use `--check` to resolve inputs, verify downloaded hashes, and build the
staged payload without contacting a phone. Downloads and Google Platform-Tools
go under the ignored `out/thyme-ram-boot/` directory. The project currently has
no release that provides the four images.

## If the phone is still in fastboot

Reconnect the data cable if needed. With only the target phone attached,
`fastboot reboot` returns it to Android. A long press of the power button can
restart the phone if the loader is unresponsive. For timed engineering runs
and kernel logs on capable development hosts, use the repository's
[`xl`](../../../xl) workflow.

## Timed daily scene on a development host

Use a single authorized thyme in Android and put `adb` and `fastboot` on
`PATH`. The soak uses the same 40% minimum charge and battery temperature
below 40 °C as the cross-platform launcher. The development profile requests a 60 °C chip return,
40 °C battery return and a sustained-rise guard on a compatible
kernel. See [power validation](power-validation.md) for the policy and
test scope. Start from a fresh loader session with the desired system
image. The script validates the embedded
loader and stages a host-only payload check before changing the USB state.

```sh
SYSTEM_IMAGE=userland/system.apfs SCENE=userland/root.apfs \
  SOAK_SECS=1800 SOAK_STEP=300 devices/thyme/soak.sh
```

Build `userland/root.apfs` for the daily scene before running this command.
The script defaults to the locally prepared wireless test scene at
`out/thyme-boot/root-wirelessfull.apfs`. It keeps the battery, thermal and
watchdog arguments from [ram.args](../ram.args). Optional interval
screenshots are requested while the kernel is running, with a one-minute
margin before the requested end.

Set `SOAK_CPU_PROFILE=eight-core` with the current thyme RAM loader for
an eight-core soak. It defaults to native UFS reads and collects the
log after XNU returns. See [eight-core recovery](power-validation.md#eight-core-ram-boot).

`SOAK_GPU_WORK_DVFS=1` enables GPU work timing for the Adreno 650
instead of relying solely on submission counts. Use a kernel built
with the updated driver. Thermal and battery limits still apply.

With a current loader, a live log request arriving just after kernel
return keeps the completed kernel log staged for USB upload. This
preserves the exit evidence when `XL_FOLLOW` overlaps thermal or timed
return. Rebuild the loader image before using the fix.

For power diagnosis, `SOAK_POWER_TRACE=1` enables early temperature and
per-core busy-counter logs. `SOAK_THERMAL_STOP_C` can lower the existing
thermal guard for that run. Use short guarded intervals and see the
[matched-condition power procedure](power-validation.md). Set
`SOAK_PMIC_FG=1` to log read-only PM8150B gauge and charger samples.
`SOAK_PMIC_FG=2` feeds five-second temperature, net-current and charge
samples to the guards. For 15 seconds a fresh sample can raise the guarded
temperature, clear a charging hint during net discharge, or lower the
charge used by the low-battery guard.

The daily launcher disables the touch latency observer. Timed soaks
enable it by default. Set `SOAK_TOUCH_TRACE=0` for power measurements.
This turns off the touch-latency instrumentation, including
SpringBoard's 10 ms diagnostic polling and per-frame trace messages.
Touch input, GPU rendering and display output use the same drivers.
Use `SOAK_FB_HZ=60` or `SOAK_FB_HZ=90` for matched display runs.
Confirm the panel's measured TE rate in the kernel log for each run.

`SOAK_THERMAL_RISE=staged` opts into the bounded thermal trial with
transient cooling, a timed hot limit and an independent chip ceiling.
It requires the new kernel and the standard 60 °C profile. See
[the staged thermal policy](power-validation.md#stock-cooling-policy-and-staged-hakios-response).

For a staged startup measurement, `SOAK_POWER_PROFILE=startup-ramp`
keeps the daily hardware settings and requests at most 1200 MHz for
the first 60 seconds of EPSS initialization, then releases one
frequency row per 500 ms. The lower thermal limit takes precedence.
For ordinary DVFS comparisons, sample after the `startup ceiling released`
marker and confirm the screen state.
`SOAK_POWER_PROFILE=isolated` selects independent CPUs, firmware
DDR requests, and a skipped SDX55 startup. `equal-quantum` enables
the first-quantum trial on the same profile. Use the standard
loader transport for comparable early traces.

```sh
SOAK_POWER_PROFILE=isolated SOAK_POWER_TRACE=1 SOAK_THERMAL_STOP_C=60 \
  SOAK_UIM_READONLY=1 SOAK_SECS=80 devices/thyme/soak.sh
```

For a startup timing comparison on thyme, `SOAK_ADSP_DELAY_S`
accepts 0–30 seconds. The default 0 starts the audio DSP normally.
A nonzero value delays normal `adsp=1` bring-up in its worker
while the rest of the system starts. A shutdown wakes and cancels
a delayed worker. Use the original scene with and without the
delay on a guarded run, and examine the DSP startup markers.

`SOAK_TURNSTILE_BATCH=1` enables the 2 ms turnstile
deallocation wakeup trial and requires `SOAK_POWER_TRACE=1`.
Compare `powermpsc` and temperature traces with the option
disabled on the same guarded profile.

Set `SOAK_RADIO_PROFILE=bluetooth-off` or `wlan-off` to skip startup of
one radio driver while collecting a guarded power trace. The default
`daily` uses the radio settings in `ram.args`. A WLAN-off run can use
loader logs for evidence. Wi-Fi HDB and SSH are unavailable in that run.

For a lock-screen comparison, `SOAK_DISABLE_AUTO_UNLOCK=1` sends
`autounlock=0` to suppress SpringBoard's development fallback.
Pair it with a companion that schedules no unlock gesture during the
measurement window.

Each run saves its upload and run transcripts, the final kernel log and any
screenshots under a unique `logs/soak.*` directory. A successful run requires
a normal loader result, the kernel timer-expiry marker, and Android boot
completion. A battery or thermal exit, a panic, or missing evidence fails the
test. A completed timer is one uptime observation. Use the native app and
long-term gates in the [checklist](../CHECKLIST.md) to record wider coverage.

## NFC-A passive polling

Build the dedicated polling scene on WSL2 and run it with the normal
battery, thermal and timer guards.

```sh
SCENE=nfcpoll METAL_PLUGIN=ca devices/thyme/build-root.sh
SCENE=out/thyme-boot/root-nfcpoll.apfs SOAK_UIM_READONLY=1 SOAK_SECS=120 devices/thyme/soak.sh
```

The scene opens `/dev/hakios-nfc`, initializes NCI 2.0, runs one bounded
passive NFC-A poll, then requests idle deactivation. It reports command
results and any discovered technology or protocol. If a known test tag
is available, present it near the rear NFC antenna during the polling
window. The scene leaves tag identifiers and contents out of the log.
The daily scene leaves this test opt-in.

## Dual-SIM inventory

With two active SIMs, `SOAK_UIM_READONLY=1` observes the modem's UIM
inventory during the normal CommCenter boot. It disables the port's
diagnostic slot switch, provisioning and SMS submit. The inventory
counts present and READY SIM/USIM applications and reports the
primary and secondary GW indices.

To sample network registration on both lines, enable the optional probe
and keep the UIM observation profile.

```sh
SOAK_UIM_READONLY=1 SOAK_DSDS_PROBE=1 SOAK_SECS=160 devices/thyme/soak.sh
```

The dedicated NAS clients bind to the two subscriptions and query their
registration and LTE/NR RSRP up to three times, then read the network
selection preference. A missing or timed-out signal result leaves the
remaining registration samples scheduled. The launcher keeps five-second
log snapshots alongside the live kernel log in `logs/` by default.
The kernel labels the samples `DSDS NAS subscription`. Native line
controls have a separate acceptance check.

## App-only Metal

Use `--metal-apps` with a compatible RAM Boot bundle to expose Metal to
separately installed applications while the compositor keeps its regular
renderer. Use `--metal-apps --check` to validate the bundle without a phone.
For the timed soak, `SOAK_METAL_APPS=1` selects the same profile.

The historical Baidu Maps verification used an operator-provided bundle.
Current build images omit it. To repeat that comparison, install an
authorized copy separately, handle first-launch choices on the phone,
then check map tiles and panning.
