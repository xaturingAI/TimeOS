# Linux compatibility matrix

Single source of truth for Linux syscall status (AGENTS.md section 9).

**Pinned Linux version: not yet chosen. Proposal: Linux 6.12 LTS** (owner to
confirm). Syscall numbers and struct layouts used so far are identical in all
6.x kernels.

**Libc targets: both musl and glibc** (owner decision, 2026-11-09). The kernel
only sees syscalls; the differences are which syscalls each libc issues:

| | musl (static) | glibc (static, then dynamic) |
|---|---|---|
| Ladder level | L1 busybox target | L1 static, L3 dynamic |
| `stat` family | `newfstatat` (262), `fstat` (5) | `newfstatat`, tries `statx` (332) first, falls back on `-ENOSYS` |
| stdio | `readv` (19) / `writev` (20) | `read` / `write` |
| `sleep` | `clock_nanosleep` (230) | `clock_nanosleep` (230) |
| startup | `arch_prctl`, `set_tid_address` | adds `set_robust_list` (273), `rseq` (334), `prlimit64` (302), `getrandom` (318), `readlink /proc/self/exe` |
| Status | expected to get through startup | startup reaches calls that return `-ENOSYS`; glibc tolerates each of them, **unverified** |
| Dynamic (L3) | **works [booted]**: PIE programs with `PT_INTERP` `/lib/ld-musl-x86_64.so.1`, `DT_NEEDED` libraries, `RUNPATH=$ORIGIN`, `dlopen`/`dlsym`, TLS in shared and `dlopen`ed libraries, threads; busybox linked dynamically passes the 158-check shell test (`l8`) | **works [booted]**: the same program with `/lib64/ld-linux-x86-64.so.2` and `libc.so.6` (glibc 2.44), all checks pass (`l8`) |

**Program loading (execve and the first program).** The kernel maps the
program's `PT_LOAD` segments at their addresses (`ET_EXEC`) or with a load
bias (`ET_DYN`: PIE programs at `0x555555550000`, else anywhere top-down;
static-pie programs work the same way). With `PT_INTERP`, the interpreter is
read from the Linux root and mapped the same way (it must be `ET_DYN`), and
the program starts at the interpreter's entry with `AT_BASE` (interpreter
load address), `AT_ENTRY`, `AT_PHDR`, `AT_PHNUM` set as Linux does. A
missing interpreter makes `execve` fail with `-ENOENT` before the old image
is dropped (previously the program was started at its own entry instead).
`/proc/<pid>/maps` lists the interpreter. The auxiliary vector also has
`AT_EXECFN` (the path given to `execve`), `AT_SECURE` 0, `AT_FLAGS` 0,
`AT_HWCAP` (CPUID leaf 1 EDX, as Linux) and `AT_HWCAP2` 0. `AT_RANDOM` is 16
bytes from the kernel generator (`docs/design/tm-random.md`), different for
every program. `AT_SYSINFO_EHDR` points at the vDSO (`linux-vdso.so.1`,
`docs/design/linux-vdso.md`, build option `ENABLE_TM_LINUX_VDSO`), shown as
`[vdso]` in `/proc/<pid>/maps`; glibc and musl take the time from it without a
system call. Not yet: `AT_MINSIGSTKSZ`.

**Shipping in the image (2026-11-14).** `TM_MUSL_LOADER` puts musl's loader
in the image as `/lib/ld-musl-x86_64.so.1`; `TM_BUSYBOX_BINARY` may then be a
busybox linked dynamically against musl (`LinuxBase/build-busybox-dynamic.sh`
builds it and gathers both). The build refuses a dynamic busybox without the
loader, and a glibc-linked one. **[booted]**: Dinit's `busybox-install`, the
busybox shell test (158/158) and Dinit boot run with the dynamic `/bin/busybox`.

## Changes 2026-11-29, later (tests `l44_prime.c` 51 checks, `l45_exitgroup.c` 6 checks; the same binaries on Linux 7.3 are the reference, same answers)

| # | Syscall | Status | Notes |
|---|---|---|---|
| 231 / 60 / 62 / 234 | exit_group, exit, kill, tgkill **[booted]** | fixed | A thread ending its own multi-threaded process (exit_group, or a fatal signal to itself or its process) ended only the threads listed before it; the others kept running in a process already marked as exiting, which took no more signals (kill -9 had no effect) and kept its files (KWin found the DRM device still held by a dead kmscube). `PspTerminateProcess` now ends every other thread and the caller last. `l45_exitgroup.c`: 6/6 on Linux 7.3 and TimeOS, 1/6 with the old kernel |
| 16 | ioctl on `/dev/dri/card0`: `PRIME_HANDLE_TO_FD`, `PRIME_FD_TO_HANDLE` **[booted]** | done | Dumb buffers as dma-buf descriptors (`GET_CAP(PRIME)` = import and export). `docs/design/linux-drm.md` step 4 |
| | dma-buf descriptor: mmap, lseek, poll, `DMA_BUF_IOCTL_SYNC` | partial | As Linux 7.3 simpledrm in `l44_prime.c`; `EXPORT_SYNC_FILE`, `IMPORT_SYNC_FILE`, `SET_NAME` are `-ENOTTY` (no sync_file yet) |

## Changes 2026-11-29 (tests `l42_fchmodat2.c` 12 checks, `l43_getpgid.c` 7 checks; the same binaries on Linux 7.3 are the reference, same answers)

