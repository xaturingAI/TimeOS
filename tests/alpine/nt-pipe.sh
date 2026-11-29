# NT handles as a Linux program's standard descriptors (cmd.exe pipes).
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
one() { tr '\n' ' ' | head -c 900; }
NT=/System/NT/system32
echo "ALM BEGIN"
got=$($NT/cmd.exe /c '%SystemRoot%\TimeOS\linux\rootbin\busybox' echo nt-pipe-ok '|' '%SystemRoot%\system32\sort.exe' 2>&1)
case "$got" in *nt-pipe-ok*) ok linux-writes-nt-pipe ;; *) bad linux-writes-nt-pipe "$(echo "$got" | one)" ;; esac
got=$($NT/cmd.exe /c echo from-nt '|' '%SystemRoot%\TimeOS\linux\rootbin\busybox' tr a-z A-Z 2>&1)
case "$got" in *FROM-NT*) ok linux-reads-nt-pipe ;; *) bad linux-reads-nt-pipe "$(echo "$got" | one)" ;; esac
got=$($NT/cmd.exe /c '%SystemRoot%\TimeOS\linux\rootbin\busybox' echo to-a-file '>' '%SystemRoot%\tm-out.txt' '&' type '%SystemRoot%\tm-out.txt' 2>&1)
case "$got" in *to-a-file*) ok linux-writes-nt-file ;; *) bad linux-writes-nt-file "$(echo "$got" | one)" ;; esac
echo "ALM DONE pass=$pass fail=$fail"
