#!/usr/bin/env bash
# Boot the TimeOS ISO in QEMU with a second CD holding Linux test binaries,
# run tests/linux-abi/launcher.cmd through the boot-time app launcher, and
# print the serial log lines between TMTEST_BEGIN and TMTEST_DONE.
#
# Usage: tests/linux-abi/run.sh [--busybox PATH] [--dyn-busybox PATH] [--alpine DIR] [--out DIR]
#                               [--timeout SECONDS] [--iso PATH]
#
# --alpine DIR: also run the Alpine package manager test (alpine_test.sh,
# alpine_run.c) with the files tests/linux-abi/alpine_fetch.sh DIR downloads;
# its reference is tests/linux-abi/alpine_host.sh on real Linux.
#
# Cases: l0 (system calls), l2fork (fork and wait), l3exec (execve), l4signal
# (signal frames, signals at any time, faults), l5threads (clone threads,
# futex, per-thread signals), l5pthread (static glibc pthreads, robust
# mutexes, /proc/self/task, sigaltstack), l6spawn (vfork, posix_spawn,
# system, popen), l7mmap (mmap, munmap, mprotect, MAP_FIXED, file
# mappings, /proc/self/maps), l9sys (getrandom, statx, sendfile, mremap, rseq,
# the vDSO), l10memfd (memfd_create, seals, /dev/shm, truncate),
# l11locks (flock, fcntl POSIX and OFD locks), l12at, l13fixes, l14more,
# l15gaps (prctl, pdeathsig, pipe size, CLONE_CLEAR_SIGHAND, rt_sigtimedwait,
# timer overruns, CPU-time timers, tee, vmsplice, /proc/<pid>/fd, xattrs,
# inotify, O_TRUNC), l16unix (AF_UNIX sockets: socketpair, datagram and
# seqpacket, SCM_RIGHTS, SCM_CREDENTIALS, shutdown, names, options),
# l17calls (linkat, O_TMPFILE, unshare, eventfd, select, getrusage, close_range,
# preadv, fallocate, utimes, pause, set*id, priority, sched_*), l18mount
# (bind mounts, tmpfs, proc, umount2, chroot, pivot_root, mount namespaces;
# reference: unshare -r -m -p -f on Linux), l21procsys (/proc/meminfo, cpuinfo,
# stat, uptime, loadavg, filesystems, /sys/devices/system/cpu), l22seccomp (seccomp
# filters, strict mode, inheritance), l23fifo (mknod, named pipes),
# l24sysctl (/proc/sys, host name), l25fds (many descriptors, RLIMIT_NOFILE),
# l26pty (/dev/ptmx pseudo terminals), l27syslog (dmesg),
# l28capsmlock (capget/capset, mlock), l29execmmsg (execveat, sendmmsg/recvmmsg),
# l30pidfd (process file descriptors), l31shm (System V shared memory),
# l32semmsg (System V semaphores and message queues), l34creds (credentials), l35netlink (netlink device events), l38epollnest (nested epoll), l41pipe (pipe2 O_CLOEXEC), l42chmod (fchmodat2, setuid and chown), l43pgid (getpgid/getsid of another process), l45exitgroup (a thread ends a process whose other threads sleep), l8 (dynamic linking with musl: a PIE
# program, shared libraries, dlopen, and the busybox shell test again with a
# dynamically linked busybox; needs musl-gcc), then the
# busybox cases. The busybox shell test (bb_test.sh, run by bb_run.c) uses
# /bin/busybox from the image if the image was built with TM_BUSYBOX_BINARY;
# otherwise it needs --busybox and installs that one itself. Its reference is
# real Linux: tests/linux-abi/bb_host.sh runs the same script there.
#
# Exit status: 0 all cases passed, 1 a case failed or did not run, 2 the
# kernel crashed.
#
# Needs: gcc, xxd, mkisofs (or genisoimage), qemu-system-x86_64, optionally KVM.
# The boot ISO must already be built (ninja bootcd).

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
ISO="$ROOT/output-Clang-amd64-debug/bootcd.iso"
OUT="${TMPDIR:-/tmp}/timeos-linux-abi"
BUSYBOX=""
DYNBUSYBOX=""
ALPINE=""
TIMEOUT=900

