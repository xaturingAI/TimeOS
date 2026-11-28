# evdev input devices for Linux programs (ladder L9, desktop step 1)

Status: approved by the owner 2026-11-28 (proposal A for who gets the input;
the owner also wants text consoles, such as cmd, on Ctrl+Alt+F1 to F9 later).
Steps 1 and 2 done (2026-11-28): `l36_evdev.c` 70/70 on Linux 7.3 and on
TimeOS (`tests/input/run.sh`); `tests/alpine/run.sh --script input.sh`:
eudev classifies the devices, evtest and `libinput list-devices` work.
Step 3 (grab/revoke with the display switch) waits for the session switch.

Implementation notes (2026-11-28):
- The class drivers reach the kernel through the named callback object
  `\Callback\TmInputTap` (`sdk/include/reactos/drivers/tminput.h`), created
  permanent so all three parties share one object. No link dependency: a
  kernel built without `ENABLE_TM_LINUX_INPUT` never registers and the
  drivers' notify does nothing.
- The devices are found by walking the device lists of `\Driver\kbdclass`
  and `\Driver\mouclass` for the `KeyboardClassN` / `PointerClassN` names
  (opening them would send a create to the class driver).
- Each mouse class device gives two evdev devices, "TimeOS Mouse" (relative
  packets) and "TimeOS Tablet" (absolute packets, 0..65535), since with
  `ConnectMultiplePorts` one class device carries every port.
- Observed on Linux and matched: a write from any reader is injected into
  the device and goes to the grabbing reader only; a key press while the key
  is down is dropped (value 2 passes); a `SYN_REPORT` with nothing before it
  is dropped; on overflow the queue keeps `SYN_DROPPED` plus the newest
  event and nothing is readable until the next `SYN_REPORT`; a clock change
  empties a non-empty queue the same way. The PS/2 driver turns hardware
  auto-repeat into value 2, so the keyboard path does that too.