| # | Syscall | Status | Notes |
|---|---|---|---|
| 452 | fchmodat2 **[booted]** | done | New. `AT_SYMLINK_NOFOLLOW` on a symbolic link is `-EOPNOTSUPP` (as Linux, which cannot change a link's mode), on anything else it changes the file; `AT_EMPTY_PATH` changes the descriptor's file; unknown flags `-EINVAL`. apk uses it (with `/proc/self/fd/N` paths) to keep setuid bits; missing, apk reported "failed to preserve ... permission" |
| 268 / 91 | fchmodat / fchmod | done | `/proc/self/fd/N` paths change the file the descriptor refers to (also for `O_PATH` descriptors) |
| 92 / 93 / 260 | chown / fchown / fchownat | partial | A regular file's setuid bit is cleared on every chown, and setgid when group-execute is set, even when owner and group stay the same (-1/-1), as Linux; `/proc/self/fd/N` paths. Ownership is still not enforced beyond the existing rules |
| 121 / 124 | getpgid / getsid | done | Were answering for the caller whatever pid was asked; now the given process, `-ESRCH` if there is none. Dinit's stop-on-timeout (signal to `-getpgid(pid)`) signalled Dinit's own group and stopped the boot |
| 59 | execve of a Windows program **[booted]** | partial | An image starting with `MZ` on an NT drive starts an NT process; the Linux process stands in for it (output through pipes to fds 1 and 2, exit code as status, signals end it). Elsewhere `-ENOEXEC`. `docs/design/linux-pe-exec.md`, option `ENABLE_TM_LINUX_PE_EXEC` |
| | descriptors 0-2 from an NT parent | partial | A Linux program started by an NT program gets the parent's standard handles when they are pipes, files or `\Device\Null` (not consoles) |

## System calls added 2026-11-13/14 (test `l9_sys.c`, `l10_memfd.c`; same binaries on Linux 7.3 are the reference)

| # | Syscall | Status | Notes |
|---|---|---|---|
| 25 | mremap **[booted]** | partial | Grow in place, shrink, `MREMAP_MAYMOVE`, `MREMAP_FIXED`, `MREMAP_DONTUNMAP`; protection kept; shared memory stays shared after a move; old size 0 on shared memory makes a second mapping; a private file mapping grows with the next pages of the file, in place or moved (file offset kept). Refused (`-EINVAL`, logged once) rather than faked: memory the loader made (program image, first stack), growing a private mapping of a file that no longer exists |
| 40 | sendfile **[booted]** | done | File to file, pipe or socket; with an offset (file position untouched) or without; stops at end of file. Pipe as source `-EINVAL`, read-only target `-EBADF`, `O_APPEND` target `-EINVAL`, as on Linux |
| 76 / 77 | truncate / ftruncate **[booted]** | done | Rewritten 2026-11-14: negative length `-EINVAL`, directory `-EISDIR` (truncate) or `-EINVAL` (ftruncate), not open for writing `-EINVAL`, seals `-EPERM`. Files are limited to 4 GiB - 4 KiB (`-EFBIG` above) |
| 96 | gettimeofday **[booted]** | done | New. Timezone is `{0, 0}` |
| 201 | time **[booted]** | done | New |
| 309 | getcpu **[booted]** | done | Processor number; node 0. The vDSO answers without a system call through `RDPID` or `RDTSCP` (the kernel sets `TSC_AUX` to the processor number on every processor); without either it calls the kernel |
| 203 / 204 | sched_setaffinity / sched_getaffinity **[booted]** | partial | Real thread affinity; up to 64 processors |
| 318 | getrandom **[booted]** | done | Kernel generator (ChaCha20, seeded from RDSEED/RDRAND and timing jitter through BLAKE2s, reseeded every 5 minutes); also `/dev/urandom`, `/dev/random`. Never blocks (seeded at first use). Up to 0x7FFFF000 bytes per call; a pending signal stops a long request at a page boundary with the partial count, as on Linux |
| 319 | memfd_create **[booted]** | done | `MFD_CLOEXEC`, `MFD_ALLOW_SEALING`; `MFD_HUGETLB` `-EINVAL` (logged; no huge pages), the 6.3+ `MFD_EXEC`/`MFD_NOEXEC_SEAL` `-EINVAL` as on 6.1. `/proc/self/fd/N` reads `/memfd:<name> (deleted)`. Read, write, `ftruncate`, `MAP_SHARED` (fork shares it) as any file |
| 72 | fcntl seals **[booted]** | done | `F_ADD_SEALS`/`F_GET_SEALS`: `SEAL`, `SHRINK`, `GROW`, `WRITE`, `FUTURE_WRITE`. `F_SEAL_WRITE` is `-EBUSY` while any shared mapping (read-only too) exists in any process; afterwards write `-EPERM`, writable shared `mmap` `-EPERM`, `mprotect` to writable `-EACCES`, private mappings still writable. Plain in-memory files report `F_SEAL_SEAL`, as tmpfs files do; pipes `-EINVAL` |
| 332 | statx **[booted]** | partial | `STATX_BASIC_STATS` from the same data as `stat`; `AT_EMPTY_PATH`, `AT_SYMLINK_NOFOLLOW`, sync flags checked. No birth time |
| 73 | flock **[booted]** | done | `LOCK_SH`/`EX`/`UN`, `LOCK_NB`; owned by the open file (shared through `dup` and `fork`), released at its last close; a signal ends a wait with `-EINTR`, or restarts it under `SA_RESTART`. Design `docs/design/linux-fs-breadth.md` §2, test `l11_locks.c` |
| 72 | fcntl locks **[booted]** | done | `F_GETLK`, `F_SETLK`, `F_SETLKW` (owner: the process's descriptor table; any close of the file drops them; not inherited by `fork`; `-EDEADLK` on a wait cycle) and `F_OFD_GETLK`/`SETLK`/`SETLKW` (owner: the open file; `l_pid` -1). Ranges split and merge as on Linux. Not done: leases, `F_NOTIFY` (`-EINVAL`), `/proc/locks` |
| 137 / 138 | statfs / fstatfs **[booted]** | done | Rewritten 2026-11-14 (the old ones wrote 32-bit fields into the 64-bit struct, ignored the path and made up sizes). tmpfs/proc/sysfs/pipefs/sockfs/devpts/anon-inode magic numbers; tmpfs sizes as Linux's default (half of RAM); `f_flags` `ST_VALID` only until there is a mount table |
| 258 / 263 / 264 / 316 / 266 / 268 | mkdirat / unlinkat / renameat / renameat2 / symlinkat / fchmodat **[booted]** | done | 2026-11-14 (`tmabi_linux_at.c`): directory descriptors, trailing slashes, `.`/`..`, Linux's errors (`EEXIST`, `EISDIR`, `ENOTDIR`, `ENOTEMPTY`, `EBUSY`, `EINVAL` for a directory into itself, `EBADF`); `AT_REMOVEDIR`; `RENAME_NOREPLACE`, `RENAME_EXCHANGE`. `RENAME_WHITEOUT` (overlay only): `-EINVAL` (logged) |
| 74 / 75 / 162 / 306 | fsync / fdatasync / sync / syncfs **[booted]** | done | With a persistent store (`docs/design/linux-persistent-root.md`): a full save of the root before returning (fsync/syncfs `-EIO` if it fails; sync always 0). Without one: nothing to write back, 0. `-EBADF`, `-EINVAL` on pipes and sockets as Linux; tested by `tests/persist/run.sh` |
| 221 | fadvise64 **[booted]** | done | A hint: checked (`EBADF`, `ESPIPE`, `EINVAL`) and accepted |
| 118 / 120 | getresuid / getresgid **[booted]** | done | Everything is uid 0 until `docs/design/linux-users.md` |
| 37 / 38 / 36 | alarm / setitimer / getitimer **[booted]** | done | `ITIMER_REAL` (one-shot and periodic, millisecond period granularity) sends `SIGALRM`; `ITIMER_VIRTUAL` / `ITIMER_PROF` send `SIGVTALRM` / `SIGPROF` after that much user (or user + system) time, checked every 10 ms. Not inherited by `fork`, kept by `execve` |
| 222-226 | timer_create / timer_settime / timer_gettime / timer_getoverrun / timer_delete **[booted]** | partial | Clocks `REALTIME`, `MONOTONIC`, `BOOTTIME` and the `_ALARM` ones; relative and `TIMER_ABSTIME`; `SIGEV_SIGNAL`, `SIGEV_NONE`, `SIGEV_THREAD_ID`; the signal carries `SI_TIMER`, the timer id and the 64-bit `sigev_value`. Not inherited by `fork`, deleted by `execve`. Since 2026-11-14 (`l15_gaps.c`): CPU-time clocks (`CLOCK_PROCESS_CPUTIME_ID`, `CLOCK_THREAD_CPUTIME_ID`, and the clock ids of other processes and threads; checked every 10 ms, tick resolution); every expiry is counted from the clock, so `si_overrun` and `timer_getoverrun` give the expirations missed while the signal was pending, fixed when it is delivered; setting or deleting a timer drops its still-pending signal, as Linux 6.14+ does |
| 326 | copy_file_range **[booted]** | done | Regular files; offsets or file positions; overlapping ranges in one file `-EINVAL`; `O_APPEND` output `-EBADF`; seals respected |
| 275 | splice **[booted]** | done | Pipe to file, file to pipe, pipe to pipe (by copy; pipe to pipe up to what fits, the others up to 64 KiB a call); offsets on the pipe side `-ESPIPE`; `SPLICE_F_NONBLOCK` (and `O_NONBLOCK` on the pipes) gives `-EAGAIN`; data from a pipe is only taken once it reached the file. `-EPIPE` raises `SIGPIPE` |
| 276 | tee **[booted]** | done | 2026-11-14. Copies between two pipes leaving the source; `-EINVAL` for a non-pipe or the same pipe; `-EAGAIN`, `-EPIPE` (+ `SIGPIPE`) as Linux |
| 278 | vmsplice **[booted]** | done | 2026-11-14. Into a pipe (write end) or out of it (read end); pages are copied, not given (`SPLICE_F_GIFT` accepted and ignored); `SPLICE_F_NONBLOCK`; `-EBADF` for a non-pipe |
| 127 | rt_sigpending **[booted]** | done | 2026-11-14 (was missing). Blocked pending signals of the thread and the process |
| 128 | rt_sigtimedwait **[booted]** | done | 2026-11-14. Takes a pending signal of the set with its `siginfo` (`si_code`, `si_pid`, `si_uid`, `si_value`, `si_status`, timer id and overrun); `-EAGAIN` at the timeout, `-EINTR` when another signal runs a handler; `-EINVAL` for a bad timeout or set size. Waits in 10 ms steps |
| 129 / 297 | rt_sigqueueinfo / rt_tgsigqueueinfo **[booted]** | done | 2026-11-14. The caller's `si_code`, `si_pid`, `si_uid`, `si_value`; a non-negative code or `SI_TKILL` to another process `-EPERM`. Real-time signals are not queued more than once yet (one pending instance per signal, as for the standard ones) |
| 157 | prctl **[booted]** | partial | 2026-11-14. `PR_SET_NAME`/`PR_GET_NAME` (per thread, shown in `/proc/<pid>/comm` and `task/<tid>/comm`), `PR_SET_PDEATHSIG`/`GET` (sent when the parent ends), `PR_SET_CHILD_SUBREAPER`/`GET` (orphans are reparented to the nearest subreaper, else init), `PR_SET_NO_NEW_PRIVS`/`GET`, `PR_GET_DUMPABLE`/`SET`, `PR_SET_TIMERSLACK`/`GET`, `PR_SET_MM` `ARG_START`/`ARG_END`/`ENV_START`/`ENV_END` (`/proc/<pid>/cmdline` follows them), `PR_GET_SECCOMP` (0). Others `-EINVAL`, logged once |
| 1031 / 1032 (fcntl) | F_SETPIPE_SZ / F_GETPIPE_SZ **[booted]** | done | 2026-11-14. Rounded up to a power of two pages; smaller than the data `-EBUSY`; over 2 GiB `-EINVAL`; not a pipe `-EBADF` |
| 435 | clone3 `CLONE_CLEAR_SIGHAND` **[booted]** | done | 2026-11-14. Handlers reset to `SIG_DFL` in the child, ignored signals stay ignored; with `CLONE_SIGHAND` `-EINVAL` |
| 188-199 | setxattr / getxattr / listxattr / removexattr (path, `l` and `f` forms) **[booted]** | done | 2026-11-14 (`tmabi_linux_xattr.c`, `tmfs_xattr.c`). Namespaces `user.` (regular files and directories only: `-EPERM` to set, `-ENODATA` to get on others), `trusted.`, `security.`; `system.` and unknown ones `-EOPNOTSUPP`; `XATTR_CREATE`/`XATTR_REPLACE`; names 1-255 bytes (`-ERANGE`), values up to 64 KiB (`-E2BIG`), 1 MiB per file (`-ENOSPC`); `-ENODATA`, `-ERANGE` as Linux. No ACLs. The 6.13 `*xattrat` calls are not there yet |
| 253 / 294 / 254 / 255 | inotify_init / inotify_init1 / inotify_add_watch / inotify_rm_watch **[booted]** | done | 2026-11-14 (`tmabi_linux_inotify.c`). Events from the Linux calls: `IN_CREATE`, `IN_DELETE`, `IN_MOVED_FROM`/`IN_MOVED_TO` (one cookie), `IN_MOVE_SELF`, `IN_DELETE_SELF` then `IN_IGNORED`, `IN_MODIFY` (write, truncate, `O_TRUNC`), `IN_ATTRIB` (chmod, chown, utimensat, xattrs, link count), `IN_OPEN`, `IN_ACCESS` (read), `IN_CLOSE_WRITE`/`IN_CLOSE_NOWRITE`, `IN_ISDIR`; the directory's watch gets children's events with the name; identical consecutive events are merged; `IN_ONESHOT`, `IN_MASK_ADD`, `IN_MASK_CREATE`, `IN_ONLYDIR`, `IN_DONT_FOLLOW`; queue of 16384 then `IN_Q_OVERFLOW`; `FIONREAD`; poll/epoll. Not yet: `IN_ACCESS` from `pread`/`getdents`, `IN_EXCL_UNLINK`, `IN_DELETE_SELF` deferred until an unlinked file's last close (sent at the unlink), `/proc/sys/fs/inotify` |
| open `O_TRUNC` / `O_CREAT \| O_EXCL` **[booted]** | | done | 2026-11-14. The main `open` path ignored both on an existing file: `O_TRUNC` now empties it (any access mode, as Linux), `O_EXCL` gives `-EEXIST` |
| `/proc/self/mounts`, `/proc/self/mountinfo`, `/proc/mounts` **[booted]** | | partial | The mounts that exist: `/` tmpfs, `/proc`, `/sys`, `/dev` devtmpfs, `/dev/pts`, `/dev/shm`; `df` works. `statfs` `f_flags` match the options. No `mount`/`umount2` yet (`docs/design/linux-fs-breadth.md` section 4); `/proc/mounts` is a file, not a link to `self/mounts` |
| `/proc/<pid>/fd` listing **[booted]** | | done | Any Linux process's descriptors (2026-11-14; was only the caller's), refreshed when the directory is opened; `readlink` of `/proc/<pid>/fd/N` too. Opening `/proc/<other pid>/fd/N` is not supported yet |
| open of `/dev/fd/N`, `/dev/stdin`, `/dev/stdout`, `/dev/stderr`, `/proc/self/fd/N` **[booted]** | | partial | A regular file opens as a new open file (own offset, `O_TRUNC` honoured), a pipe, socket or terminal as the same object; bash process substitution works. `/dev/fd` and `/dev/std*` are symbolic links in `/dev`; `stat`/`statx` of these paths describe the open file |
| 334 | rseq **[booted]** | done | Register, unregister, `cpu_id`/`cpu_id_start` kept current, critical sections aborted on preemption and on signals, wrong abort signature `SIGSEGV`; inherited by `fork` |

`/dev/shm` is a mode 1777 directory in the in-memory root: `shm_open`
(`open("/dev/shm/...")`) works, shared between processes by name.
Not yet: SysV shared memory (`shmget`, `shmat`).

| # | Syscall | Status | Notes |
|---|---|---|---|
| 24 | sched_yield **[booted]** | done | `ZwYieldExecution` |
| 28 | madvise **[booted]** | partial | `MADV_DONTNEED` on private anonymous memory drops the pages (they read zero after, protection kept); on shared memory the data stays, as on Linux. `MADV_FREE` on private anonymous memory: 0. Hints (`NORMAL`, `RANDOM`, `SEQUENTIAL`, `WILLNEED`, `COLD`, `PAGEOUT`, `HUGEPAGE`, `POPULATE_*`, `DONTDUMP`, ...): 0 when the range is mapped, `-ENOMEM` over a hole. Refused with `-EINVAL` (logged once) rather than faked: `DONTNEED` on private file mappings and on the loader's memory (image, first stack), `MADV_REMOVE`, `MADV_DONTFORK`, `MADV_WIPEONFORK` |
| 324 | membarrier **[booted]** | done | `QUERY`, `GLOBAL`, `GLOBAL_EXPEDITED`, `PRIVATE_EXPEDITED` (and `_SYNC_CORE`), `PRIVATE_EXPEDITED_RSEQ` (with `MEMBARRIER_CMD_FLAG_CPU`) with their registrations (`-EPERM` before registering), `GET_REGISTRATIONS`; the barrier is an IPI to every processor (`KeIpiGenericCall`), which is also core-serializing; the RSEQ command makes every other thread of the process abort its rseq critical section before it runs user code again |

Status values: `done` (real semantics), `partial` (real for the common
case, gaps listed), `stub` (does nothing useful), `ENOSYS` (returns
`-ENOSYS` and logs). Nothing in this table fakes success for a
state-changing call; where an older stub did, it was replaced in this pass.

**Booted and exercised (2026-11-10):** the freestanding L0 test (18 checks,
also run on real Linux as the reference) and static musl busybox
(`echo uname pwd ls cat grep sed mkdir cp stat sleep sh`-builtins) run in
QEMU via `tests/linux-abi/run.sh`. Rows used by those runs are marked
**[booted]**. That is exercised, not yet a full differential test.

## Mounts, chroot, mount namespaces (2026-11-14, test `l18_mount.c`, 37 checks; reference: the same binary under `unshare -r -m -p -f` on Linux 7.3)

Design `docs/design/linux-fs-breadth.md` section 4 (approved). Native mount
table: `ntoskrnl/tmfs/tmfs_mount.c`; system calls: `tmabi_linux_mount.c`.

| Number | Syscall | Status | Notes |
|---|---|---|---|
| 165 | mount | partial **[booted]** | `MS_BIND` (directories and files, `MS_REC`), `MS_MOVE`, propagation `MS_PRIVATE`/`SLAVE`/`SHARED`/`UNBINDABLE` (+`MS_REC`; recorded, no propagation between namespaces), `MS_REMOUNT` without ro/noexec; new `tmpfs` (`mode=`, `uid=0`/`gid=0`; `size=`/`nr_inodes=` accepted, not enforced, logged), `proc`, `sysfs`, `devtmpfs`, `devpts`. Other types `-ENODEV`; `MS_RDONLY`, `MS_NOEXEC`, `MS_NOSYMFOLLOW` on new mounts and remounts `-EINVAL` (logged; not enforced yet, so not faked); `nodev` on device filesystems `-EINVAL` |
| 166 | umount2 | done **[booted]** | `-EINVAL` on a non-mount, `-EBUSY` with mounts below unless `MNT_DETACH`; `MNT_FORCE` as plain; `MNT_EXPIRE` `-EINVAL` (logged); `UMOUNT_NOFOLLOW`; the system mounts of the initial table cannot be removed |
| 161 | chroot | done **[booted]** | Per process (inherited by fork and exec); `..` stops at the root, absolute symbolic links resolve inside it, `getcwd` outside the root gives `(unreachable)...` |
| 155 | pivot_root | partial **[booted]** | In a namespace made by `unshare(CLONE_NEWNS)`: new root must be a mount, put_old under it; the caller's cwd and root follow. Refused in the initial namespace (logged) |
| 272 | unshare(CLONE_NEWNS) | done **[booted]** | Copies the mount table; mounts and unmounts after that are private to the namespace (single-threaded callers, as `CLONE_FS` requires) |
| 79 / 80 | getcwd / chdir | fixed | `getcwd` returns the length as the system call does (was the buffer address) and names the cwd through the caller's root and mounts; `chdir` gives the real errno (was always `-ENOENT`) |
| | `/proc/<pid>/mounts`, `mountinfo`, `/proc/mounts` | done **[booted]** | Generated from the process's namespace as seen from its root (mounts outside a chroot are hidden, paths relative to it) |
| | `/proc/self`, `/proc/thread-self` | fixed | Real symbolic links (`readlink` gives the pid; listed in `/proc`; work under another proc mount); `/proc/self/...` paths unchanged |

## Calls found missing (2026-11-14, test `l17_calls.c`, 92 checks; the same binary on Linux 7.3 is the reference)

Found by comparing the dispatcher's cases with the x86-64 UAPI table (these
returned `-ENOSYS`) and by tracing Alpine's `apk` (apk-tools 3.0.9).

