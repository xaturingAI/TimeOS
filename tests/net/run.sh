#!/usr/bin/env bash
# Networking step 0 (docs/design/linux-net.md): boot TimeOS in QEMU with a
# network card and QEMU's user network (DHCP server 10.0.2.2, DNS 10.0.2.3),
# run NT's ipconfig, ping, nslookup, netstat, route from the boot-time app
# launcher, and print what they report.
#
# Usage: tests/net/run.sh [--model e1000e|virtio-net-pci|pcnet|rtl8139|none] [--out DIR] [--iso PATH]
#                         [--launcher FILE.cmd] [--add FILE]...
# --mem sets the guest RAM in MiB (default 2048).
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
LAUNCHER="$HERE/net_launcher.cmd"
ADD=()
while [ $# -gt 0 ]; do
    case "$1" in
        --model) MODEL="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --iso) ISO="$2"; shift 2 ;;
        --timeout) TIMEOUT="$2"; shift 2 ;;
        --mem) MEM="$2"; shift 2 ;;
        --launcher) LAUNCHER="$2"; shift 2 ;;
        --add) ADD+=("$2"); shift 2 ;;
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
qemu-system-x86_64 -m "$MEM" -smp 2 "${KVM[@]}" \
    -drive "file=$ISO,media=cdrom,if=ide,index=1" \
    -drive "file=$OUT/net.iso,media=cdrom,if=ide,index=3" \
    "${NIC[@]}" \
    -boot d -display none -serial "file:$OUT/serial.log" -no-reboot &
QPID=$!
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
echo "serial log: $OUT/serial.log"
