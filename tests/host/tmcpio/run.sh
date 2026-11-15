#!/usr/bin/env bash
# Host test of the cpio "newc" reader (ntoskrnl/tmabi/tmcpio_core.c): a tree of
# directories, files of sizes 0 to 9 and larger, symbolic links and modes is
# packed by GNU cpio, unpacked by the reader and compared with diff; then every
# truncation and 20000 corrupted copies run under AddressSanitizer.
# Usage: tests/host/tmcpio/run.sh      Needs: gcc, cpio.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
CORE="$HERE/../../../ntoskrnl/tmabi"
B="$(mktemp -d)"
trap 'rm -rf "$B"' EXIT
gcc -O1 -g -Wall -Wextra -fsanitize=address,undefined -I"$CORE" -o "$B/t" "$HERE/t_tmcpio.c" "$CORE/tmcpio_core.c"
mkdir -p "$B/in/usr/bin" "$B/in/usr/lib/deep/er" "$B/in/etc" "$B/in/empty"
for n in 0 1 2 3 4 5 6 7 8 9; do head -c $n /dev/urandom > "$B/in/usr/lib/f$n"; done
head -c 70000 /dev/urandom > "$B/in/usr/bin/prog"; chmod 755 "$B/in/usr/bin/prog"
printf 'x' > "$B/in/etc/a-name-of-odd-length"; chmod 600 "$B/in/etc/a-name-of-odd-length"
ln -s prog "$B/in/usr/bin/link"; ln -s ../usr/bin/prog "$B/in/etc/abs"; ln -s /dangling/target "$B/in/dang"
chmod 1777 "$B/in/empty"
(cd "$B/in" && find . -mindepth 1 | LC_ALL=C sort | cpio -o -H newc --owner=0:0 --quiet) > "$B/a.cpio"
mkdir "$B/out"
"$B/t" extract "$B/a.cpio" "$B/out"
fail=0
diff -r --no-dereference "$B/in" "$B/out" && echo "PASS tree identical" || { echo "FAIL trees differ"; fail=1; }
m1=$(cd "$B/in" && find . -printf '%m %p\n' | sort); m2=$(cd "$B/out" && find . -printf '%m %p\n' | sort)
[ "$m1" = "$m2" ] && echo "PASS modes identical" || { echo "FAIL modes differ"; diff <(echo "$m1") <(echo "$m2") | head; fail=1; }
"$B/t" fuzz "$B/a.cpio" || fail=1
[ "$fail" -eq 0 ] && echo "RESULT: PASS" || { echo "RESULT: FAIL"; exit 1; }