| Number | Syscall | Status | Notes |
|---|---|---|---|
| 86 / 265 | link / linkat | done **[booted]** | New code in `tmabi_linux_at.c` (the old `link` is gone). `AT_SYMLINK_FOLLOW` (also through `/proc/self/fd/N`), `AT_EMPTY_PATH`; directories `-EPERM`; a file with no links only if it came from `O_TMPFILE` without `O_EXCL` |
| 2 / 257 | open `O_TMPFILE` | done **[booted]** | Unnamed file in the directory's filesystem, `st_nlink` 0, linkable with `linkat` (apk installs files this way). Read-only `-EINVAL`, not a directory `-ENOTDIR` |
| 4 / 5 / 262 | stat family | fixed | `st_nlink` is the real count (was never below 1): 0 for open unlinked files and `O_TMPFILE` |
| 85 | creat | done **[booted]** | `open(O_CREAT\|O_WRONLY\|O_TRUNC)` |
| 272 | unshare | partial **[booted]** | **Was faking success** (allocated namespace records nothing used). Now: 0 for no flags and for `CLONE_FILES`/`FS`/`SYSVSEM`/`VM`/`SIGHAND`/`THREAD` in a single-threaded process; namespace flags `-EINVAL` (as a kernel built without them), logged once each; unknown bits `-EINVAL` |
| 284 / 290 | eventfd / eventfd2 | done **[booted]** | Counter and `EFD_SEMAPHORE`, `EFD_NONBLOCK`, `EFD_CLOEXEC`; blocking read and write (overflow) waits; `poll`/`epoll`/`select`; shared across `fork`; `/proc/self/fd` shows `anon_inode:[eventfd]` |
| 23 / 270 | select / pselect6 | done **[booted]** | On the same readiness as `poll`; the timeout is updated with the time left; `tv_usec` past a second is folded as on Linux; `pselect6` signal mask; `-EBADF`, `-EINVAL` |
| 271 | ppoll | fixed | The signal mask argument was ignored; it is now used for the wait (same mechanism as `rt_sigsuspend`) |
| 7 / 271 | poll / ppoll | fixed | A signal already pending when the wait starts (unblocked by the temporary mask) now gives `-EINTR`; before, only a signal arriving during the wait did |
| 98 / 100 | getrusage / times | done **[booted]** | `RUSAGE_SELF`, `RUSAGE_THREAD`, `RUSAGE_CHILDREN`: user and system time, `ru_maxrss` (peak working set), `ru_minflt`; children's times are added when they are waited for (grandchildren included). Other `rusage` fields 0 |
| 61 / 247 | wait4 / waitid rusage | fixed | Filled with the collected child's usage (was all zeros) |
| 436 | close_range | done **[booted]** | `CLOSE_RANGE_CLOEXEC`; `CLOSE_RANGE_UNSHARE` in a single-threaded process (`-EINVAL` with threads, logged) |
| 295 / 296 / 327 / 328 | preadv / pwritev / preadv2 / pwritev2 | done **[booted]** | Offset -1 in the `2` forms uses the file position; `RWF_HIPRI`, `RWF_DSYNC`, `RWF_SYNC`; other flags `-EOPNOTSUPP` (logged) |
| 285 | fallocate | partial **[booted]** | Mode 0 (grows the file) and `FALLOC_FL_KEEP_SIZE`; other modes (punch hole, zero range, collapse, insert) `-EOPNOTSUPP`, logged; pipes `-ESPIPE` |
| 132 / 235 / 261 | utime / utimes / futimesat | done **[booted]** | Through the `utimensat` code; whole seconds stored (as `utimensat`) |
| 34 | pause | done **[booted]** | Returns `-EINTR` after a handler runs |
| 135 | personality | partial **[booted]** | Query and `PER_LINUX` (0); anything else `-EINVAL`, logged (`ADDR_NO_RANDOMIZE` and the 32-bit personas are not honoured) |
| 105 / 106 / 113 / 114 / 117 / 119 / 122 / 123 | setuid ... setfsgid | partial **[booted]** | Users are not implemented (`docs/design/linux-users.md` waits for approval): every process is uid/gid 0; setting 0 (or -1, unchanged) succeeds, any other id `-EPERM`, logged. `setfsuid`/`setfsgid` return 0 |
| 115 / 116 | getgroups / setgroups | partial **[booted]** | Only group 0 can be listed; other groups `-EPERM`, logged |
| 140 / 141 | getpriority / setpriority | partial **[booted]** | `PRIO_PROCESS`: nice -20..19 stored and applied to the NT base priority of the process (`8 - nice * 7 / 20`); `PRIO_PGRP`/`PRIO_USER` `-EINVAL`, logged |
| 142-148 | sched_setparam ... sched_rr_get_interval | partial **[booted]** | Everything is `SCHED_OTHER` priority 0; `SCHED_FIFO`/`SCHED_RR` `-EPERM`, `SCHED_BATCH`/`SCHED_IDLE`/`SCHED_DEADLINE` `-EINVAL` (all logged); priority ranges as Linux |

Still `-ENOSYS` (not dispatched): `mount`, `umount2`, `chroot`, `pivot_root`
(waiting for `docs/design/linux-fs-breadth.md` section 4), `mknod`/`mknodat`,
SysV IPC (`shmget` ... `msgctl`, `semtimedop`), POSIX message queues,
`mincore`, `mlock` family, `getdents` (old), `syslog`, `sethostname`/
`setdomainname`, `settimeofday`/`clock_settime`/`adjtimex`, `capget`/`capset`,
`ioprio_*`, `sched_setattr`/`getattr`, `sync_file_range`, `readahead`,
`sendmmsg`/`recvmmsg`, `execveat`, `openat2`, `pidfd_*`, `io_uring_*`,
`epoll_pwait2`, `fchmodat2`, `futex_waitv`, `landlock_*`, the new mount API,
`process_vm_*`, `kcmp`, `bpf`, `perf_event_open`, `userfaultfd`, module calls.

### What Alpine's apk needs (traced on Linux, 2026-11-14)

apk-tools 3.0.9 (`apk.static`), on an Alpine 3.24.4 minirootfs: `info`,
`add` of a local package (runs the busybox trigger), `del`. 55 distinct
system calls as root; all present except **`chroot`**, **`mount`**. To run a
package script it does `unshare(0)` (probe), `unshare(CLONE_NEWNS)`,
`mount(MS_REC|MS_PRIVATE)` on `/`, two recursive bind mounts (`/proc`,
`/dev` into the target root, one read-only), `chroot`, then `execve` of
`/bin/sh` in the target. Files are written with `O_TMPFILE` and named with
`linkat(AT_SYMLINK_FOLLOW)` (now done). Running scripts needs the mount
namespace, bind mounts and `chroot` of `docs/design/linux-fs-breadth.md`
section 4 (steps 2 and 5).

## AF_INET sockets, UDP and TCP (2026-11-19, tests `l19_inet.c` 35 checks and `l20_tcp.c` 63 checks; the same binaries on Linux 7.3 are the reference)