while [ $# -gt 0 ]; do
    case "$1" in
        --busybox) BUSYBOX="$2"; shift 2 ;;
        --dyn-busybox) DYNBUSYBOX="$2"; shift 2 ;;
        --alpine) ALPINE="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --timeout) TIMEOUT="$2"; shift 2 ;;
        --iso) ISO="$2"; shift 2 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done

mkdir -p "$OUT/disk"
rm -f "$OUT/disk/"* "$OUT/serial.log" "$OUT/screen.ppm"
MONPORT="${MONPORT:-45454}"

gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l0.exe" "$HERE/l0_syscalls.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l2fork.exe" "$HERE/l2_fork.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l4signal.exe" "$HERE/l4_signal.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l5threads.exe" "$HERE/l5_threads.c"
# static glibc (needs the host's libc.a): pthread on top of clone3, futex, TLS
gcc -static -O2 -pthread -o "$OUT/disk/l5pthread.exe" "$HERE/l5_pthread.c"
gcc -static -O2 -o "$OUT/disk/l6spawn.exe" "$HERE/l6_spawn.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l7mmap.exe" "$HERE/l7_mmap.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l9sys.exe" "$HERE/l9_sys.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l10memfd.exe" "$HERE/l10_memfd.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l11locks.exe" "$HERE/l11_locks.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l12at.exe" "$HERE/l12_at.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l13fixes.exe" "$HERE/l13_fixes.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l14more.exe" "$HERE/l14_more.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l15gaps.exe" "$HERE/l15_gaps.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l16unix.exe" "$HERE/l16_unix.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l17calls.exe" "$HERE/l17_calls.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l18mount.exe" "$HERE/l18_mount.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l21procsys.exe" "$HERE/l21_procsys.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l22seccomp.exe" "$HERE/l22_seccomp.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l23fifo.exe" "$HERE/l23_fifo.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l24sysctl.exe" "$HERE/l24_sysctl.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l25fds.exe" "$HERE/l25_fds.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l26pty.exe" "$HERE/l26_pty.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l27syslog.exe" "$HERE/l27_syslog.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l28capsmlock.exe" "$HERE/l28_caps_mlock.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l29execmmsg.exe" "$HERE/l29_exec_mmsg.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l30pidfd.exe" "$HERE/l30_pidfd.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l31shm.exe" "$HERE/l31_shm.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l32semmsg.exe" "$HERE/l32_sem_msg.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l34creds.exe" "$HERE/l34_creds.c"
gcc -static -O2 -o "$OUT/disk/l35netlink.exe" "$HERE/l35_netlink.c"
gcc -static -O2 -o "$OUT/disk/l38epollnest.exe" "$HERE/l38_epoll_nest.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l41pipe.exe" "$HERE/l41_pipe_cloexec.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l42chmod.exe" "$HERE/l42_fchmodat2.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l43pgid.exe" "$HERE/l43_getpgid.c"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -o "$OUT/disk/l45exitgroup.exe" "$HERE/l45_exitgroup.c"
# dynamic linking (musl); the dynamic busybox is built once and kept in $OUT/l8
if command -v musl-gcc >/dev/null; then
    "$HERE/build_l8.sh" "$OUT/l8" $DYNBUSYBOX
    cp "$OUT/l8/l8run.exe" "$OUT/disk/l8run.exe"
else
    echo "musl-gcc not found: the dynamic linking test (l8) is not run"
fi
# execve test: the program it executes is embedded in it as a byte array.
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -Wl,-z,noseparate-code -Wl,--build-id=none -s \
    -o "$OUT/l3child" "$HERE/l3_child.c"
(cd "$OUT" && xxd -i -n l3_child_blob l3child > l3_child_blob.h)
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -I"$OUT" -o "$OUT/disk/l3exec.exe" "$HERE/l3_exec.c"
sed 's/$/\r/' "$HERE/launcher.cmd" > "$OUT/disk/launcher.cmd"
cp "$HERE/term_script.txt" "$OUT/disk/term_script.txt"
# busybox shell test: the launcher carries the script and, when --busybox is
# given, busybox itself (otherwise it uses /bin/busybox from the image).
cp "$HERE/bb_test.sh" "$OUT/bb_script.bin"
: > "$OUT/bb_busybox.bin"
if [ -n "$BUSYBOX" ]; then
    cp "$BUSYBOX" "$OUT/disk/busybox.exe"
    cp "$BUSYBOX" "$OUT/bb_busybox.bin"
