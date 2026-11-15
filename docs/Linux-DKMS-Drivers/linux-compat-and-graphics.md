# Design: Linux Compatibility Targets and Graphics Strategy

**Status:** Proposal (not approved, not implemented)
**Suggested location:** `docs/design/linux-compat-and-graphics.md`
**Priority:** Linux compatibility is the PRIMARY FOCUS of the project.
**Owner approval required before implementation.**

Same caveat as the other design docs: this was written without reading LiberNT's source. Where it names NT internals, confirm the real names and behavior first (Phase 0 recon) and report mismatches instead of forcing the design.

---

# Part 1: Linux Compatibility Targets

## 1.1 Goal and definition

**Goal:** unmodified Linux binaries and packages run on TimeOS with no source changes and no recompilation. Only filesystem paths are handled by the OS, through the Linux personality view (the app sees a normal FHS root).

"Compatible" means:
1. Same syscall numbers, argument layouts, struct layouts, errno values, and signal behavior as real Linux.
2. Same pseudo-filesystems (`/proc`, `/sys`, `/dev`) with the content and formats programs parse.
3. Same observable semantics for processes, threads, memory, files, sockets, and signals.
4. Anything not implemented fails loudly and traceably (see 1.8), never silently.

## 1.2 Version pinning

- Pin the target to **one Linux kernel version (a current LTS release)**, chosen at the start of Phase 1 and recorded in `docs/LINUX_COMPAT.md`. All struct layouts, syscall numbers, `/proc` formats, and later the driver shim (Part 2) follow that version.
- Report that version through `uname`. Programs use it for feature detection, so be honest: only claim features that actually work.
- Bump the pinned version deliberately, as its own tracked task. Never drift.

## 1.3 Architectures

- **x86-64:** primary.
- **i386 (32-bit compat):** needed for old 32-bit Linux binaries, mirroring the 32-bit PE support. Separate syscall table, `int 0x80` and `sysenter` entry. Lower priority than x86-64 but design for it from the start.
- **ARM64:** later. Keep architecture-specific code behind interfaces. Note ARM64 Linux has a different syscall number table.

## 1.4 Compatibility ladder (milestones with acceptance tests)

| Level | Milestone | Acceptance test |
|-------|-----------|-----------------|
| L0 | Static ELF, no libc | Hello world using `write` and `exit_group`; correct exit codes |
| L1 | Static busybox | `sh`, `ls`, `cat`, `echo`, `cp`, `mv`, `rm`, `grep`, `sed` pass a scripted test |
| L2 | Process model | `fork`, `execve`, `wait4`, pipes, job control, signals; a shell script with pipelines and background jobs works |
| L3 | Dynamic glibc and musl | `ld.so` loads libc; dynamically linked hello world; `dlopen` works |
| L4 | Core userland | bash, coreutils, util-linux, findutils, tar, gzip, make, gcc compile a small C program on TimeOS |
| L5 | Init and services | Dinit (or another init) runs as a Linux-personality process and supervises services |
| L6 | Distro rootfs | An Alpine (musl) and a Debian or Arch (glibc) minimal rootfs boots to a login prompt |
| L7 | Package managers | `apk`, `apt`, `pacman` install and remove packages inside a rootfs |
| L8 | Containers and sandboxes | user namespaces, cgroups v2, seccomp work well enough for Flatpak, bubblewrap, Chromium sandbox, then podman |
| L9 | Desktop-critical interfaces | netlink, udev events, evdev, `/dev/dri` (Part 2) |
| L10 | Full desktop | Wayland compositor, Xwayland, a full desktop environment, systemd compatibility (stretch) |

Do not skip levels. Each level's tests become permanent regression tests.

## 1.5 Syscall coverage plan

Implement in priority groups. Use the list produced by `strace -f` against the target software on real Linux as the real checklist for each level. Track every syscall in `docs/LINUX_COMPAT.md` with status: `done`, `partial` (with what is missing), `stub` (returns a harmless value), `ENOSYS`.

