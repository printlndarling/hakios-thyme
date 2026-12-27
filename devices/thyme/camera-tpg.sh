#!/bin/bash
# Capture the THYME CSID/IFE test pattern through the real DMA path.
# This is a focused camera diagnostic; it does not enable sensor streaming.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"

export PATH=${PATH}:/tmp/hakios-phone-tools:/usr/local/bin:/usr/bin:/bin
export XL_ADB_SERIAL=${XL_ADB_SERIAL-5290780a}
export XL_FIRMWARE=${XL_FIRMWARE:-silicium}
export XL_BOOT_IMAGE=${XL_BOOT_IMAGE:-devices/thyme/prebuilt/xnu-usb.img}
export XL_LOADER=${XL_LOADER:-kernel/xnuloader/loader-thyme.efi}

SYSTEM_IMAGE=${SYSTEM_IMAGE:-devices/thyme/prebuilt/system.apfs}
SCENE=${SCENE:-out/thyme-boot/root-wirelessfull.apfs}
PREFIX=${1:-logs/cam-tpg}
ARGS=$(tr -d '\n' < devices/thyme/ram.args)
# The daily args bring the camera up (cam=5); the test pattern replaces that.
ARGS=$(printf '%s\n' "$ARGS" | sed -E 's/(^| +)(cam|cam_real|cam_keep_mb)=[^ ]*//g')

[ -f "$SYSTEM_IMAGE" ] || { echo "camera-tpg: no system image: $SYSTEM_IMAGE" >&2; exit 1; }
[ -f "$SCENE" ] || { echo "camera-tpg: no full scene: $SCENE" >&2; exit 1; }

# A second kernel in one loader session is not reliable. Start from Android.
if [ "$(./tools/scripts/xl state)" != android ]; then
	echo "camera-tpg: returning the phone to Android for a fresh loader session"
	./tools/scripts/xl reboot >/dev/null || true
	for _ in $(seq 1 150); do
		[ "$(./tools/scripts/xl state)" = android ] && break
		sleep 2
	done
	[ "$(./tools/scripts/xl state)" = android ] || { echo "camera-tpg: Android did not come back" >&2; exit 1; }
fi

./tools/scripts/xl enter
./tools/scripts/xl ramdisk "$SYSTEM_IMAGE"
XL_SECS=${XL_SECS:-210} \
XL_RAMDISK="$SCENE" \
XL_CMDLINE="$ARGS cam=6 cam_after=0" \
	./tools/scripts/xl run

./tools/scripts/xl camera "$PREFIX"
./tools/scripts/xl reboot
echo "camera-tpg: frames are ${PREFIX}-*.png"