fi
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -Wa,-I"$OUT" -o "$OUT/disk/bbrun.exe" "$HERE/bb_run.c"
# LinuxBase package test (bash, coreutils from the image's packages);
# reference: tests/linux-abi/pkg_host.sh on real Linux
cp "$HERE/pkg_test.sh" "$OUT/pkg_script.bin"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -Wa,-I"$OUT" -o "$OUT/disk/pkgrun.exe" "$HERE/pkg_run.c"
# command survey (not pass/fail): everyday commands with the image's packages
cp "$HERE/cmd_probe.sh" "$OUT/probe_script.bin"
gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
    -Wa,-I"$OUT" -o "$OUT/disk/probrun.exe" "$HERE/probe_run.c"
# Alpine package manager test, only with --alpine
if [ -n "$ALPINE" ]; then
    cp "$HERE/alpine_test.sh" "$OUT/alpine_script.bin"
    cp "$ALPINE/minirootfs.tar.gz" "$OUT/alpine_rootfs.bin"
    cp "$ALPINE/apk-tools-static.apk" "$OUT/alpine_apk.bin"
    gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
        -Wa,-I"$OUT" -o "$OUT/disk/alprun.exe" "$HERE/alpine_run.c"
fi
mkisofs -quiet -J -R -V TMTEST -o "$OUT/tmtest.iso" "$OUT/disk"

KVM=()
if [ -w /dev/kvm ]; then KVM=(-enable-kvm -cpu host); fi

qemu-system-x86_64 -m 2048 -smp 2 "${KVM[@]}" \
    -drive "file=$ISO,media=cdrom,if=ide,index=1" \
    -drive "file=$OUT/tmtest.iso,media=cdrom,if=ide,index=3" \
    -boot d -display none -serial "file:$OUT/serial.log" \
    -monitor "tcp:127.0.0.1:$MONPORT,server,nowait" -no-reboot &
QPID=$!
trap 'kill $QPID 2>/dev/null || true' EXIT

end=$((SECONDS + TIMEOUT))
until grep -aq 'TMTEST_DONE\|Fatal System Error\|Entered debugger' "$OUT/serial.log" 2>/dev/null; do
    if [ $SECONDS -ge $end ]; then echo "TIMEOUT waiting for tests" >&2; break; fi
    sleep 5
done
sleep 20
python3 - "$OUT" "$MONPORT" <<'EOF' || true
import socket, sys, time
s = socket.create_connection(("127.0.0.1", int(sys.argv[2])))
s.sendall(("screendump %s/screen.ppm\n" % sys.argv[1]).encode())
time.sleep(3)
EOF
kill $QPID 2>/dev/null || true
wait $QPID 2>/dev/null || true

sed -n '/TMTEST_BEGIN/,/TMTEST_DONE/p' "$OUT/serial.log" > "$OUT/tests.log"
grep -a 'TMTEST_\|\] \[TTY\] \(L[0-9][0-9]\?G\? \|L8RUN \|BBT \|BBD \|BBRUN \|PKG \|PKGRUN \)' "$OUT/tests.log" \
    | grep -av 'BBT ok \|BBD ok \|PKG ok \|L8RUN ok \|L[0-9][0-9]\?G\? PASS\|L9 ATRANDOM' || true
echo "busybox shell test: $(grep -ac 'BBT ok ' "$OUT/tests.log") ok," \
     "$(grep -ac 'BBT FAIL ' "$OUT/tests.log") failed," \
     "$(grep -a 'BBT DONE' "$OUT/tests.log" | sed 's/.*BBT DONE/summary:/' || true)"
grep -a -A40 'Fatal System Error\|Entered debugger' "$OUT/serial.log" | head -60 || true
echo "serial log: $OUT/serial.log"
echo "screenshot: $OUT/screen.ppm"