Implemented in `ntoskrnl/tmabi/tmabi_linux_inet.c` on the NT network stack
through AFD (`docs/design/linux-net.md`, section 3.2a for how). Run with
`tests/net/inet_run.sh` (needs a network card in QEMU, so not part of
`tests/linux-abi/run.sh`).

| Call / feature | Status | Notes |
|---|---|---|
| `socket(AF_INET, SOCK_DGRAM / SOCK_STREAM)` | done | `SOCK_NONBLOCK`, `SOCK_CLOEXEC`; `SOCK_RAW` `-EPERM` (logged) until users and jails; other types `-ESOCKTNOSUPPORT` |
| `bind`, `getsockname`, `getpeername` | done | autobind on `sendto`, `connect`, `listen` |
| `connect` (TCP) | done | blocking, non-blocking (`-EINPROGRESS`, `-EALREADY`, `SO_ERROR`), refused `-ECONNREFUSED`, interrupted by signals, `SO_SNDTIMEO` |
| `listen`, `accept`, `accept4` | done | `SO_ACCEPTCONN`; non-blocking accept |
| `send*`/`recv*`/`read`/`write`/`readv`/`writev`/`sendmsg`/`recvmsg` | done | `MSG_PEEK`, `MSG_DONTWAIT`, `MSG_WAITALL`, `MSG_TRUNC` (UDP), `MSG_NOSIGNAL`; `SIGPIPE`; `SO_RCVTIMEO`; control data refused |
| `shutdown` | done | half-close; `SHUT_WR` sends FIN after queued data |
| `close` (TCP) | done | graceful in the background (60 s limit), as Linux |
| `poll`/`epoll`/`select` | done | bits per TCP state measured on Linux |
| `FIONREAD` | done | |
| options | partial | `SO_TYPE/DOMAIN/PROTOCOL/ERROR/ACCEPTCONN/REUSEADDR/SNDBUF/RCVBUF/RCVTIMEO/SNDTIMEO`, `IP_TTL` (read), `IPV6_V6ONLY` (read); `TCP_NODELAY`, `TCP_CORK`, `SO_LINGER`, `SO_KEEPALIVE` on TCP, multicast: `-ENOPROTOOPT`, logged (apk asks for `TCP_CORK` and carries on) |
| `socketpair(AF_INET)` | `-EOPNOTSUPP` | as Linux |
| AF_INET6 | partial | code paths exist (`\Device\Tcp6`, `Udp6`), not tested |
| `/etc/resolv.conf`, `/etc/hosts` | done | generated from the NT settings (DHCP DNS); a program that writes the file keeps it |
| `/proc/net/*`, interface `ioctl`s, netlink | ENOSYS / missing | networking step 4 and L9 |

Fixed 2026-11-20: **a TCP port stayed in use after its listening socket was
closed** (`l20` "port is free after closing a listener"; now 63/63). AFD's
bind returns a second handle to the TDI address object in the caller's handle
table (MSAFD keeps it and closes it in `closesocket`); the personality never
closed it, so the address object, its port and the TCP listener lived until
the process exited. The personality now closes it right after the bind.
Windows programs were not affected.

Programs checked: busybox `nslookup`, `wget` (1 MiB, checksum), Alpine
`apk.static` 3.0.9 `update`/`add` (with a dependency)/`del` from an HTTP
repository (`tests/net/apk_net.sh`, 12/12, same on Linux), on both e1000e and
virtio-net.

## System-wide /proc files and /sys/devices/system/cpu (2026-11-20, test `l21_procsys.c`, 51 checks; the same binary on Linux 7.3 is the reference)

Implemented in `ntoskrnl/tmabi/tmabi_linux_procsys.c`; regenerated each time
the file is opened. The test checks formats and that values agree with each
other (`sched_getaffinity`, `sysinfo`, a fork), not the values themselves.

| File | Status | Notes |
|---|---|---|
| `/proc/meminfo` | partial | `MemTotal`, `MemFree`, `MemAvailable` (= free pages), `CommitLimit`, `Committed_AS`, `Hugepagesize` real; the other 24 listed keys are 0 (no source yet); Linux's layout (key to column 16, value 8 wide) |
| `/proc/cpuinfo` | partial | one block per CPU from CPUID and the KPRCB (vendor, family, model, stepping, model name, MHz, L2 size, flags, clflush, address sizes); AVX-family flags only when XCR0 enables the state, as Linux; topology simplified (one package, one thread per core); `bogomips` = 2 x MHz; no `microcode`, `bugs`, `vmx flags` lines |
| `/proc/stat` | partial | per-CPU user, system, idle, irq, softirq (NT DPC time) in USER_HZ; `nice`, `iowait`, `steal`, `guest` 0; `intr` total only; `ctxt`, `btime` real; `processes` counts Linux forks and threads since boot; `procs_running` counts busy CPUs (ready threads not counted); `procs_blocked` 0 |
| `/proc/uptime` | done | idle is the sum over CPUs, as Linux |
| `/proc/loadavg` | partial | load averages are 0.00 (not measured yet; `sysinfo` says 0 as well); running/total threads and last pid real |
| `/proc/filesystems` | done | the types `mount` accepts: sysfs, tmpfs, proc, devtmpfs, devpts |
| `/sys/devices/system/cpu/{online,possible,present}`, `cpu<N>/` | done | `cpu<N>/online` for N > 0 |
| `/proc/sys`, `/proc/partitions`, `/proc/net`, `/proc/kmsg` | missing | `sysctl`, `fdisk -l`, `ip`, `dmesg` still fail |

## AF_UNIX sockets (2026-11-14, test `l16_unix.c`, 100 checks; the same binary on Linux 7.3 is the reference)

Implemented in `ntoskrnl/tmabi/tmabi_linux_socket.c` (replaces the stream-only
code that was in `tmabi_linux_event.c`; rows of older sections about sockets
are replaced by these).

