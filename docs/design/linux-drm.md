# DRM/KMS display device for Linux programs (ladder L9/L10, graphics G0 to G1)

Status: proposal, waiting for owner approval (2026-11-28). Owner asked on
2026-11-28 to "work on getting wayland support working". Depends on
`linux-evdev.md` for input.

## Why

Every Linux compositor that drives a screen (Weston's DRM backend, KWin
Wayland, sway through wlroots, Xorg's modesetting driver, SDDM's greeter
through them) talks to `/dev/dri/card0` with DRM/KMS ioctls: it asks for
connectors, modes, CRTCs and planes, allocates buffers, attaches them to a
CRTC and waits for page-flip events. Mesa (GL, EGL, GBM, Vulkan through
lavapipe) needs a DRM device or render node too, even when it renders on
the CPU.

Already shown without any of this (`tests/alpine/wayland.sh`): Weston runs
with its headless backend, Wayland clients connect, share buffers and
draw; Xwayland serves X clients inside it. What is missing is the screen.

## Sources

The UAPI headers `drm/drm.h`, `drm/drm_mode.h`, `drm/drm_fourcc.h`
(ioctl numbers, struct layouts, format codes; logged in
`docs/THIRD_PARTY.md`), the kernel's DRM user-space documentation
(`Documentation/gpu/drm-uapi.rst`, `drm-kms.rst`, read as documentation),
libdrm's man pages (`drm-kms(7)`, `drm-memory(7)`), and behaviour observed
on Linux 7.3 with `modetest`, `drm_info` and a differential test against
`simpledrm` and `bochs` in a QEMU guest. No Linux source is used.

## Shape: a "simple display" device first

Linux itself boots with `simpledrm`: a DRM driver over the firmware frame
buffer with one fixed mode, no acceleration, CPU-filled "dumb" buffers.
TimeOS starts the same way (graphics tier G0, `AGENTS.md` section 10):

