#!/usr/bin/env bash
# evdev input devices (docs/design/linux-evdev.md): runs
# tests/linux-abi/l36_evdev.c on Linux and on TimeOS with the same QEMU input
# devices (PS/2 keyboard and mouse, vmport off) and compares.
#  - Linux: the host's kernel (/boot/vmlinuz-linux*) booted in QEMU with the
#    test as /init and psmouse.ko from /lib/modules beside it.
#  - TimeOS: the boot CD with the test started by the NT launcher.
# drive.py types a key and moves the mouse through the QEMU monitor when the
# test asks for it. Needs: gcc, cpio, zstd, mkisofs, qemu-system-x86_64.
# Usage: tests/input/run.sh [--out DIR] [--linux-only|--timeos-only] [--kernel VMLINUZ]
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
ISO="$ROOT/output-Clang-amd64-debug/bootcd.iso"
OUT="${TMPDIR:-/tmp}/timeos-input"
KERNEL=""
RUN_LINUX=1
RUN_TIMEOS=1
while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT="$2"; shift 2 ;;
        --kernel) KERNEL="$2"; shift 2 ;;
        --linux-only) RUN_TIMEOS=0; shift ;;
        --timeos-only) RUN_LINUX=0; shift ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
mkdir -p "$OUT"
KVM=()
if [ -w /dev/kvm ]; then KVM=(-enable-kvm -cpu host); fi
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/l36evdev.exe" "$ROOT/tests/linux-abi/l36_evdev.c"
rc=0

if [ $RUN_LINUX = 1 ]; then
    if [ -z "$KERNEL" ]; then
        for k in /boot/vmlinuz-linux /boot/vmlinuz-linux-cachyos /boot/vmlinuz-*; do
            [ -r "$k" ] && { KERNEL="$k"; break; }
        done
    fi
    rm -rf "$OUT/initrd" "$OUT/linux.log"
    mkdir -p "$OUT/initrd"
    cp "$OUT/l36evdev.exe" "$OUT/initrd/init"
    MOD=$(find "/lib/modules/$(uname -r)" -name 'psmouse.ko*' | head -1)
    case "$MOD" in
        *.zst) zstd -q -d -c "$MOD" > "$OUT/initrd/psmouse.ko" ;;
        *.ko) cp "$MOD" "$OUT/initrd/psmouse.ko" ;;
    esac
    (cd "$OUT/initrd" && find . | cpio -o -H newc --quiet > "$OUT/initrd.cpio")
    PORT=$((46000 + RANDOM % 1000))
    qemu-system-x86_64 -machine pc,vmport=off -m 512 "${KVM[@]}" -kernel "$KERNEL" -initrd "$OUT/initrd.cpio" \
        -append "console=ttyS0 rdinit=/init panic=-1 quiet" -display none \
        -serial "file:$OUT/linux.log" -monitor "tcp:127.0.0.1:$PORT,server,nowait" -no-reboot &
    QPID=$!
    sleep 1
    python3 "$HERE/drive.py" "$OUT/linux.log" "$PORT" 120 || true
    kill $QPID 2>/dev/null || true
    wait $QPID 2>/dev/null || true
    echo "== Linux ($(basename "$KERNEL"))"
    grep -a 'L36 ' "$OUT/linux.log" | tr -d '\r' > "$OUT/linux.txt" || true
    cat "$OUT/linux.txt"
    grep -q 'L36 DONE 0' "$OUT/linux.txt" || rc=1
fi

if [ $RUN_TIMEOS = 1 ]; then
    mkdir -p "$OUT/disk"
    rm -f "$OUT/disk/"* "$OUT/serial.log"
    cp "$OUT/l36evdev.exe" "$OUT/disk/"
    printf '@echo off\r\nset DBG=%%SystemRoot%%\\system32\\dbgprint.exe\r\nset D=%%APPDRIVE%%\r\n"%%DBG%%" TMTEST_BEGIN\r\n%%D%%\\l36evdev.exe\r\n"%%DBG%%" TMTEST_DONE\r\n' \
        > "$OUT/disk/launcher.cmd"
    mkisofs -quiet -J -R -V TMTEST -o "$OUT/test.iso" "$OUT/disk"
    PORT=$((47000 + RANDOM % 1000))
    qemu-system-x86_64 -machine pc,vmport=off -m 2048 -smp 2 "${KVM[@]}" \
        -drive "file=$ISO,media=cdrom,if=ide,index=1" \
        -drive "file=$OUT/test.iso,media=cdrom,if=ide,index=3" \
        -boot d -display none -serial "file:$OUT/serial.log" \
        -monitor "tcp:127.0.0.1:$PORT,server,nowait" -no-reboot &
    QPID=$!
    sleep 1
    python3 "$HERE/drive.py" "$OUT/serial.log" "$PORT" 900 || true
    kill $QPID 2>/dev/null || true
    wait $QPID 2>/dev/null || true
    echo "== TimeOS"
    grep -a 'L36 ' "$OUT/serial.log" | sed 's/^\[[^]]*\] //; s/^\[TTY\] //' | tr -d '\r' > "$OUT/timeos.txt" || true
    cat "$OUT/timeos.txt"
    grep -a 'TMABI LINUX: /dev/input' "$OUT/serial.log" | sed 's/^\[[^]]*\] //' || true
    grep -a -A30 'Fatal System Error\|Entered debugger' "$OUT/serial.log" | head -40 || true
    grep -q 'L36 DONE 0' "$OUT/timeos.txt" || rc=1
fi
[ $rc = 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $rc
