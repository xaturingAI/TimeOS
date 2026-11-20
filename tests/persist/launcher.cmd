@echo off
rem Persistent root test (tests/persist/run.sh): one phase per boot, then a
rem real NT shutdown, so the store's shutdown save runs too.
set DBG=%SystemRoot%\system32\dbgprint.exe
set BB=%SystemRoot%\TimeOS\linux\rootbin\busybox
set D=%APPDRIVE%
"%DBG%" TMTEST_BEGIN
"%DBG%" TMTEST_CASE persist
%D%\persist.exe
"%DBG%" TMTEST_RC persist %ERRORLEVEL%
rem With --alpine: the first boot installs Alpine and a package with apk
rem (tests/linux-abi/alpine_test.sh); later boots check apk still knows it.
if not exist %D%\alprun.exe goto done
"%BB%" sh -c "test -x /alpine/sbin/apk.static"
if errorlevel 1 goto install
"%DBG%" TMTEST_CASE alpine-check
"%BB%" sh -c "A=/alpine/sbin/apk.static; echo ALPK info=$($A --root /alpine --no-network --no-cache info -e apk-tools-static 2>&1) count=$($A --root /alpine --no-network --no-cache info 2>/dev/null | /bin/busybox wc -l) chroot=$(/bin/busybox chroot /alpine /bin/sh -c '. /etc/os-release; echo $ID-$VERSION_ID' 2>&1)"
"%DBG%" TMTEST_RC alpine-check %ERRORLEVEL%
goto done
:install
"%DBG%" TMTEST_CASE alprun
%D%\alprun.exe
"%DBG%" TMTEST_RC alprun %ERRORLEVEL%
"%BB%" sync
:done
"%DBG%" TMTEST_DONE
%SystemRoot%\system32\shutdown.exe -s -f -t 0
