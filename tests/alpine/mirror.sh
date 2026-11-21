# The image's alpine and apk commands (LinuxBase/applications/alpine) against
# the real Alpine 3.24 mirror over HTTPS: unpack on first use, apk update,
# apk add htop, run it inside the root, apk del. Needs internet on the host.
# Every check prints "ALM ok <name>" or "ALM FAIL <name> got=[...]"; the last
# line is "ALM DONE pass=N fail=M". Run by tests/alpine/run.sh.
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
echo "ALM BEGIN"
got=$(alpine cat /etc/alpine-release 2>/dev/null)
[ "$got" = 3.24.4 ] && ok first-use-unpack || bad first-use-unpack "$got"
got=$(alpine cat /etc/apk/repositories 2>&1 | head -1)
case "$got" in https://*) ok https-repository ;; *) bad https-repository "$got" ;; esac
got=$(apk update 2>&1); rc=$?
[ $rc = 0 ] && ok apk-update-https || bad apk-update-https "rc=$rc $(echo "$got" | tr '\n' ' ' | head -c 400)"
got=$(apk add htop 2>&1); rc=$?
[ $rc = 0 ] && ok apk-add-htop || bad apk-add-htop "rc=$rc $(echo "$got" | tr '\n' ' ' | head -c 400)"
got=$(alpine htop --version 2>&1 | head -1)
case "$got" in htop*) ok run-htop ;; *) bad run-htop "$got" ;; esac
got=$(apk info 2>/dev/null | grep -c '^htop$')
[ "$got" = 1 ] && ok apk-info || bad apk-info "$got"
got=$(apk del htop 2>&1); rc=$?
[ $rc = 0 ] && [ ! -e /alpine/usr/bin/htop ] && ok apk-del || bad apk-del "rc=$rc $(echo "$got" | tr '\n' ' ' | head -c 300)"
echo "ALM DONE pass=$pass fail=$fail"
