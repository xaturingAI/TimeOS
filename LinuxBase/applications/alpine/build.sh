# Recipe for LinuxBase/build.sh (see its header for SRC, WORK, STAGE).
# No compiling: stage Alpine's two files and the alpine and apk commands.
mkdir -p "$STAGE/usr/share/timeos/alpine" "$STAGE/usr/bin"
cp "$SRC/minirootfs.tar.gz" "$SRC/apk-tools-static.apk" "$STAGE/usr/share/timeos/alpine/"
install -m 755 "$APP_DIR/alpine.sh" "$STAGE/usr/bin/alpine"
printf '#!/bin/sh\n# apk of the Alpine root at /alpine (see /usr/bin/alpine)\nexec /usr/bin/alpine /sbin/apk "$@"\n' > "$STAGE/usr/bin/apk"
chmod 755 "$STAGE/usr/bin/apk"
cat > "$SRC/SOURCES.txt" <<'TXT'
Alpine Linux 3.24.4 minirootfs and apk-tools-static 3.0.9-r0, unchanged.
Sources: aports tag v3.24.4, https://gitlab.alpinelinux.org/alpine/aports
and the distfiles under https://dl-cdn.alpinelinux.org/alpine/v3.24/.
TXT
