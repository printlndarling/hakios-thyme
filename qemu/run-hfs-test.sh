#!/bin/bash
# HFS Plus, built into the kernel, on a disk image of its own: userland/src/hfs_test.c as process 1 of a tiny APFS root,
# the volume on a writable virtio disk (virtio_blk=2). Run it twice on the same image to see what the first run wrote
# still there ("boot number 2").
# usage: qemu/run-hfs-test.sh [IMAGE]      (default: a new 256 MB volume in qemu/hfs-test/)
# HFS_TEST_ORDERLY_RETURN=1 leaves /private/var dirty until loader_return_after.
# HFS_TEST_EXPECT_BOOT=2 requires the first boot's counter and data on the reused image.
# HFS_TEST_SQLITE_FIXTURE=DIR adds a database and WAL made by qemu/hfs-sqlite-fixture.py.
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
expect="${HFS_TEST_EXPECT_BOOT:-0}"
if ! [[ $expect =~ ^(0|[1-9][0-9]{0,5})$ ]]; then
	echo "run-hfs-test: expected boot must be 0 to 999999" >&2
	exit 1
fi
defines+=("-DHFS_TEST_EXPECT_BOOT=$expect")
fixture_dir="${HFS_TEST_SQLITE_FIXTURE:-}"
if [ -n "$fixture_dir" ]; then
	if [ "${HFS_TEST_ORDERLY_RETURN:-0}" != 1 ]; then
		echo "run-hfs-test: SQLite fixture needs HFS_TEST_ORDERLY_RETURN=1" >&2
		exit 1
	fi
	mkdir -p "$W/root/fixture" || exit 1
	cp "$fixture_dir/session.sqlite" "$fixture_dir/session.sqlite-wal" "$W/root/fixture/" || exit 1
	defines+=(-DHFS_TEST_SQLITE=1)
fi
mkdir -p "$W/root/dev" "$W/root/mnt" "$W/root/private/var" "$W/root/sbin"
IMG=${1:-$W/hfs.img}
if [ ! -f "$IMG" ]; then
	truncate -s 256M "$IMG"
	"${MKFS:-mkfs.hfsplus}" -s -J -U 0 -G 0 -M 755 -v Data "$IMG" || exit 1
fi
IMG=$(realpath "$IMG") || exit 1
. ./xnu-env.sh
xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS${XNU_SDK_VERSION}.sdk" \
	-Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-builtin "${defines[@]}" \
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
if [ "$expect" != 0 ]; then
	grep -aqE "^hfs_test: this volume's boot number $expect[[:space:]]*$" "$W/serial.log" || exit 1
fi
if [ "${HFS_TEST_ORDERLY_RETURN:-0}" = 1 ]; then
	grep -aqF "hfs_test: buffered writes complete" "$W/serial.log" &&
	    grep -aqF "hfs: /private/var synchronized before loader return" "$W/serial.log" &&
	    ! grep -aqE 'hfs_test: FAILED|panic\(cpu' "$W/serial.log" || exit 1
	if [ "$expect" -gt 1 ]; then
		grep -aqF "hfs_test: previous boot permissions, owner and xattr matched" "$W/serial.log" || exit 1
		if [ -n "$fixture_dir" ]; then
			grep -aqF "hfs_test: previous boot SQLite database and WAL matched" "$W/serial.log" || exit 1
		fi
	fi
else
	grep -aqF "hfs_test: ALL OK" "$W/serial.log"
fi
