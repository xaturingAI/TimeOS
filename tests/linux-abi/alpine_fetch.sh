#!/usr/bin/env bash
# Download the two Alpine files used by alpine_test.sh into a folder and check
# their SHA-256 sums (Alpine 3.24.4 minirootfs, apk-tools-static 3.0.9-r0).
# Usage: tests/linux-abi/alpine_fetch.sh DIR
# Files already present with the right sum are not downloaded again.
set -euo pipefail
DIR="${1:?usage: alpine_fetch.sh DIR}"
mkdir -p "$DIR"
fetch() {   # name sha256 url
    if [ -f "$DIR/$1" ] && echo "$2  $DIR/$1" | sha256sum -c --status; then return 0; fi
    curl -fsSL -o "$DIR/$1.part" "$3"
    echo "$2  $DIR/$1.part" | sha256sum -c --status || { echo "checksum mismatch: $1" >&2; rm -f "$DIR/$1.part"; exit 1; }
    mv "$DIR/$1.part" "$DIR/$1"
}
fetch minirootfs.tar.gz cdaa38cb8de3537967ee5b6c9b6cd00cc962da2b018e6eea48696bb274923012 \
    https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/x86_64/alpine-minirootfs-3.24.4-x86_64.tar.gz
fetch apk-tools-static.apk 0a1a0682375f66a83b7b903f6e4638ccfe312547d50d336b5f2be9fc391281be \
    https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64/apk-tools-static-3.0.9-r0.apk
echo "Alpine files ready in $DIR"
