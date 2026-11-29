#!/bin/bash
# Sample the attached stock thyme without changing settings or writing to the phone.
set -euo pipefail

samples=${1:-12}
interval=${2:-10}
if ! [[ $samples =~ ^[1-9][0-9]*$ && $interval =~ ^[1-9][0-9]*$ ]]; then
    echo 'usage: sample-android-power.sh [samples] [interval-seconds]' >&2
    exit 2
fi
device=$(adb shell getprop ro.product.device | tr -d '\r')
if [[ $device != thyme ]]; then
    echo 'sample-android-power: expected stock Android on thyme' >&2
    exit 1
fi

printf 'Stock thyme Android. Battery current is signed net current while charging.\n'
for ((sample = 1; sample <= samples; sample++)); do
    adb shell 'su -c sh' <<'ANDROID' | tr -d '\r'
echo "captured_utc $(date -u +%FT%TZ)"
dumpsys power | grep -E 'mWakefulness=|Display Power: state='
dumpsys battery | grep -E 'AC powered|USB powered|Wireless powered|status:|level:|temperature:|voltage:'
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
for name in battery/current_now battery/voltage_now usb/voltage_now usb/input_current_now usb/current_now; do
    file=/sys/class/power_supply/$name
    if test -r "$file"; then IFS= read -r value <"$file"; printf 'supply %s %s\n' "$name" "$value"; fi
done
ANDROID
    if ((sample < samples)); then sleep "$interval"; fi
done
