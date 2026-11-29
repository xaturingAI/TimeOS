# Third-party sources

Every value, layout, or piece of code taken from outside this tree is listed
here (AGENTS.md section 2, rule 9).

## Linux UAPI (values and struct layouts only, no code)

Source: Linux kernel UAPI headers, x86-64. License: GPL-2.0 WITH
Linux-syscall-note (the note explicitly allows use of these interface
definitions by programs that use the kernel ABI). Only numeric constants and
structure layouts are used; no Linux source code is copied.

Pinned Linux version: **not yet confirmed by the owner** (see
`docs/LINUX_COMPAT.md`). The values below are stable across all 6.x kernels.

| Used in | What | UAPI header |
|---------|------|-------------|
| `ntoskrnl/tmabi/tmabi_linux_internal.h` | `AT_*` auxiliary vector types, `Elf64_auxv_t` layout (16 bytes) | `include/uapi/linux/auxvec.h`, `arch/x86/include/uapi/asm/auxvec.h` |
| `ntoskrnl/tmabi/tmabi_linux_internal.h` | `Elf64_Phdr` layout (56 bytes) | `include/uapi/linux/elf.h` |
| `ntoskrnl/tmabi/tmabi_linux_internal.h` | `struct sock_filter`, `struct sock_fprog` | `include/uapi/linux/filter.h` |
| `ntoskrnl/tmabi/tmabi_linux_internal.h` | `SA_SIGINFO`, `SA_RESTORER`, `SA_NODEFER`, `SA_RESETHAND` | `arch/x86/include/uapi/asm/signal.h`, `include/uapi/asm-generic/signal-defs.h` |
| `ntoskrnl/tmabi/tmabi_linux.c` | kernel `struct sigaction` layout (handler, flags, restorer, mask: 4 x 8 bytes) | `arch/x86/include/uapi/asm/signal.h` |
| `ntoskrnl/tmabi/tmabi_linux_fs.c` | x86-64 `struct stat` layout (144 bytes), `S_IF*` mode bits | `arch/x86/include/uapi/asm/stat.h`, `include/uapi/linux/stat.h` |
| `ntoskrnl/tmabi/tmabi_linux_fs.c` | `AT_FDCWD`, `AT_SYMLINK_NOFOLLOW`, `AT_EACCESS`, `AT_NO_AUTOMOUNT`, `AT_EMPTY_PATH` | `include/uapi/linux/fcntl.h` |
| `ntoskrnl/tmabi/tmabi_linux_fs.c`, `ntoskrnl/tmfs/tmfs_fd.c` | `O_ACCMODE`, `O_APPEND`, `O_NONBLOCK`, `O_CLOEXEC`, `F_DUPFD`, `F_GETFD`, `F_SETFD`, `F_GETFL`, `F_SETFL`, `F_DUPFD_CLOEXEC`, `FD_CLOEXEC` | `include/uapi/asm-generic/fcntl.h`, `include/uapi/linux/fcntl.h` |
| `ntoskrnl/tmabi/tmabi_linux_fs.c` | errno values | `include/uapi/asm-generic/errno-base.h`, `errno.h` |
| `ntoskrnl/tmabi/tmabi_linux_fs.c` | device numbers for `/dev/null` (1:3), `zero` (1:5), `urandom` (1:9), `tty` (5:0), `ptmx` (5:2) | `Documentation/admin-guide/devices.txt` |
| `ntoskrnl/tmabi/tmabi_linux.c` | x86-64 syscall numbers | `arch/x86/entry/syscalls/syscall_64.tbl` |
| `boot/tminit/tm-ntsession.c` | x86-64 syscall numbers for `read`, `write`, `open`, `close`, `lseek`, `nanosleep`, `exit_group`; `O_RDWR` | `arch/x86/entry/syscalls/syscall_64.tbl`, `include/uapi/asm-generic/fcntl.h` |

