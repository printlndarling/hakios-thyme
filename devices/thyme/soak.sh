#!/bin/bash
# Run a timed daily scene from RAM. See docs/ram-boot.md for evidence and options.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"

export PATH=${PATH}:/tmp/hakios-phone-tools:/usr/local/bin:/usr/bin:/bin
export XL_FIRMWARE=${XL_FIRMWARE:-silicium}
export XL_BOOT_IMAGE=${XL_BOOT_IMAGE:-devices/thyme/prebuilt/xnu-usb.img}
export XL_LOADER=${XL_LOADER:-kernel/xnuloader/loader-thyme.efi}

SYSTEM_IMAGE=${SYSTEM_IMAGE:-devices/thyme/prebuilt/system.apfs}
SCENE=${SCENE:-out/thyme-boot/root-wirelessfull.apfs}
SOAK_SECS=${SOAK_SECS:-1800}
SOAK_STEP=${SOAK_STEP:-300}
ARGS=$(tr -d '\n' < devices/thyme/ram.args)
# ram.args omits boot arguments that equal their kernel defaults to stay inside the
# command-line limit. Name the ones the soak switches edit so both the default run
# and an explicit override reach the loader as a single, unambiguous value.
for arg in thermal_stop=0 thermal_rise_stop=0 touch_lat=0; do
	name=${arg%%=*}
	if ! grep -Eq "(^| )${name}=[^ ]*( |$)" <<<"$ARGS"; then
		ARGS="$ARGS $arg"
	fi
done

case "${SOAK_RADIO_PROFILE:-daily}" in
daily) ;;
bluetooth-off) ARGS=$(sed -E 's/(^| )bt=1($| )/\1bt=0\2/' <<<"$ARGS") ;;
wlan-off) ARGS=$(sed -E 's/(^| )wifi=1($| )/\1wifi=0\2/' <<<"$ARGS") ;;
*) echo "soak: SOAK_RADIO_PROFILE must be daily, bluetooth-off, or wlan-off" >&2; exit 1 ;;
esac

# Thermal diagnostics can set a cutoff while keeping any non-zero ram.args cap.
if [ -n "${SOAK_THERMAL_STOP_C:-}" ]; then
	default_stop=$(sed -n 's/.*\bthermal_stop=\([0-9]*\).*/\1/p' <<<"$ARGS")
	if ! [[ $SOAK_THERMAL_STOP_C =~ ^[1-9][0-9]{0,2}$ ]] ||
	   (( SOAK_THERMAL_STOP_C > 105 )) ||
	   ! [[ $default_stop =~ ^(0|[1-9][0-9]*)$ ]] ||
	   { (( default_stop > 0 )) && (( SOAK_THERMAL_STOP_C > default_stop )); }; then
		echo "soak: SOAK_THERMAL_STOP_C must be 1..105 and at or below the daily thermal cutoff" >&2
		exit 1
	fi
	ARGS=$(sed -E "s/\bthermal_stop=[0-9]+\b/thermal_stop=$SOAK_THERMAL_STOP_C/" <<<"$ARGS")
fi
case "${SOAK_TOUCH_TRACE:-1}" in
0|1) ARGS=$(sed -E "s/(^| )touch_lat=[01]($| )/\\1touch_lat=${SOAK_TOUCH_TRACE:-1}\\2/" <<<"$ARGS") ;;
*) echo "soak: SOAK_TOUCH_TRACE must be 0 or 1" >&2; exit 1 ;;
esac
case "${SOAK_POWER_TRACE:-0}" in
0) ;;
1) ARGS="$ARGS power_trace=1"
   export XL_FOLLOW_KEEP="${XL_FOLLOW_KEEP-1}" ;;
*) echo "soak: SOAK_POWER_TRACE must be 0 or 1" >&2; exit 1 ;;
esac

if ! [[ $SOAK_SECS =~ ^[1-9][0-9]{0,5}$ && $SOAK_STEP =~ ^[1-9][0-9]{0,5}$ ]]; then
	echo "soak: SOAK_SECS and SOAK_STEP must be positive integers below 1000000" >&2
	exit 1
fi
for image in "$SYSTEM_IMAGE" "$SCENE" "$XL_BOOT_IMAGE" "$XL_LOADER"; do
	[ -s "$image" ] || { echo "soak: missing or empty image: $image" >&2; exit 1; }
done

