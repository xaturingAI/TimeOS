#!/usr/bin/env bash
# Host test of the TimeOS kernel random generator core
# (ntoskrnl/tmabi/tmrandom_core.c): ChaCha20 against OpenSSL, BLAKE2s against
# Python's hashlib, and the generator's own properties.
# Usage: tests/host/tmrandom/run.sh      Needs: gcc, openssl, python3.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
CORE="$HERE/../../../ntoskrnl/tmabi"
B="$(mktemp -d)"
trap 'rm -rf "$B"' EXIT
gcc -O2 -Wall -Wextra -fsanitize=address,undefined -I"$CORE" -o "$B/t" "$HERE/t_tmrandom.c" "$CORE/tmrandom_core.c"
fail=0; n=0

for len in 0 1 63 64 65 127 128 1000 4097; do
    for c in 0 1 7 4294967295; do
        key=$(openssl rand -hex 32); nonce=$(openssl rand -hex 12)
        iv=$(printf '%08x' "$c" | sed 's/\(..\)\(..\)\(..\)\(..\)/\4\3\2\1/')$nonce
        want=$(head -c "$len" /dev/zero | openssl enc -chacha20 -K "$key" -iv "$iv" | od -An -v -tx1 | tr -d ' \n')
        [ "$c" = 4294967295 ] && [ "$len" -gt 64 ] && continue
        got=$("$B/t" chacha "$key" "$nonce" "$c" "$len")
        n=$((n + 1))
        [ "$got" = "$want" ] || { echo "FAIL chacha len=$len counter=$c"; fail=$((fail + 1)); }
    done
done
echo "chacha20 vs openssl: $n cases"

m=0
for len in 0 1 7 55 63 64 65 128 129 1000 4096; do
    data=$(head -c "$len" /dev/urandom | od -An -v -tx1 | tr -d ' \n')
    want=$(python3 -I -c "import hashlib,sys;print(hashlib.blake2s(bytes.fromhex(sys.argv[1])).hexdigest())" "$data")
    got=$("$B/t" blake2s "$data")
    m=$((m + 1))
    [ "$got" = "$want" ] || { echo "FAIL blake2s len=$len"; fail=$((fail + 1)); }
done
echo "blake2s vs hashlib: $m cases"

"$B/t" rng || fail=$((fail + 1))
[ "$fail" -eq 0 ] && echo "RESULT: PASS" || { echo "RESULT: FAIL ($fail)"; exit 1; }