- One DRM device `card0` (major 226, minor 0) over the boot frame buffer
  the loader already hands to the kernel (`LOADER_PARAMETER_FRAMEBUFFER`,
  used by `inbvgop.c` and the `uefifb` miniport). One connector
  (`Virtual-1`, connected, one mode: the frame buffer's size at 60 Hz),
  one encoder, one CRTC, one primary plane (`XRGB8888`, `ARGB8888`
  scanned out as XRGB), later one cursor plane done in software.
- Dumb buffers are anonymous shared sections (the same objects `memfd`
  and `/dev/shm` use, so `mmap` already works). The CRTC's buffer is
  copied to the frame buffer by a kernel thread at 60 Hz, only the
  rectangles marked dirty (`DIRTYFB`) or the whole buffer after a page
  flip or set-CRTC. This is a shadow-buffer design: the frame buffer is
  never mapped into a Linux process, so a misbehaving program cannot
  scribble on the NT desktop.
- Page flips complete at the next copy; the event (`DRM_EVENT_FLIP_COMPLETE`
  with a `CLOCK_MONOTONIC` time stamp and a sequence number) is read from
  the device fd, which becomes readable for `poll`/`epoll`.
- A render node `renderD128` (minor 128) with the same device and no KMS,
  for Mesa's software drivers that open one.

Later tiers replace the bottom half, not the interface: virtio-gpu in QEMU
(G1, real page flips and 3D through virgl or venus), then real GPUs through
the LinuxKPI shim (G2), each as another DRM device under the same core.

### ioctls in this step

Core: `VERSION` (driver name `tmsimpledrm`), `GET_UNIQUE`, `GET_CAP`
(`DUMB_BUFFER=1`, `DUMB_PREFERRED_DEPTH=24`, `DUMB_PREFER_SHADOW=1`,
`TIMESTAMP_MONOTONIC=1`, `CRTC_IN_VBLANK_EVENT=1`, `CURSOR_WIDTH/HEIGHT`,
`ADDFB2_MODIFIERS=0`, `PRIME=0`, `ASYNC_PAGE_FLIP=0`), `SET_CLIENT_CAP`
(`UNIVERSAL_PLANES`, `ATOMIC`, `ASPECT_RATIO`, `WRITEBACK_CONNECTORS`
refused with `-EOPNOTSUPP` until written), `SET_MASTER`, `DROP_MASTER`,
`AUTH_MAGIC`/`GET_MAGIC`, `GEM_CLOSE`, `WAIT_VBLANK`, `CRTC_GET_SEQUENCE`,
`CRTC_QUEUE_SEQUENCE`.

KMS: `MODE_GETRESOURCES`, `GETCONNECTOR`, `GETENCODER`, `GETCRTC`,
`SETCRTC`, `GETPLANERESOURCES`, `GETPLANE`, `SETPLANE`, `OBJ_GETPROPERTIES`,
`OBJ_SETPROPERTY`, `GETPROPERTY`, `GETPROPBLOB`, `CREATEPROPBLOB`,
`DESTROYPROPBLOB`, `ADDFB`, `ADDFB2`, `GETFB`, `GETFB2`, `RMFB`, `CLOSEFB`,
`PAGE_FLIP`, `DIRTYFB`, `CREATE_DUMB`, `MAP_DUMB`, `DESTROY_DUMB`,
`CURSOR`/`CURSOR2` (software cursor composited into the copy), `GETGAMMA`/
`SETGAMMA` (identity table, stored, applied in the copy later).

`MODE_ATOMIC` is step 3: KWin and wlroots prefer it, Weston and Xorg work
with the legacy calls above. Every state-changing ioctl a client may call
without being master returns `-EACCES`, as on Linux. Unknown ioctls:
`-EINVAL`, logged once per number.

## Who owns the screen (owner decision)

The NT desktop (win32k through videoprt and the `uefifb`/`bochs`/`virtgpu`
miniports) draws to the same frame buffer. Only one side may show at a
time.

**Proposal (recommended): sessions, switched like Linux virtual terminals.**
- Session 1 is the NT desktop, session 2 the Linux display. Ctrl+Alt+F1 and
  Ctrl+Alt+F2 switch (handled in the input tap, `linux-evdev.md`).
- Switching to the Linux display: the DRM device takes the display the way
  the bugcheck screen and the kernel debugger do, through INBV display
  ownership; videoprt already stops win32k drawing and, when ownership is
  handed back, calls win32k to repaint (its INBV monitor thread). This is
  existing NT/LiberNT machinery; it has to be checked that the reset path
  does not drop the UEFI mode (`UefiFbResetHw`).
- Switching back: the DRM device stops copying, sends `DROP_MASTER`-style
  revocation to its master the way logind/seatd do on VT switch
  (`VT_RELDISP` protocol for programs that use it; libseat's "disable seat"
  for seatd clients), and releases the display.
- First boot test harness: QEMU with a second display card
  (`-device bochs-display` or `virtio-gpu`) gives the Linux side its own
  screen with no switching at all. Useful for testing; not the product
  answer, since laptops have one screen.

Alternative B: show the Linux display inside a window on the NT desktop
(like Xwayland inside Weston, but reversed). Good for running single Linux
apps next to Windows apps later, and possible on top of this device, but
a full KDE session wants the whole screen.

## Seat

Compositors open DRM and input devices through libseat. Step order:
1. Run as root with `LIBSEAT_BACKEND=noop` (devices opened directly).
2. Package `seatd` (MIT license, Alpine has it) and make it work: it needs
   `VT_*` and `KDSETMODE`/`KDSKBMODE` ioctls on `/dev/tty0` and `ttyN`,
   `DRM_IOCTL_SET_MASTER`/`DROP_MASTER`, `EVIOCREVOKE`. These map onto the
   session switch above.
3. elogind or a logind subset later, for KDE and SDDM.

## Steps and tests

1. The device, dumb buffers, legacy KMS, page-flip events, `/sys/class/drm`
   (`card0`, `card0-Virtual-1` with `status`, `modes`, `enabled`,
   `renderD128`; parent `/sys/devices/platform/simple-framebuffer.0`),
   uevents. Test `tests/linux-abi/l37_drm.c` (differential against a Linux
   7.3 QEMU guest with `simpledrm`), then `apk add libdrm-tests`,
   `modetest -M tmsimpledrm` shows its test pattern (checked by QEMU
   screendump in the harness).
2. Weston DRM backend with the pixman renderer, root, `LIBSEAT_BACKEND=noop`,
   on the second-card QEMU setup; `weston-simple-shm`,
   `weston-terminal`, Xwayland `xterm`, all checked by screendump. Then the
   session switch on the single boot frame buffer.
3. `MODE_ATOMIC` and seatd; sway as a stress test.
4. Mesa llvmpipe through GBM on the dumb-buffer device and the render node
   (`kmscube`, `weston-simple-egl`, `glxgears` under Xwayland); dma-buf
   export of dumb buffers (`PRIME_HANDLE_TO_FD`) and `sync_file`.
5. virtio-gpu as a second back end (QEMU, G1), then the laptop's Intel HD
   630 through the LinuxKPI plan (G2), then KWin, SDDM, Plasma.

## Config

`ENABLE_TM_LINUX_DRM` (menuconfig, default y, depends on
`ENABLE_TM_LINUX_ABI`). With it off there is no `/dev/dri` and the headless
Wayland test still passes.
