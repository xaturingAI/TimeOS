# TimeOS roadmap: from Linux packages to a Wayland desktop beside NT apps

Short, ordered, and honest about size. Each step ends with a test that runs
in QEMU and the same check on real Linux. Ladder levels (L0-L10) and
graphics tiers (G0-G4) are the ones in AGENTS.md sections 9 and 10.
Status as of 2026-11-14 (see docs/STATUS.md: L3 done, step 4 locks/statfs done, mounts proposed).

## Where we are

Done: L0, L1 (static busybox, 158 checks), most of L2 (fork, exec, pipes,
signals at any time, job control, interactive shell on a kernel terminal),
threads and futex, vfork/posix_spawn, and Dinit as PID 1 (L5, early).
Static glibc programs with threads run.

## Stage A: real Linux packages (L3-L4)

1. **Memory mappings** (`docs/design/linux-mmap.md`, needs approval):
   page-granular `mmap`, `MAP_FIXED`, `/proc/self/maps`, then shared memory
   and shared futexes.
2. **Dynamic linking**: dynamically linked busybox with `ld-musl`, then
   glibc programs with `ld-linux-x86-64.so.2`; `dlopen`. Needs 1.
3. **Filesystem breadth**: `mount` with a mount table, `proc`, `tmpfs`,
   bind mounts, overlay (also the writable layer over the sealed core);
   `statfs`, `inotify`, extended attributes, file locks (`flock`, `fcntl`).
4. **LinuxBase recipes with a build step**: musl toolchain (`pacman -S
   musl` on the host is enough to start), then coreutils, bash, util-linux.
   Test: their own test suites where they are small (coreutils `make
   check` subset).
5. **A compiler on TimeOS**: `tcc` first, then gcc or clang building a
   program inside TimeOS (end of L4).

## Stage B: a distribution (L5-L7)

6. **Dinit supervising real services** (syslog, a getty on `tty1`-`tty9`).
7. **Users and permissions**: uid/gid mapped to tokens (AGENTS.md 7),
   `/etc/passwd`, `login`, `su` through the `doas` broker.
8. **Networking**: sockets to the NT network stack (TCP/UDP), DNS,
   `/etc/resolv.conf`; Unix sockets with fd passing (`SCM_RIGHTS`), which
   Wayland and D-Bus need.
9. **Alpine rootfs** boots to a login (L6); `apk add` works (L7).
   Package managers run inside a writable rootfs, not on the sealed core.

## Stage C: desktop foundations (L8-L9, G0-G1)

10. **Event and IPC plumbing**: `epoll` completeness, `eventfd`,
    `timerfd`, `signalfd` (exist, need breadth), D-Bus (a user-space
    daemon, needs 8), `memfd` + sealing (needs 1).
11. **Devices**: `evdev` (keyboard, mouse from the NT input stack),
    `uinput`, netlink uevents, a udev-compatible device database,
    seat management (a `seatd`-style broker).
12. **Graphics G1**: `/dev/dri` with the DRM core interface, virtio-gpu in
    QEMU, llvmpipe (software Mesa). Test: `modetest`, `kmscube`.
13. **Wayland compositor**: Weston, then a wlroots compositor (sway).
    Test: `weston-simple-shm`, `weston-terminal`.
14. **Xwayland** for X11 programs.

## Stage D: NT and Linux on one desktop

15. **One compositor for both**: NT apps (win32k/DWM today) and Wayland
    clients on the same screen. Two ways, to be decided by a design:
    (a) the Linux compositor is the desktop and NT windows are shown
    through a bridge (each NT top-level window as a Wayland surface), or
    (b) DWM stays the desktop and Wayland surfaces become NT windows. (a)
    fits the Linux-first direction and the DRM/KMS-only graphics plan; (b)
    keeps NT apps native. Prototype both on G1 before choosing.
16. **Shared clipboard, drag and drop, file dialogs** across the two
    worlds; one input stack (evdev under both).
17. **Real GPUs (G2-G3)**: LinuxKPI, Intel then AMD, Mesa hardware drivers,
    Vulkan; DXVK/VKD3D-Proton for Windows games.

## Rules that keep this on track

- One subsystem at a time, each with a design where AGENTS.md asks for
  one, tests on TimeOS and real Linux, and `docs/STATUS.md` updated.
- The NT side keeps working at every step (Dinit boot test, NT session).
- Nothing is called done until it ran in QEMU.
