# Thyme heat and power validation

Abnormal temperature rise and idle power are P0 on thyme. The
2026-11-29 Windows USB audit received an initial 73.6 °C reading from
the hottest reported on-chip sensor before the host requested an
early reboot. Android boot completed. This reading does not identify
the sensor group, the casing temperature, or the amount of power
consumed by the device.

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


## Guarded HakiOS tracing

Enable a short, guarded RAM Boot using the checked companion and
kernel. Use the standard boot transport when capturing early
governor data. An example of a conservative diagnostic cutoff is 65 °C
on the hottest observed sensor.

```sh
SOAK_POWER_TRACE=1 SOAK_THERMAL_STOP_C=65 SOAK_USB_GADGET=0 \\
  SOAK_UIM_READONLY=1 SOAK_SECS=120 devices/thyme/soak.sh
```

The governor reports `powertrace` every four governor ticks, with
nominal elapsed time, temperatures in tenths of a degree Celsius and
each CPU's measured busy time in parts per thousand. `-1` in the busy counters means no delta was available. CPU
busy time includes interrupt work. These counters measure busy time and
do not establish the power state entered during idle. The existing
battery and timer protections remain active. Stop on unexpectedly fast
heating and record the sensor, time and return outcome.

The development USB gadget schedules a 1 ms event poll and explicitly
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
