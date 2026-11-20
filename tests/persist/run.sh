#!/usr/bin/env bash
# Persistent Linux root (docs/design/linux-persistent-root.md) in QEMU: boots
# the image three times with the same FAT32 data disk, which has a
# TimeOS-Linux folder. persist_test.c works out the phase from the disk:
# 1 writes and syncs, 2 checks and changes, 3 checks the changes. Each boot
# ends with an NT shutdown.
# With --alpine DIR (tests/linux-abi/alpine_fetch.sh DIR), boot 1 also unpacks
# Alpine to /alpine and installs a package with apk; boots 2 and 3 check that
# apk still lists it and that Alpine's own shell runs in a chroot.
# Usage: tests/persist/run.sh [--out DIR] [--timeout SECONDS] [--alpine DIR]
# Needs: gcc, mkisofs (or genisoimage), mkfs.fat, mtools, sfdisk,
#        qemu-system-x86_64, python3.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
ISO="$ROOT/output-Clang-amd64-debug/bootcd.iso"
OUT="${TMPDIR:-/tmp}/timeos-persist"
TIMEOUT=600
ALPINE=""
while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT="$2"; shift 2 ;;
        --timeout) TIMEOUT="$2"; shift 2 ;;
        --alpine) ALPINE="$2"; shift 2 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
MKISOFS="$(command -v mkisofs || command -v genisoimage)"
rm -rf "$OUT"; mkdir -p "$OUT/cd"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/cd/persist.exe" "$HERE/persist_test.c"
sed 's/$/\r/' "$HERE/launcher.cmd" > "$OUT/cd/launcher.cmd"
if [ -n "$ALPINE" ]; then
    LA="$ROOT/tests/linux-abi"
    cp "$HERE/alpine_install.sh" "$OUT/alpine_script.bin"
    cp "$ALPINE/minirootfs.tar.gz" "$OUT/alpine_rootfs.bin"
    cp "$ALPINE/apk-tools-static.apk" "$OUT/alpine_apk.bin"
    gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
        -Wa,-I"$OUT" -o "$OUT/cd/alprun.exe" "$LA/alpine_run.c"
fi
"$MKISOFS" -quiet -J -R -V TMPERSIST -o "$OUT/test.iso" "$OUT/cd"

# Data disk: MBR, one FAT32 partition at 1 MiB with an empty TimeOS-Linux folder
truncate -s 512M "$OUT/fat.part"
mkfs.fat -F 32 -n TMDATA "$OUT/fat.part" >/dev/null
mmd -i "$OUT/fat.part" ::TimeOS-Linux
truncate -s 1M "$OUT/disk.img"
cat "$OUT/fat.part" >> "$OUT/disk.img"
rm "$OUT/fat.part"
echo "2048,,c" | sfdisk -q "$OUT/disk.img" >/dev/null
FAT="$OUT/disk.img@@1M"

KVM=()
if [ -w /dev/kvm ]; then KVM=(-enable-kvm -cpu host); fi
MONPORT=$((46000 + RANDOM % 1000))

boot() {  # boot number
    local log="$OUT/serial$1.log"
    qemu-system-x86_64 -m 2048 -smp 2 "${KVM[@]}" \
        -drive "file=$OUT/disk.img,format=raw,if=ide,index=0" \
        -drive "file=$ISO,media=cdrom,if=ide,index=1" \
        -drive "file=$OUT/test.iso,media=cdrom,if=ide,index=3" \
        -boot d -display none -serial "file:$log" \
        -monitor "tcp:127.0.0.1:$MONPORT,server,nowait" -no-reboot &
    local qpid=$!
    # The CD boot sector asks for a key when a hard disk is bootable-looking
    sleep 1
    python3 - "$MONPORT" <<'PY' || true
import socket, sys, time
s = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
for i in range(12):
    s.sendall(b"sendkey ret\n"); time.sleep(0.5)
PY
    local end=$((SECONDS + TIMEOUT))
    while kill -0 $qpid 2>/dev/null; do
        if [ $SECONDS -ge $end ]; then echo "boot $1: TIMEOUT" >&2; break; fi
        if grep -aq 'Fatal System Error\|Entered debugger' "$log" 2>/dev/null; then break; fi
        sleep 3
    done
    kill $qpid 2>/dev/null || true
    wait $qpid 2>/dev/null || true
}

