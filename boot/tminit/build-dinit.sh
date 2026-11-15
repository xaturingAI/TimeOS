#!/bin/sh
# Build Dinit for the TimeOS Linux personality.
#
# Usage: build-dinit.sh <dinit source dir> <mconfig file> <work dir> <output dir>
#
# Dinit's own Makefiles build inside the source tree, so the sources are
# copied to <work dir> first and the checkout stays clean. The result is a set
# of static x86-64 Linux ELF programs in <output dir>:
#   dinit dinitctl dinit-check dinit-monitor shutdown
# plus the TimeOS helper built from tm-ntsession.c next to this script:
#   tm-ntsession
#
# Needs a Linux host with GNU make, a C++11 compiler with static libstdc++
# and libc, and a C compiler. Set TM_HOST_CXX and TM_HOST_CC to pick the
# compilers (default: g++ and gcc).

set -eu

[ $# -eq 4 ] || { echo "usage: $0 <dinit source dir> <mconfig file> <work dir> <output dir>" >&2; exit 2; }

SRC=$1
MCONFIG=$2
WORK=$3
OUT=$4
HOST_CXX=${TM_HOST_CXX:-g++}
HOST_CC=${TM_HOST_CC:-gcc}
HERE=$(cd "$(dirname "$0")" && pwd)

[ -f "$SRC/src/dinit.cc" ] ||
	{ echo "build-dinit.sh: no Dinit sources in $SRC (run: scripts/feeds update dinit)" >&2; exit 1; }
[ -f "$MCONFIG" ] || { echo "build-dinit.sh: $MCONFIG not found" >&2; exit 1; }
[ "$(uname -s)" = "Linux" ] ||
	{ echo "build-dinit.sh: Dinit must be built on a Linux host; set TM_DINIT_PREBUILT_DIR instead" >&2; exit 1; }
[ "$(uname -m)" = "x86_64" ] ||
	{ echo "build-dinit.sh: only x86_64 hosts are supported (no cross build yet)" >&2; exit 1; }
command -v "$HOST_CXX" >/dev/null 2>&1 ||
	{ echo "build-dinit.sh: host compiler '$HOST_CXX' not found" >&2; exit 1; }

command -v "$HOST_CC" >/dev/null 2>&1 ||
	{ echo "build-dinit.sh: host C compiler '$HOST_CC' not found" >&2; exit 1; }

echo "TimeOS: building Dinit (static Linux x86-64) with $HOST_CXX"

rm -rf "$WORK"
mkdir -p "$WORK" "$OUT"
# Copy everything except the nested git metadata and old build products.
(cd "$SRC" && tar -cf - --exclude=.git --exclude='*.o' --exclude='*.d' --exclude=mconfig .) |
	(cd "$WORK" && tar -xf -)
cp "$MCONFIG" "$WORK/mconfig"

# The cross toolchain environment of the main build must not leak in.
run_make() {
	env -u CC -u CXX -u CFLAGS -u CXXFLAGS -u CPPFLAGS -u LDFLAGS -u MAKEFLAGS -u MFLAGS \
		make -C "$WORK/$1" CXX="$HOST_CXX" CXX_FOR_BUILD="$HOST_CXX" all
}
run_make build
run_make src

for PROG in dinit dinitctl dinit-check dinit-monitor shutdown; do
	[ -f "$WORK/src/$PROG" ] || { echo "build-dinit.sh: $PROG was not built" >&2; exit 1; }
	cp "$WORK/src/$PROG" "$OUT/$PROG"
done

# tm-ntsession uses no C library: it only makes Linux system calls.
env -u CC -u CFLAGS -u CPPFLAGS -u LDFLAGS \
	"$HOST_CC" -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin \
	-Os -Wall -Wextra -Werror -o "$OUT/tm-ntsession" "$HERE/tm-ntsession.c"

# The personality has no dynamic loader yet: refuse a dynamic binary early.
if command -v readelf >/dev/null 2>&1; then
	for PROG in dinit tm-ntsession; do
		if readelf -l "$OUT/$PROG" | grep -q 'INTERP'; then
			echo "build-dinit.sh: $PROG is dynamically linked; TimeOS needs a static binary" >&2
			exit 1
		fi
	done
fi

echo "TimeOS: Dinit built in $OUT"
