#!/usr/bin/env bash
# Download a LinuxBase package and check every file against its pinned sha256.
#
# Usage: LinuxBase/fetch.sh PACKAGE [DESTINATION]
#   PACKAGE      a folder name under LinuxBase/applications (for example busybox)
#   DESTINATION  where to put the files; default output-Clang-amd64-debug/linuxbase
# The files land in DESTINATION/PACKAGE-VERSION/. Files already there with the
# right checksum are not downloaded again. A wrong checksum is an error and
# the file is deleted.
#
# Nothing downloaded here is committed: output-* is ignored by git.

set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
PACKAGE="${1:?usage: LinuxBase/fetch.sh PACKAGE [DESTINATION]}"
DEST="${2:-$ROOT/output-Clang-amd64-debug/linuxbase}"
CONF="$HERE/applications/$PACKAGE/package.conf"

[ -f "$CONF" ] || { echo "no package '$PACKAGE' ($CONF)" >&2; exit 2; }
command -v sha256sum >/dev/null || { echo "sha256sum is needed" >&2; exit 2; }
if command -v curl >/dev/null; then GET=(curl -sSfL -o)
elif command -v wget >/dev/null; then GET=(wget -q -O)
else echo "curl or wget is needed" >&2; exit 2; fi

NAME="" VERSION="" BINARY=""
while read -r KEY A B C D; do
    case "$KEY" in
        NAME) NAME="$A" ;;
        VERSION) VERSION="$A" ;;
    esac
done < "$CONF"
[ -n "$NAME" ] && [ -n "$VERSION" ] || { echo "$CONF: NAME and VERSION are needed" >&2; exit 2; }
OUT="$DEST/$NAME-$VERSION"
mkdir -p "$OUT"

while read -r KEY ROLE FILE SUM URL; do
    [ "$KEY" = FILE ] || continue
    TARGET="$OUT/$FILE"
    if [ -f "$TARGET" ] && [ "$(sha256sum "$TARGET" | cut -d' ' -f1)" = "$SUM" ]; then
        echo "have   $FILE"
    else
        echo "fetch  $FILE"
        "${GET[@]}" "$TARGET.part" "$URL"
        GOT="$(sha256sum "$TARGET.part" | cut -d' ' -f1)"
        if [ "$GOT" != "$SUM" ]; then
            rm -f "$TARGET.part"
            echo "checksum mismatch for $FILE: got $GOT, want $SUM" >&2
            exit 1
        fi
        mv "$TARGET.part" "$TARGET"
    fi
    [ "$ROLE" = binary ] && { chmod 755 "$TARGET"; BINARY="$TARGET"; }
done < "$CONF"

echo "ok: $OUT"
if [ "$PACKAGE" = busybox ] && [ -n "$BINARY" ]; then
    echo "to build it into the image:  cmake -DTM_BUSYBOX_BINARY=$BINARY <build folder>"
fi
