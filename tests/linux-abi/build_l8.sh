#!/usr/bin/env bash
# Build the files of the dynamic linking test (l8_run.c) into a folder.
#
# Usage: tests/linux-abi/build_l8.sh OUT [DYNAMIC_BUSYBOX]
#   OUT              folder for l8_*.bin and l8run.exe
#   DYNAMIC_BUSYBOX  a busybox linked dynamically against musl; when left out,
#                    one is built from the pinned busybox source of
#                    LinuxBase/applications/busybox (if LinuxBase/fetch.sh
#                    busybox has downloaded it) and kept in OUT/bbdyn. With no
#                    source, the busybox part of the test is left out.
#
# Needs: gcc, musl-gcc (musl), and for building busybox: make, bzip2, the
# Linux UAPI headers in /usr/include.

set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${1:?usage: build_l8.sh OUT [DYNAMIC_BUSYBOX]}"
BBDYN="${2:-}"
mkdir -p "$OUT"
command -v musl-gcc >/dev/null || { echo "build_l8.sh: musl-gcc is needed" >&2; exit 2; }

SPECS="$(grep -o '[^ "]*musl-gcc.specs' "$(command -v musl-gcc)" | head -1)"
LDMUSL="$(grep -o -- '-L/[^ ]*' "$SPECS" 2>/dev/null | head -1 | cut -c3-)/libc.so"
[ "$(head -c 4 "$LDMUSL" 2>/dev/null | od -An -tx1 | tr -d ' ')" = 7f454c46 ] ||
    { echo "build_l8.sh: musl's libc.so (the loader) not found at $LDMUSL" >&2; exit 2; }
cp "$LDMUSL" "$OUT/l8_ldmusl.bin"

musl-gcc -O2 -fPIC -shared -DL8_LIB_A -Wl,-soname,libl8a.so -o "$OUT/l8_liba.bin" "$HERE/l8_lib.c"
musl-gcc -O2 -fPIC -shared -DL8_LIB_B -Wl,-soname,libl8b.so -o "$OUT/l8_libb.bin" "$HERE/l8_lib.c"
cp "$OUT/l8_liba.bin" "$OUT/libl8a.so"
musl-gcc -O2 -fPIE -pie -o "$OUT/l8_prog.bin" "$HERE/l8_prog.c" -L"$OUT" -l:libl8a.so \
    -Wl,--enable-new-dtags,-rpath,'$ORIGIN' -lpthread
musl-gcc -O2 -fPIE -pie -o "$OUT/l8_noint.bin" "$HERE/l8_prog.c" -L"$OUT" -l:libl8a.so \
    -Wl,--dynamic-linker=/no/such/ld-musl.so -lpthread
cp "$HERE/bb_test.sh" "$OUT/l8_script.bin"

# the same program against glibc, with glibc's loader and libc.so.6 from this
# machine (RUNPATH=$ORIGIN finds libc.so.6 next to the program)
GLD="$(readlink -f /lib64/ld-linux-x86-64.so.2 2>/dev/null || true)"
GLIBC="$(readlink -f "$(gcc -print-file-name=libc.so.6)" 2>/dev/null || true)"
if [ -f "$GLD" ] && [ -f "$GLIBC" ]; then
    mkdir -p "$OUT/g"
    gcc -O2 -fPIC -shared -DL8_LIB_A -Wl,-soname,libl8a.so -o "$OUT/g/libl8a.so" "$HERE/l8_lib.c"
    gcc -O2 -fPIC -shared -DL8_LIB_B -Wl,-soname,libl8b.so -o "$OUT/l8_glibb.bin" "$HERE/l8_lib.c"
    cp "$OUT/g/libl8a.so" "$OUT/l8_gliba.bin"
    gcc -O2 -fPIE -pie -DL8_LOADER='"ld-linux-x86-64.so.2"' -o "$OUT/l8_gprog.bin" "$HERE/l8_prog.c" \
        -L"$OUT/g" -l:libl8a.so -Wl,--enable-new-dtags,-rpath,'$ORIGIN' -Wl,--dynamic-linker=/lib64/ld-linux-x86-64.so.2
    cp "$GLD" "$OUT/l8_ldglibc.bin"
    cp "$GLIBC" "$OUT/l8_libc6.bin"
else
    echo "build_l8.sh: glibc's loader or libc.so.6 not found; the glibc part is left out" >&2
    for f in l8_gprog l8_gliba l8_glibb l8_ldglibc l8_libc6; do : > "$OUT/$f.bin"; done
fi

if [ -z "$BBDYN" ]; then
    SRC="$ROOT/output-Clang-amd64-debug/linuxbase/busybox-1.35.0/busybox-1.35.0.tar.bz2"
    if [ -f "$OUT/bbdyn/busybox" ]; then
        BBDYN="$OUT/bbdyn/busybox"
    elif [ -f "$SRC" ]; then
        # the same build an image gets (LinuxBase/build-busybox-dynamic.sh)
        TM_BUSYBOX_SOURCE="$SRC" "$ROOT/LinuxBase/build-busybox-dynamic.sh" "$OUT/bbdyn" >/dev/null
        BBDYN="$OUT/bbdyn/busybox"
    fi
fi
if [ -n "$BBDYN" ]; then
    cp "$BBDYN" "$OUT/l8_busybox.bin"
else
    echo "build_l8.sh: no busybox source (LinuxBase/fetch.sh busybox); the busybox part is left out" >&2
    : > "$OUT/l8_busybox.bin"
fi

gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -Wa,-I"$OUT" -o "$OUT/l8run.exe" "$HERE/l8_run.c"
