#!/usr/bin/env bash
# The alpine/apk commands of an image built with the LinuxBase alpine package
# (LinuxBase/build.sh alpine, then add alpine.cpio to TM_LINUXBASE_ARCHIVES),
# against the real Alpine mirror over HTTPS. Needs internet on the host.
# Usage: tests/alpine/run.sh [--model virtio-net-pci|e1000e] [--out DIR] [--script mirror.sh|udev.sh|input.sh|wayland.sh|wayland-drm.sh|seat.sh] [--mem MiB] [--timeout S] [--uefi]
# TM_ALPINE_START: a cmd.exe line the NT launcher runs before the test (for
# programs that must start on the NT desktop, e.g. "start "" taskmgr.exe /services").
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
        --boot-entry) UEFI+=(--boot-entry "$2"); shift 2 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
BB=$(grep '^TM_BUSYBOX_BINARY:' "$ROOT/output-Clang-amd64-debug/CMakeCache.txt" | cut -d= -f2-)
mkdir -p "$OUT/www"
cp "$HERE/$SCRIPT" "$OUT/www/test.sh"
[ -n "${TM_ALPINE_EXTRA:-}" ] && cp $TM_ALPINE_EXTRA "$OUT/www/"
cp "$BB" "$OUT/busybox.exe"
python3 -m http.server 18080 --bind 127.0.0.1 --directory "$OUT/www" >/dev/null 2>&1 &
HPID=$!
trap 'kill $HPID 2>/dev/null || true' EXIT
EXTRA=()
if [ -z "${TM_NO_NTKEYS:-}" ] && command -v x86_64-w64-mingw32-gcc > /dev/null; then
    x86_64-w64-mingw32-gcc -O2 -o "$OUT/ntkeys.exe" "${TM_NTKEYS_SOURCE:-$ROOT/tests/ntkeys/ntkeys.c}" && EXTRA=(--add "$OUT/ntkeys.exe")
fi
if [ -n "${TM_ALPINE_START:-}" ]; then
    printf '%s\r\n' "$TM_ALPINE_START" > "$OUT/start.cmd"
    EXTRA+=(--add "$OUT/start.cmd")
fi
"$ROOT/tests/net/run.sh" --timeout "$TIMEOUT" --mem "$MEM" "${UEFI[@]}" --model "$MODEL" --out "$OUT/vm" \
    --launcher "$HERE/launcher.cmd" --add "$OUT/busybox.exe" "${EXTRA[@]}" > "$OUT/run.log" 2>&1 || true
grep "^SHOT\|^KEY" "$OUT/run.log" || true
grep -a 'ALM ' "$OUT/vm/serial.log" | sed 's/^\[[^]]*\] //'
grep -aq 'ALM DONE pass=[0-9]* fail=0' "$OUT/vm/serial.log" && echo "RESULT: PASS" || { echo "RESULT: FAIL (log $OUT/vm/serial.log)"; exit 1; }
