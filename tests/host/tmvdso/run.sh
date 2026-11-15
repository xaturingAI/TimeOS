#!/usr/bin/env bash
# Host test of the TimeOS Linux vDSO image (ntoskrnl/tmabi/tmvdso_core.c,
# tmvdso_code.h): readelf checks of the image, then the image is loaded with
# glibc's dlopen and every function is called over a fake shared data page.
# Usage: tests/host/tmvdso/run.sh      Needs: gcc, readelf (binutils), glibc.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
CORE="$HERE/../../../ntoskrnl/tmabi"
B="$(mktemp -d)"
trap 'rm -rf "$B"' EXIT
gcc -O2 -Wall -Wextra -I"$CORE" -o "$B/t" "$HERE/t_tmvdso.c" "$CORE/tmvdso_core.c" -ldl
"$B/t" write "$B/vdso.so"
fail=0

want() { if grep -qE -- "$2" "$B/re.txt"; then echo "PASS readelf: $1"; else echo "FAIL readelf: $1"; fail=$((fail + 1)); fi; }
readelf -W -a "$B/vdso.so" > "$B/re.txt" 2> "$B/re.err" || true
if [ -s "$B/re.err" ]; then echo "FAIL readelf complains:"; cat "$B/re.err"; fail=$((fail + 1)); else echo "PASS readelf: no warnings"; fi
want "shared object for x86-64"   'Type: +DYN'
want "machine"                    'Machine: +Advanced Micro Devices X86-64'
want "soname"                     'Library soname: \[linux-vdso.so.1\]'
want "version definition"         'Name: LINUX_2.6'
want "Linux note"                 'Linux +0x00000004[[:space:]]+Unknown note type: \(0x00000000\)'
want "note says 6.1.0 (as uname)" 'description data: 00 01 06 00'
want "PT_LOAD is R E at 0"        'LOAD +0x000000 0x0+ 0x0+ .* R E 0x1000'
want "PT_DYNAMIC"                 'DYNAMIC '
for f in clock_gettime gettimeofday time getcpu clock_getres; do
    want "__vdso_$f GLOBAL"        "FUNC +GLOBAL +DEFAULT +[0-9]+ __vdso_$f@@LINUX_2.6"
    want "$f WEAK"                 "FUNC +WEAK +DEFAULT +[0-9]+ $f@@LINUX_2.6"
done
want "no relocations"             'There are no relocations in this file'

"$B/t" run "$B/vdso.so" || fail=$((fail + 1))
[ "$fail" -eq 0 ] && echo "RESULT: PASS" || { echo "RESULT: FAIL ($fail)"; exit 1; }
