#!/bin/bash
# Build the canonical THYME RAM root image. Every optional component a
# daily-driver image needs is named here: GL userspace, the audio DSP, the
# QCA Bluetooth launch set, the on-demand Darwin jobs and the scenario.
# check-root.py refuses the result if any of them silently disappeared.
#
#   devices/thyme/build-root.sh
#   SCENE=jiggle devices/thyme/build-root.sh
set -euo pipefail
umask 022

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SCENE=${SCENE:-daily}
RC_JOBS=${RC_JOBS:-rc.jobs.$SCENE}
cd "$ROOT/userland"

export REST=1
export BLUETOOTH=1
export ADSP=1
export ADSP_ROOT_SLIM=${ADSP_ROOT_SLIM:-1}
export SLPI=1
export GL=1
export RC_JOBS
# When building system.apfs, keep SDX55M modem Sahara/TFTP firmware staged if present locally.
if [ -n "${SYSTEM:-}" ] && [ -z "${SDX55+x}" ] && [ -f ../fw-modem-sdx55m/qdsp6sw.mbn ]; then
	export SDX55=1
fi
# A caller's EXTRA (files for /redwood/bin, paths relative to userland/) passes
# through: the Sileo scene carries sileo-seed.sh that way.
export EXTRA="${EXTRA:-}"
# stage0 mounts the companion root at /redwood read-only. Keep 512 KiB of APFS slack.
RAM_ROOT_SLACK=128 /bin/bash ./build.sh

cd "$ROOT"
python3 devices/thyme/check-root.py userland/root "$RC_JOBS"
output="out/thyme-boot/root-$SCENE.apfs"
case "${RC_JOBS##*/}" in
rc.jobs.ssh|rc.jobs.power)
    private_image=$(mktemp "$output.XXXXXXXX")
    trap 'rm -f -- "$private_image"' EXIT
    cp -- userland/root.apfs "$private_image"
    mv -f -- "$private_image" "$output"
    ;;
*) cp userland/root.apfs "$output" ;;
esac
sha256sum "$output"