# Exit status: 0 only if every case ran and passed.
STATUS=0
grep -aq 'TMTEST_DONE' "$OUT/tests.log" || { echo "RESULT: FAIL (the tests did not finish)"; STATUS=1; }
grep -aq 'Fatal System Error\|Entered debugger' "$OUT/serial.log" && { echo "RESULT: FAIL (kernel crash)"; STATUS=2; }
# Interactive shell on a terminal: each expected line must appear, in order
if grep -aq 'TMTEST_CASE term' "$OUT/serial.log"; then
    grep -a 'TMTERM' "$OUT/serial.log" | tr -d '\r' | sed 's/^\[[^]]*\] //; s/^TMTERM| //' > "$OUT/term.log"
    MISSING=0
    while IFS= read -r WANT; do
        case "$WANT" in '#'*|'') continue ;; esac
        FOUND=0
        while [ -n "$WANT" ]; do
            ONE="${WANT%% || *}"
            grep -aqxF -- "$ONE" "$OUT/term.log" && { FOUND=1; break; }
            [ "$ONE" = "$WANT" ] && break
            WANT="${WANT#* || }"
        done
        [ $FOUND -eq 1 ] || { echo "terminal: missing line: $ONE"; MISSING=1; }
    done < "$HERE/term_expected.txt"
    if [ $MISSING -eq 0 ]; then
        echo "terminal test: PASS ($(grep -vc '^#' "$HERE/term_expected.txt") lines)"
    else
        echo "RESULT: FAIL (terminal session, see $OUT/term.log)"; [ $STATUS -ne 0 ] || STATUS=1
    fi
fi
echo "LinuxBase package test: $(grep -a 'PKG DONE' "$OUT/tests.log" | sed 's/.*PKG DONE/summary:/' || true)"
echo "command survey: $(grep -a 'CMD DONE' "$OUT/tests.log" | sed 's/.*CMD DONE/summary:/' || true)"
if [ -f "$OUT/disk/alprun.exe" ]; then
    echo "Alpine apk test: $(grep -a 'ALP DONE' "$OUT/tests.log" | sed 's/.*ALP DONE/summary:/' || true)"
fi
echo "dynamic busybox shell test: $(grep -ac 'BBD ok ' "$OUT/tests.log") ok," \
     "$(grep -ac 'BBD FAIL ' "$OUT/tests.log") failed," \
     "$(grep -a 'BBD DONE' "$OUT/tests.log" | sed 's/.*BBD DONE/summary:/' || true)"
CASES="l0 l2fork l3exec l4signal l5threads l5pthread l6spawn l7mmap l9sys l10memfd l11locks l12at l13fixes l14more l15gaps l16unix l17calls l18mount l21procsys l22seccomp l23fifo l24sysctl l25fds l26pty l27syslog l28capsmlock l29execmmsg l30pidfd l31shm l32semmsg l34creds l35netlink l38epollnest l41pipe l42chmod l43pgid l45exitgroup bbrun pkgrun"
A1="$(grep -a 'L9 ATRANDOM' "$OUT/tests.log" | sed -n 1p | sed 's/.*L9 ATRANDOM //' | tr -d '\r')"
A2="$(grep -a 'L9 ATRANDOM' "$OUT/tests.log" | sed -n 2p | sed 's/.*L9 ATRANDOM //' | tr -d '\r')"
if [ -n "$A1" ] && [ -n "$A2" ] && [ "$A1" != "$A2" ] && [ "$A1" != 00000000000000000000000000000000 ]; then
    echo "AT_RANDOM differs between two programs: PASS"
else
    echo "RESULT: FAIL (AT_RANDOM of two programs: '$A1' '$A2')"; [ $STATUS -ne 0 ] || STATUS=1
fi
[ -f "$OUT/disk/l8run.exe" ] && CASES="$CASES l8"
[ -f "$OUT/disk/alprun.exe" ] && CASES="$CASES alprun"
for CASE in $CASES; do
    RC="$(grep -a "TMTEST_RC $CASE " "$OUT/tests.log" | sed 's/.*TMTEST_RC [^ ]* //' | tr -d '\r' | head -1)"
    # bbrun fails with 100 when there is no busybox at all: not a test failure
    if [ "$CASE" = bbrun ] && [ "$RC" = 100 ]; then
        echo "busybox shell test: NOT RUN (no busybox in the image and no --busybox)"
        continue
    fi
    if [ "$CASE" = pkgrun ] && [ "$RC" = 100 ]; then
        echo "LinuxBase package test: NOT RUN (the image has no TM_LINUXBASE_ARCHIVES)"
        continue
    fi
    [ "$RC" = 0 ] || { echo "RESULT: FAIL ($CASE returned '${RC:-nothing}')"; [ $STATUS -ne 0 ] || STATUS=1; }
done
[ $STATUS -ne 0 ] || echo "RESULT: PASS"
exit $STATUS
