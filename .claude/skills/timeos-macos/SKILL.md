---
name: timeos-macos
description: Plan and build the TimeOS macOS (Mac OS X) application personality - Mach-O loader, dyld, Mach traps and XNU BSD syscalls, Objective-C runtime, Foundation/CoreFoundation, CoreGraphics (Quartz), AppKit/Cocoa, and the Swift runtime. Load for any Mach-O, .app bundle, Darling, GNUstep, Objective-C, Cocoa, Quartz or Swift work in TimeOS. Load the `timeos` skill too for the general rules.
---

# TimeOS macOS personality

Goal: unmodified Mac OS X applications (x86-64 first) run on TimeOS as their own
personality, next to ELF (Linux) and PE (NT). The owner loves macOS but not closed source,
so everything is an open reimplementation. No Apple binaries are shipped.

**Status: later phase.** The Linux ladder and the Wayland/KDE desktop come first. Design
docs and research are welcome now; write kernel code only when the owner says to start.

## Rules

- The general TimeOS rules (`timeos` skill, `AGENTS.md`) all apply: `Tm` prefix, menuconfig
  option (`TM_MACOS_ABI`), QEMU-verified claims, STATUS updates, no faked success.
- Licenses: Darling is GPLv3, so use it only as a reference for behavior, never as copied
  code. Apple's open source (XNU headers, libobjc4, CF-Lite, dyld, libdispatch: APSL 2.0 or
  Apache 2.0), GNUstep (LGPL), and swift-corelibs (Apache 2.0) can be ported **with owner
  approval** and an entry in `docs/THIRD_PARTY.md`. Never ship Apple's proprietary
  frameworks or system libraries, and never require users to copy them from a Mac.
- Struct layouts, syscall numbers and Mach message formats come from the open XNU headers
  (record the version). Pin one macOS version as the target (proposal: 10.15 Catalina
  ABI, the first x86-64-only release and well covered by open XNU sources, owner to confirm) in
  `docs/MACOS_COMPAT.md`.
- Unknown Mach traps or BSD syscalls return `ENOSYS`/`KERN_FAILURE` and are logged once.

## Layers, bottom to top

| # | Layer | Notes |
|---|---|---|
| M0 | Mach-O loader | Personality module `ntoskrnl/tmabi/tmabi_macos_*.c`, chosen by magic `0xFEEDFACF` (and fat `0xCAFEBABE`). Map `LC_SEGMENT_64`, start at `LC_MAIN` via `LC_LOAD_DYLINKER`. Test: static no-libSystem hello world with `write` and `exit`. |
| M1 | BSD syscalls | XNU x86-64 numbering (class 2 in `rax`, `0x2000000 + n`); errors via carry flag, not negative `rax`. Reuse Linux-personality internals (files, fork, signals, pipes) where semantics match; differences (`kqueue`, `posix_spawn`, `__pthread_*`, `proc_info`) get their own code. |
| M2 | Mach traps and IPC | Ports, rights, `mach_msg`, tasks, threads, `vm_allocate`, semaphores, `mach_absolute_time`. Map ports onto TimeOS handles (Design pillar 3). Bootstrap/launchd service lookup as a small user-space server. |
| M3 | dyld and libSystem | Open dyld, libSystem built from open pieces (libc from FreeBSD-derived Apple sources, libdispatch, libpthread). Test: dynamically linked command-line tools. |
| M4 | Objective-C and Foundation | libobjc4 (Apple, APSL) for ABI compatibility; CoreFoundation (CF-Lite); Foundation from GNUstep-base or swift-corelibs-foundation. Test: an Obj-C command-line program using `NSString`, `NSArray`, `NSRunLoop`. |
| M5 | CoreGraphics (Quartz) | 2D drawing API (`CGContext`, paths, images, text via CoreText) on a portable backend such as cairo or Skia. Output through a window server bridge, not real Quartz Compositor. |
| M6 | AppKit / Cocoa | GNUstep-gui as the starting point, with the Apple ABI and nib/xib loading; windows rendered as **Wayland clients** (so Mac apps sit on the same desktop as KDE) and later as NT windows. Test: TextEdit-style sample `.app` bundle launched from its folder. |
| M7 | Swift runtime | Open Swift runtime and swift-corelibs (Apache 2.0); Swift apps that use Foundation, then SwiftUI-free AppKit apps. SwiftUI is out of scope until the owner asks. |

Apps live under `/Software/<Name>/<Version>-macos-x64/` (AGENTS.md section 6), and a macOS
process sees a synthesized Mac view: `/Applications`, `/System/Library`, `/Library`,
`/Users`, `/private/{tmp,var,etc}`.

## First tasks when the owner says go

1. `docs/design/macos-personality.md`: loader selection, syscall entry (how `syscall` with
   class bits is routed alongside the Linux path), Mach port to handle mapping, license plan.
2. Draft `docs/MACOS_COMPAT.md` with the pinned version and an empty trap/syscall matrix.
3. M0 hello world built with a cross toolchain (`clang -target x86_64-apple-macos10.15`,
   `ld64`/`lld`), booted in QEMU, plus a test under `tests/macos-abi/`.

## Honest limits to state when asked

Metal, Apple's GPU stack, iCloud and App Store DRM, code-signing-enforced apps, and anything
needing Apple's closed frameworks will not work. Apple Silicon (arm64) Mac apps wait for the
ARM64 target. Expect simple Cocoa and command-line apps first; large commercial apps late.
