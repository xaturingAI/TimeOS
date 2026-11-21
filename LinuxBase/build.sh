#!/usr/bin/env bash
# Build a LinuxBase package from source and pack it for the boot image.
#
# Usage: LinuxBase/build.sh PACKAGE [DESTINATION]
#   PACKAGE      a folder under LinuxBase/applications with a package.conf and
#                a build.sh recipe
#   DESTINATION  default output-Clang-amd64-debug/linuxbase
#
# Steps: LinuxBase/fetch.sh downloads and checks the sources; the recipe's
# build.sh runs with these variables set:
#   SRC     folder with the downloaded files (DESTINATION/PACKAGE-VERSION)
#   WORK    an empty folder to unpack and build in
#   STAGE   an empty folder: the recipe installs the package here as it must
#           appear in the Linux root (STAGE/usr/bin/..., STAGE/bin/...)
#   CC      musl-gcc (programs are linked statically against musl), with
#           only the kernel's UAPI headers added (musl-gcc hides the rest)
#   JOBS    parallel jobs for make
# Then STAGE is packed as DESTINATION/PACKAGE-VERSION/PACKAGE.cpio (cpio
# "newc", the format of a Linux initramfs: files, directories, symbolic links
# and modes; owner root; times fixed so the archive is reproducible). The
# kernel unpacks every archive listed in TM_LINUXBASE_ARCHIVES into the
# in-memory root at boot. The source archives stay next to it, and the image
# carries them too (GPL).
#
# Needs: musl-gcc, cpio, make, and what the recipe lists.

set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
PACKAGE="${1:?usage: LinuxBase/build.sh PACKAGE [DESTINATION]}"
DEST="${2:-$ROOT/output-Clang-amd64-debug/linuxbase}"
APP="$HERE/applications/$PACKAGE"

[ -f "$APP/build.sh" ] || { echo "package '$PACKAGE' has no build.sh recipe" >&2; exit 2; }
command -v musl-gcc >/dev/null || { echo "musl-gcc is needed" >&2; exit 2; }
command -v cpio >/dev/null || { echo "cpio is needed" >&2; exit 2; }

"$HERE/fetch.sh" "$PACKAGE" "$DEST"
VERSION="$(awk '$1 == "VERSION" { print $2 }' "$APP/package.conf")"
SRC="$DEST/$PACKAGE-$VERSION"
WORK="$SRC/work"
STAGE="$SRC/stage"
rm -rf "$WORK" "$STAGE"
mkdir -p "$WORK" "$STAGE"

KH="$SRC/kernel-headers"
rm -rf "$KH"
mkdir -p "$KH"
for d in linux asm asm-generic mtd; do ln -s "/usr/include/$d" "$KH/$d"; done
APP_DIR="$APP"
export SRC WORK STAGE APP_DIR
export CC="musl-gcc -isystem $KH"
export JOBS="$(nproc)"
export SOURCE_DATE_EPOCH=1700000000
# a package build must not see the TimeOS git repository around it
export GIT_CEILING_DIRECTORIES="$SRC"
( cd "$WORK" && bash -euo pipefail "$APP/build.sh" ) > "$SRC/build.log" 2>&1 ||
    { tail -40 "$SRC/build.log" >&2; echo "build of $PACKAGE failed, log: $SRC/build.log" >&2; exit 1; }

find "$STAGE" -type f -perm -u+x -exec sh -c 'head -c 4 "$1" | grep -q "ELF" && strip "$1" 2>/dev/null || true' _ {} \;
find "$STAGE" -exec touch -h -d "@$SOURCE_DATE_EPOCH" {} +
( cd "$STAGE" && find . -mindepth 1 | LC_ALL=C sort |
    cpio -o -H newc --owner=0:0 --reproducible --quiet ) > "$SRC/$PACKAGE.cpio"
rm -rf "$WORK"
echo "ok: $SRC/$PACKAGE.cpio ($(du -h "$SRC/$PACKAGE.cpio" | cut -f1), $(find "$STAGE" -type f | wc -l) files)"
echo "to put it in the image: add it to TM_LINUXBASE_ARCHIVES (a ;-separated list) and run cmake"