| Group | Examples | Needed by |
|-------|----------|-----------|
| Basic I/O | `read write open openat close lseek pread64 pwrite64 readv writev dup dup2 dup3 pipe pipe2 fcntl ioctl` | L0-L1 |
| Process | `fork vfork clone clone3 execve exit exit_group wait4 waitid getpid getppid gettid setsid setpgid prctl` | L2 |
| Memory | `mmap munmap mprotect mremap madvise brk mlock msync membarrier` | L1-L3 |
| Signals | `rt_sigaction rt_sigprocmask rt_sigreturn rt_sigsuspend kill tgkill sigaltstack signalfd4` | L2 |
| Threads | `futex set_tid_address set_robust_list arch_prctl sched_yield sched_getaffinity` | L3 |
| Files/metadata | `stat fstat lstat newfstatat statx access readlink getdents64 getcwd chdir rename renameat2 unlink mkdir rmdir symlink link chmod chown utimensat truncate fallocate fsync` | L1 |
| Event I/O | `poll ppoll select pselect6 epoll_create1 epoll_ctl epoll_wait eventfd2 timerfd_* inotify_* ` | L3-L5 |
| Time | `clock_gettime nanosleep clock_nanosleep gettimeofday timer_*` (plus vDSO) | L1-L3 |
| Sockets | `socket bind listen accept4 connect sendto recvfrom sendmsg recvmsg setsockopt getsockopt socketpair shutdown` | L4-L5 |
| Identity/limits | `getuid setuid getresuid setgroups capget capset getrlimit prlimit64 uname sysinfo` | L2 |
| Sandbox/isolation | `unshare setns clone` namespace flags, `seccomp`, `pivot_root`, `mount`, `umount2`, `chroot` | L8 |
| Modern | `pidfd_open pidfd_send_signal memfd_create copy_file_range getrandom close_range openat2` | L5-L9 |
| Later | `io_uring_*`, `bpf`, `perf_event_open`, `ptrace`, `userfaultfd`, `fanotify_*`, `landlock_*` | L8+ |

Rules:
- Unknown syscall: return `-ENOSYS`, never crash, log once per syscall number per boot with the process name.
- Every user pointer is validated and accessed through probe-and-copy helpers. Bad pointers return `-EFAULT`.
- Error codes must match Linux for the same failure. Compare against real Linux with a differential test (1.9).
- Partial implementations are allowed only if documented. Prefer a correct subset of flags and `-EINVAL` or `-EOPNOTSUPP` for the rest, never silently ignoring flags.

## 1.6 Subsystem requirements

### Process and thread model
- `fork`: needs copy-on-write address space duplication. NT has no `fork`, but old NT POSIX subsystems cloned an address space using process creation with no section handle. Verify what LiberNT supports. This is the single most important Phase 3 design decision, so write a design doc before coding.
- `clone` with the flag combinations glibc and musl use for threads (`CLONE_VM|CLONE_FS|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD|CLONE_SETTLS|CLONE_PARENT_SETTID|CLONE_CHILD_CLEARTID`), then namespace flags (`CLONE_NEW*`) for L8.
- Linux PID and TID numbering separate from NT's. Maintain a per-namespace PID table. PID 1 semantics per namespace (reparenting orphans, zombie reaping).
- `execve`: shebang handling, `AT_*` auxiliary vector (`AT_PHDR AT_PHENT AT_PHNUM AT_PAGESZ AT_BASE AT_ENTRY AT_RANDOM AT_HWCAP AT_SYSINFO_EHDR AT_EXECFN`), stack layout, `argv` and `envp` limits, close-on-exec, setuid semantics mapped to the TimeOS capability model.
- Process groups, sessions, controlling terminals, `SIGHUP`/`SIGCONT` rules, orphaned process group handling.