STATUS=0
for N in 1 2 3; do
    boot $N
    LOG="$OUT/serial$N.log"
    grep -a 'PST \|TMFS store' "$LOG" | sed 's/^\[[^]]*\] //' | grep -av 'PST PASS ' || true
    if grep -aq 'Fatal System Error\|Entered debugger' "$LOG"; then
        echo "boot $N: FAIL (kernel crash, see $LOG)"; grep -a -A30 'Fatal System Error\|Entered debugger' "$LOG" | head -40
        STATUS=2; break
    fi
    grep -aq "PST PHASE $N" "$LOG" || { echo "boot $N: FAIL (phase $N did not run)"; STATUS=1; }
    grep -aq "PST DONE 0" "$LOG" || { echo "boot $N: FAIL (checks failed)"; STATUS=1; }
    grep -aq "TMFS store: saved at shutdown: 0x0" "$LOG" || { echo "boot $N: FAIL (no save at shutdown)"; STATUS=1; }
    if [ -n "$ALPINE" ]; then
        grep -a 'ALP FAIL\|ALP DONE\|ALPK ' "$LOG" | sed 's/^\[[^]]*\] //' || true
        if [ $N = 1 ]; then
            grep -aq 'ALP DONE pass=[0-9]* fail=0' "$LOG" || { echo "boot 1: FAIL (Alpine install)"; STATUS=1; }
        else
            grep -aq 'ALPK info=apk-tools-static count=17 chroot=alpine-3.24.4' "$LOG" ||
                { echo "boot $N: FAIL (Alpine and apk's package not kept)"; STATUS=1; }
        fi
    fi
    echo "boot $N: $(grep -ac 'PST PASS ' "$LOG") checks passed"
done

echo "store on the data disk after the last boot:"
mdir -i "$FAT" ::TimeOS-Linux || true
# Every data file must be named by the newest index: none leaked, none missing
mkdir -p "$OUT/idx"
mcopy -o -i "$FAT" ::TimeOS-Linux/index.a ::TimeOS-Linux/index.b "$OUT/idx/" 2>/dev/null || true
FILES=$(mdir -/ -b -i "$FAT" ::TimeOS-Linux/data 2>/dev/null | grep -v '/$' | sed 's|.*/||' | tr 'A-F' 'a-f' | sort)
NAMED=$(python3 -I - "$OUT/idx" <<'PY'
import struct, sys, os
best = None
for slot in ("index.a", "index.b"):
    try:
        d = open(os.path.join(sys.argv[1], slot), "rb").read()
    except OSError:
        continue
    if d[:8] != b"TMLXIDX1":
        continue
    seq, count = struct.unpack_from("<Q", d, 16)[0], struct.unpack_from("<I", d, 32)[0]
    if best is None or seq > best[0]:
        best = (seq, count, d)
seq, count, d = best
off, blobs = 64, set()
for i in range(count):
    size = struct.unpack_from("<I", d, off)[0]
    blob = struct.unpack_from("<Q", d, off + 32)[0]
    if blob:
        blobs.add("%016x" % blob)
    off += size
print("\n".join(sorted(blobs)))
PY
)
if [ "$FILES" = "$NAMED" ]; then
    echo "data files: $(echo "$FILES" | grep -c .), all named by the newest index, none extra"
else
    echo "FAIL: data files and the index disagree"
    diff <(echo "$FILES") <(echo "$NAMED") | head -10
    STATUS=1
fi
[ $STATUS -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL"
exit $STATUS