| Number | Syscall | Status | Notes |
|---|---|---|---|
| 41 | socket | partial **[booted]** | `AF_UNIX` `SOCK_STREAM`, `SOCK_DGRAM`, `SOCK_SEQPACKET`; `SOCK_RAW` becomes `SOCK_DGRAM` as on Linux; `SOCK_NONBLOCK`, `SOCK_CLOEXEC`. `AF_INET`/`AF_INET6` (tmabi_linux_inet.c); `AF_NETLINK` with `NETLINK_KOBJECT_UEVENT` (tmabi_linux_netlink.c; other netlink protocols `-EPROTONOSUPPORT`, logged once). Other families `-EAFNOSUPPORT` (logged once) |
| 53 | socketpair | done **[booted]** | All three types; both ends connected, `SO_PEERCRED` set; `-EFAULT` leaves no descriptors behind |
| 49 / 50 | bind / listen | done **[booted]** | Path names (socket file in TMFS, mode from the umask), abstract names (leading NUL, no file, freed on close), autobind (`addrlen` 2: `"\0"` and 5 hex digits). `listen` on datagram sockets `-EOPNOTSUPP`, on unbound ones `-EINVAL`; backlog capped at 4096 |
| 42 | connect | done **[booted]** | Stream and seqpacket to a listener (blocks when the backlog is full unless non-blocking or `SO_SNDTIMEO`); datagram connect sets the default peer, `AF_UNSPEC` disconnects. `-ENOENT` (no path), `-ECONNREFUSED` (not a socket, nobody bound or listening), `-EPROTOTYPE` (other type), `-EISCONN` |
| 43 / 288 | accept / accept4 | done **[booted]** | Peer address is the client's bound name or the unnamed address (length 2); the new socket has the listener's name |
| 44 / 45 | sendto / recvfrom | done **[booted]** | Datagram addresses, `recvfrom` of an unbound sender gives length 0 |
| 46 / 47 | sendmsg / recvmsg | done **[booted]** | `SCM_RIGHTS` (up to 253 descriptors, `MSG_CMSG_CLOEXEC`, `MSG_CTRUNC` and the extra descriptors closed when the control buffer is short; a stream read stops after the data that carried descriptors), `SCM_CREDENTIALS` sent explicitly or received with `SO_PASSCRED` (another pid only for uid 0), `msg_name`, `MSG_TRUNC`/`MSG_CTRUNC` in `msg_flags`. Unknown `SOL_SOCKET` control types `-EINVAL` |
| | send/recv flags | done **[booted]** | `MSG_PEEK` (also peeks descriptors), `MSG_DONTWAIT`, `MSG_WAITALL`, `MSG_TRUNC`, `MSG_NOSIGNAL`, `MSG_CMSG_CLOEXEC`. `MSG_OOB` `-EOPNOTSUPP` (logged once; Linux 5.15+ supports it on stream sockets) |
| 48 | shutdown | done **[booted]** | `SHUT_RD`, `SHUT_WR`, `SHUT_RDWR`, passed to the peer of a stream or seqpacket socket (peer reads end of file, writes `-EPIPE`) |
| 51 / 52 | getsockname / getpeername | done **[booted]** | Short buffers get the real length; `-ENOTCONN` without a peer |
| 54 / 55 | setsockopt / getsockopt | partial **[booted]** | `SOL_SOCKET`: `SO_TYPE`, `SO_DOMAIN`, `SO_PROTOCOL`, `SO_ERROR`, `SO_ACCEPTCONN`, `SO_PEERCRED`, `SO_PASSCRED`, `SO_SNDBUF`/`SO_RCVBUF` (doubled, capped as Linux's defaults), `SO_*BUFFORCE`, `SO_RCVTIMEO`/`SO_SNDTIMEO` (old and new), `SO_RCVLOWAT` (honoured by stream reads), `SO_REUSEADDR`, `SO_KEEPALIVE`, `SO_BROADCAST`, `SO_OOBINLINE`, `SO_PRIORITY`, `SO_LINGER`, `SO_PASSSEC` (stored; they have no effect on Linux AF_UNIX either). `SO_PEEK_OFF` set `-EOPNOTSUPP`; other options `-ENOPROTOOPT`, other levels `-EOPNOTSUPP`; all logged once |
| 0 / 1 / 19 / 20 on sockets | read / write / readv / writev | done **[booted]** | `writev` on a datagram or seqpacket socket is one message; a zero-length `read` of a datagram socket takes one datagram; `SIGPIPE` on `write`, `writev`, `sendto`, `sendmsg` (not with `MSG_NOSIGNAL`) |
| 16 on sockets | ioctl | partial **[booted]** | `FIONREAD`/`SIOCINQ` (stream: queued bytes; datagram: next message), `TIOCOUTQ`/`SIOCOUTQ`; others `-ENOTTY` |
| | poll / epoll | done **[booted]** | `POLLIN`, `POLLOUT`, `POLLHUP`, `POLLRDHUP` as Linux reports them (a stream whose peer closed is `POLLIN\|POLLOUT\|POLLHUP`) |

Limits: 212992 bytes queued per receiving socket (Linux's default buffer),
512 datagrams per queue, datagrams up to 212960 bytes (`-EMSGSIZE` above).
Waits poll every 10 ms like the rest of the personality, and are restarted
after a signal (`-ERESTARTSYS`) unless a socket timeout is set.

Not done: `AF_INET`/`AF_INET6` (roadmap step 8), `AF_NETLINK`, `sendmmsg`/
`recvmmsg`, `MSG_OOB`, `SO_PEEK_OFF`, `SO_PEERSEC`/`SO_PEERGROUPS`,
`SCM_PIDFD`. **No garbage collector for descriptors in flight**: a socket sent
over itself (or a ring of sockets sent to each other) with `SCM_RIGHTS` and then
closed is never freed (Linux collects these cycles).

**Pipe fix (same day)**: a blocked pipe read, write or splice interrupted by
any signal returned 0 (end of file) because the NT status for an alerted wait
counts as success. It now returns `-ERESTARTSYS`: restarted when the signal
has no handler or has `SA_RESTART`, `-EINTR` otherwise. This made command
substitution in the busybox shell randomly come back empty (`stat-type`,
`while-read`).

## Terminals, job control, signal frames (ladder L2, 2026-11-12, later)

Design: `docs/design/tty-bringup.md`, `docs/design/linux-fork.md` section 8.
Tests, all run on real Linux as the reference and booted on TimeOS:
`tests/linux-abi/l4_signal.c` (34 checks), the terminal session
`term_script.txt` (22 expected lines, from `term_host.py` on Linux), and
`bb_test.sh` (now 157 checks, with `kill -1`).

**Result: busybox `sh` runs interactively on a terminal** (prompt, line
editing, Ctrl-C, Ctrl-Z, `jobs`, `fg`, `bg`, background jobs stopped on
terminal input, `trap`, `read`).

| # | Syscall / interface | Status | Notes |
|---|---------|--------|-------|
| 16 | ioctl on a terminal | partial **[booted]** | `TCGETS`, `TCSETS`/`W`/`F`, `TCGETS2`, `TCSETS2`/`W2`/`F2`, `TIOCGWINSZ`, `TIOCSWINSZ`, `TIOCGPGRP`, `TIOCSPGRP`, `TIOCSCTTY`, `TIOCNOTTY`, `TIOCGSID`, `FIONREAD`, `TIOCOUTQ`, `TCFLSH`, `TCSBRK`, `TCXONC`; others `-ENOTTY` (logged) |
| 0 / 1 | read / write on a terminal | done **[booted]** | Canonical and raw (`VMIN`/`VTIME`), echo, erase/kill/word-erase/EOF, CR/NL, output `ONLCR`. Background read: `SIGTTIN` (or `-EIO` if ignored/blocked); background write with `TOSTOP`: `SIGTTOU` |
| | `/dev/tty`, `/dev/pts/N` | partial **[booted]** | `/dev/tty` is the controlling terminal. `/dev/ptmx` for Linux programs is not wired to this yet |
| 62 | kill | done **[booted]** | Now also `pid == -1`: every Linux process but the caller and init. A zombie accepts signals (0), a reaped process gives `-ESRCH` |
| 13 / 15 | rt_sigaction / rt_sigreturn | done **[booted]** | Linux `rt_sigframe`: full `ucontext`, `siginfo`, FPU area; every register a system call keeps comes back, `xmm0`-`xmm15` and `mxcsr` included; handlers may change the context |
| | stop / continue | done **[booted]** | `SIGSTOP`, `SIGTSTP`, `SIGTTIN`, `SIGTTOU` stop the process, `SIGCONT` continues it; `SIGCHLD` to the parent unless `SA_NOCLDSTOP` |
| 61 / 247 | wait4 / waitid | partial **[booted]** | Now `WUNTRACED`/`WSTOPPED` and `WCONTINUED` reports (`CLD_STOPPED`, `CLD_CONTINUED`) |
| 109 | setpgid | done | Real rules: self or own child, session leaders `-EPERM` |
| 89 / 267 | readlink of `/proc/self/fd/N` | partial **[booted]** | Path, `/dev/pts/N`, `pipe:[ino]`, `socket:[ino]`, `anon_inode:[...]`; own descriptors only |
| | `/proc/<pid>/stat` state | done | `T` for a stopped process |

Signals at any time (2026-11-12, **[booted]**): a signal sent to a process
that runs user code without system calls interrupts it and runs the
handler; every register comes back after it (all general registers,
`xmm0`-`xmm15`, `mxcsr`, `rcx` and `r11` included). CPU exceptions run
`SIGSEGV`/`SIGBUS`/`SIGFPE`/`SIGILL`/`SIGTRAP` handlers with Linux's
`si_code`, `si_addr`, `trapno`, `err` and `cr2`. Design:
`docs/design/linux-fork.md` §8, "Delivery at any time".

Sender details (2026-11-13, **[booted]**): `siginfo` and `signalfd` carry
`si_code` (`SI_USER`, `SI_TKILL`, `SI_KERNEL`, `CLD_*`), `si_pid`, `si_uid`
and for `SIGCHLD` `si_status`.

Not done: terminals
`tty1`-`tty9`.

## Busybox shell set (ladder L1 and L2, 2026-11-12)

**Result: static musl busybox 1.35.0 passes 156 of 156 checks on TimeOS**
(`tests/linux-abi/bb_test.sh`, booted in QEMU). The same script with the same
binary on real Linux is the reference and passes 156 of 156
(`tests/linux-abi/bb_host.sh`). The checks cover the shell itself, running
programs, files, directories, hard and symbolic links, text tools (`grep sed
sort awk cut tr xargs`), pipes and redirection, background jobs, `wait`,
`kill`, `trap`, `timeout`, scripts with and without `#!`, `/proc/<pid>` (`ps`,
`pidof`, `killall`), process groups, `tar`, `gzip`, `umask`, `touch -d`.

The checklist of system calls comes from tracing that run on real Linux with
`tests/linux-abi/sctrace.c` (a small `ptrace` tool; `strace` is not installed
on the build machine): **59 distinct calls**. On TimeOS two of them are
refused and busybox carries on: until 2026-11-14 `sendfile` (40, now done;
`cat` fell back to `read`/`write`) and, until 2026-11-13, `madvise` (28, now partial). Everything else in the list is `done` or
`partial` in the tables of this file.

Added or changed for it (each was a failing check first):

| # | Syscall | Status | Notes |
|---|---------|--------|-------|
| 62 | kill | partial | Another process, the caller, or a process group (`pid` 0 or negative). `kill(-1, ...)` is `-ENOSYS`. A process that has ended but is not reaped yet gives `-ESRCH` (Linux: 0) |
| 130 | rt_sigsuspend | done | New. The old mask comes back when the handler returns |
| 13 / 14 / 15 | rt_sigaction / rt_sigprocmask / rt_sigreturn | partial | Handlers run for signals from other processes, `SIGCHLD`, `SIGPIPE` and CPU faults, at any time (also while the target runs user code). `SA_RESTART` restarts `read`, `write`, `readv`, `writev`, `wait4`, `waitid`. No queueing; `sigaltstack` and `SA_ONSTACK` work; `siginfo` has `si_code`, `si_pid`, `si_uid`, `si_status` |
| 1 / 20 | write / writev | done | `-EPIPE` now also raises `SIGPIPE` |
| 22 / 293 | pipe / pipe2 | done | 2026-11-28: `O_CLOEXEC` now marks both ends close-on-exec (was ignored: no pipe end was ever closed by `execve`, so Dinit never saw a service's exec succeed) and `O_NONBLOCK` makes both ends non-blocking (was ignored too); unknown flags `-EINVAL`; test `l41_pipe_cloexec.c` (9/9 on Linux 7.3 and TimeOS). Blocking reads and writes wait for as long as the other end exists (was: gave up after 1 s). A blocking write returns when everything is written. `O_NONBLOCK` gives `-EAGAIN`. Signals interrupt the wait (`-EINTR`) |
| 59 | execve | partial | `#!` scripts (interpreter, one optional argument, up to 4 levels). Still static ELF only |
| 2 / 257, 4, 21, 80, ... | every path lookup | done | Symbolic links are followed (40 at most, `-ELOOP`); `lstat`, `readlink`, `unlink`, `rename`, `rmdir` and `AT_SYMLINK_NOFOLLOW` act on the link itself. A file in the middle of a path gives `-ENOTDIR` |
| 89 / 267 | readlink / readlinkat | done | 267 is new |
| 83 / 84 | mkdir / rmdir | partial | A trailing slash is accepted (`mkdir -p` needs it). `mkdir` honours the umask |
| 87 / 82 | unlink / rename | partial | Fixed: removing a name freed memory that the caller and open files still used. A file removed while open stays readable until closed |
| 217 | getdents64 | done | Entries removed or added during a listing no longer upset it (`rm -r` of a large directory) |
| 95 | umask | done | Stored per process, inherited by fork and exec, applied by `open(O_CREAT)` and `mkdir` (was: a stub returning 0) |
| 16 | ioctl | partial | Anything that is not the console gives `-ENOTTY`, so `isatty()` is right for pipes and files (was: every descriptor looked like a terminal) |
| 280 | utimensat | partial | New. Path or descriptor form, `UTIME_NOW`, `UTIME_OMIT`; whole seconds only |
| 99 | sysinfo | partial | New. Uptime, total and free memory, process count; the rest 0 |
| | `/proc/<pid>` | partial | New: `stat`, `status`, `cmdline`, `comm`, `exe` for every Linux process, removed when it ends. `/proc/self` works as a path prefix but is not listed. Linux processes only. Unknown `stat` fields are 0 |

Unknown system calls are now logged once per call number per boot, with the
pid and program (was: every time, which flooded the log).

Not covered by this test, known missing: an interactive shell (the console
has no keyboard input; terminals are the tty work in `docs/tty/`), job control
(`SIGTSTP`, `SIGSTOP`, `SIGCONT`, `fg`/`bg`), `kill(-1)`, threads, dynamic
busybox, `mount`, networking applets, real user ids (everything is uid 0).

### busybox in the image

busybox is not in the source tree. Build option `TM_BUSYBOX_BINARY` (CMake, or
menuconfig under "Compatibility layers"; needs `ENABLE_TM_DINIT`) takes the
path of a static x86-64 busybox. The kernel copies it to `/bin/busybox` of the
in-memory root at boot and the Dinit service `busybox-install`
(`boot/tminit/with-busybox/`) runs `busybox --install /bin`, which makes the
applet hard links. Without the option the Linux root has no shell.

## Busybox L1 set, first pass (2026-11-10; rows above replace matching rows here)

| # | Syscall | Status | Notes |
|---|---------|--------|-------|
| 0 | read **[booted]** | done | pipes, files, tty; directories give `-EISDIR` |
| 1 | write **[booted]** | done | fixed: source buffer was probed for *write*, so `.rodata` strings gave `-EFAULT` |
| 2 / 257 | open / openat **[booted]** | partial | resolves relative to cwd now (was always `/`); `dfd` other than `AT_FDCWD` still ignored; no symlink following |
| 3 | close | done | refcounted; last close of a pipe end now gives EOF / `EPIPE` |
| 4 / 6 | stat / lstat **[booted]** | done | real `struct stat` (was all zeros); no symlink following, so stat = lstat |
| 5 | fstat **[booted]** | done | pipes report `S_IFIFO` |
| 7 | poll | partial | pipes report real readiness; files and tty always ready; 10 ms polling loop, interruptible |
| 8 | lseek **[booted]** | done | `-ESPIPE` on pipes and tty (was: always returned 0) |
| 9-11 | mmap, mprotect, munmap | partial **[booted]** | 4 KB granularity on NT placeholders, per-process mapping table (`tmabi_linux_mmap.c`, design `docs/design/linux-mmap.md` step 1). Partial `munmap`, `mprotect` of single pages (`-ENOMEM` over a hole), `MAP_FIXED` over a mapping and at non-64 KB addresses, `MAP_FIXED_NOREPLACE` (`-EEXIST`), hint addresses, inherited by `fork`. File `MAP_PRIVATE` reads at the given offset without moving the file position, tail zero-filled. `MAP_SHARED \| MAP_ANONYMOUS` is a page-file section mapped over placeholders and inherited by `fork` (shared both ways, also after a partial `munmap`/`mprotect`; design step 2). `/proc/<pid>/maps` gives device and inode for file mappings and `/dev/zero (deleted)` for shared anonymous ones. `MAP_SHARED` file mappings (read and write) are views of the file's own page-file section: stores reach `read`/`pread`, `write`/`pwrite`/`ftruncate` reach every mapping, a forked child and a second mapping share the pages, the file can grow under a mapping. A read-only descriptor refuses `PROT_WRITE` with `-EACCES` (`mmap` and `mprotect`), as on Linux; generated `/proc` files give `-ENODEV`. Differences: pages of a shared mapping beyond the end of the file read as zero instead of raising `SIGBUS`; `MAP_PRIVATE` file mappings are still copies made at map time (so they do not see later writes to the file, which Linux shows until the page is written). Not yet: `MAP_SHARED` over part of a private mapping that is still partly in use (`-ENOMEM`, logged), `MAP_HUGETLB` (`-EINVAL`). Test `l7_mmap` 90/90 on Linux and TimeOS |
| 26 | msync **[booted]** | done | checks flags (`MS_ASYNC` with `MS_SYNC`: `-EINVAL`) and that the range is mapped (`-ENOMEM`); nothing to write back, since TMFS files are memory and every mapping is the file |
| 12 | brk | partial | never grows (returns old break, libc falls back to mmap) |
| 17 / 18 | pread64 / pwrite64 **[booted]** | done | regular files; position unchanged; `-ESPIPE` on pipes and terminals |
| 13 | rt_sigaction **[booted]** | done | stores handler, flags, restorer, mask (was: handler only, flags read at the wrong size) |
| 14 | rt_sigprocmask | partial | not reviewed in this pass |
| 15 | rt_sigreturn **[booted]** | partial | restores registers and mask; RIP/RSP clamped to user space; frame is not the Linux `rt_sigframe` layout, so handlers must not inspect `ucontext` |
| 16 | ioctl | partial | tty ioctl numbers need checking (TMFS_AUDIT.md item 19) |
| 19 / 20 | readv / writev **[booted]** | done | new; musl stdio depends on these |
| 21 / 269 / 439 | access / faccessat / faccessat2 **[booted]** | done | was: fake success with the path read as a `UNICODE_STRING` |
| 22 / 293 | pipe / pipe2 | partial | blocking reads time out after 1 s (TMFS_AUDIT.md item 18) |
| 32 / 33 / 292 | dup / dup2 / dup3 | done | `dup3(fd, fd)` is `-EINVAL`; new fd never inherits `FD_CLOEXEC` |
| 35 / 230 | nanosleep / clock_nanosleep **[booted]** | done | new real sleeps; 230 used to run `clock_getres` code. `TIMER_ABSTIME` gives `-EINVAL` |
| 56 / 57 / 58 | clone / fork / vfork | ENOSYS | the old code started the child as a **kernel** thread at the user RIP. Disabled until the Phase 3 fork design. Means `sh` can only run builtins |
| 59 | execve | partial | needs a rewrite in Phase 3 (modifies the caller's argv/envp arrays in place) |
| 60 / 231 | exit / exit_group | partial | |
| 61 | wait4 | partial | nothing to wait for without fork |
| 62 | kill | partial | self only; other pids `-ENOSYS` (was: fake success) |
| 63 | uname | partial | |
| 72 | fcntl **[booted]** | done | `F_DUPFD(_CLOEXEC)`, `F_GETFD/SETFD`, `F_GETFL/SETFL`, seals and record locks (see the 2026-11-14 table); leases `-EINVAL` (was: fake success for every command) |
| 79 / 80 / 81 | getcwd / chdir / fchdir | partial | chdir now relative to cwd; fchdir new |
| 82-93 | rename, mkdir, rmdir, link, unlink, symlink, readlink, chmod, chown | partial | now relative to cwd; unlink/rename refcount bugs (TMFS_AUDIT.md item 9) |
| 95 | umask | stub | returns 0, does not store the mask |
| 102-108 | getuid, getgid, geteuid, getegid | done | everything is uid 0 for now |
| 157 | prctl | partial | See the 2026-11-14 table (was: `-EINVAL` for all options) |
| 158 | arch_prctl **[booted]** | done for `ARCH_SET_FS`/`GET_FS` | FS base per thread, restored on syscall return, interrupt return and context switch |
| 217 | getdents64 | partial | |
| 218 | set_tid_address | done **[booted]** | Stores the address; cleared and futex-woken when the thread ends. Returns the thread id |
| 228 / 229 | clock_gettime / clock_getres **[booted]** | done | 2026-11-14: `REALTIME`, `MONOTONIC` (unbiased: stops while suspended), `MONOTONIC_RAW`, `BOOTTIME`, `TAI` (offset 0), the `_ALARM` clocks: precise (the performance counter, 100 ns resolution); `_COARSE`: the clock tick (resolution = tick). `PROCESS_CPUTIME_ID`, `THREAD_CPUTIME_ID` and the CPU clocks of other processes and threads (`clock_getcpuclockid` encoding): tick-based run times. Unknown clocks `-EINVAL`. The vDSO serves the coarse clocks and `time` itself and passes the precise ones to the system call (user mode cannot read the HAL's counter scale yet) |
| 262 | newfstatat **[booted]** | done | honours `dfd`, `AT_EMPTY_PATH`, `AT_SYMLINK_NOFOLLOW` |
| 271 | ppoll | partial | was numbered 270 (that is `pselect6`) |
| 302 | prlimit64 | done | self only |

Not implemented at the time of this list (later implemented: see the tables
above and below): `pselect6` (270), `epoll_*`, `getgroups` (115).

## Dinit set (ladder L5 target, started early on owner request, 2026-11-11)

Reference: a syscall trace of static glibc Dinit 0.23.0 on real Linux
(`tests/tminit/`, 37 distinct calls for the three internal services in
`boot/tminit/dinit.d`, no `fork`). Rows below were added or changed for it.
Code: `ntoskrnl/tmabi/tmabi_linux_event.c`.

| # | Syscall | Status | Notes |
|---|---------|--------|-------|
| 228 | clock_gettime | done | Was: every clock returned wall time. Now `CLOCK_REALTIME`(`_COARSE`) is Unix time, `CLOCK_MONOTONIC`(`_RAW`, `_COARSE`) and `CLOCK_BOOTTIME` are time since boot, other clocks `-EINVAL` |
| 257 | openat | partial | Now honours a directory fd (was: always relative to cwd). `O_CREAT` is still cwd-relative. Opening a socket file gives `-ENXIO` |
| 213 / 291 | epoll_create / epoll_create1 | done | |
| 233 | epoll_ctl | partial | ADD, MOD, DEL; `EPOLLONESHOT`; regular files give `-EPERM`. Nested epoll `-EINVAL`. `EPOLLEXCLUSIVE` and `EPOLLWAKEUP` are ignored (single waiter, no suspend) |
| 232 / 281 | epoll_wait / epoll_pwait | partial | Polls every 10 ms. `EPOLLET` reports a not-ready to ready change only. `epoll_pwait` with a signal mask is `-ENOSYS` |
| 283 / 286 / 287 | timerfd_create / settime / gettime | partial | `CLOCK_REALTIME`, `CLOCK_MONOTONIC`, `CLOCK_BOOTTIME`; relative and `TFD_TIMER_ABSTIME`; 10 ms granularity through epoll. `TFD_TIMER_CANCEL_ON_SET` `-EINVAL` |
| 282 / 289 | signalfd / signalfd4 | partial | Reads pending blocked signals of the calling process. Only `ssi_signo` is filled in |
| 41 | socket | partial | `AF_UNIX` `SOCK_STREAM` only. Other families `-EAFNOSUPPORT`, other types `-ESOCKTNOSUPPORT` |
| 49 / 50 | bind / listen | partial | Path names only, abstract addresses `-EINVAL`. The socket file appears in TMFS |
| 42 | connect | partial | Completes at once like Linux. No listener: `-ECONNREFUSED`. Backlog full: `-EAGAIN` |
| 43 / 288 | accept / accept4 | partial | Peer address is always the unnamed address |
| 0 / 1 / 19 / 20 on sockets | read / write / readv / writev | partial | 64 KiB buffer per direction. Write after the peer closed: `-EPIPE`, `SIGPIPE` is not raised yet |
| 202 | futex | partial **[booted]** | `WAIT`, `WAKE`, `WAIT_BITSET`, `WAKE_BITSET`, `REQUEUE`, `CMP_REQUEUE`, `WAKE_OP`, `FUTEX_CLOCK_REALTIME`, absolute and relative timeouts, `-EINTR` on a signal. Shared futexes are keyed by (shared mapping, offset) for use between processes: tested with `FUTEX_WAIT` in a forked child and `FUTEX_WAKE` in the parent on `MAP_SHARED \| MAP_ANONYMOUS` memory (`l7_mmap`). PI operations `-ENOSYS` |
| 318 | getrandom | done | See the 2026-11-14 table |

(`set_robust_list`, `readlinkat` and `rseq` are implemented now. The only
`-ENOSYS` in a full test run: `clone3` with `CLONE_CLEAR_SIGHAND` from glibc's
`posix_spawn`, which falls back to `clone`.) `prctl(PR_SET_CHILD_SUBREAPER)` works since 2026-11-14.

### Dinit starting a program (2026-11-12)

With `TM_INIT_MODE=DINIT` Dinit runs `/usr/sbin/tm-ntsession -r 3` as a
`process` service with `ready-notification = pipefd:3`. Calls Dinit makes for
that, all seen working in the boot log (`tests/tminit/run.sh`): `pipe2`
(`O_CLOEXEC` and plain), `fork`, `rt_sigprocmask`, `dup2`, `chdir`, `close`,
`openat("/dev/null")`, `setsid`, `execve`, then `epoll` on the two pipe read
ends. No system call trace from real Linux was taken for this step (`strace`
is not installed on the build machine); the same binaries and service files
were run on real Linux and the `dinitctl list` output compared instead.

A service that exits is covered since the busybox work (2026-11-12, later):
Dinit runs the scripted service `busybox-install`, learns of its end through
`SIGCHLD` on its signalfd and reaps it with `waitid`; `dinitctl list` shows it
started. Not covered yet: Dinit stopping a service (`kill` to another process
exists now, but `dinitctl stop` has not been tried), `socketpair`.

TimeOS-only interface (not Linux): the character device `/dev/tminit`, see
`docs/design/dinit-init.md` stage 2.

Fixed on the way: `/usr/bin`, `/usr/sbin`, `/usr/share` and `/usr/local` did
not exist in the in-memory root (`/usr` was created twice and the second
attempt skipped its subdirectories).

## Fork and exec set (ladder L2, 2026-11-12)

Design: `docs/design/linux-fork.md`. Code: `ntoskrnl/tmabi/tmabi_linux_fork.c`,
`tmabi_linux_exec.c`. Tests: `tests/linux-abi/l2_fork.c` (30 checks) and
`l3_exec.c` (12 checks); the same binaries on real Linux are the reference.
All pass on both.

| # | Syscall | Status | Notes |
|---|---------|--------|-------|
| 57 | fork | done **[booted]** | Copy-on-write clone, own fd table, integer and SSE registers kept. x87 stack not copied |
| 58 | vfork | done **[booted]** | Copy-on-write child; the parent sleeps until the child execs or exits and then gets every page the child changed, so it sees what shared memory would show (`docs/design/linux-fork.md` §4). `clone`/`clone3` with `CLONE_VM \| CLONE_VFORK` (glibc `posix_spawn`, `system`, `popen`) work the same way |
| | terminal job-control restart | done **[booted]** | A read/write/ioctl stopped by `SIGTTIN`/`SIGTTOU` is made again after `SIGCONT` (internal `ERESTARTSYS`), `-EINTR` only if a handler without `SA_RESTART` runs |
| 131 | sigaltstack | done **[booted]** | Per thread; `SA_ONSTACK` handlers run on it (stack overflows can be caught); `SS_ONSTACK` while on it, `SS_AUTODISARM`; `rt_sigreturn` restores the settings from `uc_stack`; kept by fork, cleared by execve |
| 273 / 274 | set_robust_list / get_robust_list | done **[booted]** | At thread end (and execve) every robust futex still owned gets `FUTEX_OWNER_DIED` and a waiter is woken: glibc's robust mutexes return `EOWNERDEAD` |
| | `/proc/<pid>/task/<tid>/` | partial **[booted]** | `stat` and `status` per thread; `Threads:` and `num_threads` are the real count |
| 56 | clone | partial **[booted]** | Threads: `CLONE_VM \| CLONE_SIGHAND \| CLONE_THREAD` with `CLONE_FS`, `FILES`, `SYSVSEM`, `SETTLS`, `PARENT_SETTID`, `CHILD_SETTID`, `CHILD_CLEARTID`, `DETACHED` (the glibc and musl set). Processes: the fork forms. `CLONE_VM` without `CLONE_THREAD` (`posix_spawn`'s `CLONE_VFORK`), namespaces and `CLONE_PIDFD`: `-ENOSYS` |
| 435 | clone3 | partial **[booted]** | Same forms as `clone` (glibc 2.34+ uses it for `pthread_create`); `set_tid`, `cgroup`, pidfd `-ENOSYS` |
| 186 | gettid | done **[booted]** | The first thread's id is the process id; other threads have their own |
| 60 | exit | done **[booted]** | Ends the calling thread; the last thread ending ends the process |
| 234 / 200 | tgkill / tkill | done **[booted]** | A signal for one thread; default actions still act on the whole process |
| 59 | execve | partial **[booted]** | Rewritten. Static ELF from TMFS only; argv, envp, close-on-exec, error codes checked. No `#!` scripts, 256 arguments and 256 KiB of strings at most |
| 61 | wait4 | partial **[booted]** | Exited and killed children, `WNOHANG`. No stopped or continued reports, no process groups, rusage is zeros |
| 247 | waitid | partial **[booted]** | `P_ALL`, `P_PID`; `WEXITED`, `WNOHANG`, `WNOWAIT`. siginfo: signo, code, pid, status |
| 60 | exit | done **[booted]** | Was: left the process alive with its files open |
| 231 | exit_group | done **[booted]** | Records the status for the parent |
| all | register preservation | done **[booted]** | Every Linux syscall now keeps `xmm0`-`xmm15` (was: `xmm0`-`xmm5` lost) |

Known failures: none in these two tests.

Still not implemented: `socketpair`, `reboot`. (Programs in the Linux root,
`kill` to another process and `SIGCHLD` handlers were added later the same
day, see "Busybox shell set".)

## Runtime fixes in this pass that busybox depends on

- Per-process file descriptor tables (was one global table for every Linux
  process). Inherited across `execve`, close-on-exec honoured.
- New Linux processes get stdin/stdout/stderr on the tty. Before, the table
  reserved fds 0-2 and then failed to install them, and the hook that did it
  was never called.
- Auxiliary vector entries are 16 bytes (were 8 because `long` is 32-bit in
  this kernel), so libc can read `AT_PHDR`, `AT_RANDOM`, and the rest.
- Per-process Linux data is zeroed at creation (was uninitialised pool:
  signal handlers, seccomp mode and the dynlink pointer were garbage).
- Dynamic symbol lookup no longer spins forever on an undefined symbol.

## LTP pass rate

Not run yet.

## Audit fixes (2026-11-20)

These rows replace the earlier ones for the same calls.

| # | Call | Status | Notes |
|---|---|---|---|
| 317 | seccomp **[booted]** | partial | Rewritten (`tmabi_linux_seccomp.c`, test `l22_seccomp.c`, same binary passes on Linux 7.3). `SET_MODE_STRICT` (read, write, exit, rt_sigreturn; anything else SIGKILL), `SET_MODE_FILTER` (classic BPF checked at install as Linux does; filters stack, fork shares and execve keeps them; most restrictive result wins, newest on a tie; `seccomp_data` with arch `AUDIT_ARCH_X86_64`, ip and both halves of each argument; ERRNO data, TRAP = SIGSYS (killed if SIGSYS is blocked, ignored or default), KILL = killed by SIGSYS, TRACE and USER_NOTIF `-ENOSYS` as with no tracer/listener, LOG allowed; 32768-instruction path limit `-ENOMEM`), `GET_ACTION_AVAIL` (USER_NOTIF `-EOPNOTSUPP`), `GET_NOTIF_SIZES`. Differences: the chain is per process (all threads, as with TSYNC); KILL_THREAD ends the process; `NEW_LISTENER` `-EINVAL`; SIGSYS siginfo has si_code SYS_SECCOMP only. Was: arch read as 0 (every libseccomp filter killed its process), no ALU/memory instructions, a new filter replaced the old one (a sandbox could lift itself), execve dropped the filter, the user `sock_fprog` was read unprobed |
| 157 | prctl `PR_GET_SECCOMP` / `PR_SET_SECCOMP` | done | the current mode (was always 0); strict or filter as seccomp(2) |
| 97 / 160 / 302 | getrlimit / setrlimit / prlimit64 | partial | Limits are stored per process, inherited by fork and execve, and read back (was: accepted and forgotten, and getrlimit wrote to user memory outside the exception guard). Unknown resource `-EINVAL`, soft > hard `-EINVAL`, `RLIMIT_NOFILE` hard above 1048576 or infinite `-EPERM`. **Not enforced yet** (open files, stack, core, CPU time). prlimit64 on another process `-EPERM` |
| 16 | ioctl on the console (`/dev/console`, `/dev/tty`: kernel log) | partial | `TCGETS`/`TCSETS*` and `TIOCGWINSZ`/`TIOCSWINSZ` store and return one termios and window size (36-byte Linux layout; the old fixed answer had `c_cc` one byte off and VSTART wrong); unknown requests `-ENOTTY` (was: success) |
| 61 | wait4 / waitid reaping | fix | the reaped child's data is read under the signal lock (a reap racing the child's own exit read freed memory: kernel page fault seen in the suite); same for orphan reparenting |
| 133 / 259 | mknod / mknodat **[booted]** | done | 2026-11-20, test `l23_fifo.c` (33/33 on Linux 7.3 and TimeOS). Regular file (type 0 too), FIFO, socket node (open `-ENXIO`), character and block device nodes (every process is root: CAP_MKNOD). A device node keeps its number (`st_rdev`); opening reaches the TimeOS driver for 1:3, 1:5, 1:8, 1:9, 5:0, 5:1, 5:2, else `-ENXIO` as on Linux. Directory `-EPERM`, other types `-EINVAL`, `-EEXIST`. Saved by the persistent store |
| | named pipes (fifo(7)) **[booted]** | done | Opening a FIFO: `O_RDONLY` waits for a writer, `O_WRONLY` for a reader (a partner that opens and closes at once still releases it), `O_NONBLOCK` writer without reader `-ENXIO`, `O_RDWR` never waits; a signal ends the wait (`-ERESTARTSYS`, restarted with `SA_RESTART`). Same pipe code as `pipe2` (EOF, `EPIPE`/SIGPIPE, `F_SETPIPE_SZ`, splice/tee, poll); `POLLHUP` only once a writer has opened since this open, as on Linux; data dropped when the last opener closes; `lseek` `-ESPIPE`. `O_PATH` does not wait |
| 2 / 257 | open / openat errors | fix | an open that fails now returns its real error (`-ENXIO`, `-EINVAL`, `-ERESTARTSYS`) instead of `-ENOMEM` |
| | `/proc/sys` **[booted]** | partial | 2026-11-20, test `l24_sysctl.c` (17/17 on Linux 7.3 as a user; the root branch on TimeOS). `kernel/{hostname,domainname}` (0644: writing renames, applied when the writer closes), `kernel/{ostype,osrelease,version,pid_max,ngroups_max,cap_last_cap,overflowuid,overflowgid}`, `kernel/random/{uuid (new per read), boot_id, entropy_avail, poolsize}`, `fs/{nr_open,pipe-max-size}`, `fs/inotify/{max_user_watches,max_queued_events}`. Only values TimeOS has; no `vm/`, `net/` yet |
| | read-only `/proc`, `/sys` files | fix | opening one for writing gives `-EACCES` as on Linux, even for root (writes used to change the text and "succeed") |
| 170 / 171 / 63 | sethostname / setdomainname / uname | done | names up to 64 bytes (`-EINVAL` above, `-EFAULT`), shown by uname and `/proc/sys/kernel/{hostname,domainname}`; default `timeos`, `(none)` |
| | descriptor table, RLIMIT_NOFILE | done | 2026-11-20, test `l25_fds.c` (15/15 on Linux and TimeOS). The table grows on demand (was fixed at 256) up to `nr_open` 65536; `RLIMIT_NOFILE` soft 1024 / hard 65536 is **enforced**: open/dup `-EMFILE`, dup2/dup3 `-EBADF`, `F_DUPFD` `-EINVAL` at the soft limit; hard limit above `nr_open` `-EPERM`. `select` handles `FD_SETSIZE` (1024) |
| | `/dev/ptmx`, `/dev/pts/N` (pseudo terminals) **[booted]** | done | 2026-11-20, test `l26_pty.c` (20/20 on Linux 7.3 and TimeOS). A master is an open file of `/dev/ptmx` (or a char 5:2 node); the slave stays locked until `unlockpt` (`-EIO`), `TIOCGPTN`, `TIOCSPTLCK`/`TIOCGPTLCK`, `TIOCGPTPEER`, `TIOCSWINSZ` (SIGWINCH to the foreground job), `FIONREAD`, termios; the line discipline is the one of `tmabi_linux_tty.c`; a session leader opening a slave without `O_NOCTTY` gets it as controlling terminal; master read after the last slave closed `-EIO`; numbers are the lowest free, as devpts. Not yet: packet mode (`TIOCPKT` on: `-EINVAL`) |
| | `/dev/tty0`..`/dev/tty63` (virtual consoles), `VT_*`/`KD*` ioctls **[booted]** | partial | 2026-11-28, test `l39_vt.c` (93/93 on Linux 7.3 and TimeOS, same list), `docs/design/linux-vt.md`. `VT_GETSTATE`, `VT_OPENQRY`, `VT_GETMODE`/`VT_SETMODE` (`VT_PROCESS` with release/acquire signals), `VT_RELDISP`, `VT_ACTIVATE`, `VT_SETACTIVATE`, `VT_WAITACTIVE`, `VT_DISALLOCATE`, `VT_LOCKSWITCH`/`VT_UNLOCKSWITCH`, `VT_GETHIFONTMASK`, `KDGETMODE`/`KDSETMODE`, `KDGKBMODE`/`KDSKBMODE`, `KDGKBTYPE`; permission rules; Ctrl+Alt+F1..F12; `/sys/class/tty/tty0/active`. seatd works on it. Not yet: text on the consoles (writes are dropped, as with Linux's dummy console), `VT_RESIZE`, `VT_WAITEVENT`, LED and keymap ioctls (`-ENOTTY`) |
| | `/proc/PID/stat` `tty_nr`, `tpgid` | done | 2026-11-28: the session's controlling terminal (4:N for consoles, 136:N for `/dev/pts/N`) and its foreground group; was always 0 and -1 |
| | `/dev/dri/card0` atomic (`DRM_IOCTL_MODE_ATOMIC`, `DRM_CLIENT_CAP_ATOMIC`) | done | 2026-11-28, test `l40_atomic.c` (42/42 on Linux 7.3 simpledrm and TimeOS). Fences refused (`-EINVAL`) until sync_file exists |
| | text on `/dev/tty2`..`/dev/tty63` | partial | 2026-11-28, Linux console control sequences, US keyboard, 8x13 Latin-1 font; UEFI boots only; test `tests/alpine/console.sh` |
| 23 / 270 | select / pselect6, poll: process ended while waiting | done | 2026-11-28: a thread being terminated now leaves the wait (was: spun in the kernel forever, evtest bug) |
| 103 | syslog (`dmesg`) **[booted]** | done | test `l27_syslog.c`. A kernel log of messages for Linux (boot banner, system calls not implemented, seccomp kills) in Linux's record format; `READ`, `READ_ALL`, `READ_CLEAR`, `CLEAR`, `SIZE_UNREAD`, `SIZE_BUFFER`, `CONSOLE_*`. TimeOS's own debug output is not in it |
| 125 / 126 | capget / capset **[booted]** | partial | test `l28_caps_mlock.c`. Versions 1-3 (bad version: `-EINVAL` with the preferred one written back), probing; root has all 41 capabilities; capset may drop (raising is `-EPERM`), kept per process, shared by fork, full again after execve. **Not enforced** until users exist |
| 149-152 / 325 | mlock, munlock, mlockall, munlockall, mlock2 **[booted]** | done | Pages locked with `NtLockVirtualMemory` (the working set minimum is raised for them); `MLOCK_ONFAULT` locks at once; `MCL_FUTURE` locks later mappings; unmapped `-ENOMEM` |
| 322 | execveat **[booted]** | done | test `l29_exec_mmsg.c`. `AT_EMPTY_PATH` (fexecve), relative to a directory, `AT_SYMLINK_NOFOLLOW` on a link `-ELOOP` |
| 299 / 307 | recvmmsg / sendmmsg **[booted]** | done | loops of recvmsg/sendmsg with `msg_len`; first error returned only if nothing went through; `MSG_WAITFORONE`; recvmmsg timeout checked after each message, as Linux |
| 434 / 424 / 438 / 247 | pidfd_open / pidfd_send_signal / pidfd_getfd / waitid `P_PIDFD` **[booted]** | partial | test `l30_pidfd.c`. A pidfd holds the process; poll readable once it ended; zombies take signals, reaped processes `-ESRCH`; always close-on-exec. Not yet: `PIDFD_THREAD`, a caller siginfo, `PIDFD_SIGNAL_THREAD`/`PROCESS_GROUP` (`-EINVAL`), `CLONE_PIDFD` |
| 29-31 / 67 | shmget, shmat, shmctl, shmdt (System V shared memory) **[booted]** | done | test `l31_shm.c` (25/25). Segments are hidden memory files mapped with `MAP_SHARED`: shared across fork and between attachments, `SHM_RDONLY`, `SHM_RND`, `SHM_REMAP`; `IPC_STAT`/`SET`/`RMID` (removed segments go with their last detach), `IPC_INFO`, `SHM_INFO`, `SHM_STAT(_ANY)`; detached on exec and exit. Not yet: `SHM_LOCK`/`UNLOCK`, `SHM_HUGETLB` (`-EINVAL`); permissions recorded, not checked; a segment unmapped with munmap stays counted until exit. Semaphores and message queues: not yet |
| | NT drives in the tree | done | `/Devices/Storage/<label>` and `/mnt/<letter>` (`docs/design/host-drives.md`, test `tests/hostfs/run.sh`) |
| 64-66 / 220 / 68-71 | semget, semop, semtimedop, semctl; msgget, msgsnd, msgrcv, msgctl **[booted]** | done | 2026-11-20, `tmabi_linux_sysvipc.c`, test `l32_sem_msg.c` (39/39 on Linux 7.3 and TimeOS). semop all or nothing, waits (GETNCNT/GETZCNT), semtimedop timeout `-EAGAIN`, `SEM_UNDO` applied at exit, SETVAL/SETALL/GETALL/GETPID, IPC_STAT/SET/RMID (waiters get `-EIDRM`), IPC_INFO/SEM_INFO/SEM_STAT. Queues: type rules (0, >0, <0, `MSG_EXCEPT`), `MSG_NOERROR`/`-E2BIG`, `-ENOMSG`, blocking send and receive, msqid64_ds, MSG_INFO/MSG_STAT. Waits end with `-EINTR` on a signal (never restarted, as Linux). `MSG_COPY` `-ENOSYS`; permissions recorded, not checked |
| (devices) | `/dev/sdX`, `/dev/sdXN` block devices, `/proc/partitions`, `/sys/block`, `/sys/dev/block`, `/sys/class/block` **[booted]** | partial | 2026-11-20, `ntoskrnl/tmfs/tmfs_disk.c`, test `l33_disk.c` via `tests/disks/run.sh` (27/27 on TimeOS; expected values from proc(5), devices.txt, sysfs-block and the disk layout; a real-Linux run needs a root loop device, not done). Each `\Device\HarddiskN` is `sd<a+N>` (8:N*16), partitions 8:N*16+M. read, lseek (SEEK_END = size), ioctls BLKGETSIZE64, BLKGETSIZE, BLKSSZGET, BLKPBSZGET, BLKBSZGET, BLKIOMIN/OPT, BLKALIGNOFF, BLKROGET, HDIO_GETGEO; BLKRRPART `-EBUSY`. **Read-only**: open for writing is `-EACCES` (a raw write would go under NT's mounted file system); disks found at boot only (no hotplug, no uevents) |
| 102/104/107/108, 105/106, 113/114, 117-120, 122/123, 115/116 | getuid…getegid, setuid, setgid, setreuid, setregid, setresuid, getresuid, setresgid, getresgid, setfsuid, setfsgid, getgroups, setgroups; prctl PR_GET/SET_KEEPCAPS **[booted]** | done | 2026-11-20, `tmabi_linux_creds.c`, test `l34_creds.c` (55/55 on Linux 7.3 as root of a user namespace with ids 0-65536 mapped (`unshare --map-root-user --map-auto`); TimeOS run in the same round). Real, effective, saved and filesystem ids per process (fork copies, execve keeps); CAP_SETUID/CAP_SETGID decide; supplementary groups sorted (NGROUPS_MAX 65536); capability changes on uid changes and at execve as capabilities(7); `/proc/<pid>/status` Uid/Gid/Groups; `si_uid` of sent signals. No file permission checks yet (users step 2); set-user-ID files have no effect (design 3.4); ambient and bounding sets not yet (step 3) |

## Netlink device events (2026-11-21, test `l35_netlink.c`: 56/56 on Linux 7.3 as namespace root, 66/66 on TimeOS)

| Interface | Status | Notes |
|-----------|--------|-------|
| `socket(AF_NETLINK, SOCK_RAW/SOCK_DGRAM, NETLINK_KOBJECT_UEVENT)` **[booted]** | done | bind (port id: the pid, then -4096, -4097...), `-EADDRINUSE`, rebind rules, connect/`AF_UNSPEC`, getsockname/getpeername; 32 groups (bind mask, `NETLINK_ADD/DROP_MEMBERSHIP`, `NETLINK_LIST_MEMBERSHIPS`); sending to a group or socket needs `CAP_NET_ADMIN` (`-EPERM`), receiving does not; the sender never gets its own multicast; `-ECONNREFUSED` for a free port; `SO_PASSCRED` (`SCM_CREDENTIALS`, pid 0 uid 0 for kernel events), `NETLINK_PKTINFO`; `MSG_PEEK`/`MSG_TRUNC`/`MSG_DONTWAIT`, `SO_RCVTIMEO`/`SO_SNDTIMEO`; receive buffer limit with `-ENOBUFS` once (`NETLINK_NO_ENOBUFS`); poll; listen/accept/shutdown/socketpair `-EOPNOTSUPP`; ioctls `-ENOTTY`. Messages to the kernel itself `-EOPNOTSUPP` (logged): Linux uses them only between network namespaces. Buffer accounting counts 576 bytes per message (Linux counts its buffer sizes) |
| Other netlink protocols (`NETLINK_ROUTE`...) | ENOSYS-like | `-EPROTONOSUPPORT`, logged once; `NETLINK_ROUTE` is step 4 of docs/design/linux-netlink.md |
| `SO_ATTACH_FILTER`/`SO_DETACH_FILTER`/`SO_LOCK_FILTER` (classic BPF) **[booted]** | done on netlink sockets | checked like Linux (known opcodes, jumps in range, constant division by zero, shifts >= 32, scratch memory read before written, last instruction a return: `-EINVAL`); big-endian loads, return value cuts or drops the message. Ancillary loads (`SKF_AD_*`) `-EINVAL` (logged). Not on AF_UNIX/AF_INET sockets yet |
| `/sys/devices/.../uevent` writes **[booted]** | done | `add remove change move online offline bind unbind`, optional UUID (`SYNTH_UUID`, else `SYNTH_UUID=0`) and `KEY=value` (`SYNTH_ARG_KEY`); others `-EINVAL`. The event: `ACTION@DEVPATH`, `ACTION`, `DEVPATH`, `SUBSYSTEM`, synth values, the device's properties, `SEQNUM` to group 1. `/sys/kernel/uevent_seqnum` |
| `/sys/devices` tree | partial | `virtual/mem/{null,zero,random,urandom}`, `virtual/tty/{tty,ptmx}`, disks as `virtual/block/sdX[/sdXN]` (no PCI/SCSI path yet); `/sys/class/<subsystem>/*`, `/sys/block/*`, `/sys/dev/{block,char}/M:m` are links. No hot-plug events from drivers yet (there is no hot-plug yet) |
