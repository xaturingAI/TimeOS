#!/usr/bin/env bash
# Boot the TimeOS ISO in QEMU and report what the TimeOS init did:
# whether /etc/dinit.d was seeded, whether Dinit was started, and how far
# Dinit got (its console output and the Linux system calls it was refused).
#
# It then asks the running Dinit for its service list with dinitctl, started
# from the NT side by tests/tminit/launcher.cmd on a second CD. On real Linux
# the same Dinit and service files give (tests/tminit/expected-list.txt):
#   [[+]     ] boot
#   [{+}     ] nt-session
#   [{+}     ] linux-base
#
# With TM_INIT_MODE=DINIT (detected from the log) two more things must hold:
# the kernel started the NT session because Dinit asked for it, not because
# the 30 second fallback ran, and nt-session is a running process:
#   [{+}     ] nt-session (pid: N)
#
# If the image has busybox (TM_BUSYBOX_BINARY) the busybox-install service
# must be started as well:
#   [{+}     ] busybox-install
#
# Usage: tests/tminit/run.sh [--iso PATH] [--out DIR] [--timeout SECONDS]
#
# The ISO must be built with ENABLE_TM_DINIT=ON (ninja bootcd).
# Needs: mkisofs, qemu-system-x86_64, optionally KVM.
# Exit status: 0 if dinitctl listed the boot service as started (and, in
# DINIT mode, Dinit started the NT session), 1 if not, 2 on a kernel crash.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
ISO="$ROOT/output-Clang-amd64-debug/bootcd.iso"
OUT="${TMPDIR:-/tmp}/timeos-tminit"
TIMEOUT=600
SETTLE=20
DINITCTL=""

while [ $# -gt 0 ]; do
    case "$1" in
        --iso) ISO="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --timeout) TIMEOUT="$2"; shift 2 ;;
        --dinitctl) DINITCTL="$2"; shift 2 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done

[ -f "$ISO" ] || { echo "no ISO at $ISO (build it with: ninja bootcd)" >&2; exit 2; }
[ -n "$DINITCTL" ] || DINITCTL="$(dirname "$ISO")/boot/tminit/out/dinitctl"
[ -f "$DINITCTL" ] || { echo "no dinitctl at $DINITCTL (pass --dinitctl PATH)" >&2; exit 2; }
mkdir -p "$OUT/disk"
LOG="$OUT/serial.log"
rm -f "$LOG" "$OUT/disk/"*

# Second CD: the launcher script and dinitctl. cmd.exe needs the .exe name.
sed 's/$/\r/' "$HERE/launcher.cmd" > "$OUT/disk/launcher.cmd"
cp "$DINITCTL" "$OUT/disk/dinitctl.exe"
mkisofs -quiet -J -R -V TMINIT -o "$OUT/tminit.iso" "$OUT/disk"

KVM=()
if [ -w /dev/kvm ]; then KVM=(-enable-kvm -cpu host); fi

qemu-system-x86_64 -m 2048 -smp 2 "${KVM[@]}" \
    -drive "file=$ISO,media=cdrom,if=ide,index=1" \
    -drive "file=$OUT/tminit.iso,media=cdrom,if=ide,index=3" \
    -boot d -display none \
    -serial "file:$LOG" -monitor none -no-reboot &
QPID=$!
trap 'kill $QPID 2>/dev/null || true' EXIT

end=$((SECONDS + TIMEOUT))
until grep -aq 'TMINIT_TEST_DONE\|Fatal System Error\|Entered debugger' "$LOG" 2>/dev/null; do
    if [ $SECONDS -ge $end ]; then echo "TIMEOUT waiting for the dinitctl test" >&2; break; fi
    if ! kill -0 $QPID 2>/dev/null; then echo "QEMU exited early" >&2; break; fi
    sleep 2
done
# Let trailing output reach the serial log.
sleep "$SETTLE"
kill $QPID 2>/dev/null || true
wait $QPID 2>/dev/null || true

echo "== TimeOS init =="
grep -a 'TMINIT:' "$LOG" || echo "(no TMINIT lines: was the ISO built with ENABLE_TM_DINIT=ON?)"
echo "== Dinit process (Linux personality log, from its start) =="
sed -n '/TMINIT: Dinit started/,$p' "$LOG" | grep -a 'TMABI\|dinit\|Dinit\|ENOSYS\|exit' | head -80 || true
echo "== dinitctl (from the NT side) =="
sed -n '/TMINIT_TEST_BEGIN/,/TMINIT_TEST_DONE/p' "$LOG" | grep -a 'TMINIT_\|\] \|Service\|State\|dinitctl' | head -40 || true
echo "== NT session =="
grep -a "will use the 'nt' loader" "$LOG" | head -12 || true
echo "serial log: $LOG"

if grep -aq 'Fatal System Error\|Entered debugger' "$LOG"; then
    grep -a -A30 'Fatal System Error\|Entered debugger' "$LOG" | head -50
    exit 2
fi
grep -aq 'TMINIT: Dinit started' "$LOG" || { echo "RESULT: Dinit was not started"; exit 1; }
LIST="$(sed -n '/TMINIT_TEST_BEGIN/,/TMINIT_TEST_DONE/p' "$LOG")"
if ! grep -aq '\[\[+\] *\] boot' <<<"$LIST"; then
    echo "RESULT: FAIL (Dinit was started but dinitctl did not list boot as started)"
    exit 1
fi

# Dinit-first boot: Dinit is created before smss.exe.
# An image built with TM_BUSYBOX_BINARY has one more service, a scripted one:
# Dinit runs "busybox --install /bin" and has to notice that it ended.
if grep -aq "TMINIT: copied .* to /bin " "$LOG"; then
    if ! grep -aq '\[{+} *\] busybox-install' <<<"$LIST"; then
        echo "RESULT: FAIL (busybox is in the image but busybox-install is not started)"
        exit 1
    fi
    echo "busybox: copied to /bin, busybox-install is started"
fi

DINIT_LINE="$(grep -an 'TMINIT: Dinit started' "$LOG" | head -1 | cut -d: -f1)"
SMSS_LINE="$(grep -an "smss.exe' will use the 'nt' loader" "$LOG" | head -1 | cut -d: -f1)"
if [ -n "$SMSS_LINE" ] && [ "$DINIT_LINE" -lt "$SMSS_LINE" ]; then
    echo "init mode: DINIT (Dinit was started before smss.exe)"
    if grep -aq 'TMINIT: Dinit did not ask for the NT session' "$LOG"; then
        echo "RESULT: FAIL (the kernel fallback started the NT session, Dinit did not ask for it)"
        exit 1
    fi
    grep -aq 'TMINIT: Dinit asked for the NT session' "$LOG" ||
        { echo "RESULT: FAIL (no NT session request from Dinit in the log)"; exit 1; }
    grep -aq '\[{+} *\] nt-session (pid: [0-9]*)' <<<"$LIST" ||
        { echo "RESULT: FAIL (nt-session is not a running process service)"; exit 1; }
    echo "RESULT: PASS (Dinit is the first process, started the NT session, and reports boot as started)"
else
    echo "init mode: COMPANION (smss.exe was started before Dinit)"
    echo "RESULT: PASS (Dinit runs and reports the boot service as started)"
fi
