# Installing TimeOS

TimeOS is a fork of [LiberNT](https://github.com/LiberNT/LiberNT); its setup and images come
from LiberNT.

## Building the images

Set up the build environment and configure a build as described in
[Building TimeOS](README.md#building-timeos). Then build the image you need from the output
folder, for example `output-Clang-amd64-debug`:

| Command | Creates | Use it to |
|---|---|---|
| `ninja bootcd` | `bootcd.iso` | Run TimeOS from a CD image, or start TimeOS Setup from it and install TimeOS on a disk. |
| `ninja liberntimg` | `TimeOS.img` | Boot a disk with TimeOS already installed. It boots with UEFI or BIOS. |
| `ninja liberntvhd` | `TimeOS.vhd` | Use the same preinstalled disk in virtual machines that take VHD disks, such as Hyper-V and VirtualBox. |

Each target builds everything it needs first, and the files are written to the output folder.

## Installing from the setup CD

Boot `bootcd.iso` in a virtual machine or on a PC, and follow the instructions of TimeOS
Setup. Setup lists the drives the way Windows Setup does, and can create, delete, format,
shrink and extend partitions. It installs TimeOS on NTFS and creates the EFI system partition
it needs. NVMe, SATA (AHCI) and USB disks are supported.

## Using the preinstalled disk

`TimeOS.img` needs no setup. Start it in a virtual machine such as QEMU, or write it to a USB
drive and boot the machine from it. Use `TimeOS.vhd` for virtual machines that take VHD disks.

The preinstalled disk also carries TimeOS Setup. Run `C:\<architecture>\libernt.exe`, for
example `C:\amd64\libernt.exe`, to install TimeOS on another disk from the running system.

## Real hardware

See [docs/HARDWARE.md](docs/HARDWARE.md) for supported devices and known gaps. Try a live
boot from USB before installing over a disk you need.

## Help

If something goes wrong, report it in [Issues](https://github.com/xaturingAI/TimeOS/issues)
with the architecture, the build type, the commit you built and the steps that lead to the
problem.
