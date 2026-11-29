#!/usr/bin/env bash
# Networking step 0 (docs/design/linux-net.md): boot TimeOS in QEMU with a
# network card and QEMU's user network (DHCP server 10.0.2.2, DNS 10.0.2.3),
# run NT's ipconfig, ping, nslookup, netstat, route from the boot-time app
# launcher, and print what they report.
#
# Usage: tests/net/run.sh [--model e1000e|virtio-net-pci|pcnet|rtl8139|none] [--out DIR] [--iso PATH]
#                         [--launcher FILE.cmd] [--add FILE]...
# --boot-entry N chooses boot menu entry N (0 is the first; UEFI only).
# --mem sets the guest RAM in MiB (default 2048). --uefi boots q35 with OVMF (the
# firmware frame buffer is then /dev/dri/card0) and takes a QEMU screendump
# into OUT/shots for every "SHOT <name>" line in the serial log.
# --launcher replaces net_launcher.cmd (it must print TMNET_DONE at the end);
# --add copies a file onto the test CD (%APPDRIVE%).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
ISO="$ROOT/output-Clang-amd64-debug/bootcd.iso"
OUT="${TMPDIR:-/tmp}/timeos-net"
MODEL=e1000e
TIMEOUT=600
MEM=2048
UEFI=0
LAUNCHER="$HERE/net_launcher.cmd"
ADD=()
while [ $# -gt 0 ]; do
    case "$1" in
        --model) MODEL="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --iso) ISO="$2"; shift 2 ;;
        --timeout) TIMEOUT="$2"; shift 2 ;;
        --mem) MEM="$2"; shift 2 ;;
        --uefi) UEFI=1; shift ;;
        --launcher) LAUNCHER="$2"; shift 2 ;;
        --add) ADD+=("$2"); shift 2 ;;
        --boot-entry) export TM_BOOT_ENTRY="$2"; shift 2 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
mkdir -p "$OUT/disk"
rm -f "$OUT/disk/"* "$OUT/serial.log"
sed 's/$/\r/' "$LAUNCHER" > "$OUT/disk/launcher.cmd"
for f in "${ADD[@]}"; do cp "$f" "$OUT/disk/"; done
NIC=(-nic "user,model=$MODEL")
[ "$MODEL" = none ] && NIC=(-nic none)
mkisofs -quiet -J -R -V TMTEST -o "$OUT/net.iso" "$OUT/disk"
KVM=()
if [ -w /dev/kvm ]; then KVM=(-enable-kvm -cpu host); fi
if [ $UEFI = 1 ]; then
    CODE=""
    for f in /usr/share/edk2/x64/OVMF_CODE.4m.fd /usr/share/OVMF/OVMF_CODE.fd /usr/share/edk2-ovmf/x64/OVMF_CODE.fd; do
        [ -r "$f" ] && { CODE="$f"; break; }
    done
    cp "${CODE/CODE/VARS}" "$OUT/vars.fd"
    mkdir -p "$OUT/shots"
    PORT=$((48000 + RANDOM % 1000))
    qemu-system-x86_64 -machine q35 -m "$MEM" -smp 2 "${KVM[@]}" \
        -drive "if=pflash,format=raw,readonly=on,file=$CODE" -drive "if=pflash,format=raw,file=$OUT/vars.fd" \
        -drive "file=$ISO,media=cdrom,if=none,id=cd0" -device ide-cd,drive=cd0,bus=ide.0,bootindex=0 \
        -drive "file=$OUT/net.iso,media=cdrom,if=none,id=cd1" -device ide-cd,drive=cd1,bus=ide.1 \
        "${NIC[@]}" -vga std \
        -display none -serial "file:$OUT/serial.log" -monitor "tcp:127.0.0.1:$PORT,server,nowait" -no-reboot &
    QPID=$!
    python3 "$ROOT/tests/display/shot.py" "$OUT/serial.log" "$PORT" "$OUT/shots" "$QPID" > "$OUT/shots.txt" 2>&1 &
else
    qemu-system-x86_64 -m "$MEM" -smp 2 "${KVM[@]}" \
        -drive "file=$ISO,media=cdrom,if=ide,index=1" \
        -drive "file=$OUT/net.iso,media=cdrom,if=ide,index=3" \
        "${NIC[@]}" \
        -boot d -display none -serial "file:$OUT/serial.log" -no-reboot &
    QPID=$!
fi
trap 'kill $QPID 2>/dev/null || true' EXIT
end=$((SECONDS + TIMEOUT))
until grep -aq 'TMNET_DONE\|Fatal System Error\|Entered debugger' "$OUT/serial.log" 2>/dev/null; do
    if [ $SECONDS -ge $end ]; then echo "TIMEOUT" >&2; break; fi
    sleep 5
done
sleep 3
kill $QPID 2>/dev/null || true
wait $QPID 2>/dev/null || true
echo "== NIC model: $MODEL"
grep -a -i -E "e1000|netkvm|virtio.?net|pcnet|rtl8139|ndis|tcpip|afd|dhcp" "$OUT/serial.log" | grep -av TMNET | head -40 || true
echo "== launcher"
grep -a 'TMNET_' "$OUT/serial.log" | sed 's/^\[[^]]*\] //' || true
grep -a -A30 'Fatal System Error\|Entered debugger' "$OUT/serial.log" | head -40 || true
[ -f "$OUT/shots.txt" ] && cat "$OUT/shots.txt"
echo "serial log: $OUT/serial.log"
