#!/system/bin/sh
# Switch active boot slot from Android (boot_a) to HakiOS (boot_b) and reboot.
# Must be run as root (e.g. su -c /data/local/tmp/boot-hakios.sh).
set -eu

if [ "$(id -u)" != "0" ]; then
	echo "boot-hakios: must run as root (su)" >&2
	exit 1
fi

if [ -z "${BOOTCTL:-}" ]; then
	for candidate in \
		/data/adb/ksu/bin/bootctl \
		/data/adb/magisk/bootctl \
		/data/adb/ap/bin/bootctl \
		/vendor/bin/bootctl \
		/system/bin/bootctl \
		/system/xbin/bootctl; do
		if [ -x "$candidate" ]; then
			BOOTCTL="$candidate"
			break
		fi
	done
fi
if [ -z "${BOOTCTL:-}" ]; then
	BOOTCTL=$(command -v bootctl 2>/dev/null || true)
fi
if [ -z "${BOOTCTL:-}" ] || [ ! -x "$BOOTCTL" ]; then
	echo "boot-hakios: missing bootctl (checked KernelSU, Magisk, APatch, and PATH)" >&2
	exit 1
fi

DEV=/dev/block/by-name/boot_b
if [ ! -e "$DEV" ]; then
	echo "boot-hakios: missing $DEV" >&2
	exit 1
fi

MAGIC=$(dd if="$DEV" bs=1 count=8 2>/dev/null || true)
BOARD=$(dd if="$DEV" bs=1 skip=48 count=7 2>/dev/null || true)
if [ "$MAGIC" != "ANDROID!" ] || [ "$BOARD" != "HACKiOS" ]; then
	echo "boot-hakios: refusing to switch: boot_b is not a HakiOS image (magic='$MAGIC', board='$BOARD')" >&2
	exit 1
fi

AUTO=0
if [ "${1:-}" = "--auto" ]; then
	AUTO=1
fi

echo "boot-hakios: verified HakiOS image on boot_b; switching active slot to 1 (_b)"
if [ "$AUTO" = "1" ]; then
	MISC=/dev/block/by-name/misc
	if [ ! -e "$MISC" ]; then
		echo "boot-hakios: missing $MISC for --auto" >&2
		exit 1
	fi
	printf 'HAKIOS_AUTO_ONCE' | dd of="$MISC" bs=4096 seek=256 conv=notrunc 2>/dev/null
	echo "boot-hakios: armed one-shot HAKIOS_AUTO_ONCE in misc (offset 1 MiB)"
fi
"$BOOTCTL" set-active-boot-slot 1
if [ "$AUTO" = "1" ]; then
	echo "boot-hakios: rebooting straight into HakiOS..."
else
	echo "boot-hakios: rebooting into HakiOS Boot Menu..."
fi
sync
reboot
