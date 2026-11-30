#!/bin/bash
# Verify that XNU can return from the checkpoint before PE_init_platform().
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

python3 xnuloader/mkpayload.py -o "$work/qemu/payload.bin" "kernel=$kernel" \
    --cmdline "cpus=1 debug=0x8" --checkpoint 10 >/dev/null
marker="STOPPED AT CHECKPOINT 10"
status=0
QEMU_STOP_AFTER_SERIAL="$marker" QEMU_SMP=1 "$work/qemu/run.sh" 20 > "$work/serial.log" || status=$?
if [ "$status" = 0 ] && grep -aFq -- "$marker" "$work/serial.log"; then
    printf 'Checkpoint 10 returned to the loader (%s)\n' "$work/serial.log"
else
    tail -25 "$work/serial.log"
    exit 1
fi
