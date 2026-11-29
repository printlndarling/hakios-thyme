#!/bin/bash
# Sample the attached stock thyme without changing settings or writing to the phone.
set -euo pipefail

idle_states=0
boot_sample=0
while (( $# )); do
    case "$1" in
        --idle-states) idle_states=1 ;;
        --boot) boot_sample=1 ;;
        *) break ;;
    esac
    shift
done
samples=${1:-12}
interval=${2:-10}
if ! [[ $samples =~ ^[1-9][0-9]*$ && $interval =~ ^[1-9][0-9]*$ ]]; then
    echo 'usage: sample-android-power.sh [--idle-states] [--boot] [samples] [interval-seconds]' >&2
    exit 2
fi
device=$(adb shell getprop ro.product.device | tr -d '\r')
if [[ $device != thyme ]]; then
    echo 'sample-android-power: expected stock Android on thyme' >&2
    exit 1
fi

printf 'Stock thyme Android. Battery current is signed net current while charging.\n'
for ((sample = 1; sample <= samples; sample++)); do
    {
        printf 'idle_states=%d\n' "$idle_states"
        printf 'boot_sample=%d\n' "$boot_sample"
        cat <<'ANDROID'
echo "captured_utc $(date -u +%FT%TZ)"
if [ "$boot_sample" = 1 ]; then
    IFS=' ' read -r uptime _ </proc/uptime
    printf 'android_uptime_seconds %s\n' "$uptime"
    printf 'android_boot_completed %s\n' "$(getprop sys.boot_completed)"
else
    dumpsys power | grep -E 'mWakefulness=|Display Power: state='
    dumpsys battery | grep -E 'AC powered|USB powered|Wireless powered|status:|level:|temperature:|voltage:'
fi
grep '^cpu' /proc/stat
for zone in /sys/class/thermal/thermal_zone*; do
    test -r "$zone/type" && test -r "$zone/temp" || continue
    IFS= read -r name <"$zone/type"
    case "$name" in
        cpu*usr|gpu*usr|*skin*|*quiet*|*batt*|aoss*usr|*pm8150*)
            IFS= read -r value <"$zone/temp"
            printf 'thermal_milli_C %s %s\n' "$name" "$value"
            ;;
    esac
done
for name in battery/temp battery/current_now battery/voltage_now usb/voltage_now usb/input_current_now usb/current_now; do
    file=/sys/class/power_supply/$name
    if test -r "$file"; then IFS= read -r value <"$file"; printf 'supply %s %s\n' "$name" "$value"; fi
done
if [ "$idle_states" = 1 ]; then
    IFS=' ' read -r uptime _ </proc/uptime
    printf 'cpuidle_uptime_seconds %s\n' "$uptime"
    states_seen=0
    for cpu in /sys/devices/system/cpu/cpu[0-9]*; do
        for state in "$cpu"/cpuidle/state[0-9]*; do
            test -r "$state/name" && test -r "$state/time" && test -r "$state/usage" || continue
            IFS= read -r name <"$state/name" || continue
            IFS= read -r time_us <"$state/time" || continue
            IFS= read -r usage <"$state/usage" || continue
            printf 'cpuidle\t%s\t%s\t%s\t%s\t%s\n' "${cpu##*/}" "${state##*/}" "$name" "$time_us" "$usage"
            states_seen=$((states_seen + 1))
        done
    done
    if [ "$states_seen" = 0 ]; then
        printf 'cpuidle unavailable\n'
    fi
fi
ANDROID
    } | adb shell 'su -c sh' | tr -d '\r'
    if ((sample < samples)); then sleep "$interval"; fi
done
