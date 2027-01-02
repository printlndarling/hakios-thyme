#!/bin/bash
# Round trip RAMFS xattrs through the normal standalone archive commands.
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."
W=qemu/var-store-test
kernel="${KERNEL:-hakios-kernel}"
# An existing APFS directory rejects setxattr before the fresh RAMFS is mounted.
mkdir -p "$W/root/dev" "$W/root/private/var/dir" "$W/root/archive" "$W/root/sbin"
. ./tools/scripts/xnu-env.sh
cc=(xnu-clang -arch arm64 -Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-builtin)
link=(-Wl,-e,_start -Wl,-pagezero_size,0x100000000)
"${cc[@]}" -Iuserland/libmini -c userland/libmini/mini.c -o "$W/mini.o"
"${cc[@]}" -c userland/libmini/start.S -o "$W/start.o"
"${cc[@]}" -Iuserland/libmini "${link[@]}" -o "$W/root/sbin/var_store" \
	userland/src/var_store.c "$W/mini.o" "$W/start.o"
"${cc[@]}" -Iuserland/libmini "${link[@]}" -o "$W/root/sbin/launchd" \
	userland/src/var_store_test.c "$W/mini.o" "$W/start.o"
python3 tools/apfs/mkapfs.py -o "$W/root.apfs" Root="$W/root" >/dev/null
python3 kernel/xnuloader/mkpayload.py -o qemu/payload.bin "kernel=$kernel" "ramdisk=$W/root.apfs" \
	--cmdline "cpus=1 debug=0x8 rd=md0" >/dev/null
marker="var_store_test: xattr round trip and failure reporting passed"
status=0
QEMU_STOP_AFTER_SERIAL="$marker" qemu/run.sh 35 > "$W/serial.log" || status=$?
grep -aE 'var_store(_test)?:' "$W/serial.log" || tail -30 "$W/serial.log"
[ "$status" = 0 ] && grep -aqF "$marker" "$W/serial.log" &&
    grep -aqF "could not restore attribute com.hakios.directory" "$W/serial.log" &&
    grep -aqF "var_store: archive file saved (" "$W/serial.log" &&
    grep -aqF "interrupted save preserved the previous archive" "$W/serial.log" &&
    grep -aqF "preserved the last valid slot through corruption, interruption and a read error" "$W/serial.log"
