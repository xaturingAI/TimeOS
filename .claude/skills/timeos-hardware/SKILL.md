---
name: timeos-hardware
description: Bring up real hardware on TimeOS - write or fix NT drivers so the owner's Acer Predator G3-571 (and other real PCs) work. Covers RTL8168 Ethernet, QCA6174 Wi-Fi, Intel HD 630 graphics, NVIDIA GTX 1060, NVMe install, RTS5287 card reader, QCA Bluetooth, touchpad, audio, and how to test drivers without serial ports. Load for any driver, real-hardware boot, PCI ID, or docs/HARDWARE.md work. Load the `timeos` skill too for the general rules.
---

# TimeOS real-hardware bring-up

Goal: TimeOS runs fully on the owner's real machine, an **Acer Predator G3-571**
(i7-7700HQ, HM175, Intel HD 630 + GTX 1060 Mobile, NVMe, RTL8168, QCA6174). The device
table and status live in `docs/HARDWARE.md`; keep it current after every change.

## Two driver sources, both supported

1. **Vendor Windows (NT) drivers** run as-is on TimeOS's NT kernel: Realtek, Qualcomm,
   Intel, NVIDIA `.sys` drivers the user installs. This is the overall goal for every device
   and often the fastest way to get hardware working. Check one with
   `scripts/tm-driver-check.py DRIVER.sys` (lists kernel imports TimeOS still lacks), then
   implement the missing exports with real behavior. Never commit vendor binaries.
2. **Our own open drivers** in `drivers/` for devices where no Windows driver fits or the
   owner wants an open one.

For the NVIDIA GTX 1060, see `docs/design/hw-nvidia.md`: the Windows driver first, and later
NVIDIA's Linux driver (580 legacy branch, the last for Pascal) through LinuxKPI. Both must
work on this card.

## Kernel config

Every driver or driver-support feature gets a menuconfig option (`sdk/cmake/rosconfig.def`
menu "Hardware drivers", matching `option()` in `sdk/cmake/config.cmake`, `if()` around
`add_subdirectory`). Registry entries go in the driver's own `*_reg.inf` via
`add_registry_inf`, and installer lines in `txtsetup.sif` use
`$<$<TARGET_EXISTS:name>:...>`, so turning an option off leaves nothing behind. Run
`./menuconfig.sh --self-test` after editing.

## Ground rules

- Drivers are **NT drivers** (WDM, NDIS, StorPort, KMDF), so they serve both NT and Linux
  processes. Linux-facing devices (evdev, DRM, `/sys`) sit on top of them in the Linux
  personality; never write a second driver for the same hardware.
- Licenses decide where code may come from. Check each file's header, not just the project:
  - **OK to port with a `docs/THIRD_PARTY.md` entry:** FreeBSD/OpenBSD/NetBSD drivers
    (BSD/ISC), Linux files that carry a permissive header (ath10k is ISC; i915 and nouveau
    files are MIT), vendor datasheets and programming manuals.
  - **Reference only, never copied:** GPL-only Linux files (for example `r8169`, many
    `rtsx` files). Read for behavior, write fresh code.
  - **Firmware blobs** (QCA6174, Bluetooth, NVIDIA): don't commit them. Fetch at image build
    time from `linux-firmware`, record the license file, and document in `SOURCES.txt` style
    as `LinuxBase`/`boot/tminit` already do.
  - Owner approval before importing any driver source.
- One driver per task, a design note in `docs/design/hw-<device>.md` for anything larger than
  an ID addition, small commits.
- Never claim a device works until it ran on the real laptop. "Works in QEMU" and "works on
  the G3-571" are different rows.

## Testing without a serial port

The laptop has no COM port.

1. **QEMU first** where QEMU emulates the device class (NVMe, AHCI, xHCI, HDA, e1000e).
2. **VFIO passthrough** for devices QEMU can't emulate (RTL8168, QCA6174, Intel GPU): on
   the laptop's Linux, bind the device to `vfio-pci` and pass it to QEMU
   (`-device vfio-pci,host=03:00.1`). VT-d must be on in the BIOS. This gives real hardware
   with serial logs and GDB. Unbinding the NIC takes the host offline; ask the owner first.
3. **Live USB boot** on the laptop: write `bootcd.iso` to a stick, Secure Boot off. Add a
   boot entry with `/DEBUGPORT=SCREEN` (`boot/bootdata/bootcd.ini` uses `COM1`), or log to
   a file on the stick. Ask the owner for a photo of any bugcheck screen.
