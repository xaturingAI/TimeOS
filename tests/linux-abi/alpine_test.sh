# Alpine package manager test for the TimeOS Linux personality (ladder L6/L7).
#
# Unpacks the Alpine 3.24.4 minirootfs, then drives Alpine's apk (apk-tools
# 3.0.9, apk.static from the apk-tools-static package) on it with no network:
# list packages, verify a package signature, install a local package (its
# scripts run in a chroot with /proc and /dev bound in), check the files,
# run Alpine's own dynamically linked busybox and apk inside the root, and
# remove the package again.
#
# Run by busybox "sh". Every check prints "ALP ok <name>" or
# "ALP FAIL <name> got=[...]"; the last line is "ALP DONE pass=N fail=M".
# Needs (environment):
#   BB         busybox to use for the tools (default /bin/busybox)
#   ALP_FILES  folder with minirootfs.tar.gz and apk-tools-static.apk
#   ALP_ROOT   where to unpack Alpine (default /alpine)
#   ALP_WORK   scratch folder (default /tmp/alpine-work)
# Reference: tests/linux-abi/alpine_host.sh runs this on real Linux.

BB=${BB:-/bin/busybox}
F=${ALP_FILES:-/tmp/alpine-files}
R=${ALP_ROOT:-/alpine}
W=${ALP_WORK:-/tmp/alpine-work}
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALP ok $1"; }
bad() { fail=$((fail + 1)); echo "ALP FAIL $1 got=[$2]"; }

echo "ALP BEGIN"
$BB rm -rf "$R" "$W"
$BB mkdir -p "$R" "$W/apkx" || { echo "ALP FAIL setup"; echo "ALP DONE pass=0 fail=1"; exit 1; }

sum=$($BB sha256sum "$F/minirootfs.tar.gz" | $BB cut -d' ' -f1)
[ "$sum" = cdaa38cb8de3537967ee5b6c9b6cd00cc962da2b018e6eea48696bb274923012 ] && ok rootfs-checksum || bad rootfs-checksum "$sum"
sum=$($BB sha256sum "$F/apk-tools-static.apk" | $BB cut -d' ' -f1)
[ "$sum" = 0a1a0682375f66a83b7b903f6e4638ccfe312547d50d336b5f2be9fc391281be ] && ok package-checksum || bad package-checksum "$sum"

$BB tar -xzf "$F/minirootfs.tar.gz" -C "$R" 2>"$W/tar.err"
got=$($BB cat "$R/etc/alpine-release" 2>&1)
[ "$got" = 3.24.4 ] && ok unpack-rootfs || bad unpack-rootfs "$got $($BB head -c 200 "$W/tar.err")"
[ -L "$R/bin/sh" ] && [ -x "$R/bin/busybox" ] && ok rootfs-links || bad rootfs-links "$($BB ls -l "$R/bin/sh" 2>&1)"

$BB tar -xzf "$F/apk-tools-static.apk" -C "$W/apkx" 2>/dev/null
A="$W/apkx/sbin/apk.static"
[ -x "$A" ] && ok extract-apk-static || bad extract-apk-static "$($BB ls -la "$W/apkx" 2>&1 | $BB head -5)"

got=$("$A" --root "$R" --no-network --no-cache info 2>"$W/info.err" | $BB sort | $BB tr '\n' ' ')
case "$got" in *"alpine-baselayout "*"busybox "*"musl "*) ok apk-info ;; *) bad apk-info "$got $($BB head -c 300 "$W/info.err")" ;; esac
n=$(echo "$got" | $BB wc -w)
[ "$n" = 16 ] && ok apk-info-count || bad apk-info-count "$n"

got=$("$A" --root "$R" --no-network --keys-dir "$R/etc/apk/keys" verify "$F/apk-tools-static.apk" 2>&1)
case "$got" in *OK*) ok apk-verify-signature ;; *) bad apk-verify-signature "$got" ;; esac

"$A" --root "$R" --no-network --no-cache --force-non-repository add "$F/apk-tools-static.apk" >"$W/add.out" 2>&1
rc=$?
got=$($BB tr '\n' ' ' <"$W/add.out")
[ $rc = 0 ] && ok apk-add || bad apk-add "rc=$rc $got"
case "$got" in *"Executing busybox"*) ok apk-add-ran-trigger ;; *) bad apk-add-ran-trigger "$got" ;; esac
case "$got" in *"OK: "*"17 packages"*) ok apk-add-summary ;; *) bad apk-add-summary "$got" ;; esac
[ -x "$R/sbin/apk.static" ] && $BB cmp -s "$R/sbin/apk.static" "$A" && ok installed-file || bad installed-file "$($BB ls -l "$R/sbin/apk.static" 2>&1)"
got=$("$A" --root "$R" --no-network --no-cache info -e apk-tools-static 2>&1)
[ "$got" = apk-tools-static ] && ok apk-database || bad apk-database "$got"

got=$($BB chroot "$R" /bin/busybox echo inside 2>&1)
[ "$got" = inside ] && ok chroot-alpine-busybox || bad chroot-alpine-busybox "$got"
got=$($BB chroot "$R" /bin/sh -c '. /etc/os-release; echo $ID $VERSION_ID' 2>&1)
[ "$got" = "alpine 3.24.4" ] && ok chroot-alpine-shell || bad chroot-alpine-shell "$got"
got=$($BB chroot "$R" /sbin/apk --no-network --no-cache info 2>/dev/null | $BB wc -l)
[ "$got" = 17 ] && ok alpine-dynamic-apk || bad alpine-dynamic-apk "$got $($BB chroot "$R" /sbin/apk --no-network info 2>&1 | $BB head -c 300)"
got=$($BB chroot "$R" /sbin/apk.static --no-network --no-cache info -e musl 2>&1)
[ "$got" = musl ] && ok chroot-installed-apk-static || bad chroot-installed-apk-static "$got"

"$A" --root "$R" --no-network --no-cache del apk-tools-static >"$W/del.out" 2>&1
rc=$?
[ $rc = 0 ] && [ ! -e "$R/sbin/apk.static" ] && ok apk-del || bad apk-del "rc=$rc $($BB tr '\n' ' ' <"$W/del.out")"
got=$("$A" --root "$R" --no-network --no-cache info 2>/dev/null | $BB wc -l)
[ "$got" = 16 ] && ok apk-del-database || bad apk-del-database "$got"

$BB rm -rf "$R" "$W"
echo "ALP DONE pass=$pass fail=$fail"
[ $fail = 0 ]