# The thyme loader's run-payload window is 0x03f00000 bytes.
export XL_USB_HANDOFF=${SOAK_USB_HANDOFF:-0}
case "$XL_USB_HANDOFF" in
0|1) ;;
*) echo "soak: SOAK_USB_HANDOFF must be 0 or 1" >&2; exit 1 ;;
esac
cpu_profile=${SOAK_CPU_PROFILE:-default}
loader_check=--check-loader
case "$cpu_profile" in
default) ;;
eight-core)
	if [ "$XL_USB_HANDOFF" = 1 ] || (( SOAK_SECS > 999944 )); then
		echo "soak: eight-core requires EFI USB and room for a 55 s recovery margin" >&2
		exit 1
	fi
	ARGS=$(sed -E 's/(^| )bootcpu=7( |$)/\1bootcpu=0\2/; s/(^| )cpus=7( |$)/\1cpus=8\2/' <<<"$ARGS")
	ARGS="$ARGS small_cores_after=0 apss_wdt_boot=1 cpu0_guard_on_return=1 cpu0_reset_after_return=1 cpu0_reset_after=$((SOAK_SECS + 55))"
	SOAK_UFS_NATIVE=${SOAK_UFS_NATIVE:-1}
	export XL_FOLLOW=
	loader_check=--check-eight-core-loader
	;;
*) echo "soak: SOAK_CPU_PROFILE must be default or eight-core" >&2; exit 1 ;;
esac
export XL_MAX_PAYLOAD=66060288 XL_SECS=$SOAK_SECS XL_REBOOT_AFTER=1 XL_DETACH=0 XL_HOME=android XL_RAMDISK="$SCENE"
pcie2_test=1
pcie2_bhi=2
pcie2_mhi=2
case "${SOAK_POWER_PROFILE:-daily}" in
daily) ;;
startup-ramp)
	ramp_s=${SOAK_STARTUP_RAMP_S:-1}
	if ! [[ $ramp_s =~ ^[1-9][0-9]{0,2}$ ]] || (( ramp_s > 600 )); then
		echo "soak: SOAK_STARTUP_RAMP_S must be an integer from 1 to 600" >&2
		exit 1
	fi
	if grep -Eq '(^| )cpufreq_startup=[0-9]+($| )' <<<"$ARGS"; then
		ARGS=$(sed -E "s/(^| )cpufreq_startup=[0-9]+($| )/\\1cpufreq_startup=$ramp_s\\2/" <<<"$ARGS")
	else
		ARGS="$ARGS cpufreq_startup=$ramp_s"
	fi
	;;
isolated|equal-quantum)
	pcie2_test=0
	pcie2_bhi=0
	pcie2_mhi=0
	equal_quantum=0
	if [ "$SOAK_POWER_PROFILE" = equal-quantum ]; then
		equal_quantum=1
	fi
	ARGS="$ARGS small_cores=0 ddr=0 sched_equal_quantum=$equal_quantum"
	;;
*) echo "soak: SOAK_POWER_PROFILE must be daily, startup-ramp, isolated, or equal-quantum" >&2; exit 1 ;;
esac
export XL_CMDLINE="debug=0x8 rd=md0 $ARGS pcie2_test=$pcie2_test pcie2_bhi=$pcie2_bhi ufs=2 pcie2_msi=1 pcie2_sid=5 pcie2_mhi=$pcie2_mhi pcie2_nr=0"
case "${SOAK_PMIC_FG:-0}" in
0) ;;
1|2) XL_CMDLINE="$XL_CMDLINE pmic_fg=$SOAK_PMIC_FG" ;;
*) echo "soak: SOAK_PMIC_FG must be 0, 1 or 2" >&2; exit 1 ;;
esac
case "${SOAK_TURNSTILE_BATCH:-0}" in
0) ;;
1)
	if [ "${SOAK_POWER_TRACE:-0}" != 1 ]; then
		echo "soak: SOAK_TURNSTILE_BATCH requires SOAK_POWER_TRACE=1" >&2
		exit 1
	fi
	XL_CMDLINE="$XL_CMDLINE turnstile_batch=1"
	;;
