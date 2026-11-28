# TimeOS

> [!IMPORTANT]
> **TimeOS is a fork of [LiberNT](https://github.com/LiberNT/LiberNT)**, the free NT
> operating system started by [Ahmed Arif](https://github.com/ahmedarif193). TimeOS is its own
> operating system with its own goals and does not contribute back to LiberNT. All LiberNT
> code keeps its authors' copyright notices.

> [!WARNING]
> TimeOS is in active development. Run it in a virtual machine or on spare hardware, not on
> a computer you depend on.

TimeOS is an open-source operating system built on the NT 10.0 kernel from LiberNT, reshaped
into an **NT-Unix kernel**: NT underneath, with the openness and freedom Linux users expect.
It aims to run software from three worlds natively, side by side:

- **Windows (NT 10.0 / Windows 11) programs and games**, including 32-bit programs, through
  the native NT personality.
- **Unmodified Linux programs and packages**, run directly as ELF processes (never wrapped
  in an EXE), with bash, the standard Linux userland, and later Wayland, Xwayland, Xorg and
  a full desktop such as KDE Plasma with a Linux login manager.
- **Mac OS X applications** later: Mach-O, the Objective-C runtime, Cocoa/AppKit, Quartz
  and the Swift runtime, all as open reimplementations.

TimeOS starts with a custom **Dinit** init system that also fronts NT services. The goal is
complete user freedom: install Linux packages easily, pick your desktop environment, login
screen, and later your init system, while NT services keep working underneath.

## What works today

| Area | Status |
| --- | --- |
| Windows programs | The NT 10.0 personality from LiberNT: desktop, setup, Win32 programs |
| Linux programs | Static and dynamic ELF (musl and glibc), `fork`/`exec`, signals, pipes, job control, ptys, sockets, netlink and udev |
| Linux userland | bash, busybox, Alpine Linux root with `apk` over HTTPS; `htop` and `nano` tested by hand |
| Init | Dinit, with a front end for NT services |
| Storage | NVMe install and boot (tested in QEMU), AHCI/SATA, USB storage |
| Graphics | Firmware framebuffer and the WDDM stack from LiberNT; Wayland/DRM work is next |

Details: [docs/STATUS.md](docs/STATUS.md) (latest work), [docs/LINUX_COMPAT.md](docs/LINUX_COMPAT.md)
(Linux system call matrix), [docs/HARDWARE.md](docs/HARDWARE.md) (real hardware) and
[docs/ROADMAP.md](docs/ROADMAP.md).

## Building TimeOS

TimeOS builds with RosBE, the cross-build toolchain LiberNT uses. The steps work on Linux and
macOS, and on Windows through WSL2.

### 1. Install the toolchain

You need Git, CMake, Ninja, Flex, Bison and a C/C++ compiler for your own machine. RosBE adds
the cross compilers (prebuilt by the LiberNT project):

```sh
curl -fsSL https://raw.githubusercontent.com/LiberNT/libernt-build-toolchain/main/rosbe-unix-bootstrap.sh | sh
```

### 2. Get the source

```sh
git clone https://github.com/xaturingAI/TimeOS.git
cd TimeOS
```

The first configure run also fetches the submodules and external sources the build needs.

### 3. Configure

```sh
./configure.sh
```

With no options, this sets up an AMD64 Debug build with Clang in `output-Clang-amd64-debug`.

| Option | What it does |
| --- | --- |
| `-a`, `--arch <arch>` | Target architecture: `amd64` (default), `i386`, `arm64` or `riscv64` |
| `--clang` / `--gcc` | Compiler from RosBE (Clang is the default) |
| `-r`, `--release` | Optimized Release build instead of Debug |
| `menuconfig` | Choose optional components first (see below) |
| `--no-feeds-update` | Skip fetching the external sources in `feeds.conf` |
| `-D<name>=<value>` | Pass a setting straight to CMake |

Like the Linux kernel, TimeOS is configured in a menu:

```sh
./configure.sh menuconfig
```

Every TimeOS subsystem is an option there: the Linux personality and its limits, Dinit, the
Linux base packages, hardware drivers (for example the NVMe driver), graphics, WoW64 and more.
Press `?` on any option for help, `S` to save and `Q` to quit.

### 4. Build

```sh
cd output-Clang-amd64-debug
ninja bootcd
```

| Command | Creates | Use it to |
| --- | --- | --- |
| `ninja bootcd` | `bootcd.iso` | Run TimeOS live, or start TimeOS Setup and install it on a disk |
| `ninja liberntimg` | `TimeOS.img` | Boot a disk with TimeOS already installed (UEFI or BIOS) |
| `ninja liberntvhd` | `TimeOS.vhd` | The same preinstalled disk for VHD-based virtual machines |

### 5. Test

```sh
tests/linux-abi/run.sh          # Linux personality suite in QEMU
tests/alpine/run.sh             # Alpine root and apk against the real mirror
```

See [INSTALL.md](INSTALL.md) for installing, and [docs/HARDWARE.md](docs/HARDWARE.md) for
running on real PCs and testing GPU drivers with VFIO passthrough.

## Project structure

```text
TimeOS/
├── base/            # Applications, services, setup and the shell
├── boot/            # FreeLoader, boot data, Dinit (boot/tminit) and boot images
├── bootloader/      # Boot manager, Windows loader, UEFI support
├── dll/             # User-mode DLLs, including ntdll and the Win32 libraries
├── drivers/         # Kernel-mode drivers
├── hal/             # Hardware abstraction layers
├── LinuxBase/       # Linux packages built into the image (busybox, Alpine, ...)
├── ntoskrnl/        # The NT kernel; ntoskrnl/tmabi is the Linux personality
├── sdk/             # Headers, libraries and build tools
├── tests/           # QEMU test suites (Linux ABI, Alpine, disks, network, hardware)
├── win32ss/         # win32k, USER, GDI and display drivers
└── docs/            # Status, compatibility matrix, designs and hardware notes
```

## Contributing

Report bugs and ideas in [Issues](https://github.com/xaturingAI/TimeOS/issues). Rules for
code and agents are in [AGENTS.md](AGENTS.md): small changes, every change tested in a real
QEMU boot, Linux behavior implemented from man pages and UAPI headers, and no GPL code copied
from Linux, Wine or ReactOS without recording it in `docs/THIRD_PARTY.md`.

> [!WARNING]
> **Legal notice:** if you have seen proprietary Microsoft Windows source code (including
> leaked Windows NT source code and the Windows Research Kernel), your contribution can't be
> accepted.

## License

TimeOS is licensed under the [GNU GPL 3.0](COPYING), like LiberNT. Code inherited from other
projects keeps the licence stated in its file headers, most of it GPL 2.0 or later. The GPL
2.0, LGPL 2.1 and BSD texts those files refer to are in [COPYING2](COPYING2),
[COPYING.LIB](COPYING.LIB) and [COPYING.ARM](COPYING.ARM).

TimeOS is a fork of LiberNT. The changes made in LiberNT are Copyright © 2026 the LiberNT
contributors; inherited and third-party code keeps the copyright notices of its authors (see
[CREDITS.md](CREDITS.md)). Changes made in TimeOS are Copyright © 2026 the TimeOS
contributors.

TimeOS is an independent project. It is not affiliated with, endorsed by or sponsored by
Microsoft, Apple or the Linux Foundation. Windows® is a registered trademark of Microsoft
Corporation; macOS® and Mac OS® are trademarks of Apple Inc.; Linux® is the registered
trademark of Linus Torvalds.
