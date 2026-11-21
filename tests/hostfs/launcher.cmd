@echo off
rem NT drives in the Linux tree (tests/hostfs/run.sh), then the terminal's
rem default shell started in this folder (a drive: /mnt/<letter>).
set DBG=%SystemRoot%\system32\dbgprint.exe
set BB=%SystemRoot%\TimeOS\linux\rootbin\busybox
set D=%APPDRIVE%
"%DBG%" TMTEST_BEGIN
"%DBG%" TMTEST_CASE hostfs
"%BB%" sh -c "for m in /mnt/*; do [ -f $m/hostfs_test.sh ] && exec /bin/sh $m/hostfs_test.sh; done; echo HFS FAIL no-script; exit 1"
"%DBG%" TMTEST_RC hostfs %ERRORLEVEL%
"%DBG%" TMTEST_CASE termshell
%SystemRoot%\system32\tmterm.exe --script %D%\term_script.txt
"%DBG%" TMTEST_RC termshell %ERRORLEVEL%
"%DBG%" TMTEST_DONE
%SystemRoot%\system32\shutdown.exe -s -f -t 0
