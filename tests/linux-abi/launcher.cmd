@echo off
set DBG=%SystemRoot%\system32\dbgprint.exe
set D=%APPDRIVE%

"%DBG%" TMTEST_BEGIN
"%DBG%" TMTEST_CASE l0
%D%\l0.exe one "two words"
"%DBG%" TMTEST_RC l0 %ERRORLEVEL%

"%DBG%" TMTEST_CASE l2fork
%D%\l2fork.exe
"%DBG%" TMTEST_RC l2fork %ERRORLEVEL%

"%DBG%" TMTEST_CASE l3exec
%D%\l3exec.exe
"%DBG%" TMTEST_RC l3exec %ERRORLEVEL%

"%DBG%" TMTEST_CASE l4signal
%D%\l4signal.exe
"%DBG%" TMTEST_RC l4signal %ERRORLEVEL%

rem Threads: raw clone and futex, then glibc's pthread on top of them
"%DBG%" TMTEST_CASE l5threads
%D%\l5threads.exe
"%DBG%" TMTEST_RC l5threads %ERRORLEVEL%

"%DBG%" TMTEST_CASE l5pthread
%D%\l5pthread.exe
"%DBG%" TMTEST_RC l5pthread %ERRORLEVEL%

if not exist %D%\busybox.exe goto bbrun
for %%C in (
    "echo hello from busybox"
    "uname -a"
    "pwd"
    "ls /"
    "ls -l /System"
    "cat /etc/os-release"
    "grep ID /etc/os-release"
    "sed s/ID/XX/ /etc/os-release"
    "mkdir /tmp/tmtest"
    "cp /etc/os-release /tmp/tmtest/copy"
    "cat /tmp/tmtest/copy"
    "stat /System"
    "sleep 1"
    "ls /Devices/Hardware"
) do (
    "%DBG%" TMTEST_CASE busybox %%~C
    %D%\busybox.exe %%~C
    call "%DBG%" TMTEST_RC busybox %%ERRORLEVEL%%
)

"%DBG%" TMTEST_CASE busybox sh -c builtins
%D%\busybox.exe sh -c "echo builtin; cd /System; pwd; echo $((6*7))"
"%DBG%" TMTEST_RC busybox %ERRORLEVEL%

:bbrun
"%DBG%" TMTEST_CASE bbrun
%D%\bbrun.exe
"%DBG%" TMTEST_RC bbrun %ERRORLEVEL%

rem LinuxBase packages (bash, coreutils) unpacked from the image
"%DBG%" TMTEST_CASE pkgrun
%D%\pkgrun.exe
"%DBG%" TMTEST_RC pkgrun %ERRORLEVEL%

rem vfork, posix_spawn, system, popen (static glibc); after bbrun, so
rem /bin/sh is there for certain
"%DBG%" TMTEST_CASE l6spawn
%D%\l6spawn.exe
"%DBG%" TMTEST_RC l6spawn %ERRORLEVEL%

rem Memory mappings at 4 KB granularity, file mappings, /proc/self/maps
"%DBG%" TMTEST_CASE l7mmap
%D%\l7mmap.exe
"%DBG%" TMTEST_RC l7mmap %ERRORLEVEL%

