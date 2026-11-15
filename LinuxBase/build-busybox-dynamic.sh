#!/usr/bin/env bash
# Build busybox linked dynamically against musl, and gather what an image
# needs to ship it, into one folder:
#
#   OUT/busybox                   the program (needs /lib/ld-musl-x86_64.so.1)
#   OUT/busybox-1.35.0.tar.bz2    its source (GPL-2.0: goes with the binary)
#   OUT/busybox-dynamic.config    its build configuration
#   OUT/ld-musl-x86_64.so.1       musl's dynamic loader (musl's libc.so, MIT)
#   OUT/COPYRIGHT                 musl's licence, when the host has it
#
# Usage: LinuxBase/build-busybox-dynamic.sh OUT
# Then:  cmake -DTM_BUSYBOX_BINARY=OUT/busybox \
#              -DTM_MUSL_LOADER=OUT/ld-musl-x86_64.so.1 output-Clang-amd64-debug
#
# Needs: the busybox source from "LinuxBase/fetch.sh busybox", musl-gcc
# (musl), gcc, make, bzip2, and the Linux UAPI headers in /usr/include.
# busybox's default configuration is used, dynamically linked; tc is left out
# (it does not build against current kernel headers: CBQ is gone).

set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
OUT="${1:?usage: build-busybox-dynamic.sh OUT}"
VERSION=1.35.0
SRC="${TM_BUSYBOX_SOURCE:-$ROOT/output-Clang-amd64-debug/linuxbase/busybox-$VERSION/busybox-$VERSION.tar.bz2}"

command -v musl-gcc >/dev/null || { echo "build-busybox-dynamic.sh: musl-gcc is needed" >&2; exit 2; }
[ -f "$SRC" ] || { echo "build-busybox-dynamic.sh: no busybox source at $SRC (run LinuxBase/fetch.sh busybox)" >&2; exit 2; }

SPECS="$(grep -o '[^ "]*musl-gcc.specs' "$(command -v musl-gcc)" | head -1)"
MUSLLIB="$(grep -o -- '-L/[^ ]*' "$SPECS" 2>/dev/null | head -1 | cut -c3-)"
LDMUSL="$MUSLLIB/libc.so"
[ "$(head -c 4 "$LDMUSL" 2>/dev/null | od -An -tx1 | tr -d ' ')" = 7f454c46 ] ||
    { echo "build-busybox-dynamic.sh: musl's libc.so (the loader) not found at $LDMUSL" >&2; exit 2; }

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
W="$OUT/work"
rm -rf "$W"
mkdir -p "$W/kh"
# musl-gcc hides the kernel headers; only these are passed in
for d in linux asm asm-generic mtd; do ln -s "/usr/include/$d" "$W/kh/$d"; done
tar -xjf "$SRC" -C "$W"
(
    cd "$W/busybox-$VERSION"
    make CC=musl-gcc HOSTCC=gcc defconfig >/dev/null
    sed -i 's/^CONFIG_TC=y/# CONFIG_TC is not set/; s/^CONFIG_STATIC=y/# CONFIG_STATIC is not set/' .config
    # the second run picks up what a parallel first run raced over
    make CC="musl-gcc -isystem $W/kh" HOSTCC=gcc -j"$(nproc)" >build.log 2>&1 ||
        make CC="musl-gcc -isystem $W/kh" HOSTCC=gcc -j"$(nproc)" >>build.log 2>&1 ||
        { tail -30 build.log >&2; exit 1; }
)
cp "$W/busybox-$VERSION/busybox" "$OUT/busybox"
cp "$W/busybox-$VERSION/.config" "$OUT/busybox-dynamic.config"
cp "$SRC" "$OUT/"
cp "$LDMUSL" "$OUT/ld-musl-x86_64.so.1"
for c in "$MUSLLIB/../COPYRIGHT" /usr/share/licenses/musl/COPYRIGHT /usr/share/doc/musl/COPYRIGHT; do
    if [ -f "$c" ]; then cp "$c" "$OUT/COPYRIGHT"; break; fi
done
rm -rf "$W"

INTERP="$(readelf -lW "$OUT/busybox" 2>/dev/null | sed -n 's/.*Requesting program interpreter: \(.*\)]/\1/p')"
[ "$INTERP" = /lib/ld-musl-x86_64.so.1 ] ||
    { echo "build-busybox-dynamic.sh: unexpected interpreter '$INTERP'" >&2; exit 1; }
echo "busybox (dynamic, musl): $OUT/busybox"
echo "musl loader:             $OUT/ld-musl-x86_64.so.1"
[ -f "$OUT/COPYRIGHT" ] || echo "note: musl's COPYRIGHT was not found on this host; the image build will warn" >&2
