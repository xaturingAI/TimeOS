# AGENTS.md

Instructions for AI agents working in this repository.

## 1. Project Summary

**Project name: TimeOS.** The build should print "Compiling TimeOS" (or equivalent) on start and finish. Code prefix: `Tm` (for example `TmAbi*`, `TmNs*`, `TmCap*`). Confirm with the owner before using a different prefix.

This repo is a fork of LiberNT (an open NT-compatible kernel). We are NOT maintaining LiberNT. We are using it as a starting point to build a **new kernel and OS** with its own design.

**PRIMARY FOCUS: Linux compatibility.** Until the owner says otherwise, prioritize work that moves the Linux compatibility ladder (section 9) forward. Windows (PE) support must keep working but is not the active focus.

**Goals**
1. Keep native support for Windows binaries (PE: EXE/DLL), including 32-bit apps.
2. Run unmodified Linux binaries and packages natively as ELF processes. Linux processes are launched directly as ELF, never wrapped in an EXE/DLL.
3. Later: Mach-O (macOS) binaries.
4. Run a full Linux desktop (Wayland/Xorg), bash, and standard Linux userland.
5. Every ABI sees the environment it expects from its own OS (its own filesystem layout, identity, devices).
6. Strong security by design (jails, capabilities, privilege separation, optional VM isolation).
7. Diverge from NT's design where it helps (see section 5).

**Non-goals:** staying compatible with upstream LiberNT, merging upstream changes, contributing back, or spoofing/impersonating Windows to third-party software (see section 8).

## 2. Git Safety Rules (HARD RULES)

This repo is a fork: `https://github.com/xaturingAI/LiberNT-testing`. The original LiberNT repo is **off limits for writes**.

1. Only push to `origin` (the xaturingAI fork). Never push anywhere else.
2. Never add or use an `upstream` remote. If one exists, remove it or make it fetch-only with a disabled push URL.
3. NEVER run `git pull`, `git fetch`, `git merge`, or `git rebase` against the original LiberNT repo. Do not sync the fork with upstream. GitHub's "Sync fork" button must not be used.
4. NEVER open pull requests against the original LiberNT repo. When creating a PR, verify the base repository is `xaturingAI/LiberNT-testing`.
5. Before any push, run `git remote -v` and confirm every URL points at `xaturingAI/LiberNT-testing`.
6. Never force-push. Never rewrite published history. Never push to `main` directly: work on a branch named `phase-N-short-description` and open a PR into this fork's main for the owner to review.
7. Commit small and often. One logical change per commit, with a clear message explaining what and why.
8. Never commit secrets, tokens, or large binaries (disk images, build output). Use `.gitignore`.
9. Respect LiberNT's license. Keep existing license headers and notices. Do not copy code from Linux (GPL), Wine, ReactOS, Darling, FreeBSD, or OpenBSD into this tree without recording the source and license in `docs/THIRD_PARTY.md` and getting owner approval. BSD-licensed code (FreeBSD, OpenBSD, bhyve, doas) is the preferred source for ported components, but still must be logged.
10. If unsure whether an action could affect anything outside this fork, stop and ask.

## 3. Working Rules

- Work on ONE subsystem or syscall per task. Do not attempt large rewrites in a single step.
- Every change needs a test or a reproducible verification step. If it can't be tested yet, say so.
- Build and boot in QEMU before claiming anything works. Never say "done" without having run it.
- Do not delete or disable existing functionality (especially Win32/PE paths) without owner approval.
- Prefer small, reviewable diffs. Explain design decisions in `docs/design/`.
- At the end of every task, update `docs/STATUS.md` with: what was done, what works, what is broken, what is next.
- When behavior must match Linux, verify against a real Linux machine (strace output, man pages, LTP). Do not guess struct layouts or syscall numbers: copy them from the Linux UAPI headers (record the source).
- Keep kernel code and user-space code in separate directories. Keep each ABI personality in its own module directory.
- Make every new subsystem selectable in LiberNT's existing TUI kernel configuration (the menuconfig-style tool), so builds can include or exclude it. Personalities, security features, and optional drivers are all config options with sensible defaults.
- The build output should identify itself as TimeOS.
- Primary target: x86-64, with 32-bit x86 app support. ARM64 is a later target. Do not break the existing LiberNT ARM64 code, but do not spend effort on it yet. Keep architecture-specific code behind clear interfaces so ARM64 can follow.

