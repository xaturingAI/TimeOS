#!/usr/bin/env bash
# PROJECT:  TimeOS
# LICENSE:  GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:  Boot TimeOS with a 16 MiB raw disk (make_disk.py) and run
#           tests/linux-abi/l33_disk.c: /dev/sda, /dev/sda1, /dev/sda2,
#           /proc/partitions, /sys/block, block ioctls, reads.
# Usage: tests/disks/run.sh [--out DIR] [--timeout S]
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${TMPDIR:-/tmp}/timeos-disks"
ARGS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT="$2"; ARGS+=(--out "$2"); shift 2 ;;
        --timeout) ARGS+=(--timeout "$2"); shift 2 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
mkdir -p "$OUT"
python3 "$HERE/make_disk.py" "$OUT/disk.img"
QUICK_DISK="$OUT/disk.img" "$HERE/../linux-abi/quick.sh" "${ARGS[@]}" l33disk=l33_disk.c | tee "$OUT/result.txt"
if grep -q "L33 DONE 0" "$OUT/result.txt" && grep -q "TMTEST_RC l33disk 0" "$OUT/result.txt"; then
    echo "RESULT: PASS"
else
    echo "RESULT: FAIL"
    exit 1
fi
