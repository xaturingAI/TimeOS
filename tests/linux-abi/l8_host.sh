#!/usr/bin/env bash
# Run the dynamic linking test (l8run.exe from build_l8.sh) on this real
# Linux machine, in a throwaway root made with bubblewrap, as bb_host.sh does
# for the busybox test. This is the reference for the same test on TimeOS.
#
# Usage: tests/linux-abi/l8_host.sh FOLDER   (the OUT folder of build_l8.sh)
# Needs: bwrap (bubblewrap) with unprivileged user namespaces.

set -euo pipefail
DIR="${1:?usage: l8_host.sh FOLDER}"
R="$(mktemp -d)"
trap 'rm -rf "$R"' EXIT

mkdir -p "$R/bin" "$R/etc" "$R/tmp" "$R/proc" "$R/dev" "$R/usr/bin" "$R/sbin" "$R/usr/sbin" "$R/lib" "$R/lib64"
printf 'root:x:0:0:root:/root:/bin/sh\n' > "$R/etc/passwd"
cp "$DIR/l8run.exe" "$R/tmp/l8run"
chmod 755 "$R/tmp/l8run"

bwrap --bind "$R" / --proc /proc --dev /dev --unshare-all --uid 0 --gid 0 \
      --hostname timeos --clearenv --chdir / /tmp/l8run