## 4. Roadmap

Linux compatibility is the primary focus. Full details, acceptance tests, and syscall groups are in `docs/design/linux-compat-and-graphics.md` (sections 9 and 10 below summarize it). Do not skip phases.

### Phase 0: Setup
- Reproducible build from a clean checkout (document the exact commands).
- Boot in QEMU with serial output. Kernel debugging via serial plus GDB or WinDbg.
- CI that builds, boots, and runs a smoke test.
- Map out the existing TUI config system and how modules are selected.
- **Done when:** a fresh clone builds and boots with one command.

### Phase 1: ABI personality framework (Linux L0)
- Implement `docs/design/abi-personality.md` once approved. Personalities are loadable modules selectable in the TUI config.
- Pin the target Linux version (owner confirms) and record it in `docs/LINUX_COMPAT.md`.
- Minimal Linux personality: static ELF loader, `write` and `exit_group` only.
- **Done when:** a static no-libc hello world prints and exits with the right code, and PE still runs.

### Phase 2: Temporary Linux root (Linux L1)
- In-memory root with `/bin /usr /etc /dev /proc /tmp`, basic `/dev` nodes, minimal `/proc`.
- Implement the syscalls static busybox needs, driven by `strace -f` from real Linux. One at a time, each with a differential test.
- Loud `-ENOSYS` policy and unimplemented-syscall logging (compat doc section 1.8).
- **Done when:** static busybox `sh`, `ls`, `cat`, `echo`, `cp`, `grep`, `sed` pass a scripted test.

### Phase 3: Unix semantics (Linux L2)
- Write a `fork` design doc first (NT has no native `fork`; verify what LiberNT supports), then implement `fork`, `clone`, `execve`, `wait4`.
- `mmap` family with exact Linux flag behavior, `brk`, memory granularity decision (NT 64 KB versus Linux 4 KB).
- Signals (own implementation, Linux frames), process groups, sessions, controlling TTY, job control.
- Unix permissions, symlinks, hard links, case-sensitive names, per-process namespaces.
- **Done when:** an interactive shell with pipes, background jobs, and job control works.

### Phase 4: Real userland (Linux L3 to L5)
- Dynamic linking with glibc and musl, `futex`, TLS, `epoll`, `eventfd`, `timerfd`, `inotify`, Unix domain sockets, pty, `/proc` and `/sys` coverage, vDSO.
- bash, coreutils, util-linux, then a C compiler building a program on TimeOS.
- Dinit running as a Linux-personality process, supervising services.
- **Milestone metrics:** LTP pass rate and the compat matrix, tracked in `docs/STATUS.md`.

### Phase 5: Distros and sandboxing (Linux L6 to L8)
- Alpine rootfs boots to a login, then a Debian or Arch rootfs.
- `apk`, `apt`, `pacman` working in a rootfs.
- User, PID, mount, network namespaces, cgroups v2, `seccomp`, enough for bubblewrap, Flatpak, Chromium sandbox, then podman.

### Phase 6: Desktop-critical interfaces and graphics foundation (Linux L9, graphics G0 to G1)
- netlink (route and uevent), udev compatibility, `evdev`, `uinput`, seat management.
- `/dev/dri` and the DRM core interface, virtio-gpu, software rendering (llvmpipe), Weston, Xwayland.
- See section 10 for graphics tiers.

### Phase 7: Real GPUs and the full desktop (Linux L10, graphics G2 to G3)
- LinuxKPI shim, then virtio-gpu, Intel, AMD drivers, Mesa hardware drivers, Vulkan.
- sway, then a full desktop environment, systemd compatibility as a stretch.
- DXVK and VKD3D-Proton for Windows games through the Windows personality.

