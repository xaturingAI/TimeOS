#!/usr/bin/env bash
# Run tests/linux-abi/bb_test.sh on this (real Linux) machine with the given
# static busybox, inside a throwaway root made with bubblewrap. This is the
# reference for the same script on TimeOS: every check must pass here.
#
# Usage: tests/linux-abi/bb_host.sh /path/to/static/busybox [/path/to/static/sctrace]
# With sctrace (built from sctrace.c) the system calls made are listed on
# stderr as "SC ..." and "SCARG ..." lines.
# Needs: bwrap (bubblewrap) with unprivileged user namespaces.

set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BB="${1:?usage: bb_host.sh /path/to/static/busybox [sctrace]}"
TRACE="${2:-}"
R="$(mktemp -d)"
trap 'rm -rf "$R"' EXIT

mkdir -p "$R/bin" "$R/etc" "$R/tmp" "$R/proc" "$R/dev" "$R/usr/bin" "$R/sbin" "$R/usr/sbin"
cp "$BB" "$R/bin/busybox"
chmod 755 "$R/bin/busybox"
printf 'root:x:0:0:root:/root:/bin/sh\n' > "$R/etc/passwd"
cp "$HERE/bb_test.sh" "$R/tmp/bb_test.sh"
RUN="exec /bin/busybox sh /tmp/bb_test.sh"
if [ -n "$TRACE" ]; then
    cp "$TRACE" "$R/tmp/sctrace"
    RUN="exec /tmp/sctrace /bin/busybox sh /tmp/bb_test.sh"
fi

bwrap --bind "$R" / --proc /proc --dev /dev --unshare-all --uid 0 --gid 0 \
      --hostname timeos --clearenv --chdir / \
      /bin/busybox sh -c "/bin/busybox --install /bin && $RUN"
