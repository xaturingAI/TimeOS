@echo off
rem Run by tests/alpine/run.sh: wait for DHCP, then run the test script
rem (test.sh, served by the host at 10.0.2.2:18080) with the image's busybox.
set DBG=%SystemRoot%\system32\dbgprint.exe
set D=%APPDRIVE%
"%DBG%" TMNET_BEGIN
ping -n 15 127.0.0.1 > nul
if exist %D%\ntkeys.exe start "" /b %D%\ntkeys.exe
if exist %D%\start.cmd call %D%\start.cmd
"%DBG%" TMNET_STEP alpine-test
%D%\busybox.exe sh -c "wget -q -O /tmp/test.sh http://10.0.2.2:18080/test.sh && sh /tmp/test.sh"
"%DBG%" TMNET_RC alpine-test %ERRORLEVEL%
"%DBG%" TMNET_DONE
