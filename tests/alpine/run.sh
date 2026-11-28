#!/usr/bin/env bash
# The alpine/apk commands of an image built with the LinuxBase alpine package
# (LinuxBase/build.sh alpine, then add alpine.cpio to TM_LINUXBASE_ARCHIVES),
# against the real Alpine mirror over HTTPS. Needs internet on the host.
# Usage: tests/alpine/run.sh [--model virtio-net-pci|e1000e] [--out DIR] [--script mirror.sh|udev.sh|input.sh|wayland.sh|wayland-drm.sh|seat.sh] [--mem MiB] [--timeout S] [--uefi]
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${TMPDIR:-/tmp}/timeos-alpine"
MODEL=virtio-net-pci
SCRIPT=mirror.sh
MEM=2048
TIMEOUT=900
UEFI=()
while [ $# -gt 0 ]; do
    case "$1" in
        --model) MODEL="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --script) SCRIPT="$2"; shift 2 ;;
        --mem) MEM="$2"; shift 2 ;;
        --timeout) TIMEOUT="$2"; shift 2 ;;
        --uefi) UEFI=(--uefi); shift ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
BB=$(grep '^TM_BUSYBOX_BINARY:' "$ROOT/output-Clang-amd64-debug/CMakeCache.txt" | cut -d= -f2-)
mkdir -p "$OUT/www"
cp "$HERE/$SCRIPT" "$OUT/www/test.sh"
cp "$BB" "$OUT/busybox.exe"
python3 -m http.server 18080 --bind 127.0.0.1 --directory "$OUT/www" >/dev/null 2>&1 &
HPID=$!
trap 'kill $HPID 2>/dev/null || true' EXIT
"$ROOT/tests/net/run.sh" --timeout "$TIMEOUT" --mem "$MEM" "${UEFI[@]}" --model "$MODEL" --out "$OUT/vm" \
    --launcher "$HERE/launcher.cmd" --add "$OUT/busybox.exe" > "$OUT/run.log" 2>&1 || true
grep "^SHOT\|^KEY" "$OUT/run.log" || true
grep -a 'ALM ' "$OUT/vm/serial.log" | sed 's/^\[[^]]*\] //'
grep -aq 'ALM DONE pass=[0-9]* fail=0' "$OUT/vm/serial.log" && echo "RESULT: PASS" || { echo "RESULT: FAIL (log $OUT/vm/serial.log)"; exit 1; }
