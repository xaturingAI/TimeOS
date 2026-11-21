#!/usr/bin/env bash
# NT drives in the Linux tree (docs/design/host-drives.md) in QEMU: one boot
# with a FAT32 disk labelled TMDATA; hostfs_test.sh (found by the launcher
# through /mnt/<letter> of the test CD) reads, writes, renames and deletes on
# it; then tmterm's default shell must be bash and start in the launcher's
# folder. After the shutdown the disk is read on the host with mtools.
# Usage: tests/hostfs/run.sh [--out DIR] [--timeout SECONDS]
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
ISO="$ROOT/output-Clang-amd64-debug/bootcd.iso"
OUT="${TMPDIR:-/tmp}/timeos-hostfs"
TIMEOUT=600
while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT="$2"; shift 2 ;;
        --timeout) TIMEOUT="$2"; shift 2 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
MKISOFS="$(command -v mkisofs || command -v genisoimage)"
rm -rf "$OUT"; mkdir -p "$OUT/cd"
cp "$HERE/hostfs_test.sh" "$OUT/cd/"
sed 's/$/\r/' "$HERE/launcher.cmd" > "$OUT/cd/launcher.cmd"
sed 's/$/\r/' "$HERE/term_script.txt" > "$OUT/cd/term_script.txt"
"$MKISOFS" -quiet -J -R -V TMHOSTFS -o "$OUT/test.iso" "$OUT/cd"

truncate -s 128M "$OUT/fat.part"
mkfs.fat -F 32 -n TMDATA "$OUT/fat.part" >/dev/null
printf 'hello from the host\n' > "$OUT/marker.txt"
printf 'inner\n' > "$OUT/inner.txt"
mcopy -i "$OUT/fat.part" "$OUT/marker.txt" ::marker.txt
mmd -i "$OUT/fat.part" "::Sub Dir"
mcopy -i "$OUT/fat.part" "$OUT/inner.txt" "::Sub Dir/inner.txt"
truncate -s 1M "$OUT/disk.img"; cat "$OUT/fat.part" >> "$OUT/disk.img"; rm "$OUT/fat.part"
echo "2048,,c" | sfdisk -q "$OUT/disk.img" >/dev/null
FAT="$OUT/disk.img@@1M"

KVM=(); [ -w /dev/kvm ] && KVM=(-enable-kvm -cpu host)
MONPORT=$((47000 + RANDOM % 1000))
LOG="$OUT/serial.log"
qemu-system-x86_64 -m 2048 -smp 2 "${KVM[@]}" \
    -drive "file=$OUT/disk.img,format=raw,if=ide,index=0" \
    -drive "file=$ISO,media=cdrom,if=ide,index=1" \
    -drive "file=$OUT/test.iso,media=cdrom,if=ide,index=3" \
    -boot d -display none -serial "file:$LOG" \
    -monitor "tcp:127.0.0.1:$MONPORT,server,nowait" -no-reboot &
QPID=$!
sleep 1
python3 - "$MONPORT" <<'PY' || true
import socket, sys, time
s = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
for i in range(12):
    s.sendall(b"sendkey ret\n"); time.sleep(0.5)
PY
end=$((SECONDS + TIMEOUT))
while kill -0 $QPID 2>/dev/null; do
    [ $SECONDS -ge $end ] && { echo "TIMEOUT"; break; }
    grep -aq 'Fatal System Error\|Entered debugger' "$LOG" 2>/dev/null && break
    sleep 3
done
kill $QPID 2>/dev/null || true; wait $QPID 2>/dev/null || true

STATUS=0
grep -a 'HFS \|TMFS host\|TMTERM| SHELL\|TMTERM| /' "$LOG" | sed 's/^\[[^]]*\] //' | grep -av 'HFS ok ' || true
if grep -aq 'Fatal System Error\|Entered debugger' "$LOG"; then
    echo "FAIL: kernel crash"; grep -a -A30 'Fatal System Error\|Entered debugger' "$LOG" | head -40; STATUS=2
fi
grep -aq 'HFS DONE pass=[0-9]* fail=0' "$LOG" || { echo "FAIL: drive checks"; STATUS=1; }
grep -a 'TMTERM| ' "$LOG" | sed 's/^\[[^]]*\] //; s/^TMTERM| //' | tr -d '\r' > "$OUT/term.log"
grep -qx 'SHELL=\[5\]' "$OUT/term.log" || { echo "FAIL: the terminal's shell is not bash 5"; STATUS=1; }
grep -qx '/mnt/[a-z]' "$OUT/term.log" || { echo "FAIL: the terminal did not start in the launcher's folder"; STATUS=1; }
# What Linux wrote, read on the host
check() { if [ "$2" = "$3" ]; then echo "ok   host: $1"; else echo "FAIL host: $1 got=[$3]"; STATUS=1; fi; }
check keep.txt "written by linux
more" "$(mtype -i "$FAT" ::keep.txt 2>&1 | tr -d '\r')"
check stay/f.txt "stays" "$(mtype -i "$FAT" ::stay/f.txt 2>&1 | tr -d '\r')"
check new.txt-gone "gone" "$(mdir -i "$FAT" ::new.txt >/dev/null 2>&1 && echo present || echo gone)"
check newdir-gone "gone" "$(mdir -i "$FAT" ::newdir >/dev/null 2>&1 && echo present || echo gone)"
check big.bin-size "1048576" "$(mdir -i "$FAT" -b ::big.bin >/dev/null 2>&1; mcopy -i "$FAT" ::big.bin - 2>/dev/null | wc -c)"
[ $STATUS -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $STATUS
