@echo off
rem Run by tests/alpine/run.sh: wait for DHCP, then run mirror.sh (served by
rem the host at 10.0.2.2:18080) with the image's busybox.
set DBG=%SystemRoot%\system32\dbgprint.exe
set D=%APPDRIVE%
"%DBG%" TMNET_BEGIN
ping -n 15 127.0.0.1 > nul
"%DBG%" TMNET_STEP alpine-mirror
%D%\busybox.exe sh -c "wget -q -O /tmp/mirror.sh http://10.0.2.2:18080/mirror.sh && sh /tmp/mirror.sh"
"%DBG%" TMNET_RC alpine-mirror %ERRORLEVEL%
"%DBG%" TMNET_DONE