4. Never write to the internal NVMe disk unless the owner asks.

## Device playbooks (priority order)

### 1. NVMe install entry (done on branch `phase-hw-nvme-installer`)
`ENABLE_STORNVME` (default on) builds `stornvme` and registers it as a boot driver from
`stornvme_reg.inf`. Install and boot from NVMe verified in QEMU (UEFI, q35). Boot drivers
come from the registry hive: nothing in the tree reads `txtsetup.sif`'s
`HardwareIdsDatabase`/`SCSI.Load`, so a new boot-critical driver needs a `*_reg.inf` with
`Start=0`. Still to do: a live boot on the laptop that lists the NVMe disk (read only).

QEMU install test recipe: q35 + OVMF (`/usr/share/edk2/x64/OVMF_CODE.4m.fd` and a copy of
`OVMF_VARS.4m.fd`), `-device nvme`, monitor on TCP (`-monitor tcp:127.0.0.1:PORT,...`;
unix socket paths under the scratchpad are too long), drive setup with `sendkey` and
`screendump`, then reboot without the CD.

### 2. RTL8168 Ethernet `10ec:8168` rev 12 (RTL8411B) - gives internet
- New NDIS 6 miniport `drivers/network/dd/rtl8168/`. Use `drivers/network/dd/e1000e/` as
  the template (`init.c`, `send_ndis6.c`, `receive_ndis6.c`, `interrupt_ndis6.c`,
  `oid_ndis6.c`, `.inf`) and `rtl8139` for Realtek register habits.
- Source: Realtek datasheet and FreeBSD `re(4)` (`if_re.c`, BSD). Linux `r8169` is GPL:
  reference only. This chip revision needs the right MAC version detection
  (`TxConfig` bits), PHY init sequence, and descriptor rings (64-bit, `RxDescAddr`).
- Steps: probe and read MAC, PHY link up, send/receive with polling, interrupts (MSI),
  checksum offload last.
- Test: VFIO passthrough, then `ping`, then `tests/alpine/run.sh`-style `apk update` on the
  laptop.

### 3. Intel HD 630 graphics `8086:591b` (Gen9 Kaby Lake)
- Today: `uefifb` gives a fixed firmware mode, enough for evdev/DRM dumb buffers and Weston
  with software rendering. Don't block the Wayland work on this.
- Next: a KMS driver for Gen9 display (pipes, planes, DDI, eDP panel, page flips). Sources:
  Intel's public PRMs ("Intel Graphics Developer's Manual, Kaby Lake") and i915 files with
  MIT headers. Plan it as the LinuxKPI-or-native decision in `docs/design/` first.
- Later: Mesa `iris`/`anv` for acceleration on top of the DRM interface.

### 4. QCA6174 Wi-Fi `168c:003e`
- Big job: PCI transport, copy engine, WMI/HTT firmware protocol, firmware load
  (`firmware-6.bin`, `board-2.bin` from `linux-firmware/ath10k/QCA6174/hw3.0`).
- Plug into the existing 802.11 framework `drivers/network/nwifi` (check what it provides
  first, write findings into the design doc). ath10k is ISC-licensed: portable with logging.
- Test: VFIO passthrough, scan, WPA2 connect.

### 5. Smaller devices
- **RTS5287 card reader `10ec:5287`:** Realtek's own register interface. Check OpenBSD
  `rtsx(4)` for supported chips before starting; plug into `drivers/storage/port/sdport`.
- **QCA Bluetooth `04ca:3016`:** extend `bthusb` with the QCA rampatch/NVM download
  (firmware from `linux-firmware/qca`), then normal HCI.
- **Touchpad (I2C HID), audio (HDA), webcam (UVC):** drivers exist. First live boot, then
  fix what fails. Add per-device notes to `docs/HARDWARE.md`.

### 6. NVIDIA GTX 1060 Mobile `10de:1c20` (stretch)
State this honestly: no driver exists, the open path (nouveau-style, MIT files) can't
reclock Pascal GPUs, so performance stays low, and NVIDIA's open kernel modules support only
Turing and newer. Treat it as last. The laptop screen works through the Intel GPU anyway.
Optimus switching (render on NVIDIA, show on Intel) comes after a working NVIDIA driver.

## After each step

Update `docs/HARDWARE.md` (status, how it was tested), `docs/STATUS.md`, and
`docs/THIRD_PARTY.md` for any imported code or firmware. Report to the owner what ran on
the real laptop and what only ran in QEMU or VFIO.