### Memory
- `mmap` flags: `MAP_PRIVATE`, `MAP_SHARED`, `MAP_ANONYMOUS`, `MAP_FIXED`, `MAP_FIXED_NOREPLACE`, `MAP_GROWSDOWN`, `MAP_STACK`, `MAP_NORESERVE`, `MAP_POPULATE`, `MAP_HUGETLB` (later). Fixed-address mappings must be honored exactly. NT's 64 KB allocation granularity versus Linux's 4 KB pages is a known trap, so decide how the Linux personality gets 4 KB granularity.
- Overcommit: Linux apps assume lazy allocation and an OOM killer. NT refuses to promise memory it cannot back. The Linux personality gets its own commit policy (heuristic overcommit by default, mirroring `vm.overcommit_memory` semantics) and an OOM policy. Coordinate with the swap and zram design.
- `/proc/self/maps`, `/proc/self/smaps`, `/proc/meminfo` must be accurate. Many runtimes (JVM, Go, glibc malloc, Chromium) parse them.
- vDSO: map a small shared object with `clock_gettime`, `gettimeofday`, `time`, `getcpu` fast paths, advertised through `AT_SYSINFO_EHDR`. Start with a vDSO that makes real syscalls, optimize later.
- Stack growth, guard pages, `MAP_GROWSDOWN` behavior as programs expect.
- ASLR for Linux processes, and W^X policy decisions made explicitly (some JITs require RWX or `mprotect` transitions).

### Signals
- Linux signal frames on the user stack, `rt_sigreturn`, `sigaltstack`, per-thread masks, process-directed versus thread-directed delivery, `SA_RESTART`, `SA_SIGINFO` with correct `siginfo_t` and `ucontext_t` layouts, real-time signals, `SIGCHLD` semantics, core dump behavior (`SIGSEGV` etc.) and `WCOREDUMP` status bits.
- The Linux personality owns signal delivery entirely. Do not try to merge it with NT exceptions or APCs. NT hardware exceptions are translated into the matching Linux signal (`SIGSEGV`, `SIGBUS`, `SIGFPE`, `SIGILL`, `SIGTRAP`).

### Threads and synchronization
- `futex` is the most important primitive: `FUTEX_WAIT`, `FUTEX_WAKE`, `FUTEX_REQUEUE`, `FUTEX_CMP_REQUEUE`, `FUTEX_WAIT_BITSET`, priority-inheritance futexes, private versus shared futexes, robust futex lists on thread exit. Back it with NT keyed events or wait blocks, but test semantics against Linux.
- TLS via FS base (`arch_prctl`), preserved across context switches.
- `set_tid_address`, `CLONE_CHILD_CLEARTID` wake-on-exit behavior (glibc `pthread_join` depends on it).
- Scheduling syscalls and affinity mapped onto the NT scheduler with documented differences.

### Files and filesystem semantics
- Case-sensitive names, arbitrary bytes except `/` and NUL in names, symlinks (including loops and `ELOOP` limits), hard links, `O_TMPFILE`, `O_PATH`, `O_DIRECT` (best effort), `O_CLOEXEC`, `AT_*` flags on all `*at` syscalls, `renameat2` flags.
- Unix permission bits, owner and group, `umask`, sticky and setgid directories, ACL and xattr support where the underlying filesystem allows (`user.*`, `trusted.*`, `security.*`, `system.posix_acl_*`).
- Locking: `flock`, POSIX record locks (`fcntl F_SETLK`, with their odd per-process semantics), open file description locks (`F_OFD_*`).
- Notification: `inotify` first (huge number of desktop tools depend on it), `fanotify` later.
- Special files: FIFOs, Unix domain sockets as filesystem objects, device nodes, `/dev/null`, `/dev/zero`, `/dev/full`, `/dev/random`, `/dev/urandom`, `/dev/tty`, `/dev/ptmx`, `/dev/pts/*`, `/dev/shm`, `/dev/fd`, `/dev/stdin|out|err`.
- `statx`, `getdents64` ordering and `d_type`, correct `st_dev`, `st_ino`, `st_nlink`, `st_blksize`.
- Mount semantics: bind mounts, `MS_*` flags, mount namespaces, `pivot_root`, `/proc/self/mountinfo` format.

### Pseudo-filesystems
Implement as filesystem drivers generating content on demand, with formats parsed by real software.

