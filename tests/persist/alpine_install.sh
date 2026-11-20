#!/bin/sh
# Persistent root test, boot 1 with --alpine (tests/persist/run.sh): unpack
# the Alpine minirootfs to /alpine and install a package into it with Alpine's
# apk, and keep both (unlike tests/linux-abi/alpine_test.sh, which removes
# them). Later boots check that apk still lists the package.
# Run by alprun.exe (tests/linux-abi/alpine_run.c), which writes the two
# Alpine files to $ALP_FILES first.
BB=${BB:-/bin/busybox}
F=${ALP_FILES:-/tmp/alpine-files}
R=/alpine
W=/tmp/alpine-work
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALP ok $1"; }
bad() { fail=$((fail + 1)); echo "ALP FAIL $1 got=[$2]"; }

$BB rm -rf "$R" "$W"
$BB mkdir -p "$R" "$W/apkx"
$BB tar -xzf "$F/minirootfs.tar.gz" -C "$R" 2>"$W/tar.err"
got=$($BB cat "$R/etc/alpine-release" 2>&1)
[ "$got" = 3.24.4 ] && ok unpack-rootfs || bad unpack-rootfs "$got $($BB head -c 200 "$W/tar.err")"
$BB tar -xzf "$F/apk-tools-static.apk" -C "$W/apkx" 2>/dev/null
A="$W/apkx/sbin/apk.static"
"$A" --root "$R" --no-network --no-cache --force-non-repository add "$F/apk-tools-static.apk" >"$W/add.out" 2>&1
rc=$?
[ $rc = 0 ] && ok apk-add || bad apk-add "rc=$rc $($BB tr '\n' ' ' <"$W/add.out")"
got=$("$R/sbin/apk.static" --root "$R" --no-network --no-cache info -e apk-tools-static 2>&1)
[ "$got" = apk-tools-static ] && ok apk-database || bad apk-database "$got"
$BB sync
echo "ALP DONE pass=$pass fail=$fail"
[ $fail = 0 ]
