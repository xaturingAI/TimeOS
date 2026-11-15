#!/usr/bin/env bash
# Reference run of tests/linux-abi/pkg_test.sh on real Linux: a bubblewrap
# root made of the same LinuxBase package archives TimeOS unpacks at boot.
# Usage: tests/linux-abi/pkg_host.sh ARCHIVE.cpio...
# Needs: bwrap (bubblewrap) with unprivileged user namespaces, cpio.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
R="$(mktemp -d)"
trap 'rm -rf "$R"' EXIT
mkdir -p "$R/tmp" "$R/dev" "$R/proc"
for a in "$@"; do (cd "$R" && cpio -idm --quiet < "$a"); done
cp "$HERE/pkg_test.sh" "$R/pkg_test.sh"
bwrap --bind "$R" / --proc /proc --dev /dev --unshare-all --uid 0 --gid 0 \
    --setenv PATH /usr/bin:/bin --setenv HOME / /usr/bin/bash /pkg_test.sh
