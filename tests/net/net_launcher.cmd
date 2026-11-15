@echo off
rem Networking step 0 (docs/design/linux-net.md): does the NT side have a
rem working network in QEMU? Every output line goes to the serial log.
set DBG=%SystemRoot%\system32\dbgprint.exe
set O=%TEMP%\netprobe.txt
"%DBG%" TMNET_BEGIN
"%DBG%" TMNET_STEP wait-for-dhcp
ping -n 15 127.0.0.1 > nul
call :run "ipconfig /all"
call :run "ping -n 3 10.0.2.2"
call :run "ping -n 3 127.0.0.1"
call :run "nslookup example.com 10.0.2.3"
call :run "netstat -an"
call :run "route print"
"%DBG%" TMNET_DONE
goto :eof

:run
"%DBG%" TMNET_STEP %~1
%~1 > "%O%" 2>&1
"%DBG%" TMNET_RC %ERRORLEVEL%
for /f "usebackq delims=" %%L in ("%O%") do "%DBG%" TMNET_OUT %%L
goto :eof