rem getrandom, /dev/urandom, statx, sendfile, mremap, rseq, affinity; then
rem AT_RANDOM of two separate programs (run.sh compares them)
"%DBG%" TMTEST_CASE l9sys
%D%\l9sys.exe
"%DBG%" TMTEST_RC l9sys %ERRORLEVEL%
"%DBG%" TMTEST_CASE l10memfd
%D%\l10memfd.exe
"%DBG%" TMTEST_RC l10memfd %ERRORLEVEL%
"%DBG%" TMTEST_CASE l11locks
%D%\l11locks.exe
"%DBG%" TMTEST_RC l11locks %ERRORLEVEL%
"%DBG%" TMTEST_CASE l12at
%D%\l12at.exe
"%DBG%" TMTEST_RC l12at %ERRORLEVEL%
"%DBG%" TMTEST_CASE l13fixes
%D%\l13fixes.exe
"%DBG%" TMTEST_RC l13fixes %ERRORLEVEL%
"%DBG%" TMTEST_CASE l14more
%D%\l14more.exe
"%DBG%" TMTEST_RC l14more %ERRORLEVEL%
"%DBG%" TMTEST_CASE l15gaps
%D%\l15gaps.exe
"%DBG%" TMTEST_RC l15gaps %ERRORLEVEL%
"%DBG%" TMTEST_CASE l16unix
%D%\l16unix.exe
"%DBG%" TMTEST_RC l16unix %ERRORLEVEL%
"%DBG%" TMTEST_CASE l17calls
%D%\l17calls.exe
"%DBG%" TMTEST_RC l17calls %ERRORLEVEL%
"%DBG%" TMTEST_CASE l18mount
%D%\l18mount.exe
"%DBG%" TMTEST_RC l18mount %ERRORLEVEL%
"%DBG%" TMTEST_CASE l21procsys
%D%\l21procsys.exe
"%DBG%" TMTEST_RC l21procsys %ERRORLEVEL%
"%DBG%" TMTEST_CASE l22seccomp
%D%\l22seccomp.exe
"%DBG%" TMTEST_RC l22seccomp %ERRORLEVEL%
"%DBG%" TMTEST_CASE l23fifo
%D%\l23fifo.exe
"%DBG%" TMTEST_RC l23fifo %ERRORLEVEL%
"%DBG%" TMTEST_CASE l24sysctl
%D%\l24sysctl.exe
"%DBG%" TMTEST_RC l24sysctl %ERRORLEVEL%
"%DBG%" TMTEST_CASE l25fds
%D%\l25fds.exe
"%DBG%" TMTEST_RC l25fds %ERRORLEVEL%
"%DBG%" TMTEST_CASE l26pty
%D%\l26pty.exe
"%DBG%" TMTEST_RC l26pty %ERRORLEVEL%
"%DBG%" TMTEST_CASE l27syslog
%D%\l27syslog.exe
"%DBG%" TMTEST_RC l27syslog %ERRORLEVEL%
"%DBG%" TMTEST_CASE l28capsmlock
%D%\l28capsmlock.exe
"%DBG%" TMTEST_RC l28capsmlock %ERRORLEVEL%
"%DBG%" TMTEST_CASE l29execmmsg
%D%\l29execmmsg.exe
"%DBG%" TMTEST_RC l29execmmsg %ERRORLEVEL%
"%DBG%" TMTEST_CASE l30pidfd
%D%\l30pidfd.exe
"%DBG%" TMTEST_RC l30pidfd %ERRORLEVEL%
"%DBG%" TMTEST_CASE l31shm
%D%\l31shm.exe
"%DBG%" TMTEST_RC l31shm %ERRORLEVEL%
"%DBG%" TMTEST_CASE l32semmsg
%D%\l32semmsg.exe
"%DBG%" TMTEST_RC l32semmsg %ERRORLEVEL%
"%DBG%" TMTEST_CASE l34creds
%D%\l34creds.exe
"%DBG%" TMTEST_RC l34creds %ERRORLEVEL%
"%DBG%" TMTEST_CASE l35netlink
%D%\l35netlink.exe
"%DBG%" TMTEST_RC l35netlink %ERRORLEVEL%
"%DBG%" TMTEST_CASE l38epollnest
%D%\l38epollnest.exe
"%DBG%" TMTEST_RC l38epollnest %ERRORLEVEL%
"%DBG%" TMTEST_CASE l41pipe
%D%\l41pipe.exe
"%DBG%" TMTEST_RC l41pipe %ERRORLEVEL%
"%DBG%" TMTEST_CASE l42chmod
%D%\l42chmod.exe
"%DBG%" TMTEST_RC l42chmod %ERRORLEVEL%
"%DBG%" TMTEST_CASE l43pgid
%D%\l43pgid.exe
"%DBG%" TMTEST_RC l43pgid %ERRORLEVEL%
"%DBG%" TMTEST_CASE l45exitgroup
%D%\l45exitgroup.exe
"%DBG%" TMTEST_RC l45exitgroup %ERRORLEVEL%
%D%\l9sys.exe atrandom
%D%\l9sys.exe atrandom

rem Dynamic linking with musl: PIE program, shared libraries, dlopen, then
rem the busybox shell test with a dynamically linked busybox
if not exist %D%\l8run.exe goto afterl8
"%DBG%" TMTEST_CASE l8
%D%\l8run.exe
"%DBG%" TMTEST_RC l8 %ERRORLEVEL%
:afterl8

rem Command survey (cmd_probe.sh): reports, never fails
"%DBG%" TMTEST_CASE probrun
%D%\probrun.exe
"%DBG%" TMTEST_RC probrun %ERRORLEVEL%

rem Alpine package manager test (run.sh --alpine DIR)
if not exist %D%\alprun.exe goto afteralp
"%DBG%" TMTEST_CASE alprun
%D%\alprun.exe
"%DBG%" TMTEST_RC alprun %ERRORLEVEL%
:afteralp

rem After bbrun the applets exist in /bin, so the shell can run them.
if not exist %D%\busybox.exe goto term
"%DBG%" TMTEST_CASE busybox sh -c external
%D%\busybox.exe sh -c "ls /"
"%DBG%" TMTEST_RC busybox %ERRORLEVEL%

:term
rem Interactive shell on a kernel terminal: tmterm types term_script.txt
rem into busybox sh and logs what the terminal shows ("TMTERM| ...").
if not exist %SystemRoot%\TimeOS\linux\rootbin\busybox goto tmfiles
"%DBG%" TMTEST_CASE term
rem busybox sh is named explicitly: with no program tmterm starts the login
rem shell from /etc/passwd (bash), and the reference (term_host.py) is sh.
%SystemRoot%\system32\tmterm.exe --script %D%\term_script.txt %SystemRoot%\TimeOS\linux\rootbin\busybox sh -c "exec /bin/sh"
"%DBG%" TMTEST_RC term %ERRORLEVEL%

:tmfiles
"%DBG%" TMTEST_CASE tmfiles
start "" %SystemRoot%\tmfiles.exe
"%DBG%" TMTEST_DONE
