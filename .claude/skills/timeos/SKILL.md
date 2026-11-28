---
name: timeos
description: How to work on TimeOS, the open-source NT-Unix kernel and OS forked from LiberNT. Load before any TimeOS kernel, Linux-personality, Dinit, LinuxBase, graphics/desktop, macOS-personality, build, QEMU-test or docs/STATUS work in this repo, and whenever the owner asks what to do next, how something fits the vision, or to plan a milestone (Wayland, Xorg, KDE, login manager, Mach-O, Swift, Cocoa).
---

# TimeOS

TimeOS is its own operating system: an NT 10.0 kernel (from LiberNT) reshaped into an
open, Unix-like NT kernel. It is not LiberNT and never contributes back. The owner loves NT
and macOS but not closed source, so every compatibility layer here is an open
reimplementation. `AGENTS.md` holds the binding rules; this skill is the working guide.

## The vision (what every change should move toward)

1. **Full native Linux.** Unmodified Linux ELF binaries and packages run directly (never
   wrapped in an EXE). Already working: bash/sh, busybox, musl and glibc dynamic programs,
   Alpine root with `apk` over HTTPS, `htop`, `nano`, eudev/udev. Owner-tested on real boots.
2. **Full Linux desktop.** Wayland, Xwayland, then Xorg, rendering on TimeOS; target is a
   **KDE Plasma session at startup**, plus a Linux **login manager** (SDDM first, others
   later), side by side with the **NT desktop**.
3. **Full NT 10.0 (Windows 11 era) software** keeps working through the PE personality,
   including 32-bit apps and games (games run natively on NT, no DXVK). Never break PE paths.
4. **macOS software later:** Mach-O loader and Mach traps, then Objective-C runtime,
   Foundation/AppKit/Cocoa, CoreGraphics (Quartz), and later the Swift runtime. Study
   Darling and GNUstep for design; log anything ported in `docs/THIRD_PARTY.md`.
5. **Dinit is the init system**, customized with a front end for NT services
   (`boot/tminit/`, `docs/design/dinit-init.md`). Later, users may swap in another Linux init
   while NT services keep a backend.
6. **100% user freedom:** easy Linux package install, choose any desktop environment, any
   login screen, later any init. Design for swappable parts, not one blessed stack.

Priority order today: Linux compatibility ladder first (AGENTS.md section 9), desktop
interfaces next, macOS last. If a request jumps ahead (for example "make KDE boot"), break
it down to the next unfinished ladder step and say which steps lie between.

## Hard rules (check every time)

- Remote `origin` is `https://github.com/xaturingAI/TimeOS.git`. Run `git remote -v` before
  any push; push only there. No `upstream` remote, no fetch/pull/merge/rebase from LiberNT,
  no PRs to LiberNT, no force-push.
- Default branch is `Time-mian-nt10` (spelled that way). Work on `phase-N-short-description`
  branches; open PRs into `Time-mian-nt10` only when the owner asks.
- Commit only when asked; small commits, one logical change, message says what and why.
- No GPL code (Linux, Wine, ReactOS) copied or closely paraphrased. Implement from man pages,
  UAPI headers, and observed behavior; record header sources in `docs/THIRD_PARTY.md`.
  BSD/MIT sources preferred, still logged. GPL drivers need owner approval first.
- Never fake success for a state-changing syscall. Unknown syscall: `-ENOSYS`, logged once.
  Bad pointer: `-EFAULT` via probe-and-copy. No Linux syscall may panic the kernel.
- Never claim something works without building and booting it in QEMU.
- Code prefix `Tm` (`TmAbi*`, `TmLinux*`, `TmNs*`). New subsystems get a menuconfig option.
- No anti-cheat spoofing of a stock Windows kernel (AGENTS.md section 8).

## Code map

| Area | Where |
|---|---|
| Linux personality (syscalls, fork, signals, mmap, futex, sockets, netlink, tty, /proc, /sys) | `ntoskrnl/tmabi/tmabi_linux_*.c`, shared header `tmabi_linux_internal.h` |
| Personality registry / loader selection | `ntoskrnl/tmabi/tmabi_registry.c`, `ntoskrnl/ps/process.c` |
| Config options | `sdk/cmake/rosconfig.def`, `./configure.sh menuconfig` |
| Init (Dinit + NT session) | `boot/tminit/` (`dinit.d/`, `tm-ntsession.c`, `build-dinit.sh`) |
| Linux userland packed into the image | `LinuxBase/` (`build.sh <pkg>`, `fetch.sh`, then add the `.cpio` to `TM_LINUXBASE_ARCHIVES`) |
| Tests | `tests/linux-abi/` (`lN_*.c` differential tests), `tests/alpine/`, `tests/disks/`, `tests/net/`, `tests/persist/`, `tests/tminit/` |
| Designs (write one before hard subsystems) | `docs/design/*.md` |
| Status and compat matrix | `docs/STATUS.md`, `docs/LINUX_COMPAT.md` |

Read the matching `docs/design/` file before touching a subsystem, and the top of
`docs/STATUS.md` to see what was just done and what is "Next".

## Build and test

