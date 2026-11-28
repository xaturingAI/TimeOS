# TimeOS hardware support

Which real machines TimeOS supports and what each device needs. Status words:
**works** (booted on that hardware), **expected** (driver in the tree matches the
device, not yet booted on it), **missing** (no driver), **n/a**.

As of 2026-11-27, TimeOS has been booted only in QEMU (and GNOME Boxes). No row below
is "works" yet.

## Owner's laptop: Acer Predator G3-571 (BIOS V1.22)

Hardware list from `lspci -nn` and `lsusb` on the machine itself (CachyOS, 2026-11-27).

| Device | Chip (PCI/USB ID) | TimeOS driver | Status | Notes |
|---|---|---|---|---|
| CPU | Intel Core i7-7700HQ, Kaby Lake, 4C/8T | `hal/halx86` (APIC, x2APIC, ACPI MADT) | expected | |
| Firmware | UEFI | `/efi/boot` + `loader/efisys.bin` on `bootcd.iso` | expected | Turn **Secure Boot off** (the loader is unsigned) |
| Chipset | HM175 (Kaby Lake PCH-H) | `drivers/bus/pci`, `drivers/bus/acpi` | expected | |
| NVMe SSD | Realtek RTS5765DL `10ec:5765` (DRAM-less) | `drivers/storage/port/stornvme` (menuconfig `ENABLE_STORNVME`, default on) | expected | Install and boot from NVMe **work in QEMU** (UEFI, q35, `-device nvme`, 2026-11-27). The owner's earlier LiberNT crash (`0x7B`, `0xC0000034` in `IopMarkBootPartition`) was a missing NVMe boot driver. Not yet booted on the laptop; this SSD is DRAM-less (uses the NVMe host memory buffer) |
| SATA | HM170 AHCI `8086:a103` | `storahci` | expected | No SATA disk fitted right now |
| USB 3.0 | xHCI `8086:a12f` | `usbxhci`, `usbhub`, `usbstor` | expected | |
| USB keyboard/mouse | HP Elite keyboard, Corsair Scimitar | `hidusb`, `kbdhid`, `mouhid` | expected | |
| Built-in keyboard | PS/2 (AT set 2) | `i8042prt`, `kbdclass` | expected | |
| Touchpad | Synaptics `SYNA7DB5` on I2C (`8086:a160/a161`) | `drivers/bus/inteli2c` + `drivers/hid/hidi2c` | expected | `inteli2c` lists `0xa160`/`0xa161` |
| Webcam | Quanta HD webcam `0408:a060` (UVC) | `usbvideo` | expected | |
| Audio | HM175 HDA `8086:a171`, Realtek codec | `hdaudbus` (matches `PCI\CC_0403`) + `hdaudio` | expected | |
| HDMI audio | NVIDIA `10de:10f1` | `hdaudbus` | expected | Useless without the NVIDIA GPU |
| Laptop screen | Intel HD Graphics 630 `8086:591b` | `uefifb` (firmware framebuffer only) | expected | Fixed mode set by firmware, no acceleration. The panel is wired to the Intel GPU (Optimus) |
| Discrete GPU | NVIDIA GTX 1060 Mobile `10de:1c20` | none | missing | `nvnet` is an nForce network driver, not a GPU driver. HDMI/mDP ports are probably wired to this GPU, so an external monitor likely won't work |
| Ethernet | Realtek RTL8168/8111 (RTL8411B) `10ec:8168` rev 12 | none | missing | Only `rtl8139` and `e1000e` exist |
| Wi-Fi | Qualcomm Atheros QCA6174 `168c:003e` | none | missing | Needs firmware files. `drivers/network/nwifi` provides the 802.11 framework |
| Bluetooth | Lite-On/QCA `04ca:3016` | `bthusb` (generic) | missing | QCA chips need a firmware patch download first |
| SD card reader | Realtek RTL8411B `10ec:5287` | none | missing | Realtek's own interface, not standard SDHCI |

### Workarounds until drivers exist

- **Network:** a USB Ethernet adapter with an ASIX chip (`usbasix`) or USB tethering
  from a phone (`usbrndis`).
- **Install target:** boot `bootcd.iso` live from a USB stick first; don't install over the
  laptop's NVMe disk (it holds CachyOS) until a live boot on the laptop sees it.
- **Debug output:** the laptop has no serial port. `bootcd.ini` uses `/DEBUGPORT=COM1`;
  for this machine add a boot entry with `/DEBUGPORT=SCREEN`, or write the log to the USB
  stick.

### GPU passthrough (VFIO) for testing drivers in QEMU

Hands the laptop's GTX 1060 to a TimeOS guest in QEMU, so GPU drivers can be tested
with serial logs and a debugger. Host facts (CachyOS, 2026-11-27): VT-d present, but the
IOMMU was off (no `intel_iommu=on`); KDE's KWin keeps the NVIDIA GPU open through
`nvidia_drm`, so the GPU must be held from boot, not unbound live. GPU group members:
`01:00.0` (GPU) and `01:00.1` (HDMI audio); the root port `00:01.0` stays on the host.

1. `scripts/vfio/setup-host.sh --print` shows the GRUB entry; `sudo scripts/vfio/setup-host.sh`
   adds it ("CachyOS - TimeOS GPU passthrough test"): same kernel and options plus
   `intel_iommu=on iommu=pt module_blacklist=nvidia,...`. `grub.cfg` is backed up first;
   the normal entry is unchanged; `--undo` removes it.
2. Reboot into that entry. The desktop runs on the Intel GPU; the HDMI port (NVIDIA) is off.
3. In a terminal: `sudo scripts/vfio/bind-gpu.sh --shell-pid $$` binds `01:00.0` and
   `01:00.1` to `vfio-pci`, gives your user the VFIO group, raises that shell's locked-memory
   limit, and saves the VBIOS if readable (`~/Downloads/timeos-nvidia-582.78/`).
4. `tests/hw/nvidia-vfio/run.sh [--vnc]` boots `bootcd.iso` with the GPU as a second adapter
   (subsystem `1025:118b` so NVIDIA's Acer INF matches) and passes if TimeOS lists
   `[10de:1c20]` on its PCI bus.
5. Back to normal: reboot into the normal entry (or `sudo scripts/vfio/bind-gpu.sh --undo`).

Known laptop-GPU issues to expect later, when NVIDIA's driver runs in the guest: the ROM
BAR may be empty (pass `--rom` with a VBIOS), and mobile NVIDIA drivers may require a
battery in ACPI and the vendor's `_DSM`/`_ROM` ACPI methods.

### Plan (most useful first)

1. NVMe: done in QEMU (install + boot). Next: a live USB boot on the laptop that lists the
   SSD (read only), then an install to a spare disk.
2. RTL8168 Ethernet (NDIS 6 miniport). Gives internet, so `apk` works.
3. Intel HD 630 display (modesetting, then acceleration). Needed for the Wayland/KDE path
   beyond the firmware framebuffer.
4. QCA6174 Wi-Fi.
5. RTS5287 card reader, QCA Bluetooth.
6. NVIDIA GTX 1060: long-term stretch. Open drivers for Pascal can't reclock, so
   performance would stay low.

The `timeos-hardware` skill (`.claude/skills/timeos-hardware/SKILL.md`) has the
bring-up method for each item.
