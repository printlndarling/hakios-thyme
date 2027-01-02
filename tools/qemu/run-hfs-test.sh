#!/bin/bash
# HFS Plus, built into the kernel, on a disk image of its own: userland/src/hfs_test.c as process 1 of a tiny APFS root,
# the volume on a writable virtio disk (virtio_blk=2). Run it twice on the same image to see what the first run wrote
# still there ("boot number 2").
# usage: qemu/run-hfs-test.sh [IMAGE]      (default: a new 256 MB volume in qemu/hfs-test/)
# HFS_TEST_ORDERLY_RETURN=1 leaves /private/var dirty until loader_return_after.
# HFS_TEST_CRASH_AFTER_SYNC=1 kills QEMU after the guest completes F_FULLFSYNC.
# HFS_TEST_EXPECT_BOOT=2 requires the first boot's counter and data on the reused image.
# HFS_TEST_SQLITE_FIXTURE=DIR adds a database and WAL made by qemu/hfs-sqlite-fixture.py.
# needs: the kernel built (make kernel), mkfs.hfsplus (hfsprogs) in $PATH or $MKFS
cd "$(dirname "$(readlink -f "$0")")/.." || exit 1
W=qemu/hfs-test
defines=()
args="cpus=1 debug=0x8 rd=md0 virtio_blk=2"
persist=0
crash="${HFS_TEST_CRASH_AFTER_SYNC:-0}"
case "$crash" in
0|1) ;;
*) echo "run-hfs-test: HFS_TEST_CRASH_AFTER_SYNC must be 0 or 1" >&2; exit 1 ;;
esac
if [ "${HFS_TEST_ORDERLY_RETURN:-0}" = 1 ] || [ "$crash" = 1 ]; then
	W=qemu/hfs-return-test
	persist=1
	defines=(-DHFS_TEST_PERSISTENCE=1)
	if [ "$crash" = 1 ]; then
		defines+=(-DHFS_TEST_CRASH_AFTER_SYNC=1)
	else
		args="$args loader_return_after=20"
	fi
fi
expect="${HFS_TEST_EXPECT_BOOT:-0}"
if ! [[ $expect =~ ^(0|[1-9][0-9]{0,5})$ ]]; then
	echo "run-hfs-test: expected boot must be 0 to 999999" >&2
	exit 1
fi
defines+=("-DHFS_TEST_EXPECT_BOOT=$expect")
fixture_dir="${HFS_TEST_SQLITE_FIXTURE:-}"
if [ -n "$fixture_dir" ]; then
	if [ "$persist" != 1 ]; then
		echo "run-hfs-test: SQLite fixture needs the orderly return or hard stop test" >&2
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
. ./tools/scripts/xnu-env.sh
xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS${XNU_SDK_VERSION}.sdk" \
	-Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-builtin "${defines[@]}" \
	-Wl,-e,__start -Wl,-pagezero_size,0x100000000 -o $W/root/sbin/launchd userland/src/hfs_test.c || exit 1
python3 tools/apfs/mkapfs.py -o $W/root.apfs Root=$W/root >/dev/null || exit 1
kernel/xnuloader/mkpayload.py -o qemu/payload.bin kernel=hakios-kernel ramdisk=$W/root.apfs \
	--cmdline "$args" >/dev/null || exit 1
seconds=60
[ "$persist" != 1 ] || seconds=30
stop_marker=
drive_cache=
if [ "$crash" = 1 ]; then
	stop_marker='hfs_test: F_FULLFSYNC completed; waiting for hard stop'
	drive_cache=',cache=directsync'
fi
status=0
QEMU_STOP_AFTER_SERIAL="$stop_marker" qemu/run.sh "$seconds" -global virtio-mmio.force-legacy=false \
	-drive "file=$IMG,format=raw,if=none,id=hd$drive_cache" -device virtio-blk-device,drive=hd > "$W/serial.log" || status=$?
grep -aE 'hfs_test|^hfs:|^jnl:|virtio-blk|panic\(|^qemu:.*hard stop|^qemu:.*SIGKILL' "$W/serial.log"
if [ "$status" -ne 0 ] && [ "$status" -ne 124 ]; then
	exit "$status"
fi
if [ "$expect" != 0 ]; then
	grep -aqE "^hfs_test: this volume's boot number $expect[[:space:]]*$" "$W/serial.log" || exit 1
fi
if [ "$persist" = 1 ]; then
	! grep -aqE 'hfs_test: FAILED|panic\(cpu' "$W/serial.log" || exit 1
	if [ "$crash" = 1 ]; then
		grep -aqF "$stop_marker" "$W/serial.log" &&
		    grep -aqF "qemu: child killed with SIGKILL after serial marker" "$W/serial.log" &&
		    ! grep -aqF "hfs: /private/var synchronized before loader return" "$W/serial.log" || exit 1
	else
		grep -aqF "hfs_test: buffered writes complete" "$W/serial.log" &&
		    grep -aqF "hfs: /private/var synchronized before loader return" "$W/serial.log" || exit 1
	fi
	if [ "$expect" -gt 1 ]; then
		grep -aqF "hfs_test: previous boot permissions, owner and xattr matched" "$W/serial.log" || exit 1
		if [ -n "$fixture_dir" ]; then
			grep -aqF "hfs_test: previous boot SQLite database and WAL matched" "$W/serial.log" || exit 1
		fi
	fi
else
	grep -aqF "hfs_test: ALL OK" "$W/serial.log"
fi
