#!/usr/bin/env bash
# Reference run of alpine_test.sh on real Linux, as root of a user namespace
# (no real root needed): unshare -r -m, the given busybox, the given files.
# Usage: tests/linux-abi/alpine_host.sh BUSYBOX FILES_DIR
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BB="$(realpath "${1:?usage: alpine_host.sh BUSYBOX FILES_DIR}")"
FILES="$(realpath "${2:?usage: alpine_host.sh BUSYBOX FILES_DIR}")"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
unshare -r -m env BB="$BB" ALP_FILES="$FILES" ALP_ROOT="$WORK/root" ALP_WORK="$WORK/work" \
    "$BB" sh "$HERE/alpine_test.sh"
