#!/bin/bash
# Verify the selected XNU checkpoints in the loader. Default is checkpoint 10.
# BOOT_CPU=1 QEMU_SMP=2 exercises the watched path instead of direct CPU0.
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."
ROOT=$PWD
kernel=$(realpath -e "${KERNEL:-hakios-kernel}")
loader=$(realpath -e "${LOADER:-xnuloader/loader.efi}")
mkdir -p out
work=$(mktemp -d "$ROOT/out/qemu-checkpoint.XXXXXXXX")
mkdir -p "$work/qemu" "$work/xnuloader"
cp qemu/run.sh qemu/hard-stop-on-serial.py "$work/qemu/"
ln -s "$loader" "$work/xnuloader/loader.efi"

args="cpus=1 debug=0x8"
cores="${QEMU_SMP:-1}"
if [ -n "${BOOT_CPU:-}" ]; then
    [[ $BOOT_CPU =~ ^[0-7]$ ]] || { echo "BOOT_CPU must be a core number from 0 to 7" >&2; exit 2; }
    args="$args bootcpu=$BOOT_CPU"
    cores="${QEMU_SMP:-$((BOOT_CPU + 1))}"
fi
[ "$#" -ne 0 ] || set -- 10

for checkpoint in "$@"; do
    [[ $checkpoint =~ ^[1-9][0-9]{0,2}$ ]] || { echo "Invalid checkpoint: $checkpoint" >&2; exit 2; }
    python3 kernel/xnuloader/mkpayload.py -o "$work/qemu/payload.bin" "kernel=$kernel" \
        --cmdline "$args" --checkpoint "$checkpoint" >/dev/null
    marker="STOPPED AT CHECKPOINT $checkpoint"
    log="$work/checkpoint-$checkpoint.log"
    status=0
    QEMU_STOP_AFTER_SERIAL="$marker" QEMU_SMP="$cores" "$work/qemu/run.sh" 20 > "$log" || status=$?
    if [ "$status" = 0 ] && grep -aFq -- "$marker" "$log"; then
        if [ "${BOOT_CPU:-0}" != 0 ]; then
            grep -aFq -- "the kernel will run on core $BOOT_CPU" "$log"
        fi
        printf 'Checkpoint %s returned to the loader (%s)\n' "$checkpoint" "$log"
    else
        tail -25 "$log"
        exit 1
    fi
done