*) echo "soak: SOAK_TURNSTILE_BATCH must be 0 or 1" >&2; exit 1 ;;
esac
case "${SOAK_STARTUP_SYSCALLS:-0}" in
0) ;;
1|2) XL_CMDLINE="$XL_CMDLINE startup_syscalls=$SOAK_STARTUP_SYSCALLS" ;;
*) echo "soak: SOAK_STARTUP_SYSCALLS must be 0, 1 or 2" >&2; exit 1 ;;
esac
case "${SOAK_ADSP_DELAY_S:-0}" in
0) ;;
[1-9]|[12][0-9]|30) XL_CMDLINE="$XL_CMDLINE adsp_start_delay=$SOAK_ADSP_DELAY_S" ;;
*) echo "soak: SOAK_ADSP_DELAY_S must be an integer from 0 to 30" >&2; exit 1 ;;
esac
case "${SOAK_DISABLE_AUTO_UNLOCK:-0}" in
0) ;;
1) XL_CMDLINE="$XL_CMDLINE autounlock=0" ;;
*) echo "soak: SOAK_DISABLE_AUTO_UNLOCK must be 0 or 1" >&2; exit 1 ;;
esac
case "${SOAK_USB_GADGET:-0}" in
0) ;;
1|2|3) if [ "$XL_USB_HANDOFF" != 1 ]; then
       echo "soak: SOAK_USB_GADGET requires SOAK_USB_HANDOFF=1" >&2
       exit 1
   fi
   XL_CMDLINE="$XL_CMDLINE usb_gadget=$SOAK_USB_GADGET" ;;
*) echo "soak: SOAK_USB_GADGET must be 0, 1, 2 or 3" >&2; exit 1 ;;
esac
case "${SOAK_METAL_APPS:-0}" in
0) ;;
1) python3 devices/thyme/ram-boot.py --check-metal-apps "$SCENE"
   XL_CMDLINE="$XL_CMDLINE metal=1 metal_apps=2" ;;
*) echo "soak: SOAK_METAL_APPS must be 0 or 1" >&2; exit 1 ;;
esac
case "${SOAK_DSDS_PROBE:-0}" in
0) ;;
1) XL_CMDLINE="$XL_CMDLINE pcie2_dsds_probe=1"
   export XL_FOLLOW="${XL_FOLLOW-5}" XL_FOLLOW_KEEP="${XL_FOLLOW_KEEP-1}" ;;
*) echo "soak: SOAK_DSDS_PROBE must be 0 or 1" >&2; exit 1 ;;
esac
case "${SOAK_HDB_SCREEN:-0}" in
0) ;;
1) XL_CMDLINE="$XL_CMDLINE hdb_screen=1" ;;
*) echo "soak: SOAK_HDB_SCREEN must be 0 or 1" >&2; exit 1 ;;
esac
case "${SOAK_HDB_USB_LOG:-0}" in
0) ;;
1) XL_CMDLINE="$XL_CMDLINE hdb_usb_log=1" ;;
*) echo "soak: SOAK_HDB_USB_LOG must be 0 or 1" >&2; exit 1 ;;
esac
case "${SOAK_UIM_READONLY:-0}" in
0) ;;
1) XL_CMDLINE="$XL_CMDLINE pcie2_uiswitch=0 pcie2_no_sms=1" ;;
*) echo "soak: SOAK_UIM_READONLY must be 0 or 1" >&2; exit 1 ;;
esac
case "${SOAK_VAR_STORE:-0}" in
0) ;;
1) XL_CMDLINE="$XL_CMDLINE var_store=1" ;;
*) echo "soak: SOAK_VAR_STORE must be 0 or 1" >&2; exit 1 ;;
esac
case "${SOAK_UFS_NATIVE:-0}" in
0) ;;
1|2|3) XL_CMDLINE="$XL_CMDLINE ufs_native=$SOAK_UFS_NATIVE" ;;
*) echo "soak: SOAK_UFS_NATIVE must be 0, 1, 2 or 3" >&2; exit 1 ;;
esac
case "${SOAK_GPU_WORK_DVFS:-1}" in
0|1)
	if grep -Eq '(^| )gpu_dvfs_work=[01]($| )' <<<"$XL_CMDLINE"; then
		XL_CMDLINE=$(sed -E "s/(^| )gpu_dvfs_work=[01]($| )/\\1gpu_dvfs_work=${SOAK_GPU_WORK_DVFS:-1}\\2/" <<<"$XL_CMDLINE")
	else
		XL_CMDLINE="$XL_CMDLINE gpu_dvfs_work=${SOAK_GPU_WORK_DVFS:-1}"
	fi
	;;
*) echo "soak: SOAK_GPU_WORK_DVFS must be 0 or 1" >&2; exit 1 ;;
esac
python3 devices/thyme/ram-boot.py "$loader_check" "$XL_BOOT_IMAGE"
./tools/scripts/xl check-payload

