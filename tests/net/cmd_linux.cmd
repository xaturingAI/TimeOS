@echo off
rem Linux programs started from NT cmd: output, redirection, pipes into NT
rem programs, exit codes, input from NT. busybox.exe is the image's static
rem busybox copied onto the test CD (an ELF file; the loader picks the Linux
rem personality by the file's signature).
set DBG=%SystemRoot%\system32\dbgprint.exe
set D=%APPDRIVE%
set O=%TEMP%\lxout.txt
"%DBG%" TMNET_BEGIN
call :run "%D%\busybox.exe echo hello-from-linux"
call :run "%D%\busybox.exe ls /usr/bin/ls /bin/sh"
call :run "%D%\busybox.exe sh -c ""ls /usr/bin | wc -l"""
call :run "%D%\busybox.exe sh -c ""exit 7"""
"%DBG%" TMNET_STEP redirect-to-file
%D%\busybox.exe echo redirected > "%O%"
for /f "usebackq delims=" %%L in ("%O%") do "%DBG%" TMNET_OUT %%L
"%DBG%" TMNET_STEP pipe-into-nt-find
%D%\busybox.exe printf "alpha\nbeta\n" | find "beta" > "%O%" 2>&1
"%DBG%" TMNET_RC %ERRORLEVEL%
for /f "usebackq delims=" %%L in ("%O%") do "%DBG%" TMNET_OUT %%L
"%DBG%" TMNET_STEP nt-output-into-linux
echo from-nt-echo | %D%\busybox.exe tr a-z A-Z > "%O%" 2>&1
"%DBG%" TMNET_RC %ERRORLEVEL%
for /f "usebackq delims=" %%L in ("%O%") do "%DBG%" TMNET_OUT %%L
"%DBG%" TMNET_STEP linux-reads-nt-file
echo nt-file-line> %TEMP%\ntfile.txt
%D%\busybox.exe cat %TEMP%\ntfile.txt > "%O%" 2>&1
"%DBG%" TMNET_RC %ERRORLEVEL%
for /f "usebackq delims=" %%L in ("%O%") do "%DBG%" TMNET_OUT %%L
"%DBG%" TMNET_DONE
goto :eof

:run
"%DBG%" TMNET_STEP %~1
%~1 > "%O%" 2>&1
"%DBG%" TMNET_RC %ERRORLEVEL%
for /f "usebackq delims=" %%L in ("%O%") do "%DBG%" TMNET_OUT %%L
goto :eof
