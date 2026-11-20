# Alpine apk over the network (docs/design/linux-net.md step 2): download the
# Alpine 3.24.4 minirootfs and apk.static over HTTP, then let apk use an HTTP
# repository (the real signed APKINDEX of Alpine 3.24 main plus tree, jq and
# oniguruma) served by tests/net/inet_run.sh on the host: apk update, apk add
# with a dependency, run the programs, apk del.
#
# Run by busybox "sh". Every check prints "APN ok <name>" or
# "APN FAIL <name> got=[...]"; the last line is "APN DONE pass=N fail=M".
# Environment:
#   BB     busybox to use (default /bin/busybox)
#   SRV    base URL of the files (default http://10.0.2.2:18080)
#   R      where to unpack Alpine (default /alpine-net)
# Reference on real Linux (as user-namespace root, from tests/net):
#   SRV=http://127.0.0.1:18080 R=/tmp/apn-root unshare -r busybox sh apk_net.sh

BB=${BB:-/bin/busybox}
SRV=${SRV:-http://10.0.2.2:18080}
R=${R:-/alpine-net}
W=${W:-/tmp/apn-work}
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "APN ok $1"; }
bad() { fail=$((fail + 1)); echo "APN FAIL $1 got=[$2]"; }

echo "APN BEGIN"
$BB rm -rf "$R" "$W"
$BB mkdir -p "$R" "$W/apkx"

$BB wget -q -O "$W/minirootfs.tar.gz" "$SRV/minirootfs.tar.gz" && ok wget-rootfs || bad wget-rootfs "$?"
$BB wget -q -O "$W/apk-tools-static.apk" "$SRV/apk-tools-static.apk" && ok wget-apk-tools || bad wget-apk-tools "$?"
sum=$($BB sha256sum "$W/minirootfs.tar.gz" | $BB cut -d' ' -f1)
[ "$sum" = cdaa38cb8de3537967ee5b6c9b6cd00cc962da2b018e6eea48696bb274923012 ] && ok rootfs-checksum || bad rootfs-checksum "$sum"
sum=$($BB sha256sum "$W/apk-tools-static.apk" | $BB cut -d' ' -f1)
[ "$sum" = 0a1a0682375f66a83b7b903f6e4638ccfe312547d50d336b5f2be9fc391281be ] && ok apk-tools-checksum || bad apk-tools-checksum "$sum"

$BB tar -xzf "$W/minirootfs.tar.gz" -C "$R" 2>/dev/null
$BB tar -xzf "$W/apk-tools-static.apk" -C "$W/apkx" 2>/dev/null
A="$W/apkx/sbin/apk.static"
[ -x "$A" ] && [ -f "$R/etc/alpine-release" ] && ok unpack || bad unpack "$($BB ls "$R" 2>&1 | $BB tr '\n' ' ')"

REPO="$SRV/alpine/v3.24/main"
echo "$REPO" > "$R/etc/apk/repositories"
got=$("$A" --root "$R" --no-cache update 2>&1)
rc=$?
case "$got" in *"OK: "*) [ $rc = 0 ] && ok apk-update || bad apk-update "rc=$rc $got" ;; *) bad apk-update "rc=$rc $got" ;; esac

got=$("$A" --root "$R" --no-cache add tree jq 2>&1)
rc=$?
[ $rc = 0 ] && ok apk-add || bad apk-add "rc=$rc $(echo "$got" | $BB tr '\n' ' ')"
case "$got" in *"oniguruma"*) ok apk-add-dependency ;; *) bad apk-add-dependency "$(echo "$got" | $BB tr '\n' ' ')" ;; esac

got=$("$A" --root "$R" --no-network info 2>/dev/null | $BB sort | $BB tr '\n' ' ')
case "$got" in *"jq "*"oniguruma "*"tree "*) ok apk-info ;; *) bad apk-info "$got" ;; esac

$BB mkdir -p "$R/srv/a/b"
$BB touch "$R/srv/a/b/c"
got=$($BB chroot "$R" /usr/bin/tree /srv 2>&1 | $BB tail -1)
[ "$got" = "3 directories, 1 file" ] && ok run-tree || bad run-tree "$got"
got=$(echo '{"a":[1,2,3]}' | $BB chroot "$R" /usr/bin/jq -c '.a|map(.*2)' 2>&1)
[ "$got" = "[2,4,6]" ] && ok run-jq || bad run-jq "$got"

got=$("$A" --root "$R" --no-cache del tree jq 2>&1)
rc=$?
# Alpine's busybox has a tree applet: the busybox trigger that runs after the
# removal links /usr/bin/tree to busybox again. The package's file must be gone.
[ $rc = 0 ] && { [ ! -e "$R/usr/bin/tree" ] || [ -L "$R/usr/bin/tree" ]; } && [ ! -e "$R/usr/bin/jq" ] &&
    [ ! -e "$R/usr/lib/libonig.so.5" ] && ok apk-del || bad apk-del "rc=$rc $($BB ls -l "$R/usr/bin/tree" 2>&1) $got"

echo "APN DONE pass=$pass fail=$fail"
[ $fail = 0 ]