```bash
./configure.sh --clang -a amd64 --no-feeds-update   # once, creates output-Clang-amd64-debug/
cd output-Clang-amd64-debug && ninja bootcd         # builds bootcd.iso
tests/linux-abi/quick.sh NAME=tests/linux-abi/lNN_x.c   # one case in QEMU, fast iteration
tests/linux-abi/run.sh                              # full suite (serial log TMTEST_BEGIN..DONE)
tests/alpine/run.sh [--script udev.sh]              # apk against the real mirror (needs internet)
```

Differential testing: run each new `lNN_*.c` on the host Linux first (for root-only checks
use `unshare --map-root-user --map-auto`, no sudo needed), then on TimeOS, and compare.
Report both counts (for example "56/56 on Linux, 66/66 on TimeOS"). Rerun once before
calling a failure real: timing races have shown up in `jobs` and `membarrier` checks.

## Workflow for a task

1. Pick one subsystem or syscall group. Check `docs/LINUX_COMPAT.md` and `docs/STATUS.md`.
2. For a real program, get `strace -f` from host Linux; that list is the checklist.
3. If the subsystem is on the "needs a design doc" list (fork/clone, mmap, signals, futex,
   OOM, namespaces/cgroups, and new graphics or Mach work), write or update `docs/design/`
   first and get owner approval for anything large.
4. Implement in the `tmabi_linux_*.c` file for that area, with `Tm` names and errno exactly
   as Linux.
5. Add or extend a `tests/linux-abi/lNN_*.c` test and register it in `run.sh`.
6. Build, boot in QEMU, run the test and the full suite.
7. Update `docs/STATUS.md` (new dated section at the top: Problem, Done, Verified, Not yet,
   Next) and the rows in `docs/LINUX_COMPAT.md`.
8. Report to the owner plainly: what works, what was verified and how, what is broken.

## Desktop path: Wayland and Xorg rendering, then KDE (active focus)

The owner's goal is **Wayland (then Xorg/Xwayland) rendering on TimeOS**, because KDE
Plasma needs a working Wayland stack. Windows games run on the native NT personality, so
**DXVK/VKD3D-Proton are not part of this path**; do not plan or add them.

Already there to build on: netlink uevents, the `/sys` device tree, eudev, AF_UNIX with
`SCM_RIGHTS`, memfd and seals, `/dev/shm`, epoll/eventfd/timerfd, ptys. NT already has video
miniports (`win32ss/drivers/miniport/`: `uefifb`, `vbe`, `bochs`, `virtgpu`, `vmx_svga`) and
input class drivers (`drivers/input/`: `kbdclass`, `mouclass`, `i8042prt`). Linux devices should
sit on top of these (one owner of the hardware, two front ends), not duplicate them.

Steps in order, each with its own test before moving on:

1. **evdev input:** `/dev/input/event*` fed from `kbdclass`/`mouclass`, `EVIOC*` ioctls,
   `/sys/class/input` entries and uevents. Test: `evtest`, then `libinput debug-events`.
2. **DRM/KMS dumb buffers:** `/dev/dri/card0` over the boot framebuffer (`uefifb`/`bochs`),
   one CRTC/connector/plane, `DRM_IOCTL_MODE_*`, dumb buffer create/map, page flip with
   vblank events on the fd. Test: `modetest`, `kmscube` later.
3. **Seat:** `seatd` (small, BSD-licensed) or a logind subset, so compositors can open DRM
   and input as a user. VT switching between the NT desktop and Linux sessions.
4. **Weston** with the pixman renderer on DRM: `weston-simple-shm`, `weston-terminal`.
5. **Xwayland** inside Weston: `xterm`, `xeyes`. Native Xorg (`xf86-video-modesetting`) after.
6. **Mesa llvmpipe** (GL/EGL, GBM) and render nodes (`/dev/dri/renderD128`), dma-buf,
   sync_file. Test: `weston-simple-egl`, `glxgears` under Xwayland. Then virtio-gpu 3D.
7. **dbus, polkit, NETLINK_ROUTE**, then a light compositor (sway) as a stress test.
8. **KDE Plasma (KWin Wayland)** and **SDDM** as the login manager. Expect a long tail of
   syscalls, `/proc` and `/sys` files; drive it with `strace -f` from a real Plasma session.
9. Real GPU drivers (LinuxKPI shim: Intel, then AMD) for hardware acceleration.

Write `docs/design/linux-drm.md` and `docs/design/linux-evdev.md` before coding steps 1 and
2 (structs and ioctl numbers from the UAPI headers `drm.h`, `drm_mode.h`, `input.h`,
`input-event-codes.h`, logged in `docs/THIRD_PARTY.md`). Each milestone test (evtest,
modetest, weston-simple-shm, Xwayland xterm, glxgears, Plasma login) becomes a permanent
regression test in `tests/`.

## Real hardware

See the `timeos-hardware` skill and `docs/HARDWARE.md` for the owner's laptop (Acer
Predator G3-571) and the plan for its missing drivers.

## macOS apps

See the `timeos-macos` skill (`.claude/skills/timeos-macos/SKILL.md`) for the plan to run
Mac OS X applications. It is a later phase: plan and design freely, but implement only
when the owner says to start.

## Talking with the owner

The owner writes quickly and informally; read for intent. Give honest status (what booted,
what did not), short plans with the next concrete step, and ask before big redesigns,
license-sensitive imports, or anything outside this repo.
