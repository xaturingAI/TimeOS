#!/usr/bin/env bash
# Download a tiny Alpine 3.24 "main" mirror for tests/net/apk_net.sh into DIR:
# the signed APKINDEX.tar.gz and the tree, jq and oniguruma packages, laid out
# as DIR/alpine/v3.24/main/x86_64/. The index changes when Alpine updates
# packages, so it is not pinned here; apk itself checks the index signature
# (keys in the minirootfs) and every package's hash against the index.
# Package versions are taken from the index. Never committed (docs/THIRD_PARTY.md).
# Usage: tests/net/alpine_mirror_fetch.sh DIR
set -euo pipefail
DIR="${1:?usage: alpine_mirror_fetch.sh DIR}"
URL=https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64
D="$DIR/alpine/v3.24/main/x86_64"
mkdir -p "$D"
curl -fsSL -o "$D/APKINDEX.tar.gz" "$URL/APKINDEX.tar.gz"
INDEX="$(tar -xzOf "$D/APKINDEX.tar.gz" APKINDEX)"
for p in tree jq oniguruma; do
    v="$(awk -v p="$p" 'BEGIN { RS = ""; FS = "\n" } { n = ""; v = ""; for (i = 1; i <= NF; i++) { if ($i == "P:" p) n = p; if ($i ~ /^V:/) v = substr($i, 3) } if (n != "") print v }' <<< "$INDEX")"
    [ -n "$v" ] || { echo "package $p not in the index" >&2; exit 1; }
    [ -f "$D/$p-$v.apk" ] || curl -fsSL -o "$D/$p-$v.apk" "$URL/$p-$v.apk"
done
echo "Alpine mirror ready in $DIR"