serial=$(python3 devices/thyme/ram-boot.py --preflight)
if [ -n "${XL_ADB_SERIAL:-}" ] && [ "$XL_ADB_SERIAL" != "$serial" ]; then
	echo "soak: XL_ADB_SERIAL does not match the verified device" >&2
	exit 1
fi
attached=$(timeout -k 2 10 fastboot devices)
if [ -n "$attached" ]; then
	echo "soak: disconnect other fastboot devices before starting" >&2
	exit 1
fi
export XL_ADB_SERIAL=$serial

mkdir -p logs
evidence=$(mktemp -d logs/soak.XXXXXXXX)
if [ "$cpu_profile" = eight-core ]; then
	echo "soak: ${SOAK_SECS}s eight-core scene, evidence $evidence"
else
	echo "soak: ${SOAK_SECS}s timed scene, framebuffer interval ${SOAK_STEP}s, evidence $evidence"
fi
capture_pid=
recover=1
cleanup() {
	if [ -n "$capture_pid" ]; then
		kill "$capture_pid" 2>/dev/null || true
		wait "$capture_pid" 2>/dev/null || true
	fi
	if [ "$recover" = 1 ] && [ "$(timeout -k 2 15 ./tools/scripts/xl state)" = loader ]; then
		timeout -k 2 15 ./tools/scripts/xl reboot >&2 || true
	fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP

# Always start from Android and upload the chosen system image for this run.
./tools/scripts/xl ramdisk "$SYSTEM_IMAGE" | tee "$evidence/ramdisk.log"

if [ "$XL_USB_HANDOFF" = 0 ] && [ "$cpu_profile" = default ]; then
	(
		for ((elapsed=SOAK_STEP; elapsed <= SOAK_SECS - 60; elapsed+=SOAK_STEP)); do
			sleep "$SOAK_STEP" </dev/null >/dev/null 2>&1
			./tools/scripts/xl screenshot-live "$evidence/screen-$elapsed.png" || true
		done
	) &
	capture_pid=$!
fi

run_status=0
./tools/scripts/xl run | tee "$evidence/host.log" || run_status=$?

# An authorized adb transport appears before Android has finished booting.
for ((attempt=0; attempt<45; attempt++)); do
	booted=$(timeout -k 2 3 adb -s "$serial" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r' || true)
	[ "$booted" = 1 ] && break
	# Fix up a failed loader reboot before waiting out the full deadline.
	if [ "$attempt" = 0 ] && [ "$(timeout -k 2 15 ./tools/scripts/xl state)" = loader ]; then
		timeout -k 2 15 ./tools/scripts/xl reboot || true
	fi
	sleep 2
done
if [ "$booted" != 1 ]; then
	echo "soak: Android boot completion was not observed" >&2
	exit 1
fi
recover=0
echo "soak: Android boot completed"

if [ "$XL_USB_HANDOFF" = 1 ]; then
	if [ "$run_status" != 0 ]; then
		echo "soak: USB handoff run failed" >&2
		exit 1
	fi
	echo "soak: USB handoff reset observed; use the LAN session to capture live diagnostics"
	exit 0
fi

log=$(tr -d '\r' < "$evidence/host.log" |
	sed -nE 's/^result: returned [1-9][0-9]* 0 +\[(logs\/([0-9]{8}-)?[0-9]{6}-run\.log)\]$/\1/p')
if [ "$run_status" != 0 ] || [ ! -s "$log" ]; then
	echo "soak: no clean loader return with a kernel log" >&2
	exit 1
fi
cp -- "$log" "$evidence/kernel.log"
sha256sum "$evidence/kernel.log"
if [ "${SOAK_POWER_TRACE:-0}" = 1 ]; then
	for live in "$log".live "$log".live.*; do
		if [ -s "$live" ]; then
			copy="$evidence/kernel-${live##*.log.}.log"
			cp -- "$live" "$copy"
			sha256sum "$copy"
		fi
	done
fi
for sample in "$evidence"/kernel-live*.log "$evidence/kernel.log"; do
	if [ -s "$sample" ] &&
	   grep -aEq -- '--- (battguard|thermal): [^[:cntrl:]]*back to the loader ---' "$sample"; then
		echo "soak: power guard exit recorded in $sample" >&2
		exit 1
	fi
done
if ! grep -axq -- '--- loader_return_after expired ---' "$evidence/kernel.log" ||
	grep -aEq 'panic\(cpu|Debugger message: panic' "$evidence/kernel.log"; then
	echo "soak: the log does not show a clean timed return" >&2
	exit 1
fi
echo "soak: timed return verified for ${SOAK_SECS}s; evidence $evidence"
