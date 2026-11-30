#!/bin/bash
# HFS Plus, built into the kernel, on a disk image of its own: userland/src/hfs_test.c as process 1 of a tiny APFS root,
# the volume on a writable virtio disk (virtio_blk=2). Run it twice on the same image to see what the first run wrote
# still there ("boot number 2").
# usage: qemu/run-hfs-test.sh [IMAGE]      (default: a new 256 MB volume in qemu/hfs-test/)
# HFS_TEST_ORDERLY_RETURN=1 leaves /private/var dirty until loader_return_after.
# Reuse the same image for a second boot to check the first boot's data.
# needs: the kernel built (make kernel), mkfs.hfsplus (hfsprogs) in $PATH or $MKFS
cd "$(dirname "$(readlink -f "$0")")/.." || exit 1
W=qemu/hfs-test
defines=()
args="cpus=1 debug=0x8 rd=md0 virtio_blk=2"
if [ "${HFS_TEST_ORDERLY_RETURN:-0}" = 1 ]; then
	W=qemu/hfs-return-test
	defines=(-DHFS_TEST_ORDERLY_RETURN=1)
	args="$args loader_return_after=20"
fi
mkdir -p "$W/root/dev" "$W/root/mnt" "$W/root/private/var" "$W/root/sbin"
IMG=${1:-$W/hfs.img}
if [ ! -f "$IMG" ]; then
	truncate -s 256M "$IMG"
	"${MKFS:-mkfs.hfsplus}" -s -J -U 0 -G 0 -M 755 -v Data "$IMG" || exit 1
fi
IMG=$(realpath "$IMG") || exit 1
. ./xnu-env.sh
xnu-clang -arch arm64 -Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-builtin "${defines[@]}" \
	-Wl,-e,__start -Wl,-pagezero_size,0x100000000 -o $W/root/sbin/launchd userland/src/hfs_test.c || exit 1
python3 tools/apfs/mkapfs.py -o $W/root.apfs Root=$W/root >/dev/null || exit 1
xnuloader/mkpayload.py -o qemu/payload.bin kernel=hakios-kernel ramdisk=$W/root.apfs \
	--cmdline "$args" >/dev/null || exit 1
seconds=60
[ "${HFS_TEST_ORDERLY_RETURN:-0}" != 1 ] || seconds=30
status=0
qemu/run.sh "$seconds" -global virtio-mmio.force-legacy=false \
	-drive "file=$IMG,format=raw,if=none,id=hd" -device virtio-blk-device,drive=hd > "$W/serial.log" || status=$?
grep -aE 'hfs_test|^hfs:|^jnl:|virtio-blk|panic\(' "$W/serial.log"
if [ "$status" -ne 0 ] && [ "$status" -ne 124 ]; then
	exit "$status"
fi
if [ "${HFS_TEST_ORDERLY_RETURN:-0}" = 1 ]; then
	grep -aqF "hfs_test: buffered writes complete" "$W/serial.log" &&
	    grep -aqF "hfs: /private/var synchronized before loader return" "$W/serial.log"
else
	grep -aqF "hfs_test: ALL OK" "$W/serial.log"
fi
