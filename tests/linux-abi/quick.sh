#!/usr/bin/env bash
# Quick QEMU run of a few test programs (for debugging one case without the
# whole suite). Each argument is NAME=SOURCE.c[:ARGS]; programs are built like
# run.sh builds them (-Wa,-I$OUT so .incbin files in $OUT are found).
# Usage: tests/linux-abi/quick.sh [--out DIR] [--timeout S] NAME=FILE.c[:ARGS] ...
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
ISO="$ROOT/output-Clang-amd64-debug/bootcd.iso"
OUT="${TMPDIR:-/tmp}/timeos-quick"
TIMEOUT=600
while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT="$2"; shift 2 ;;
        --timeout) TIMEOUT="$2"; shift 2 ;;
        *) break ;;
    esac
done
mkdir -p "$OUT/disk"
rm -f "$OUT/disk/"* "$OUT/serial.log"
{
    printf '@echo off\r\nset DBG=%%SystemRoot%%\\system32\\dbgprint.exe\r\nset D=%%APPDRIVE%%\r\n"%%DBG%%" TMTEST_BEGIN\r\n'
    for spec in "$@"; do
        name="${spec%%=*}"; rest="${spec#*=}"; src="${rest%%:*}"; args=""
        [ "$rest" != "$src" ] && args="${rest#*:}"
        gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
            -Wa,-I"$OUT" -o "$OUT/disk/$name.exe" "$HERE/$src"
        printf '"%%DBG%%" TMTEST_CASE %s\r\n%%D%%\\%s.exe %s\r\n"%%DBG%%" TMTEST_RC %s %%ERRORLEVEL%%\r\n' \
            "$name" "$name" "$args" "$name"
    done
    printf '"%%DBG%%" TMTEST_DONE\r\n'
} > "$OUT/disk/launcher.cmd"
mkisofs -quiet -J -R -V TMTEST -o "$OUT/quick.iso" "$OUT/disk"
KVM=()
if [ -w /dev/kvm ]; then KVM=(-enable-kvm -cpu host); fi
qemu-system-x86_64 -m 2048 -smp 2 "${KVM[@]}" \
    -drive "file=$ISO,media=cdrom,if=ide,index=1" \
    -drive "file=$OUT/quick.iso,media=cdrom,if=ide,index=3" \
    -boot d -display none -serial "file:$OUT/serial.log" -no-reboot &
QPID=$!
trap 'kill $QPID 2>/dev/null || true' EXIT
end=$((SECONDS + TIMEOUT))
until grep -aq 'TMTEST_DONE\|Fatal System Error\|Entered debugger' "$OUT/serial.log" 2>/dev/null; do
    if [ $SECONDS -ge $end ]; then echo "TIMEOUT" >&2; break; fi
    sleep 5
done
sleep 2
kill $QPID 2>/dev/null || true
wait $QPID 2>/dev/null || true
grep -a 'TMTEST_\|\[TTY\]' "$OUT/serial.log" | sed 's/^\[[^]]*\] //' || true
grep -a -A30 'Fatal System Error\|Entered debugger' "$OUT/serial.log" | head -40 || true
echo "serial log: $OUT/serial.log"
