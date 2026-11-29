# Windows programs run from Linux (docs/design/linux-pe-exec.md) and the NT
# services under Dinit (docs/design/dinit-init.md stage 3), from the busybox
# shell of the launcher.
# Run by tests/alpine/run.sh --script nt-services.sh --uefi, with
# TM_ALPINE_START='start "" taskmgr.exe /services' for the Task Manager
# screendump (taskmgr-services: the Services tab lists the Dinit services).
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
one() { tr '\n' ' ' | head -c 900; }
NT=/System/NT/system32
echo "ALM BEGIN"
[ -x $NT/cmd.exe ] && ok system-nt-link || bad system-nt-link "$(ls -la /System 2>&1 | one)"
got=$($NT/cmd.exe /c echo hello from cmd 2>&1); rc=$?
case "$got" in *"hello from cmd"*) [ $rc = 0 ] && ok cmd-echo || bad cmd-echo "rc=$rc $got" ;; *) bad cmd-echo "rc=$rc $(echo "$got" | one)" ;; esac
$NT/cmd.exe /c exit 3; rc=$?
[ $rc = 3 ] && ok exit-code || bad exit-code "$rc"
got=$($NT/cmd.exe /c "echo to-stderr 1>&2" 2>&1 >/dev/null)
case "$got" in *to-stderr*) ok stderr ;; *) bad stderr "$(echo "$got" | one)" ;; esac
$NT/ping.exe -n 60 127.0.0.1 > /tmp/ping.out 2>&1 &
pp=$!
sleep 3
kill $pp
sleep 3
kill -0 $pp 2>/dev/null && bad sigterm-ends "still there" || ok sigterm-ends
cp $NT/cmd.exe /tmp/cmd-copy.exe
/tmp/cmd-copy.exe /c echo x > /tmp/copy.out 2>&1; rc=$?
[ $rc != 0 ] && ok not-on-nt-drive-refused || bad not-on-nt-drive-refused "rc=$rc $(one < /tmp/copy.out)"
got=$($NT/tm-ntsvc.exe status EventLog 2>&1); rc=$?
case "$got" in *EventLog*running*) ok tm-ntsvc-status ;; *) bad tm-ntsvc-status "rc=$rc $(echo "$got" | one)" ;; esac
i=0
while [ $i -lt 180 ] && ! dinitctl status nt-services 2>/dev/null | grep -q STARTED; do sleep 1; i=$((i + 1)); done
case "$(dinitctl status nt-services 2>&1)" in *STARTED*) ok dinit-nt-services ;; *) bad dinit-nt-services "$(dinitctl status nt-services 2>&1 | one) $(one < /tmp/nt-services.log)" ;; esac
sleep 5
sed 's/^/ALM log nt-services.log /' /tmp/nt-services.log
got=$(dinitctl list 2>&1)
echo "$got" | sed 's/^/ALM log dinit /'
n=$(echo "$got" | grep -c 'nt-svc@')
[ "$n" -ge 3 ] && ok dinit-lists-nt-services || bad dinit-lists-nt-services "$n $(one < /tmp/nt-svc.log)"
case "$(dinitctl status nt-svc@EventLog 2>&1)" in *STARTED*) ok nt-svc-eventlog-started ;; *) bad nt-svc-eventlog-started "$(dinitctl status nt-svc@EventLog 2>&1 | one)" ;; esac
got=$(tmctl services 2>&1)
echo "$got" | sed 's/^/ALM log tmctl /'
case "$got" in *"[NT   ] nt-svc@"*"[Linux]"*|*"[Linux]"*"[NT   ] nt-svc@"*) ok tmctl-tags ;; *) bad tmctl-tags "$(echo "$got" | one)" ;; esac
got=$(tmctl services --all 2>&1)
case "$got" in *"[NT-driver]"*) ok tmctl-all-drivers ;; *) bad tmctl-all-drivers "$(echo "$got" | tail -5 | one)" ;; esac
got=$(tmctl services --tsv 2>&1 | head -3)
case "$got" in *"$(printf '\t')"*) ok tmctl-tsv ;; *) bad tmctl-tsv "$(echo "$got" | one)" ;; esac
got=$($NT/cmd.exe /c '%SystemRoot%\TimeOS\linux\rootbin\busybox' echo nt-pipe-ok '|' '%SystemRoot%\system32\sort.exe' 2>&1)
case "$got" in *nt-pipe-ok*) ok linux-writes-nt-pipe ;; *) bad linux-writes-nt-pipe "$(echo "$got" | one)" ;; esac
got=$($NT/cmd.exe /c echo from-nt '|' '%SystemRoot%\TimeOS\linux\rootbin\busybox' tr a-z A-Z 2>&1)
case "$got" in *FROM-NT*) ok linux-reads-nt-pipe ;; *) bad linux-reads-nt-pipe "$(echo "$got" | one)" ;; esac
sleep 5
echo "ALM SHOT taskmgr-services"
sleep 3
echo "ALM DONE pass=$pass fail=$fail"
