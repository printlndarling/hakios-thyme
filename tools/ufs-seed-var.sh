#!/usr/bin/env bash
# Stream persistent UFS /private/var/hakios/ runtime assets to a booted HakiOS device over HDB SSH.
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
HOST=""
PORT=2222
KEY="$ROOT/ssh/hdb/client_key"
SAPD_DIR="${SAPD_DIR:-$HOME/hakios-build/sapd}"
DRY_RUN=0

usage() {
	cat <<EOF
Usage: tools/ufs-seed-var.sh --host <IP> [options]

Stream persistent UFS /private/var/hakios/ runtime assets over HDB SSH:
  - fw-modem-sdx55m/        -> /private/var/hakios/fw/modem/
  - fw-modem/image/         -> /private/var/hakios/fw/image/
  - fw-baseband/Mav17/      -> /private/var/hakios/usr_local/standalone/firmware/Baseband/Mav17/
  - SAPD_DIR/sapd-ios       -> /private/var/hakios/usr_local/sapd (0755)
  - SAPD_DIR/sap-cache/...  -> /private/var/hakios/usr_local/sapd-home/Library/Caches/ipatool/sap/apple-assets-v2/
  - jb/root/var/jb/         -> /private/var/hakios/jb/ (optional overlay if present)
  - libOSMesa/HakiosMetal/ldid -> /private/var/hakios/lib/ (used by SLIM_VAR_LIBS=1)
  - fw-audio/adsp.* & fw-slpi/slpi.* -> /private/var/hakios/fw/ (used by SLIM_VAR_LIBS=1)

Options:
  --host <IP>       Phone IP address reachable over HDB SSH (required)
  --port <PORT>     SSH port (default: 2222)
  --key <PATH>      SSH private key (default: ssh/hdb/client_key)
  --sapd-dir <DIR>  Directory containing sapd-ios and sap-cache/ (default: \$SAPD_DIR or ~/hakios-build/sapd)
  --dry-run         Validate local inputs and print planned transfers without connecting
  -h, --help        Show this help message
EOF
}

while [ $# -gt 0 ]; do
	case "$1" in
		--host) HOST="${2:-}"; shift 2 ;;
		--port) PORT="${2:-}"; shift 2 ;;
		--key) KEY="${2:-}"; shift 2 ;;
		--sapd-dir) SAPD_DIR="${2:-}"; shift 2 ;;
		--dry-run) DRY_RUN=1; shift ;;
		-h|--help) usage; exit 0 ;;
		*) echo "ufs-seed-var: unknown option: $1" >&2; usage >&2; exit 1 ;;
	esac
done

if [ -z "$HOST" ]; then
	echo "ufs-seed-var: --host <IP> is required" >&2
	usage >&2
	exit 1
fi

SSH_OPTS=(
	-p "$PORT"
	-i "$KEY"
	-o StrictHostKeyChecking=no
	-o UserKnownHostsFile=/dev/null
	-o BatchMode=yes
	-o ConnectTimeout=10
)
REMOTE="root@$HOST"

remote_sh() {
	ssh "${SSH_OPTS[@]}" "$REMOTE" "/var/jb/bin/sh -c '$1'"
}

stream_dir() {
	local src="$1"
	local dst="$2"
	local label="$3"
	if [ ! -d "$src" ]; then
		echo "  SKIP $label (missing $src)"
		return 0
	fi
	if [ "$DRY_RUN" = 1 ]; then
		echo "  PLAN $label: $src -> $dst"
		return 0
	fi
	echo "  SEND $label: $src -> $dst"
	tar -C "$src" -cf - . | ssh "${SSH_OPTS[@]}" "$REMOTE" \
		"/var/jb/bin/sh -c 'mkdir -p \"$dst\" && tar -xf - -C \"$dst\"'"
}

stream_file() {
	local src="$1"
	local dst="$2"
	local mode="$3"
	local label="$4"
	if [ ! -f "$src" ]; then
		echo "  SKIP $label (missing $src)"
		return 0
	fi
	if [ "$DRY_RUN" = 1 ]; then
		echo "  PLAN $label: $src -> $dst (mode $mode)"
		return 0
	fi
	echo "  SEND $label: $src -> $dst (mode $mode)"
	local dst_dir
	dst_dir=$(dirname "$dst")
	ssh "${SSH_OPTS[@]}" "$REMOTE" \
		"/var/jb/bin/sh -c 'mkdir -p \"$dst_dir\" && cat > \"$dst\" && chmod $mode \"$dst\"'" < "$src"
}

