#!/usr/bin/env bash
# DRM/KMS display device (docs/design/linux-drm.md): runs
# tests/linux-abi/l37_drm.c on Linux (simpledrm) and on TimeOS, both booted
# with OVMF (UEFI) on q35 so the firmware frame buffer is the display, and
# checks the QEMU screen while the test shows a coloured buffer.
#  - Linux: the host's kernel (/boot/vmlinuz-linux*) with the test as /init.
#  - TimeOS: the boot CD with the test started by the NT launcher.
# Needs: gcc, cpio, mkisofs, qemu-system-x86_64, OVMF (edk2).
# --test l40_atomic runs tests/linux-abi/l40_atomic.c instead (atomic modesetting).
# Usage: tests/display/run.sh [--out DIR] [--linux-only|--timeos-only] [--kernel VMLINUZ] [--test l37_drm|l40_atomic]
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
ISO="$ROOT/output-Clang-amd64-debug/bootcd.iso"
OUT="${TMPDIR:-/tmp}/timeos-display"
KERNEL=""
RUN_LINUX=1
RUN_TIMEOS=1
TEST=l37_drm
while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT="$2"; shift 2 ;;
        --kernel) KERNEL="$2"; shift 2 ;;
        --linux-only) RUN_TIMEOS=0; shift ;;
        --timeos-only) RUN_LINUX=0; shift ;;
        --test) TEST="$2"; shift 2 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
CODE=""
for f in /usr/share/edk2/x64/OVMF_CODE.4m.fd /usr/share/OVMF/OVMF_CODE.fd /usr/share/edk2-ovmf/x64/OVMF_CODE.fd; do
    [ -r "$f" ] && { CODE="$f"; break; }
done
VARS="${CODE/CODE/VARS}"
mkdir -p "$OUT"
rm -f "$OUT"/screen*.ppm
cp "$VARS" "$OUT/vars.fd"
KVM=()
if [ -w /dev/kvm ]; then KVM=(-enable-kvm -cpu host); fi
FW=(-drive "if=pflash,format=raw,readonly=on,file=$CODE" -drive "if=pflash,format=raw,file=$OUT/vars.fd")
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/l37drm.exe" "$ROOT/tests/linux-abi/$TEST.c"
TAG="L$(echo "$TEST" | sed 's/^l\([0-9]*\).*/\1/')"
export TM_DISPLAY_TAG="$TAG"
rc=0

if [ $RUN_LINUX = 1 ]; then
    if [ -z "$KERNEL" ]; then
        for k in /boot/vmlinuz-linux /boot/vmlinuz-linux-cachyos /boot/vmlinuz-*; do
            [ -r "$k" ] && { KERNEL="$k"; break; }
        done
    fi
    rm -rf "$OUT/initrd" "$OUT/linux.log"
    mkdir -p "$OUT/initrd"
    cp "$OUT/l37drm.exe" "$OUT/initrd/init"
    (cd "$OUT/initrd" && find . | cpio -o -H newc --quiet > "$OUT/initrd.cpio")
    PORT=$((46000 + RANDOM % 1000))
    mkdir -p "$OUT/linux"
    qemu-system-x86_64 -machine q35 -m 1024 "${KVM[@]}" "${FW[@]}" -kernel "$KERNEL" -initrd "$OUT/initrd.cpio" \
        -append "console=ttyS0 rdinit=/init panic=-1 quiet" -display none -vga std \
        -serial "file:$OUT/linux.log" -monitor "tcp:127.0.0.1:$PORT,server,nowait" -no-reboot &
    QPID=$!
    sleep 1
    python3 "$HERE/drive.py" "$OUT/linux.log" "$PORT" 180 "$OUT/linux" "$QPID" > "$OUT/linux-screen.txt" || true
    kill $QPID 2>/dev/null || true
    wait $QPID 2>/dev/null || true
    echo "== Linux ($(basename "$KERNEL"))"
    { grep -a "$TAG "'' "$OUT/linux.log" | tr -d '\r'; cat "$OUT/linux-screen.txt"; } > "$OUT/linux.txt" || true
    cat "$OUT/linux.txt"
    grep -q "$TAG "'DONE 0' "$OUT/linux.txt" && ! grep -q 'SCREENCHECK.* bad' "$OUT/linux.txt" || rc=1
fi

if [ $RUN_TIMEOS = 1 ]; then
    mkdir -p "$OUT/disk" "$OUT/timeos"
    rm -f "$OUT/disk/"* "$OUT/serial.log"
    cp "$OUT/l37drm.exe" "$OUT/disk/"
    printf '@echo off\r\nset DBG=%%SystemRoot%%\\system32\\dbgprint.exe\r\nset D=%%APPDRIVE%%\r\n"%%DBG%%" TMTEST_BEGIN\r\n%%D%%\\l37drm.exe\r\n"%%DBG%%" TMTEST_DONE\r\n' \
        > "$OUT/disk/launcher.cmd"
    mkisofs -quiet -J -R -V TMTEST -o "$OUT/test.iso" "$OUT/disk"
    PORT=$((47000 + RANDOM % 1000))
    qemu-system-x86_64 -machine q35 -m 2048 -smp 2 "${KVM[@]}" "${FW[@]}" \
        -drive "file=$ISO,media=cdrom,if=none,id=cd0" -device ide-cd,drive=cd0,bus=ide.0,bootindex=0 \
        -drive "file=$OUT/test.iso,media=cdrom,if=none,id=cd1" -device ide-cd,drive=cd1,bus=ide.1 \
        -display none -vga std -serial "file:$OUT/serial.log" \
        -monitor "tcp:127.0.0.1:$PORT,server,nowait" -no-reboot &
    QPID=$!
    sleep 1
    python3 "$HERE/drive.py" "$OUT/serial.log" "$PORT" 900 "$OUT/timeos" "$QPID" > "$OUT/timeos-screen.txt" || true
    kill $QPID 2>/dev/null || true
    wait $QPID 2>/dev/null || true
    echo "== TimeOS"
    { grep -a "$TAG "'' "$OUT/serial.log" | sed 's/^\[[^]]*\] //; s/^\[TTY\] //' | tr -d '\r'; cat "$OUT/timeos-screen.txt"; } > "$OUT/timeos.txt" || true
    cat "$OUT/timeos.txt"
    grep -a -A30 'Fatal System Error\|Entered debugger' "$OUT/serial.log" | head -40 || true
    grep -q "$TAG "'DONE 0' "$OUT/timeos.txt" && ! grep -q 'SCREENCHECK.* bad' "$OUT/timeos.txt" || rc=1
fi
[ $rc = 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $rc