| Path | Minimum content |
|------|-----------------|
| `/proc/self/*`, `/proc/<pid>/*` | `exe cwd root fd/ fdinfo/ maps smaps status stat statm cmdline environ comm cgroup ns/ mountinfo limits` |
| `/proc` system | `cpuinfo meminfo uptime loadavg version stat mounts filesystems swaps cmdline sys/ net/` |
| `/proc/sys` | `kernel/{hostname,osrelease,pid_max,random/*}`, `vm/{overcommit_memory,swappiness,max_map_count}`, `fs/{inotify/*,file-max}`, `net/*` |
| `/sys` | `devices/system/cpu`, `class/*`, `block/*`, `bus/pci/devices`, `kernel/mm`, DRM and input device nodes (Part 2), `fs/cgroup` |
| `/dev` | devtmpfs behavior plus the special files above |
| cgroupfs | cgroup v2 unified hierarchy (`cpu memory pids io`), mapped to TimeOS jails and quotas |

### Networking
- Socket families: `AF_UNIX` (stream, dgram, seqpacket, abstract namespace, `SCM_RIGHTS` fd passing, `SCM_CREDENTIALS`), `AF_INET`, `AF_INET6`, `AF_NETLINK` (route, uevent, generic), `AF_PACKET` (later).
- Netlink is required for NetworkManager, `ip`, udev, and many desktop components. Do not defer it past L9.
- Socket options and behaviors programs depend on: non-blocking I/O, `SO_REUSEADDR`, `SO_REUSEPORT`, `TCP_NODELAY`, `SO_PEERCRED`, `MSG_NOSIGNAL`, `SOCK_CLOEXEC`.
- Network stack choice is a separate design decision (reuse and adapt the NT stack versus a BSD-derived stack). Whichever is chosen, the Linux socket ABI sits on top.

### Identity and security
- UID/GID model with supplementary groups, mapped onto TimeOS capabilities and tokens (see Security Model in AGENTS.md). Linux uid 0 inside a jail maps to a restricted, jail-scoped token.
- POSIX capabilities (`capget`, `capset`, `CAP_*` semantics) mapped to TimeOS capabilities.
- `seccomp`: strict mode and BPF filter mode (needed by Chromium, Flatpak, systemd, Docker). Implement the classic BPF interpreter. Filters must run before dispatch.
- User namespaces (needed for unprivileged sandboxes), PID, mount, network, UTS, IPC namespaces, and the `/proc/self/ns/*` handles.
- `no_new_privs`, `prctl` options, `setrlimit` limits.

### Terminals
- `pty` (`/dev/ptmx`, `/dev/pts`), full termios and ioctl set (`TCGETS`, `TCSETS*`, `TIOCGWINSZ`, `TIOCSWINSZ`, `TIOCSCTTY`, `TIOCNOTTY`), line discipline behavior, `SIGWINCH`, virtual consoles later.

## 1.7 `uname`, identity, and detection
- `uname` reports `Linux` as sysname for Linux personality processes (programs check it). Provide a distinct, documented marker for TimeOS (for example in `/etc/os-release` and a TimeOS-specific `/proc` entry) so tools can detect it when they need to, without breaking programs that check for Linux.
- `/etc/os-release` identity is a design decision for the owner (see open questions).

## 1.8 Unimplemented features policy
- Return `-ENOSYS` for unknown syscalls and `-EOPNOTSUPP` or `-EINVAL` for unsupported flags, matching real Linux where it would also refuse.
- A kernel log line the first time any process hits an unimplemented syscall or flag, including process name and arguments, so the missing-feature list builds itself from real use.
- A compatibility counter file (for example `/proc/timeos/compat`) listing unimplemented hits, used by the agent to choose what to implement next.
- Never "fake success" for operations that change state (for example pretending `mount` succeeded).

## 1.9 Testing strategy