| `ntoskrnl/tmabi/tmabi_linux_signal.c` | signal numbers (`SIGKILL`, `SIGPIPE`, `SIGCHLD`, `SIGCONT`, `SIGSTOP`, `SIGTSTP`, `SIGTTIN`, `SIGTTOU`, `SIGURG`, `SIGWINCH`), `SA_RESTART` | `arch/x86/include/uapi/asm/signal.h`, `include/uapi/asm-generic/signal-defs.h` |
| `ntoskrnl/tmabi/tmabi_linux_fs.c` | `struct sysinfo` layout for x86-64 (112 bytes) | `include/uapi/linux/sysinfo.h` |
| `ntoskrnl/tmabi/tmabi_linux_fs.c` | `UTIME_NOW`, `UTIME_OMIT`, `struct timespec` (2 x 8 bytes) | `include/linux/stat.h` values as documented in `utimensat(2)`, `include/uapi/linux/time_types.h` |
| `ntoskrnl/tmabi/tmabi_linux_exec.c` | `#!` rules: 256 byte first line, one optional argument, 4 levels | `execve(2)` manual page (behaviour only) |
| `ntoskrnl/tmabi/tmabi_linux_proc.c` | `/proc/<pid>/stat` field order (52 fields), `status` line names | `proc(5)` manual page (format only, no kernel source) |
| `tests/linux-abi/bb_run.c` | x86-64 syscall numbers for `write`, `open`, `close`, `access`, `fork`, `execve`, `wait4`, `exit_group`; `O_WRONLY`, `O_CREAT`, `O_TRUNC` | `arch/x86/entry/syscalls/syscall_64.tbl`, `include/uapi/asm-generic/fcntl.h` |

