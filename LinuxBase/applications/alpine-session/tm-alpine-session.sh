#!/bin/sh
# tm-alpine-session: the Wayland session services of the Alpine root, for the
# Dinit services in boot/tminit/dinit.d.
#   tm-alpine-session install       unpack the Alpine root (the alpine command
#                                   does it on first use; with this package it
#                                   is the root with eudev, dbus and seatd
#                                   installed) and prepare /run
#   tm-alpine-session udevd         run udevd (in the foreground)
#   tm-alpine-session udev-trigger  wait for udevd, announce all devices, settle
#   tm-alpine-session dbus          run the D-Bus system bus (foreground)
#   tm-alpine-session seatd         run seatd for group "seat" (foreground)
R=${ALPINE_ROOT:-/alpine}
case "$1" in
    install)
        /usr/bin/alpine true || exit 1
        [ -x "$R/usr/bin/seatd" ] && [ -x "$R/sbin/udevd" ] && [ -x "$R/usr/bin/dbus-daemon" ] ||
            { echo "tm-alpine-session: the Alpine root has no session packages" >&2; exit 1; }
        exec /usr/bin/alpine sh -c 'mkdir -p /run/dbus /run/udev; dbus-uuidgen --ensure'
        ;;
    udevd)
        exec /usr/bin/alpine /sbin/udevd --resolve-names=never
        ;;
    udev-trigger)
        exec /usr/bin/alpine sh -c 'i=0; while [ ! -S /run/udev/control ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
            udevadm trigger --action=add && udevadm settle --timeout=30'
        ;;
    dbus)
        exec /usr/bin/alpine dbus-daemon --system --nofork --nopidfile
        ;;
    seatd)
        exec /usr/bin/alpine seatd -g seat -l info
        ;;
    *)
        echo "usage: tm-alpine-session install|udevd|udev-trigger|dbus|seatd" >&2
        exit 2
        ;;
esac