1. **Differential tests:** every syscall test runs on real Linux and on TimeOS, with the outputs compared (return values, errno, struct contents). Store expected results as fixtures.
2. **Linux Test Project (LTP):** track pass rate per syscall group in `docs/LINUX_COMPAT.md`. Maintain a known-failures list with reasons.
3. **Kernel selftests** (Linux `tools/testing/selftests`) where they apply to the user-visible interface.
4. **libc test suites:** musl's libc-test and glibc's own tests, run inside TimeOS.
5. **Real software ladder** (section 1.4): each level's test is an automated QEMU boot-and-run script.
6. **Strace-driven:** for each target program, collect `strace -f -ff` from real Linux and use it as the checklist and as a regression trace.
7. **Fuzzing:** syscall fuzzing of the Linux dispatcher (syzkaller-style, or a simple coverage-guided harness), including bad pointers, invalid flags, huge sizes, and concurrent calls. The kernel must never panic from a Linux-personality syscall.
8. **Stress tests:** many threads with futexes, fork bombs inside a jail with limits, large mmap churn, signal storms.
9. **Performance baselines:** compare syscall latency, context switch, pipe throughput, `fork+exec`, and file I/O against Linux in the same VM. Track regressions.

All tests run in CI in QEMU. A failing regression blocks merge.

## 1.10 Licensing rules
- Implement from man pages, the Linux UAPI headers (exported user-space API headers, which carry the Linux syscall exception), and observed behavior. Record the source and kernel version of every header copied in `docs/THIRD_PARTY.md`.
- Do NOT copy code from the Linux kernel (GPLv2) into the TimeOS tree. Do not paraphrase kernel code from memory closely enough to be a derivative. If a subsystem needs a reference, read its behavior from documentation and tests.
- Code taken from BSD-licensed projects (FreeBSD, OpenBSD) needs owner approval and a log entry. FreeBSD's Linuxulator is a useful reference design for the syscall layer.
- Check LiberNT's own license for how it combines with any imported code.

## 1.11 Risks (Linux compatibility)

| Risk | Mitigation |
|------|-----------|
| `fork` on NT is hard to get right and fast | Dedicated design doc, prototype, and benchmarks before Phase 3 coding |
| NT 64 KB allocation granularity versus Linux 4 KB pages | Decide mapping strategy early; test `mmap` with fixed addresses heavily |
| Signal delivery races | Own signal implementation, stress tests, fuzzing |
| Overcommit and OOM mismatch | Separate commit policy per personality, integrated with swap design |
| Hidden dependence on exact `/proc` formats | Capture real `/proc` files from Linux and diff formats |
| Scope explosion | Strict ladder, no skipping levels, compat matrix as single source of truth |
| Silent wrong behavior | Differential tests, loud `ENOSYS`, never fake success |

---

# Part 2: Graphics Strategy

## 2.1 Principle

**Make the Linux DRM/KMS stack the single GPU foundation.** Wayland, Xwayland, Mesa, and games all sit on it. Windows games run through DXVK and VKD3D-Proton (Direct3D to Vulkan on Mesa), so they do not need Microsoft's `dxgkrnl`. Native WDDM support (`dxgkrnl` reimplementation) is an optional long-term stretch, not a dependency of the desktop.

## 2.2 Tiers

| Tier | What | When |
|------|------|------|
| **G0** | Firmware framebuffer (UEFI GOP or basic VGA), text console, software drawing | Boot and the always-available fallback floor |
| **G1** | virtio-gpu (QEMU) plus software rendering (Mesa llvmpipe for OpenGL, lavapipe for Vulkan); Wayland compositor works | First desktop milestone, no real GPU driver needed |
| **G2** | LinuxKPI plus real DRM drivers: Intel (i915/xe), AMD (amdgpu), then others | Real hardware acceleration |
| **G3** | Mesa hardware drivers, Vulkan, plus DXVK and VKD3D-Proton for Windows games | Gaming milestone |
| **G4 (stretch)** | Native WDDM / `dxgkrnl` reimplementation for vendor Windows GPU drivers | Only if needed; clean-room, large effort |

Per-device driver fallback follows the fallback chain design: hardware DRM driver, then retry, then alternate driver, then G1 software rendering, then G0 framebuffer. Record last-known-good per device.

## 2.3 Components needed