| `ntoskrnl/tmabi/tmabi_linux_tty.c` | `struct termios` (36 bytes), `termios2` (44), `struct winsize`; `c_iflag`/`c_oflag`/`c_cflag`/`c_lflag` bits; `c_cc` indices; `TCGETS`...`TIOCGSID` request numbers | `asm-generic/termbits.h`, `asm-generic/termbits-common.h`, `asm-generic/termios.h`, `asm-generic/ioctls.h` (read from the build host's `/usr/include`) |
| `ntoskrnl/tmabi/tmabi_linux_internal.h`, `tmabi_linux_process.c`, `tmabi_linux_signal.c` | `struct sigcontext` (x86-64, 256 bytes), `struct _fpstate_64` (512 bytes, `fxsave` layout), `struct ucontext`, `stack_t`; signal frame order (return address, ucontext, siginfo) | `asm/sigcontext.h`, `asm-generic/ucontext.h`, `asm-generic/signal.h`; frame order from `sigreturn(2)` and observed behaviour (`tests/linux-abi/l4_signal.c` on real Linux) |
| `ntoskrnl/tmabi/tmabi_linux_thread.c` | `CLONE_*` flag values, `struct clone_args` layout (clone3) | `include/uapi/linux/sched.h` (values and layout only), `clone(2)` |
| `ntoskrnl/tmabi/tmabi_linux_thread.c` (robust list), `tmabi_linux_signal.c` (sigaltstack) | `struct robust_list_head` layout, `FUTEX_WAITERS`, `FUTEX_OWNER_DIED`, `FUTEX_TID_MASK`; `stack_t` layout, `SS_ONSTACK`, `SS_DISABLE`, `SS_AUTODISARM`, `MINSIGSTKSZ`, `SA_ONSTACK` | `include/uapi/linux/futex.h`, `asm-generic/signal-defs.h`, `include/uapi/linux/signal.h` (values only); `set_robust_list(2)`, `sigaltstack(2)`, kernel documentation `robust-futex-ABI` (behaviour, not code) |
| `ntoskrnl/tmabi/tmabi_linux_signal.c`, `tmabi_linux_process.c`, `tmabi_linux_event.c` (sender details) | `SI_USER`, `SI_KERNEL`, `SI_TKILL`, `CLD_*` values; `siginfo_t` offsets of `si_pid`, `si_uid`, `si_status`; `struct signalfd_siginfo` offsets | `asm-generic/siginfo.h`, `include/uapi/linux/signalfd.h` (values and layout only); checked with `tests/linux-abi/l4_signal.c` on real Linux |
| `ntoskrnl/tmabi/tmabi_linux_futex.c` | `FUTEX_*` operations and flags, `FUTEX_OP` encoding for `FUTEX_WAKE_OP` | `include/uapi/linux/futex.h` (values only), `futex(2)` |
| `ntoskrnl/tmabi/tmabi_linux_process.c` (`TmLinuxHandleUserException`) | `si_code` values `SEGV_MAPERR`, `SEGV_ACCERR`, `BUS_ADRALN`, `FPE_INTDIV`, `FPE_FLT*`, `ILL_ILLOPN`, `TRAP_TRACE`, `SI_KERNEL`; `si_addr` offset; x86 exception vectors and page-fault error code bits as Linux reports them in `sigcontext` | `asm-generic/siginfo.h` (values only), Intel SDM vol. 3 (vectors, error code); checked on real Linux with `tests/linux-abi/l4_signal.c` |
| `ntoskrnl/tmabi/tmabi_linux_fork.c` | wait status words for stopped (`sig << 8 | 0x7f`) and continued (`0xffff`) children; `CLD_STOPPED`, `CLD_CONTINUED` | `wait(2)`, `asm-generic/siginfo.h` |
| `tests/linux-abi/l4_signal.c` | syscall numbers, `SA_RESTORER`, `SA_SIGINFO`, ucontext offsets | as above |

**To do:** confirm each value against the pinned version's headers once the
owner pins it, and replace this note with the exact version and file hashes.

## Test-only binaries (not in the tree)

| Binary | Source | License | Use |
|--------|--------|---------|-----|
| busybox 1.35.0 static, x86_64 musl | https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-musl/busybox (sha256 `6e123e7f3202a8c1e9b1f94d8941580a25135382b99e8d3e34fb858bba311348`) | GPL-2.0 | Passed to `tests/linux-abi/run.sh --busybox` and put on a temporary test CD. Never committed or shipped in the ISO. |
| busybox 1.35.0, dynamically linked against musl | Built by `tests/linux-abi/build_l8.sh` from the pinned source archive of `LinuxBase/applications/busybox` (busybox `defconfig`, `CONFIG_TC` off), with the build host's `musl-gcc` | GPL-2.0 | Embedded in `l8run.exe` on the temporary test CD (dynamic linking test). Never committed or shipped in the ISO. |
| musl `libc.so` (the musl dynamic loader `ld-musl-x86_64.so.1`), build host version (tested: musl 1.2.6) | The build host's musl package, found through `musl-gcc`'s spec file | MIT | Embedded in `l8run.exe` on the temporary test CD and written to `/lib/ld-musl-x86_64.so.1` in TimeOS's in-memory root by the test. Never committed or shipped in the ISO. |
| glibc `ld-linux-x86-64.so.2` and `libc.so.6`, build host version (tested: glibc 2.44) | The build host's `/lib64/ld-linux-x86-64.so.2` and `libc.so.6` (found with `gcc -print-file-name`) | LGPL-2.1-or-later | Embedded in `l8run.exe` on the temporary test CD; written to `/lib64` and `/tmp/l8g` in TimeOS's in-memory root by the test. Never committed or shipped in the ISO. |

## LinuxBase packages (downloaded at build time, never committed)

Recipes in `LinuxBase/applications/<package>/package.conf`; downloaded by
`LinuxBase/fetch.sh` into the build folder and checked against the pinned
sha256.

| Package | Files | License | Owner approval |
|---------|-------|---------|----------------|
| busybox 1.35.0 | binary `https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-musl/busybox` (sha256 `6e123e7f...1348`), source `https://busybox.net/downloads/busybox-1.35.0.tar.bz2` (sha256 `faeeb244...a694`, matches busybox.net's published `.sha256`), build configuration `.../1.35.0-x86_64-linux-musl/config` (sha256 `bc04f022...57a6`) | GPL-2.0-only | Shipping in images approved by the owner on 2026-11-12, with the source; the image carries the source archive and the configuration in `\Windows\TimeOS\linux\src\busybox` |

### Built from source by LinuxBase/build.sh (2026-11-14)

Shipped only when listed in `TM_LINUXBASE_ARCHIVES` (default empty). The
image carries each source archive in `\Windows\TimeOS\linux\src\<package>`;
the build refuses a package archive with no source next to it.

| Package | Source and how it was checked | License | Owner approval |
|---------|-------------------------------|---------|----------------|
| GNU coreutils 9.12 | `https://ftp.gnu.org/gnu/coreutils/coreutils-9.12.tar.xz`, sha256 `a4801985...e210`; GNU signature checked with gnu-keyring.gpg (key 6C37DC12121A5006BC1DB804DF6FD971306037D9) | GPL-3.0-or-later | **Owner to confirm** |
| GNU bash 5.3 | `https://ftp.gnu.org/gnu/bash/bash-5.3.tar.gz`, sha256 `0d5cd869...31ba`; GNU signature checked (key 7C0135FB088AAF6C66C650B9BB5869F064EA74AB) | GPL-3.0-or-later | **Owner to confirm** |
| musl 1.2.6 (musl-dev: headers, libc.a, crt*.o) | `https://musl.libc.org/releases/musl-1.2.6.tar.gz`, sha256 `d585fd3b...512a`; release signature checked with musl.pub (key 56BCDB593020450F) | MIT | **Owner to confirm** |
| tcc (tinycc development line, commit d9d02c56401e, 2026-07-14; reports 0.9.28rc) | Alpine's archive of that commit, `https://dev.alpinelinux.org/archive/tcc/tcc-d9d02c56...tar.gz`, sha256 `b25f68a4...37ae`; its SHA-512 matches Alpine's APKBUILD (aports community/tcc). The 0.9.27 release was tried first: its static links of musl programs crash, and it has no published signature | LGPL-2.1-or-later | **Owner to confirm** |

## Optional third-party program supplied by the builder

| Program | Source | License | Use | Owner approval |
|---------|--------|---------|-----|----------------|
| busybox (any static x86-64 build; tested with the 1.35.0 musl binary in the table above) | Not in this repository and not downloaded by the build. The builder passes a path with `TM_BUSYBOX_BINARY` | GPL-2.0 | Copied unchanged into the boot image (`TimeOS/linux/rootbin/busybox`) and to `/bin/busybox` at boot. Default: option empty, nothing shipped. No busybox code is in the tree | **Needed before an image with busybox is given to anyone else:** GPL-2.0 requires offering the busybox source with it |
| busybox 1.35.0 linked dynamically against musl (2026-11-14) | Built by `LinuxBase/build-busybox-dynamic.sh` from the pinned source above (busybox `defconfig`, `CONFIG_TC` and `CONFIG_STATIC` off) with the build host's `musl-gcc`; passed with `TM_BUSYBOX_BINARY` | GPL-2.0-only | As above; the image carries the source archive and the exact build configuration (`busybox-dynamic.config`) in `\Windows\TimeOS\linux\src\busybox` | Same approval as busybox (2026-11-12); the dynamic build is new, owner to confirm |
| musl's dynamic loader (`libc.so`, tested with musl 1.2.6 from the build host) | Not in this repository. The builder passes its path with `TM_MUSL_LOADER` (`LinuxBase/build-busybox-dynamic.sh` copies the host's) | MIT (musl `COPYRIGHT`) | Copied unchanged into the boot image (`TimeOS/linux/rootlib/ld-musl-x86_64.so.1`) and to `/lib/ld-musl-x86_64.so.1` at boot. musl's `COPYRIGHT` is shipped in `\Windows\TimeOS\linux\src\musl` (the build warns when it cannot find it). Default: option empty | **Owner to confirm** shipping it (MIT: only the notice must go with it) |

## Shipped third-party programs

| Program | Source | License | Use | Owner approval |
|---------|--------|---------|-----|----------------|
| Dinit 0.23.0 (tag `v0.23.0`, commit `1da9c8f`), with the bundled Dasynq event loop library | https://github.com/davmac314/dinit, as the feed `dinit` in `feeds.conf.default`, checked out to `submodules/dinit` (not part of this repository) | Apache-2.0 (`LICENSE` in the checkout) | TimeOS init and service manager, run as a Linux-personality process. Built unmodified by `boot/tminit/build-dinit.sh` with `boot/tminit/mconfig.TimeOS`, and placed in the image only when `ENABLE_TM_DINIT` is on (off by default). | Approved by the owner on 2026-11-12 (feed, like Mesa). |
| glibc and libstdc++ (host versions), linked statically into the Dinit binaries | The build host's toolchain | LGPL-2.1-or-later (glibc), GPL-3.0-or-later with the GCC Runtime Library Exception (libstdc++) | Only inside the Dinit binaries above. Static linking of LGPL code requires that the Dinit objects or sources stay available for relinking; they are. | Not yet reviewed by the owner. A musl build would avoid it. |

## Algorithms implemented from specifications (no code copied)

| File | Algorithm | Specification |
|------|-----------|---------------|
| `ntoskrnl/tmabi/tmrandom_core.c` | ChaCha20 block function | RFC 8439 section 2.3 |
| `ntoskrnl/tmabi/tmrandom_core.c` | BLAKE2s-256 (unkeyed) | RFC 7693 |
| `ntoskrnl/tmabi/tmrandom_core.c` | fast-key-erasure generator | D. J. Bernstein, "Fast-key-erasure random-number generators" (2017), described design only |
| `ntoskrnl/tmabi/tmabi_linux_thread.c` | rseq registration and abort rules | `rseq(2)`, UAPI `linux/rseq.h` (values only) |
| `ntoskrnl/tmabi/tmabi_linux_fs.c` | `struct statx` layout | UAPI `linux/stat.h` (layout and values only) |
| `ntoskrnl/tmabi/tmcpio_core.c` | cpio "newc" archive reader | `cpio(5)` format description |
| `ntoskrnl/tmabi/tmabi_linux_lock.c` | `flock`, POSIX and OFD record locks | `flock(2)`, `fcntl(2)`, UAPI `asm-generic/fcntl.h` (values, `struct flock` layout) |
| `ntoskrnl/tmabi/tmabi_linux_at.c`, `tmabi_linux_event.c` (interval timers) | `*at` calls, `renameat2` flags, `setitimer`/`alarm` | the man pages of each call, UAPI `linux/fcntl.h`, `linux/time.h` (values only) |
| `ntoskrnl/tmabi/tmvdso_core.c`, `tmvdso_code.h` | vDSO image: ELF layout, SysV hash table, symbol versions (`LINUX_2.6`); the functions' code is TimeOS's own | System V ABI (gABI) and its x86-64 supplement; LSB symbol versioning; `vdso(7)` for the symbol names and version |
| `ntoskrnl/tmabi/tmabi_linux_fs.c`, `tmabi_linux_mmap.c`, `tmfs/` | `memfd_create` flags and file seals (`F_ADD_SEALS`, `F_SEAL_*`) | `memfd_create(2)`, `fcntl(2)`, UAPI `linux/memfd.h`, `linux/fcntl.h` (values only); behaviour checked against Linux 7.3 by `l10_memfd.c` |

## Alpine Linux test files (downloaded at test time, never committed)

`tests/linux-abi/alpine_fetch.sh` downloads two files from the Alpine mirror
for the Alpine package manager test; they are embedded only into the test
program on the test CD, not into the TimeOS image, and are not stored in the
repository.

| File | Version | Licence | SHA-256 |
|---|---|---|---|
| `alpine-minirootfs-3.24.4-x86_64.tar.gz` | Alpine 3.24.4 | the licences of its packages (musl MIT, busybox GPL-2.0-only, apk-tools GPL-2.0-only, OpenSSL Apache-2.0, zlib, ...) | `cdaa38cb8de3537967ee5b6c9b6cd00cc962da2b018e6eea48696bb274923012` |
| `apk-tools-static-3.0.9-r0.apk` | apk-tools 3.0.9 | GPL-2.0-only | `0a1a0682375f66a83b7b903f6e4638ccfe312547d50d336b5f2be9fc391281be` |

Shipping either in the image would need the source to go with it (GPL), like
the LinuxBase packages.

`tests/net/alpine_mirror_fetch.sh` (networking test, 2026-11-19) downloads a
tiny Alpine 3.24 `main` mirror the same way: the signed `APKINDEX.tar.gz`
(not pinned, it changes with Alpine updates; apk checks its signature with the
keys in the minirootfs and every package against it) and the packages
`tree` (GPL-2.0-or-later), `jq` (MIT) and `oniguruma` (BSD-2-Clause). They
are served to the test VM over HTTP by `tests/net/inet_run.sh`, never put in
the image or the repository.

## Formats of /proc/meminfo, cpuinfo, stat, uptime, loadavg (2026-11-20)

`ntoskrnl/tmabi/tmabi_linux_procsys.c` writes these files in the layout
described by the proc(5) manual page and seen in the output of the files on
Linux 7.3 (column widths, field order). CPU flag names are the names Linux
prints for the CPUID feature bits; the bits are from the Intel SDM and the AMD
APM. No Linux source was used or copied.

## seccomp and classic BPF constants (2026-11-20)

`ntoskrnl/tmabi/tmabi_linux_seccomp.c` uses the values of the Linux UAPI
headers `linux/seccomp.h` (operations, filter flags, `SECCOMP_RET_*`, the
layout of `struct seccomp_data` and `struct seccomp_notif_sizes`),
`linux/filter.h` / `linux/bpf_common.h` (classic BPF instruction encoding,
`BPF_MAXINSNS`, `BPF_MEMWORDS`) and `linux/audit.h` (`AUDIT_ARCH_X86_64`).
Values only (GPL-2.0 WITH Linux-syscall-note). The behaviour (which
instructions a filter may use, action precedence, the path limit) follows the
seccomp(2) manual page and `Documentation/userspace-api/seccomp_filter.rst`,
and was checked with `tests/linux-abi/l22_seccomp.c` on Linux 7.3. No kernel
source was copied.

## Pseudo terminals, file system magics, device numbers (2026-11-20)

Values only, from the Linux UAPI headers (GPL-2.0 WITH Linux-syscall-note):
`asm-generic/ioctls.h` (`TIOCGPTN`, `TIOCSPTLCK`, `TIOCGPTLCK`, `TIOCGPTPEER`,
`TIOCPKT`) for `tmabi_linux_tty.c`; `linux/magic.h` (`MSDOS_SUPER_MAGIC`,
`NTFS_SB_MAGIC`, `EXFAT_SUPER_MAGIC`, `ISOFS_SUPER_MAGIC`, `UDF_SUPER_MAGIC`)
for `tmfs_host.c`; the character device numbers of `devices.txt` (1:3, 1:5,
1:8, 1:9, 5:0, 5:1, 5:2) for `tmfs_dev.c`. Behaviour from the pty(7),
fifo(7), mknod(2), proc(5) and sethostname(2) manual pages, checked with
`tests/linux-abi/l23_fifo.c` to `l26_pty.c` on Linux 7.3. No kernel source
was copied.

## Disk block devices (2026-11-20)

`ntoskrnl/tmfs/tmfs_disk.c`, `tmabi_linux_fs.c` (`TmLinuxDiskIoctl`): values only, no code.
- Block major 8 and minors 16 per disk: Linux `Documentation/admin-guide/devices.txt` (GPL-2.0 documentation; numbers are an interface).
- `/proc/partitions` format: proc(5) and the observed output of Linux 7.3 (`cat /proc/partitions`).
- `/sys/block/<disk>/{dev,size,ro,removable,queue/*}`, `<part>/{start,partition}`: `Documentation/ABI/testing/sysfs-block`.
- ioctl numbers BLKGETSIZE64 0x80081272, BLKGETSIZE 0x1260, BLKSSZGET 0x1268, BLKROGET 0x125e, BLKRRPART 0x125f, BLKBSZGET 0x80081270, BLKIOMIN 0x1278, BLKIOOPT 0x1279, BLKALIGNOFF 0x127a, BLKPBSZGET 0x127b: UAPI `linux/fs.h`; HDIO_GETGEO 0x0301 and `struct hd_geometry`: UAPI `linux/hdreg.h` (Linux-syscall-note).
- `tests/disks/make_disk.py`: MBR layout (partition entries at 446, signature at 510) from the public MBR format description.

## Netlink sockets, socket filters, /sys device events (2026-11-21)

`ntoskrnl/tmabi/tmabi_linux_netlink.c`, `ntoskrnl/tmfs/tmfs_sysfs.c`: values and layouts only, no code.
- UAPI `linux/netlink.h` (GPL-2.0 WITH Linux-syscall-note): `AF_NETLINK` 16, `NETLINK_KOBJECT_UEVENT` 15, `struct sockaddr_nl` (12 bytes), `SOL_NETLINK` 270 and its options (`NETLINK_ADD_MEMBERSHIP` 1, `DROP_MEMBERSHIP` 2, `PKTINFO` 3, `BROADCAST_ERROR` 4, `NO_ENOBUFS` 5, `LISTEN_ALL_NSID` 8, `LIST_MEMBERSHIPS` 9, `CAP_ACK` 10, `EXT_ACK` 11, `GET_STRICT_CHK` 12).
- UAPI `linux/filter.h` and `linux/bpf_common.h`: classic BPF instruction encoding (`struct sock_filter`, `struct sock_fprog`, opcode classes, `BPF_MAXINSNS` 4096, `BPF_MEMWORDS` 16, `SKF_AD_OFF`); `asm-generic/socket.h`: `SO_ATTACH_FILTER` 26, `SO_DETACH_FILTER` 27, `SO_LOCK_FILTER` 44. The checker and interpreter follow the instruction semantics in the classic BPF documentation (`Documentation/networking/filter.rst`) and observed behaviour; no kernel code.
- `Documentation/ABI/testing/sysfs-uevent` (writing ACTION [UUID [KEY=value]] to a `uevent` file, `SYNTH_UUID`, `SYNTH_ARG_`), `sysfs-devices`, `sysfs-dev`, `sysfs-class`; the uevent message layout and the `/sys/devices/virtual/{mem,tty}` entries as seen on Linux 7.3 (`cat .../uevent`, `readlink`).
- Behaviour checked with `tests/linux-abi/l35_netlink.c` on Linux 7.3 as root of a user and network namespace.

## evdev input devices (2026-11-28)

`ntoskrnl/tmabi/tmabi_linux_input.c`: values and layouts only, no code.
- UAPI `linux/input.h` (GPL-2.0 WITH Linux-syscall-note): `struct input_event` (24 bytes on x86-64), `struct input_id`, `struct input_absinfo` (24 bytes), the `EVIOC*` ioctl numbers (`EVIOCGVERSION` 0x80044501, `EVIOCGID`, `EVIOCGREP`/`EVIOCSREP`, `EVIOCGNAME/PHYS/UNIQ/PROP`, `EVIOCGKEY/LED/SND/SW`, `EVIOCGBIT`, `EVIOCGABS`/`EVIOCSABS`, `EVIOCSFF`, `EVIOCRMFF`, `EVIOCGEFFECTS`, `EVIOCGRAB` 0x40044590, `EVIOCREVOKE` 0x40044591, `EVIOCSCLOCKID` 0x400445a0), `BUS_VIRTUAL` 6, the version 0x010001.
- UAPI `linux/input-event-codes.h`: event types, `SYN_REPORT`, `SYN_DROPPED`, key and button codes (the set-1 scan code table in the file is built from these names and the published PC set-1 scan code list), `REL_*`, `ABS_*`, `MSC_SCAN`, `LED_*`, `REP_*`, the `*_MAX` values.
- `/sys/class/input` layout and file formats (capability bitmaps, `uevent` keys and order, `modalias`) as read on a Linux 7.3 machine.
- Behaviour checked with `tests/linux-abi/l36_evdev.c` (70 checks) on Linux 7.3 booted in QEMU with the same PS/2 devices (`tests/input/run.sh`).

## DRM/KMS display device (2026-11-28)

`ntoskrnl/tmabi/tmabi_linux_drm.c`, `drivers/directx/dxgkrnl/display.c` (handoff callback only): values and layouts only, no code.
- UAPI `drm/drm.h`, `drm/drm_mode.h`, `drm/drm_fourcc.h` (MIT license): ioctl numbers and struct layouts of `drm_version`, `drm_unique`, `drm_get_cap`, `drm_set_client_cap`, `drm_set_version`, `drm_gem_close`, `drm_event_vblank`, `drm_mode_card_res`, `drm_mode_crtc`, `drm_mode_modeinfo`, `drm_mode_get_connector`, `drm_mode_get_encoder`, `drm_mode_get_property`, `drm_mode_property_enum`, `drm_mode_connector_set_property`, `drm_mode_obj_get_properties`, `drm_mode_obj_set_property`, `drm_mode_get_blob`, `drm_mode_create_blob`, `drm_mode_destroy_blob`, `drm_mode_fb_cmd`, `drm_mode_fb_cmd2`, `drm_mode_crtc_page_flip`, `drm_mode_fb_dirty_cmd`, `drm_mode_create_dumb`, `drm_mode_map_dumb`, `drm_mode_destroy_dumb`, `drm_mode_get_plane_res`, `drm_mode_get_plane`, `drm_mode_set_plane`, `drm_mode_crtc_lut`; capability and client capability numbers, property flags, object type tags, `DRM_FORMAT_XRGB8888`, `DRM_EVENT_FLIP_COMPLETE`, `DRM_MODE_PAGE_FLIP_EVENT`.
- Device number 226:0 and the `/sys/class/drm` layout from `Documentation/admin-guide/devices.txt` and a Linux 7.3 machine.
- The capabilities, mode, object counts and error numbers follow Linux 7.3's simpledrm as observed with `tests/linux-abi/l37_drm.c` booted under OVMF in QEMU (`tests/display/run.sh`); where TimeOS differs (no `PRIME`, no `ADDFB2_MODIFIERS`, no atomic modesetting) it reports the capability as absent.

## Virtual consoles (2026-11-28)

`ntoskrnl/tmabi/tmabi_linux_vt.c`, `tmabi_linux_tty.c` (console terminals, `tty_nr`): values and layouts only, no code.
- UAPI `linux/vt.h`, `linux/kd.h` (GPL-2.0 WITH Linux-syscall-note): ioctl numbers `VT_*` and `KD*`, `struct vt_mode`, `struct vt_stat`, `struct vt_setactivate`, `VT_AUTO`/`VT_PROCESS`/`VT_ACKACQ`, `KD_TEXT`/`KD_GRAPHICS`, `K_RAW`..`K_OFF`, `KB_101`, `MAX_NR_CONSOLES`; key codes `KEY_LEFTCTRL`, `KEY_LEFTALT`, `KEY_F1`..`KEY_F12`, `KEY_RIGHTCTRL`, `KEY_RIGHTALT` from `linux/input-event-codes.h`.
- Device numbers 4:0 to 4:63 and the pseudo-terminal numbering in `tty_nr` from `Documentation/admin-guide/devices.txt`; `/sys/class/tty/tty0/active` from a Linux 7.3 machine.
- Switching rules, permissions and error numbers from `ioctl_vt(2)`, `ioctl_console(2)` and behaviour observed on Linux 7.3 with `tests/linux-abi/l39_vt.c` (`tests/vt/run.sh`).
- seatd (MIT, https://git.sr.ht/~kennylevinsen/seatd) was read to learn which calls a seat manager makes; none of its code is in the tree. Alpine's seatd package is installed at test time by `tests/alpine/seat.sh`.

## Console font and atomic modesetting (2026-11-28)

- `ntoskrnl/tmabi/tmabi_linux_font.h`: the 8x13 glyphs already in the tree in `drivers/base/bootvid/fontdata.c` (misc-fixed 8x13 by Markus Kuhn, public domain), copied as a table for the text consoles.
- `tmabi_linux_vtcon.c`: the Linux console's control sequences from `console_codes(4)` and the `linux` terminfo entry; no code copied.
- `tmabi_linux_drm.c` atomic modesetting: `struct drm_mode_atomic`, `DRM_MODE_ATOMIC_*` flags, `DRM_MODE_PROP_ATOMIC`/`OBJECT`/`SIGNED_RANGE`, `struct drm_format_modifier_blob` from UAPI `drm/drm.h`, `drm/drm_mode.h` (MIT); property names, ranges and error numbers as observed on Linux 7.3 simpledrm with `tests/linux-abi/l40_atomic.c`.
- `tests/ntkeys/ntkeys.c`: Win32 API only, built with mingw-w64 at test time.

## Alpine session packages (2026-11-28)

`LinuxBase/applications/alpine-session`: Alpine Linux v3.24 packages eudev 3.2.14-r6 (GPL-2.0), udev-init-scripts 35-r1, libblkid 2.42.3-r1, libeconf 0.8.3-r0, kmod-libs 34.2-r1, xz-libs 5.8.4-r0, zstd-libs 1.6.0-r1, dbus 1.16.2-r2 and dbus-libs (AFL-2.1 OR GPL-2.0), libexpat 2.11.0-r0 (MIT), seatd 0.9.3-r0 (MIT), downloaded with sha256 checks at build time and installed unchanged into a copy of the minirootfs by Alpine's apk; never committed. Sources: aports tag v3.24.4. An image that is passed on must carry the sources (SOURCES.txt next to the archive).

## NT services in Dinit, PE exec, fchmodat2 (2026-11-29)

- `tmabi_linux.c`/`tmabi_linux_at.c` `fchmodat2` (number 452, `AT_SYMLINK_NOFOLLOW`, `AT_EMPTY_PATH`): from the UAPI header `asm-generic/unistd.h` and `linux/fcntl.h` (Linux 7.3, `GPL-2.0 WITH Linux-syscall-note`) and the `fchmodat(2)` man page; errno and setuid-clearing rules observed on Linux 7.3 with `tests/linux-abi/l42_fchmodat2.c`. Which calls apk makes was seen by running apk-tools 3.0.9 (GPL-2.0-only) on Linux; no apk code is used.
- `tmabi_linux_pexec.c`: the console handle value -4 (`CONSOLE_HANDLE_SHELL_NO_WINDOW`) is the constant already in the tree's Wine-derived `sdk/include/wine/condrv.h` (LGPL-2.1-or-later); the command-line quoting follows Microsoft's documented C runtime rules ("Parsing C command-line arguments"). No Wine or WSL code is copied.
- `base/applications/cmdutils/tm-ntsvc`, `boot/tminit/scripts/tmctl`, `tm-nt-services`, `tm-boot-text-off`, Task Manager's `svcpage.c`: written for TimeOS against the documented Win32 service API and Dinit's `dinitctl` command line (Dinit is Apache-2.0; no Dinit code is used).

## DRM PRIME, process termination, KDE probe (2026-11-29)

- `tmabi_linux_drm.c` PRIME and the dma-buf descriptor: `struct drm_prime_handle`, `DRM_CLOEXEC`/`DRM_RDWR`, `DRM_CAP_PRIME`/`DRM_PRIME_CAP_*` from UAPI `drm/drm.h` (MIT); `struct dma_buf_sync`, `DMA_BUF_IOCTL_SYNC` and its flags from UAPI `linux/dma-buf.h` (Linux 7.3, `GPL-2.0 WITH Linux-syscall-note`, numbers only); the behaviour (one open file per buffer, `lseek`, `mmap`, `poll`, errors, `/dmabuf:` link) observed on Linux 7.3 simpledrm with `tests/linux-abi/l44_prime.c`. No Linux code is used.
- `ntoskrnl/ps/kill.c` `PspTerminateProcess`: the caller's own thread is ended last, as NT's `NtTerminateProcess` already does in this tree; own change, no outside code.
- `tests/alpine/kde.sh`, `gl-kill.sh`: install Alpine v3.24 packages at test time (Mesa 26.1.6, MIT; kmscube, MIT; Weston, MIT; KWin 6 and Qt 6, GPL/LGPL) from the Alpine mirror; nothing is copied into the tree or the image.
