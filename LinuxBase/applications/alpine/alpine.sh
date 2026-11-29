#!/bin/sh
# alpine: the Alpine Linux 3.24.4 root at /alpine, with its package manager.
#   alpine              a shell inside Alpine (exit to leave)
#   alpine CMD ARGS...  run CMD inside Alpine, for example: alpine apk add htop
#   apk ARGS...         same as: alpine /sbin/apk ARGS...
# The first use unpacks the root from /usr/share/timeos/alpine. /dev, /proc,
# /sys and /tmp of TimeOS are bound into it, and /etc/resolv.conf is copied
# in, so apk can reach the Alpine mirror (HTTPS) and programs find devices.
R=${ALPINE_ROOT:-/alpine}
S=/usr/share/timeos/alpine

# The root with the session services (LinuxBase package alpine-session)
# when the image has it, else the plain minirootfs.
T="$S/minirootfs.tar.gz"
[ -f "$S/rootfs-session.tar.gz" ] && T="$S/rootfs-session.tar.gz"
if [ ! -f "$R/etc/alpine-release" ]; then
    echo "alpine: unpacking the Alpine root into $R (first use) ..." >&2
    mkdir -p "$R" && tar -xzf "$T" -C "$R" ||
        { echo "alpine: could not unpack $T" >&2; exit 1; }
fi

for d in dev proc sys tmp; do
    mkdir -p "$R/$d"
    if ! grep -q " $R/$d " /proc/mounts 2>/dev/null; then
        mount --bind "/$d" "$R/$d" 2>/dev/null ||
            echo "alpine: warning: could not bind /$d into $R" >&2
    fi
done
[ -f /etc/resolv.conf ] && cp /etc/resolv.conf "$R/etc/resolv.conf" 2>/dev/null

export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
if [ $# = 0 ]; then
    exec chroot "$R" /bin/sh -l
fi
exec chroot "$R" "$@"