### Phase 8: Native filesystem
- Implement `docs/design/filesystem-layout.md` (can start earlier on the temporary root as planned there).
- Read-only NTFS and ext4 support, btrfs and ZFS as system root candidates.

### Phase 9: Security model
- Jails, capability tokens, doas broker, pledge/unveil-style restrictions, optional VM isolation tier (section 7).

### Phase 10: More ABIs
- Mach-O loader and Mach traps (study Darling). Every ABI remains a loadable personality module.

## 5. Design Pillars (what makes this a new kernel, not a modded NT)

Treat these as direction. Propose designs in `docs/design/` and get owner approval before big implementation.

1. **Pluggable ABI personalities.** PE, ELF, Mach-O are all loadable modules. The loader is chosen by file signature. Each personality owns its syscall table, process model, identity, and path view. Linux processes are launched as ELF directly.
2. **Per-process namespaces (from Plan 9 and Linux).** Each process has its own view of the filesystem, devices, and network. Personalities are mostly namespace presets.
3. **Everything is a handle (from NT, unified with Unix).** NT handles and Unix file descriptors are the same object underneath.
4. **Software as folders (from GoboLinux, with ideas from Haiku's packagefs).** Each installed program is its own immutable folder under `/Software`, tagged by platform and architecture. The folder tree is the package database. Per-process views are composed from the active links. Install, upgrade, and rollback are file and link operations.
5. **Immutable system with atomic updates (from macOS sealed volumes, FreeBSD boot environments, NixOS).** System root is read-only. Updates are snapshots with instant rollback.
6. **Queryable filesystem metadata (from Haiku BFS).** Extended attributes and indexes are first class.
7. **User-space drivers by default (from Redox and Fuchsia).** Only drivers that must be in-kernel are.
8. **Capability-based security (from Fuchsia, seL4, FreeBSD Capsicum).** Apps get explicit capabilities, with compatibility mapping for Unix UIDs and NT tokens.
9. **Jails as native objects (from FreeBSD).** Isolation is a kernel primitive.
10. **Copy-on-write filesystem with checksums and snapshots (from ZFS, APFS, btrfs).**
11. **Observability built in (from FreeBSD DTrace and Linux eBPF).**
12. **OpenBSD-style hardening.** pledge/unveil-style self-restriction, W^X enforcement, strong ASLR, privilege-separated system daemons, a minimal default install, and (stretch goal) randomized kernel layout at boot.

## 6. Filesystem and Namespace Design

Full design: `docs/design/filesystem-layout.md` (Layout E). Five places: System, Software, Settings, Users, Devices.

```
/System/                   sealed OS
  Generations/<N>/         boot picks one; rollback = pick another
  Current -> Generations/<N>
  History/                 read-only snapshots (OS, settings, data)
/Software/<Name>/
  <Version>-<platform>-<arch>/    Manifest, Files/, Services/
  Current-<platform>-<arch>  -> active version
  Previous-<platform>-<arch> -> kept for rollback
/Settings/                 system-wide config
  System/  <Name>/
/Users/<name>/
  Documents Desktop Downloads Music Pictures Projects ...
  Software/   view of /Software (read-only here)
  Games/      view of /Software, only programs whose Manifest has category: game
  Settings/   union view: /Settings (system, read-only) with this user's own settings on top
  Data/<Name>/  Cache/<Name>/
/Devices/
  Storage/<label>/         disks, USB, network shares (named, not lettered)
  Hardware/                input, graphics, audio, processes, sockets
```

Rules:
- **The filesystem is the package database.** Installed means the version folder exists in `/Software`. No separate database. Any index is a disposable cache. Provide a `tm-verify` repair tool.
- **Platform is in the folder name.** `<platform>` is `native`, `linux`, `windows`, or `macos`; `<arch>` is `x64`, `x86`, or later `arm64`. The `Manifest` is the source of truth and `tm-verify` flags mismatches. Dependencies resolve only within the same platform (plus `native`). A Linux process never sees `-windows-` folders and vice versa.
- Install, upgrade, rollback, and uninstall are file operations using atomic link replacement (create temp link, then rename). Keep at least 3 old versions per platform and architecture. Use a lock file per program name.
- **Settings layering:** program defaults, then `/Settings/<Name>` (all users), then `Users/<name>/Settings/<Name>` (that user). Removing a program never deletes Settings or Data.
- **Per-user views:** `Users/<name>/Software`, `Games`, and `Settings` are namespace-layer views (not copies, not plain symlinks). `Software` is read-only; `Games` is `Software` filtered by `category: game`; `Settings` is a union with the user's writable layer on top (copy on first write). The user's own settings are stored inside the user's folder. Personality views filter `Software` and `Games` by platform, so a Linux process never sees `-windows-` folders through `/home`.
- **Rule printed in READMEs:** cache is disposable, settings are resettable, data is never auto-deleted, user folders are the user's own.
- No drive letters in the native namespace. Windows processes get a synthesized `C:` (`C:\Windows` from System, `Program Files` from `-windows` software, `ProgramData` from Settings, `Users` from Users with `AppData` split into Settings, Data, Cache). Linux processes get a synthesized FHS view (`/usr` from `-linux` software, `/etc` from Settings, `/home` from Users, `/dev /mnt /media` from Devices; `/proc /sys /run` synthesized).
- Views are generated per (platform, architecture, active link set) and cached, since composing a Linux root from thousands of packages at process start is expensive. Invalidate when a `Current-*` link changes.
- Unmapped paths must look nonexistent: same "not found" error as a missing path, no leaks through listings, `/proc`, `/sys`, mount tables, or error messages. Write escape tests (`..`, symlinks, hard links, handle passing, `openat`).
- Per-program sandbox view: `/app`, `/data`, `/config`, `/cache`, `/shared`. Sandbox tier comes from the `Manifest`. Domains are not part of this layout and can be added later as an optional layer.
- Target filesystems: btrfs, ZFS, XFS, NTFS. Probe capabilities at mount time and degrade gracefully. Recommended system root: btrfs or ZFS. NTFS needs a symlink (reparse point) mapping layer and is weakest as a system root. Check OpenZFS (CDDL) license compatibility before porting.
- Per-directory case sensitivity: the `/Software` store is always case-sensitive. Windows views get case-insensitive behavior where needed, Linux views case-sensitive.

Implementation order follows section 12 of the layout design doc. Do not start until the owner approves it.

## 7. Security Model

### Jails
- Jails are kernel objects combining a namespace root, a restricted token, resource limits, and a network scope. Inspired by FreeBSD jails.
- On the NT base, investigate whether LiberNT supports job objects and server silos (the Windows container mechanism) and build on them if so. Report findings in `docs/ARCHITECTURE_NOTES.md` before designing.
- "Root" inside a jail is limited to that jail.

### Administrative privilege and doas
- Do not hack a setuid-style mechanism onto NT. NT uses tokens, SIDs, and privileges, not setuid.
- Implement `doas` (port from OpenBSD, BSD license, log in `THIRD_PARTY.md`) as a small client that talks to a minimal trusted **privilege broker**. The broker reads `doas.conf`, authenticates, and launches the command with an elevated token.
- Treat "root" as a set of capabilities, not a magic UID. The Linux personality maps uid 0 to a restricted, jail-scoped token. The Windows personality keeps normal elevation behavior. `doas` is the single way to request elevation.
- Keep the broker tiny, privilege-separated, and heavily tested. It is a prime attack target.

### Isolation tiers per package
1. **Trusted native:** capability sandbox only.
2. **Untrusted native:** jail plus pledge/unveil-style limits.
3. **Hostile or unknown:** micro-VM (hypervisor guest) with its VM monitor itself placed in a jail, so a VM escape lands in a second containment layer. Consider porting FreeBSD's bhyve (BSD license).
- Packages declare their requested tier and capabilities in a manifest. The user can raise but not silently lower the tier.
- Known costs to document: VM tiers need a hypervisor, GPU acceleration inside VMs is hard, and each VM runs a guest kernel. VMs are for risky apps, not the default desktop path.

### OpenBSD and Qubes-inspired features
- pledge/unveil-style API for apps to restrict themselves after startup.
- W^X and strong ASLR enforced by default.
- Privilege-separated system services.
- Qubes-style trust domains and controlled inter-domain channels for the VM tier.

## 8. Gaming and Anti-Cheat

Be realistic and honest about this area.

- **Games without kernel anti-cheat** should run through the PE/Win32 personality, provided the graphics stack works. The planned path is DXVK and VKD3D-Proton (Direct3D translated to Vulkan) on Mesa drivers over Linux DRM, which does not need `dxgkrnl` (see section 10). The graphics driver path is the biggest technical risk, not the CPU architecture. Track it as its own workstream with owner-visible status.
- **Kernel-mode anti-cheat (Easy Anti-Cheat, BattlEye, Vanguard, FACEIT)** loads its own driver and inspects Windows kernel internals, driver signing, boot integrity, and sometimes Secure Boot and TPM state. A custom kernel will be treated as unsupported or tampered. Expect these games not to work, and do not promise otherwise.
- **User-mode anti-cheat modes** (EAC and BattlEye offer Linux/Proton modes that individual developers must enable) are the realistic path. Support this by making the Windows personality capable of hosting those user-mode components, and test only against games whose developers enabled it.
- **Do NOT spoof or impersonate a stock Windows kernel to evade anti-cheat.** It violates terms of service, risks bans for the user, and is an arms race we should not join. Anti-cheat compatibility work must be limited to being a legitimately supported platform.
- Document tested games and their status in `docs/GAMES.md` (works, works without multiplayer, does not work, and why).

## 9. Linux Compatibility Targets (PRIMARY FOCUS)

Full design: `docs/design/linux-compat-and-graphics.md` (Part 1). Summary:

**Definition:** unmodified Linux binaries and packages run with no code changes. The Linux personality gives each process a normal FHS root. Same syscall numbers, struct layouts, errno values, signal behavior, and pseudo-filesystem formats as real Linux.

**Rules**
- Pin ONE Linux LTS version as the target. Record it in `docs/LINUX_COMPAT.md`. Struct layouts, syscall numbers, `/proc` formats, and later the driver shim follow it. Do not drift.
- Architectures: x86-64 first, i386 compat second, ARM64 later.
- Keep `docs/LINUX_COMPAT.md` as the single source of truth: every syscall with status (`done`, `partial`, `stub`, `ENOSYS`), plus LTP pass rates.
- Unknown syscalls return `-ENOSYS` and are logged once per syscall per boot with the process name. Unsupported flags return `-EINVAL` or `-EOPNOTSUPP`. NEVER fake success for state-changing operations.
- Every user pointer goes through probe-and-copy helpers. Bad pointers return `-EFAULT`. No Linux syscall may ever panic the kernel.
- Implement from man pages, UAPI headers, and observed behavior. Do NOT copy or closely paraphrase Linux kernel (GPLv2) source. Log every header source in `docs/THIRD_PARTY.md`.

**Compatibility ladder (do not skip levels)**

| Level | Milestone |
|-------|-----------|
| L0 | Static ELF hello world |
| L1 | Static busybox |
| L2 | `fork`, `exec`, pipes, job control, signals |
| L3 | Dynamic glibc and musl, `dlopen` |
| L4 | bash, coreutils, util-linux, a compiler |
| L5 | Dinit running and supervising services |
| L6 | Alpine, then Debian or Arch rootfs boots to login |
| L7 | `apk`, `apt`, `pacman` work |
| L8 | Namespaces, cgroups v2, `seccomp`: Flatpak, bubblewrap, Chromium sandbox, podman |
| L9 | netlink, udev events, evdev, `/dev/dri` |
| L10 | Full Wayland and Xwayland desktop; systemd compatibility as a stretch |

**Hard subsystems that need their own design doc before coding:** `fork`/`clone`, memory granularity and `mmap` semantics, signal delivery, `futex`, overcommit and OOM policy (coordinate with the swap design), namespaces and cgroups mapping onto TimeOS jails.

**Testing (all in CI under QEMU)**
1. Differential tests: run each test on real Linux and TimeOS and compare return values, errno, and struct contents.
2. Linux Test Project pass rate per syscall group, with a documented known-failures list.
3. musl libc-test and glibc tests run inside TimeOS.
4. `strace -f` from real Linux as the checklist and regression trace for each target program.
5. Syscall fuzzing (syzkaller-style or a simple coverage-guided harness): bad pointers, invalid flags, huge sizes, concurrency.
6. Stress tests: futex storms, fork bombs inside a limited jail, mmap churn, signal storms.
7. Performance baselines against Linux in the same VM (syscall latency, context switch, pipe throughput, fork+exec).

## 10. Graphics Strategy

Full design: `docs/design/linux-compat-and-graphics.md` (Part 2). Summary:

**Principle:** Linux DRM/KMS is the single GPU foundation. Wayland, Xwayland, Mesa, and games sit on it. Windows games use DXVK and VKD3D-Proton (Direct3D to Vulkan on Mesa), so `dxgkrnl` is NOT required. Native WDDM/`dxgkrnl` is an optional long-term stretch, only if the owner asks.

| Tier | What |
|------|------|
| G0 | Firmware framebuffer (UEFI GOP/VGA), text console; always-available fallback floor |
| G1 | virtio-gpu in QEMU plus software rendering (llvmpipe, lavapipe); Wayland compositor works |
| G2 | LinuxKPI plus real DRM drivers: Intel, then AMD |
| G3 | Mesa hardware drivers, Vulkan, DXVK and VKD3D-Proton for Windows games |
| G4 (stretch) | Native WDDM/`dxgkrnl` reimplementation |

**Driver strategy:** LinuxKPI shim (FreeBSD's method), pinned to the same Linux version as the ABI. Port virtio-gpu first, then Intel, then AMD. Ship a `tm-linux-headers` package so `dkms` can build simple modules. State plainly in user docs that this runs the main DRM drivers and simple modules, not every DKMS module. NVIDIA is a stretch target. Check current upstream status before promising anything.

**Rules**
- Detect and use an IOMMU (Intel VT-d, AMD-Vi). Warn when absent, since driver isolation depends on it.
- Run X applications through Xwayland first. Native Xorg is a later milestone.
- Desktop-critical kernel interfaces (netlink, uevents, evdev, dma-buf, sync_file, render nodes, memfd, seat management) are Linux compat work, not graphics-only work. Do not defer netlink past L9.
- Linux drivers are GPLv2. Do not import any driver source until the owner approves the license policy. Keep GPL driver code in clearly separated, labeled modules.
- Per-device fallback chain: hardware driver, retry, alternate driver, software rendering (G1), framebuffer (G0). Record last-known-good per device. Boot-time fallback comes before live switching.
- Graphics milestone tests (modetest, weston-simple-shm, weston, libinput events, Xwayland xterm, kmscube, glxgears, vkcube, glmark2, DXVK sample) are listed in the design doc. Each one is a permanent regression test.

## 11. First Tasks for the Agent

Start with Phase 0. Report back with:
1. The exact build commands that worked.
2. A log of a successful QEMU boot.
3. A list of the LiberNT components found (kernel, HAL, drivers, subsystems, TUI config system), written to `docs/ARCHITECTURE_NOTES.md`. Include: whether job objects or silos exist, how drive letters and the object namespace are implemented, how syscall entry works, and how the memory manager handles paging and process creation.
4. Specific facts for the Linux focus: can LiberNT create a process by cloning an address space (needed for `fork`), what page allocation granularity is exposed to user mode, how signals and exceptions are delivered, and what filesystems and storage drivers exist.
5. Whether any WDDM or `dxgkrnl` support exists (informational only).
6. A proposed module-loading plan for personalities, as a document only. Do not implement until the owner approves.
7. Draft `docs/LINUX_COMPAT.md` with the empty compat matrix and the proposed pinned Linux version for owner confirmation.