echo "ufs-seed-var: target $REMOTE:$PORT (dry_run=$DRY_RUN)"
if [ "$DRY_RUN" = 0 ]; then
	if [ ! -f "$KEY" ]; then
		echo "ufs-seed-var: missing SSH key: $KEY" >&2
		exit 1
	fi
	remote_sh "export PATH=/var/jb/usr/bin:/var/jb/bin:/usr/bin:/bin; test -d /private/var"
fi

stream_dir "$ROOT/fw-modem-sdx55m" "/private/var/hakios/fw/modem" "fw-modem-sdx55m"
stream_dir "$ROOT/fw-modem/image" "/private/var/hakios/fw/image" "fw-modem/image"
stream_dir "$ROOT/fw-baseband/Mav17" "/private/var/hakios/usr_local/standalone/firmware/Baseband/Mav17" "fw-baseband/Mav17"
stream_file "$SAPD_DIR/sapd-ios" "/private/var/hakios/usr_local/sapd" "0755" "sapd-ios"
stream_dir "$SAPD_DIR/sap-cache/apple-assets-v2" "/private/var/hakios/usr_local/sapd-home/Library/Caches/ipatool/sap/apple-assets-v2" "sap-cache/apple-assets-v2"
stream_dir "$ROOT/jb/root/var/jb" "/private/var/hakios/jb" "jb/root/var/jb"
stream_file "$ROOT/userland/obj/libOSMesa.8.dylib" "/private/var/hakios/lib/libOSMesa.8.dylib" "0755" "libOSMesa.8.dylib"
stream_file "$ROOT/userland/obj/HakiosMetal" "/private/var/hakios/lib/HakiosMetal" "0755" "HakiosMetal"
stream_file "$ROOT/userland/trollstore/tsldid/ldid" "/private/var/hakios/lib/ldid" "0755" "ldid"
stream_file "$ROOT/userland/obj/redwood_nacd" "/private/var/hakios/bin/redwood_nacd" "0755" "redwood_nacd"
stream_file "$ROOT/userland/obj/redwood_fpdec" "/private/var/hakios/bin/redwood_fpdec" "0755" "redwood_fpdec"
stream_glob() {
	local src_dir="$1"
	local pattern="$2"
	local dst_dir="$3"
	local label="$4"
	if [ ! -d "$src_dir" ]; then
		echo "  SKIP $label (missing $src_dir)"
		return 0
	fi
	local -a files=()
	shopt -s nullglob
	files=("$src_dir"/$pattern)
	shopt -u nullglob
	if [ ${#files[@]} -eq 0 ]; then
		echo "  SKIP $label (no matches for $src_dir/$pattern)"
		return 0
	fi
	if [ "$DRY_RUN" = 1 ]; then
		echo "  PLAN $label: ${#files[@]} files from $src_dir/$pattern -> $dst_dir"
		return 0
	fi
	echo "  SEND $label: ${#files[@]} files from $src_dir/$pattern -> $dst_dir"
	tar -C "$src_dir" -cf - "${files[@]##*/}" | ssh "${SSH_OPTS[@]}" "$REMOTE" \
		"/var/jb/bin/sh -c 'mkdir -p \"$dst_dir\" && tar -xf - -C \"$dst_dir\"'"
}
stream_glob "$ROOT/fw-audio" "adsp.mdt" "/private/var/hakios/fw" "fw-audio/adsp.mdt"
stream_glob "$ROOT/fw-audio" "adsp.b[0-9][0-9]" "/private/var/hakios/fw" "fw-audio/adsp.b*"
stream_glob "$ROOT/fw-slpi" "slpi.mdt" "/private/var/hakios/fw" "fw-slpi/slpi.mdt"
stream_glob "$ROOT/fw-slpi" "slpi.b[0-9][0-9]" "/private/var/hakios/fw" "fw-slpi/slpi.b*"

if [ "$DRY_RUN" = 1 ]; then
	echo "ufs-seed-var: dry-run complete"
	exit 0
fi

remote_sh 'export PATH=/var/jb/usr/bin:/var/jb/bin:/usr/bin:/bin; mkdir -p /private/var/hakios; date -u +%Y-%m-%dT%H:%M:%SZ > /private/var/hakios/.seeded; ls -la /private/var/hakios/fw/modem/qdsp6sw.mbn /private/var/hakios/usr_local/sapd /private/var/hakios/.seeded 2>&1'
echo "ufs-seed-var: done"
