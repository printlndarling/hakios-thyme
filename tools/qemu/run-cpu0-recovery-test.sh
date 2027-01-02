#!/bin/bash
# Verify that EFI releases the reserved core after a checkpoint and resets
# the VM when CPU0 spins forever at XNU entry.
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."
kernel=$(realpath -e "${KERNEL:-hakios-kernel}")
loader=$(realpath -e "${LOADER:-xnuloader/loader.efi}")
mkdir -p out
work=$(mktemp -d "$PWD/out/qemu-cpu0-recovery.XXXXXXXX")
mkdir "$work/qemu" "$work/xnuloader"
cp qemu/run.sh qemu/hard-stop-on-serial.py "$work/qemu/"
ln -s "$loader" "$work/xnuloader/loader.efi"

# Change the entry instruction in a private copy, leaving the loader and
# the original kernel exactly as built. The CPU never reaches XNU's timers.
python3 - "$kernel" "$work/stalled-kernel" <<'PY'
from pathlib import Path
import struct
import sys

image = bytearray(Path(sys.argv[1]).read_bytes())
magic, _, _, _, commands, size, _, _ = struct.unpack_from("<8I", image)
assert magic == 0xfeedfacf and 32 + size <= len(image)
entry = None
segments = []
pos = 32
for _ in range(commands):
    kind, length = struct.unpack_from("<II", image, pos)
    assert 8 <= length and pos + length <= 32 + size
    if kind == 0x19 and length >= 72:  # LC_SEGMENT_64
        address, _, offset, backed = struct.unpack_from("<4Q", image, pos + 24)
        segments.append((address, offset, backed))
    elif kind == 5 and length >= 16 + 33 * 8:  # LC_UNIXTHREAD
        entry, = struct.unpack_from("<Q", image, pos + 16 + 32 * 8)
    pos += length
assert entry is not None
locations = [offset + entry - address for address, offset, size in segments
             if address <= entry <= address + size - 4]
assert len(locations) == 1 and 0 <= locations[0] <= len(image) - 4
struct.pack_into("<I", image, locations[0], 0x14000000)  # b .
Path(sys.argv[2]).write_bytes(image)
PY

make_payload() {
    local file=$1 args=$2
    shift 2
    python3 kernel/xnuloader/mkpayload.py -o "$work/qemu/payload.bin" "kernel=$file" --cmdline "$args" "$@" >/dev/null
}

make_payload "$kernel" "cpus=2 debug=0x8 cpu0_reset_after=6" --checkpoint 10
marker="CPU0 recovery: core 1 powered off on return"
QEMU_STOP_AFTER_SERIAL="$marker" QEMU_SMP=4 "$work/qemu/run.sh" 15 > "$work/checkpoint.log"
grep -aFq 'cores for the kernel, in the order it takes them: 0 2 3' "$work/checkpoint.log"
grep -aFq 'CPU0 recovery: core 1 armed for 6 s' "$work/checkpoint.log"
grep -aFq 'STOPPED AT CHECKPOINT 10' "$work/checkpoint.log"
grep -aFq "$marker" "$work/checkpoint.log"

make_payload "$work/stalled-kernel" "cpus=1 debug=0x8" --checkpoint 10
status=0
QEMU_STOP_AFTER_SERIAL= QEMU_SMP=2 "$work/qemu/run.sh" 12 > "$work/without-recovery.log" || status=$?
test "$status" = 124
grep -aFq 'jumping to' "$work/without-recovery.log"
! grep -aFq 'kernel returned:' "$work/without-recovery.log"

make_payload "$work/stalled-kernel" "cpus=1 debug=0x8 cpu0_reset_after=3" --checkpoint 10
QEMU_STOP_AFTER_SERIAL= QEMU_SMP=2 "$work/qemu/run.sh" 15 > "$work/reset.log"
grep -aFq 'CPU0 recovery: core 1 armed for 3 s' "$work/reset.log"
grep -aFq 'jumping to' "$work/reset.log"
! grep -aFq 'kernel returned:' "$work/reset.log"
printf 'Checkpoint returned and released the core. A stalled CPU0 reset the VM (%s)\n' "$work"
