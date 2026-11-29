# Recipe for LinuxBase/build.sh (see its header for SRC, WORK, STAGE).
# Installs the session packages into a copy of the minirootfs with Alpine's
# own apk, inside a user namespace (unshare, no root), runs their install
# scripts and triggers there (eudev's hardware database is built here, not
# at boot), and ships the result as the root the alpine command unpacks.
command -v unshare > /dev/null || { echo "alpine-session needs unshare (util-linux)" >&2; exit 2; }
ROOTFS="$WORK/root"
mkdir -p "$ROOTFS"
tar -xzf "$SRC/minirootfs.tar.gz" -C "$ROOTFS"
mkdir -p "$ROOTFS/var/cache/timeos-session"
cp "$SRC"/*.apk "$ROOTFS/var/cache/timeos-session/"
unshare --map-root-user --map-auto env PATH=/usr/sbin:/usr/bin:/sbin:/bin \
    chroot "$ROOTFS" /bin/sh -c \
    'apk add --no-network --repositories-file /dev/null --force-non-repository /var/cache/timeos-session/*.apk'
rm -r "$ROOTFS/var/cache/timeos-session"
mkdir -p "$STAGE/usr/share/timeos/alpine" "$STAGE/usr/sbin"
unshare --map-root-user --map-auto tar --numeric-owner -czf "$STAGE/usr/share/timeos/alpine/rootfs-session.tar.gz" -C "$ROOTFS" .
unshare --map-root-user --map-auto rm -r "$ROOTFS"
install -m 755 "$APP_DIR/tm-alpine-session.sh" "$STAGE/usr/sbin/tm-alpine-session"
cat > "$SRC/SOURCES.txt" <<'TXT'
Alpine Linux v3.24 minirootfs with eudev, dbus, seatd and their libraries
installed by apk, packages unchanged.
Sources: aports tag v3.24.4, https://gitlab.alpinelinux.org/alpine/aports
and the distfiles under https://dl-cdn.alpinelinux.org/alpine/v3.24/.
TXT
