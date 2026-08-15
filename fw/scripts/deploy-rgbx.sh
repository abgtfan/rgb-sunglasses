#!/usr/bin/env bash
# Upload one RGBX effect package to the running glasses firmware, verify the
# exact bytes by reading them back, then restart so the boot-time registry
# admits and registers the new package. This never uploads a firmware image.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
# shellcheck source=lib/serial-port.sh
source "$REPO_ROOT/fw/scripts/lib/serial-port.sh"

PACKAGE=""
NAME=""
PORT=""
RESET=1
BAUD=115200
MCUMGR_TIMEOUT="${RGBSG_MCUMGR_TIMEOUT:-120}"
MCUMGR_MTU="${RGBSG_MCUMGR_MTU-768}"

die() { echo "[!] $*" >&2; exit 1; }

while [ "$#" -gt 0 ]; do
  case "$1" in
    --name) shift; NAME="${1:?--name needs a file name}" ;;
    --port) shift; PORT="${1:?--port needs a device path}" ;;
    --no-reset) RESET=0 ;;
    -h|--help)
      sed -n '2,8p' "$0" | sed 's/^# \{0,1\}//'
      echo "Usage: fw/scripts/deploy-rgbx.sh <package.rgbx> [--name name.rgbx] [--port DEV] [--no-reset]"
      exit 0
      ;;
    -*) die "unknown option: $1" ;;
    *) [ -z "$PACKAGE" ] || die "only one package may be deployed"; PACKAGE="$1" ;;
  esac
  shift
done

[ -n "$PACKAGE" ] || die "a .rgbx package is required"
[ -f "$PACKAGE" ] || die "package does not exist: $PACKAGE"
case "$PACKAGE" in *.rgbx) ;; *) die "package must end in .rgbx" ;; esac
[ "$(dd if="$PACKAGE" bs=4 count=1 2>/dev/null)" = "RGBX" ] || die "package has no RGBX envelope"

[ -n "$NAME" ] || NAME="$(basename "$PACKAGE")"
case "$NAME" in
  *.rgbx) ;;
  *) die "device file name must end in .rgbx" ;;
esac
[ "${#NAME}" -le 31 ] || die "device file name exceeds the firmware's 31-byte limit"
case "$NAME" in *..*|*/*|*\\*) die "device file name contains a forbidden path component" ;; esac

if [ -n "${CLAUDECODE:-}" ] && [ -z "${RGBSG_NO_LOCK:-}" ]; then
  "$REPO_ROOT/scripts/hw-lock.sh" check board >/dev/null 2>&1 ||
    die "the board hardware lock is not held by this session"
fi

command -v mcumgr >/dev/null 2>&1 || die "mcumgr is not on PATH"
if [ -z "$PORT" ]; then
  serial_recreate_dev_nodes
  PORT="$(serial_find_mcumgr_port || true)"
fi
[ -n "$PORT" ] || die "could not find the running firmware's MCUmgr serial port"

CONNSTRING="dev=$PORT,baud=$BAUD"
[ -z "$MCUMGR_MTU" ] || CONNSTRING="$CONNSTRING,mtu=$MCUMGR_MTU"
mcm() {
  mcumgr --conntype serial --connstring "$CONNSTRING" -t "$MCUMGR_TIMEOUT" "$@"
}

# Some mcumgr releases exit zero even when the device returns a legacy
# top-level `Error: <rc>` response. Treat that wire-level error as failure so
# an unsupported or rejected upload cannot fall through to an empty read-back.
mcm_checked() {
  local output status
  set +e
  output="$(mcm "$@" 2>&1)"
  status=$?
  set -e
  printf '%s\n' "$output"
  [ "$status" -eq 0 ] || return "$status"
  if printf '%s\n' "$output" | grep -Eq '^Error: [0-9]+$'; then
    return 1
  fi
}

REMOTE="/NAND:/ext/$NAME"
VERIFY_DIR="$(mktemp -d)"
cleanup() { rm -rf "$VERIFY_DIR"; }
trap cleanup EXIT

echo "[*] Uploading $PACKAGE -> $REMOTE"
mcm_checked fs upload "$PACKAGE" "$REMOTE" || die "device rejected the package upload"
echo "[*] Reading the package back for exact verification"
mcm_checked fs download "$REMOTE" "$VERIFY_DIR/$NAME" || die "device rejected the package read-back"

source_hash="$(shasum -a 256 "$PACKAGE" | awk '{print $1}')"
device_hash="$(shasum -a 256 "$VERIFY_DIR/$NAME" | awk '{print $1}')"
[ "$source_hash" = "$device_hash" ] || die "read-back digest mismatch: source $source_hash, device $device_hash"
echo "[*] Verified SHA-256 $source_hash"

if [ "$RESET" -eq 1 ]; then
  echo "[*] Restarting to rescan RGBX packages (no firmware image was uploaded)"
  mcm reset || true
else
  echo "[*] Package installed. Restart the glasses to rescan it."
fi