**Kernel side (TimeOS provides):**
- DRM core: device nodes `/dev/dri/card*` and `/dev/dri/renderD*`, the ioctl set libdrm uses, `drmModeGetResources` and atomic KMS (`DRM_IOCTL_MODE_ATOMIC`), page flip events, vblank.
- Memory management for GPUs: GEM and TTM-style buffer objects, `dma-buf` export and import (file descriptors passed between processes via `SCM_RIGHTS`), `sync_file` and explicit sync fences, `memfd` for shared memory.
- PCI enumeration, BAR mapping (`ioremap`), MSI/MSI-X interrupts, DMA mapping with an **IOMMU** (Intel VT-d, AMD-Vi). Without an IOMMU a buggy driver can corrupt memory through DMA, so isolation claims depend on it.
- Power management hooks: runtime PM, ACPI, suspend and resume basics.
- Input: `evdev` (`/dev/input/event*`), `uinput`, correct `EVIOCG*` ioctls, hotplug via uevents.
- Udev events: a netlink uevent socket plus `/sys` device attributes, so udev (or eudev, or mdev-style replacements) can create nodes and apply rules.
- Seat and session support: `seatd` or logind-compatible interface for compositors to take devices without root.

**User space (ported or packaged):**
- libdrm, Mesa (with the Linux personality's loader), libinput, libevdev, xkbcommon, libwayland, a compositor, Xwayland, PipeWire/ALSA for audio, D-Bus, polkit.
- Compositors, in order: Weston (simple, good test), a wlroots-based compositor (sway), then KDE Plasma or GNOME.
- **Xorg** itself needs KMS and real hardware access; run X applications through **Xwayland** by default. Support native Xorg as a later milestone once the KMS and input paths are mature.
- TimeOS-native compositor idea (stretch): one compositor that hosts Wayland surfaces and Win32 windows as equals.

## 2.4 Running Linux GPU drivers: LinuxKPI strategy

There is no stable Linux in-kernel driver ABI. DKMS works because it recompiles module source against the exact kernel headers in use. TimeOS options:

| Approach | Verdict |
|----------|---------|
| **LinuxKPI shim** (FreeBSD's method) | **Recommended.** Provide Linux-compatible kernel headers and APIs implemented on TimeOS primitives. Compile drivers from source against them. FreeBSD runs amdgpu and i915 this way. |
| Load prebuilt `.ko` binaries | Brittle; depends on exact config and struct layouts. Not recommended. |
| Real Linux kernel as a driver domain (VM or library OS) | Accurate but sharing the GPU with the host is hard. Possible fallback for specific hardware. |

Plan:
1. **Pin one Linux version** (the same as Part 1) for the shim headers and the driver sources.
2. Implement the shim layer in dependency order: types and macros, `kmalloc`/`kfree`, `kref`, `list_head`, `idr`, `mutex`, `spinlock`, `rwsem`, RCU (simplified), `workqueue`, `timer`, `wait_queue`, `completion`, `atomic_*`, `kthread`, PCI API, `ioremap`, DMA API (`dma_alloc_coherent`, `dma_map_*`), IRQ API, `firmware loading`, `device model` (`struct device`, `kobject`, sysfs attributes), `i2c`, `acpi` helpers, `dma-buf`, `dma-fence`, DRM core, `ttm`.
3. Port in this order: **virtio-gpu** (simple, works in QEMU, no hardware needed), then Intel integrated graphics, then AMD (amdgpu is large but well supported by the FreeBSD precedent), then others.
4. Ship a **`tm-linux-headers`** package so `dkms` can find and build simple out-of-tree modules against the shim.
5. **Honest limits:** this will run the main DRM drivers and simple modules that stay within the shim. It will not run every DKMS module. Modules using obscure internals, patched kernels, or tight version dependencies will need individual porting. State this in user-facing docs.
6. **NVIDIA:** the proprietary driver is a closed binary with its own kernel interface layer, and the open kernel modules depend heavily on current Linux internals. Check the current upstream status before promising anything. Treat NVIDIA as a stretch target after AMD and Intel work, and consider the nouveau/NVK open path.
7. **Licensing:** Linux drivers are GPLv2. Check how loading GPL driver code interacts with LiberNT's license and TimeOS distribution, and decide before importing any driver source. Keep GPL driver code in clearly separated modules with its own license notices (the FreeBSD approach of keeping LinuxKPI-consuming drivers separate from the BSD core is a precedent).

## 2.5 Windows graphics (games and apps)

- **Primary path:** DXVK (D3D9/10/11) and VKD3D-Proton (D3D12) running in the Windows personality, translating to Vulkan on the Mesa drivers from G2/G3. No `dxgkrnl` needed.
- The Windows personality needs a user-mode graphics layer that makes `d3d*.dll` and `dxgi.dll` resolve to those translation DLLs, plus a Win32 window and presentation path that hands buffers to the compositor.
- Anti-cheat caveats are in the Gaming section of AGENTS.md. Do not promise kernel anti-cheat support.
- **Native WDDM (G4):** only if the owner decides vendor Windows GPU drivers matter. It requires a clean-room `dxgkrnl` reimplementation (you cannot copy Microsoft's code) and compatibility with undocumented internals. Do not start this before G3 works.

## 2.6 Graphics milestones and tests

| Milestone | Test |
|-----------|------|
| G0 | Text console and a framebuffer pixel test on QEMU and real hardware |
| G1a | virtio-gpu driver binds; `modetest` lists connectors and sets a mode |
| G1b | `weston-simple-shm`, then Weston desktop on software rendering |
| G1c | `libinput` events reach a Wayland client (keyboard and mouse), `weston-terminal` works |
| G1d | Xwayland runs `xterm` and `xeyes` |
| G2a | Intel or AMD driver binds on real hardware; modeset works |
| G2b | `kmscube`, then `glxgears` (via Xwayland) with hardware acceleration |
| G2c | `vkcube` and `vulkaninfo` report a real device |
| G3a | `glmark2` and a desktop environment (sway first, then Plasma or GNOME) |
| G3b | DXVK and VKD3D-Proton run a Direct3D sample from the Windows personality |
| G3c | A real game through the Windows personality (single player, no kernel anti-cheat) |

Add a hotplug test (monitor connect and disconnect), a suspend and resume test, a GPU hang and reset test (feeds the driver fallback chain), and a multi-monitor test.

## 2.7 Graphics risks

| Risk | Mitigation |
|------|-----------|
| LinuxKPI shim is huge | Port virtio-gpu first, add APIs only when a driver needs them, track shim coverage |
| GPL license interactions | Decide policy before importing drivers; keep GPL code isolated and labeled |
| GPU buffer sharing semantics (dma-buf, fences) are subtle | Test with a simple compositor before real drivers |
| No IOMMU on some machines | Detect and warn; run drivers in a more guarded mode; document reduced isolation |
| Driver reset and fallback complexity | Boot-time fallback first, live switching later |
| Vendor driver quality (NVIDIA) | Treat as stretch; document support status per vendor |
| Anti-cheat expectations | Be honest in docs; support only user-mode modes developers opt into |

---

# Part 3: Open questions for the owner

1. Which Linux LTS version should be pinned? (Agent proposes the current LTS at Phase 1 start; owner confirms.)
2. What should `/etc/os-release` and `uname` identify as for Linux processes? (Proposal: `uname` says Linux, `os-release` says TimeOS with an ID-LIKE entry.)
3. i386 Linux support: required for the first release, or after x86-64 is solid?
4. First distro rootfs target: Alpine (musl, small) first, or Debian/Arch (glibc) first? (Proposal: Alpine first.)
5. Is the GPL driver policy acceptable: LinuxKPI-consuming GPL drivers kept in separate, labeled modules?
6. Should the compositor path start with Weston (testing) and then sway, or go straight toward a TimeOS-native compositor?
7. Native Xorg: needed, or is Xwayland acceptable as the X11 story?
8. Is native WDDM / `dxgkrnl` (G4) in scope at all, or permanently out of scope?
