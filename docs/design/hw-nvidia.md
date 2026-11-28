# NVIDIA GPU support (GTX 1060 Mobile, Pascal GP106)

Status: **proposal, owner to choose a path.** Target machine: Acer Predator G3-571,
`10de:1c20` GP106M, Optimus laptop (the internal panel is wired to the Intel HD 630; the
external ports are probably wired to the NVIDIA GPU).

## What already exists

- `drivers/directx/dxgkrnl` (~109k lines), `dxgmms2`, `win32ss/drivers/wddm`: a WDDM
  host aimed at the Windows 11 24H2 contract (`REACTOS_WDDM_LEVEL` 3.2, WDDM 2.0 or newer
  miniports only). It already runs in-tree WDDM miniports (`softgpu`, `hypervvid`, vc4).
- No NVIDIA driver of any kind (`nvnet` is the old nForce network driver).

## The three possible paths

| Path | What runs | Performance on GP106 | Open source | Effort |
|---|---|---|---|---|
| **A. NVIDIA's Windows WDDM driver** on TimeOS's dxgkrnl | `nvlddmkm.sys` + its user-mode D3D/OpenGL/Vulkan DLLs, installed by the user | Full speed (NVIDIA does reclocking) | No (user-supplied binary; TimeOS side is open) | Large: every kernel and dxgkrnl call it uses must behave like Windows |
| **B. NVIDIA's Linux driver** through a LinuxKPI shim | `nvidia.ko` (580 series is the last with Pascal) + Linux user-mode libraries | Full speed | No (closed core, open OS interface layer, as NVIDIA ships for FreeBSD) | Very large: needs LinuxKPI first, then NVIDIA's interface layer ported |
| **C. Open driver** (nouveau-style, MIT-licensed files) | Our own kernel driver + Mesa `nouveau`/NVK | **Low**: Pascal can't be reclocked by open drivers, so it stays at boot clocks | Yes | Very large, and the result is slow |

## Recommendation: path A first

- It matches the TimeOS position that Windows games run natively on the NT personality:
  games then use NVIDIA's own D3D11/D3D12/Vulkan drivers at full speed.
- The WDDM host is the most developed graphics stack in the tree.
- The Linux desktop (Wayland/KDE) keeps rendering on the Intel GPU through DRM, which is
  what drives the laptop panel anyway. Linux apps using the NVIDIA GPU (path B or C) is a
  later, separate step.
- The owner dislikes closed source: path A ships nothing closed in TimeOS. The user
  installs NVIDIA's driver like on Windows. Not committed, not redistributed.
- NVIDIA ended Game Ready updates for Pascal in late 2025; security-only branches continue.
  Pin one driver version (owner chooses) and test only against it.

## Pinned driver

**582.78** (GeForce security-update driver, the newest one that supports Pascal; 581.80 was
the last Game Ready driver). Package
`582.78-notebook-win10-win11-64bit-international-dch-whql.exe` (912,739,352 bytes) from
`us.download.nvidia.com`, kept outside the repository. The Acer INF `nvaci.inf` lists the
owner's GPU, `PCI\VEN_10DE&DEV_1C20&SUBSYS_118B1025`. Sources for the version facts:
[TechPowerUp](https://www.techpowerup.com/343612/nvidia-deprecates-geforce-gtx-900-series-maxwell-and-gtx-10-series-pascal-with-590-driver),
[VideoCardz](https://videocardz.com/newz/nvidia-releases-geforce-582-78-security-driver-for-gtx-700-900-and-10-series-gpus).

## Import check results (2026-11-27, build of branch `phase-hw-nvme-installer`)

`scripts/tm-driver-check.py` (resolves API sets the way `sdk/lib/apisets/apisets.c` does
and picks modules of the driver's CPU type):

| File | Role | Imports resolved |
|---|---|---|
| `nvlddmkm.sys` | WDDM kernel miniport | 336/336 (hal, ksecdd, netio, ntoskrnl) |
| `nvpciflt.sys` | PCI filter driver | 77/77 |
| `nvldumdx.dll` | user-mode driver loader | 135/135 |
| `nvwgf2umx.dll` | D3D10/11/12 user-mode driver | 342/342 |
| `nvd3dumx.dll` | D3D9 user-mode driver | 288/288 |
| `nvoglv64.dll` | OpenGL and Vulkan | 385/385 |
| `nvgpucomp64.dll` | shader compiler | 187/187 |

Every file links. `nvlddmkm.sys` imports nothing from dxgkrnl directly: it gets the WDDM
interface at runtime through `DxgkInitialize`. So the remaining risk is behavior, which
only running the driver shows.

## Steps for path A (each with a test)

1. **Import check: done** (table above).
2. Implement missing exports, one group at a time (Ke/Mm/Io/Ex/Wmi/Etw...), real behavior,
   no fake success. Re-run the checker after each group.
3. Load test in QEMU with a **VFIO passthrough** of the GTX 1060 (VT-d on; note NVIDIA
   mobile GPUs need the VBIOS supplied to QEMU, and Optimus GPUs often refuse to init
   without the laptop's ACPI `_DSM`/`_ROM`). Goal: `DriverEntry` returns success and
   `DxgkInitialize` registers the miniport.
4. Adapter start: `DxgkDdiAddDevice`, `StartDevice`, query adapter info, segments, memory.
5. Optimus: the NVIDIA adapter renders, the Intel adapter (needs its own WDDM driver or
   the `uefifb` path) displays. Hybrid-graphics WDDM support (`DXGK_DRIVERCAPS` hybrid
   flags, cross-adapter resources).
6. User-mode: install NVIDIA's UMD DLLs, run a D3D11 sample, then a game.
7. On the real laptop: live USB boot with the driver installed.

## Path B later: NVIDIA's Linux driver must work on this card too

Owner requirement (2026-11-27): when the Linux GPU work reaches NVIDIA, the GTX 1060 must
run with NVIDIA's Linux driver (`nvidia.ko` plus its user-mode libraries), not only with the
Windows driver.

- Pascal (GP106) is supported by NVIDIA's **580 legacy branch**, the last one for Pascal;
  NVIDIA's open kernel modules (`open-gpu-kernel-modules`) need Turing or newer, so this
  card needs the proprietary `nvidia.ko` from the 580 series. Pin that version in
  `docs/LINUX_COMPAT.md` when the work starts.
- `nvidia.ko` talks to the kernel through its shipped OS interface layer (`nvidia/os-*.c`,
  `nv-*.c`). The plan is the FreeBSD method: TimeOS's LinuxKPI shim provides the Linux
  kernel functions that layer calls (PCI, DMA, IRQ, `mmap` of BARs, `/dev/nvidia*`
  character devices, `nvidia-drm` on top of TimeOS's DRM). Check this card against each
  shim step with `/proc/driver/nvidia/version` and `nvidia-smi`.
- Both drivers must not own the GPU at the same time: one driver per device, chosen at
  boot by config (`TM_NVIDIA_DRIVER=windows|linux`, planned).

## Not doing

- No anti-cheat spoofing (AGENTS.md section 8).
- No committing or redistributing NVIDIA binaries or firmware.

## Kernel config

`ENABLE_WDDM_VENDOR_DRIVERS` (planned, menu "Hardware drivers"): build the extra kernel
exports and dxgkrnl behavior that third-party WDDM drivers need. Added with step 2's
first code change.