- Not yet: `EVIOCGKEYCODE`/`EVIOCSKEYCODE`, `EVIOCGMASK`/`EVIOCSMASK`
  (-EINVAL, logged), keyboard LEDs reaching the hardware, software key
  repeat (repeats come from the keyboard's own typematic repeat), 32-bit
  callers' 16-byte events, input devices plugged in after boot.

## Why

A Wayland compositor (Weston, KWin, sway) reads the keyboard and mouse
through libinput. libinput finds devices with libudev (`/sys/class/input`,
udev properties such as `ID_INPUT_KEYBOARD`) and reads `struct input_event`
records from `/dev/input/eventN`. Without these, a compositor starts with no
input, and Weston's DRM backend refuses to start at all unless
`--continue-without-input` is given.

## Sources

input(4)-style documentation in the kernel tree's `Documentation/input/`
(`input.rst`, `event-codes.rst`, read as documentation), the UAPI headers
`linux/input.h` and `linux/input-event-codes.h` (ioctl numbers, struct
layouts, key and button codes, logged in `docs/THIRD_PARTY.md`), the sysfs
ABI document for `/sys/class/input`, and behaviour observed on Linux 7.3 with
`evtest`, `libinput debug-events` and a new differential test. No Linux
source is used.

## One owner of the hardware, two front ends

NT already drives the keyboard and mouse: port drivers (`i8042prt`, `kbdhid`,
`mouhid`, `hyperkbd`, `hypermou`) hand `KEYBOARD_INPUT_DATA` and
`MOUSE_INPUT_DATA` packets to `kbdclass` and `mouclass` through
`ClassCallback`; win32k's raw input thread reads `\Device\KeyboardClass0` and
`\Device\PointerClass0`. A class device has one read queue and one pending
read, so a second reader would steal packets from win32k.

So the Linux side is a tap, not a second driver:

- ntoskrnl exports `TmInputReportKeyboard` and `TmInputReportMouse`
  (prefix `Tm`, in a new `ntoskrnl/tmabi/tmabi_linux_input.c`). `kbdclass`
  and `mouclass` call them from `ClassCallback`, at DISPATCH_LEVEL, with the
  same packets they queue for win32k, plus the class device object (one
  evdev device per class device, so a USB keyboard and the PS/2 one are
  separate `eventN`, as on Linux).
- The tap copies packets into a per-device ring under a spin lock and
  returns; translation to `input_event` and the wake-up happen in the
  reader's context (a DPC-safe ring, no allocation at DISPATCH_LEVEL).
- Built only with `ENABLE_TM_LINUX_INPUT` (new menuconfig option, default
  y, depends on `ENABLE_TM_LINUX_ABI`). With it off, the drivers' calls
  compile away.

### Who gets the input (owner decision)

Both front ends see every key until a Linux program asks for the device
alone with `EVIOCGRAB` (Weston and KWin do this on the DRM backend). Then:

- **Proposal A (recommended):** a grab only cuts off other Linux readers
  (Linux semantics). Which side the user is typing to is decided by the
  display owner (see `linux-drm.md`): while a Linux session owns the screen,
  win32k gets no keyboard or mouse packets; switching back to the NT
  desktop gives them back. The switch key is Ctrl+Alt+F1 (NT desktop) and
  Ctrl+Alt+F2 (Linux session), handled in the tap so it works whichever
  side has focus.
- Proposal B: a grab also cuts off win32k. Simpler, but a crashed
  compositor that keeps its grab would leave the NT desktop dead.

## Devices

| NT source | evdev device | Capabilities |
|---|---|---|
| keyboard class device | "AT Translated Set 2 keyboard" (PS/2) or the HID name | `EV_SYN EV_KEY EV_MSC(MSC_SCAN) EV_LED EV_REP`, keys from the scan-code table |
| mouse class device, relative packets | "ImPS/2 Generic Wheel Mouse" or HID name | `EV_SYN EV_KEY(BTN_LEFT..BTN_EXTRA) EV_REL(REL_X REL_Y REL_WHEEL REL_HWHEEL, plus REL_WHEEL_HI_RES)` |
| mouse class device, `MOUSE_MOVE_ABSOLUTE` packets (QEMU usb-tablet, VM tablets) | "QEMU Tablet"-style absolute pointer | `EV_ABS(ABS_X ABS_Y 0..65535)`, buttons, `INPUT_PROP_DIRECT` not set (it is a pointer, not a touch screen) |

A mouse class device can send relative and absolute packets; its
capabilities are fixed when the first packet arrives in a new mode, and the
device is re-announced (`remove` then `add` uevent) if they change, as a
re-plugged USB device would be.

Scan codes to key codes: set-1 make codes 1 to 88 equal Linux key codes;
`E0`-prefixed and the rest go through a table built from
`input-event-codes.h` names and the published set-1 scan-code list (data
only). Key repeat is generated by the evdev layer (`EV_REP` defaults 250 ms
delay, 33 ms period, value 2 events), not taken from the typematic packets.

## The character device

- Major 13, minor 64 + N, path `/dev/input/eventN`, mode 0660 group
  `input` (gid from `/etc/group` in the root; 0 until users exist).
- `read` returns whole `struct input_event` records (24 bytes on x86-64,
  16 for 32-bit callers), `-EINVAL` for a buffer smaller than one record,
  `-EAGAIN` with `O_NONBLOCK`, blocks otherwise. Each open file has its own
  queue (64 events per device by default, as Linux sizes it from the
  device's capabilities); on overflow the queue is emptied and a
  `SYN_DROPPED` event is queued.
- `poll`/`epoll` readiness, `O_NONBLOCK`, `fcntl(F_SETFL)`.
- Time stamps: `CLOCK_REALTIME` by default, `EVIOCSCLOCKID` switches to
  `CLOCK_MONOTONIC` or `CLOCK_BOOTTIME` (libinput uses monotonic).
- `write` of `EV_LED` events sets keyboard LEDs (sent to the port driver
  with `IOCTL_KEYBOARD_SET_INDICATORS`); other writes are accepted and
  ignored only where Linux ignores them, otherwise `-EINVAL`.
- ioctls: `EVIOCGVERSION`, `EVIOCGID`, `EVIOCGNAME/PHYS/UNIQ/PROP`,
  `EVIOCGBIT` (all types), `EVIOCGKEY/LED/SW/SND`, `EVIOCGABS`/`EVIOCSABS`,
  `EVIOCGREP`/`EVIOCSREP`, `EVIOCGRAB`, `EVIOCREVOKE` (later reads give
  `-ENODEV`, as libseat needs), `EVIOCGMASK`/`EVIOCSMASK`,
  `EVIOCSCLOCKID`, `EVIOCGKEYCODE(_V2)`/`EVIOCSKEYCODE(_V2)`. Force
  feedback ioctls `-EINVAL` (no `EV_FF`). Unknown: `-EINVAL`, logged once.

## /sys and device events

Under the existing tree (`tmfs_sysfs.c`), as Linux lays out virtual and
platform input devices:

```
/sys/devices/platform/i8042/serio0/input/input0/       (PS/2; HID devices under their USB path later)
    name phys uniq modalias properties uevent subsystem -> /sys/class/input
    id/{bustype,vendor,product,version}
    capabilities/{ev,key,rel,abs,msc,led,sw,snd,ff}
    event0/{dev,uevent,subsystem}                       dev = 13:64
/sys/class/input/{input0,event0} -> links into the tree
/sys/dev/char/13:64 -> .../event0
```

`uevent` of `inputN` carries `PRODUCT=`, `NAME=`, `PHYS=`, `PROP=`, `EV=`,
`KEY=`, `REL=`, `ABS=`, `MSC=`, `LED=`, `MODALIAS=`; of `eventN` `MAJOR=13`,
`MINOR=`, `DEVNAME=input/eventN`. Each new device sends `add` events on the
netlink socket already written for udev, so eudev's `input_id` builtin
sets `ID_INPUT=1`, `ID_INPUT_KEYBOARD=1`, `ID_INPUT_MOUSE=1`, and libinput
takes it with no TimeOS-specific rules.

## Steps and tests

1. Tap in `kbdclass`/`mouclass`, devices, `/dev/input/eventN`, read, poll,
   the ioctls above, `/sys` entries and `add` events.
   Test `tests/linux-abi/l36_evdev.c`: opens every `/dev/input/event*`,
   checks the ioctls and `/sys` files against what a QEMU guest running
   Linux 7.3 reports for the same QEMU devices (PS/2 keyboard and mouse,
   usb-tablet). Key injection with QEMU's `sendkey` / `mouse_move`
   from the test harness, checked on both systems.
2. `tests/alpine/run.sh --script input.sh`: `apk add evtest libinput-tools`,
   `evtest --query`, `libinput list-devices`, `libinput debug-events` sees
   injected keys.
3. Grab, revoke and the display-owner switch (after `linux-drm.md` step 2).

## Not in this step

Touchpads with multitouch (`ABS_MT_*`, the laptop's I2C HID touchpad needs
`tpadhid` packets first), joysticks and game pads (`xboxhid`), `uinput`
(virtual devices made from user space), force feedback, hot-plug of USB
input devices (comes with PnP device events).
