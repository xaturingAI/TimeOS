@echo off
set DBG=%SystemRoot%\system32\dbgprint.exe
set D=%APPDRIVE%
set N=0

"%DBG%" TMINIT_TEST_BEGIN

rem Dinit is started by the kernel; give it up to 30 seconds to open its socket.
:wait
%D%\dinitctl.exe -s list >NUL 2>&1
if not errorlevel 1 goto ready
set /a N=N+1
if %N% GEQ 30 goto ready
ping -n 2 127.0.0.1 >NUL
goto wait

:ready
"%DBG%" TMINIT_CASE dinitctl list
%D%\dinitctl.exe -s list
"%DBG%" TMINIT_RC dinitctl-list %ERRORLEVEL%
"%DBG%" TMINIT_CASE dinitctl status boot
%D%\dinitctl.exe -s status boot
"%DBG%" TMINIT_RC dinitctl-status %ERRORLEVEL%
"%DBG%" TMINIT_TEST_DONE
