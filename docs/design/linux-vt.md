# Virtual consoles and session switching (ladder L9, graphics G0)

Status: implemented 2026-11-28 under the owner's approval of the session
switching proposal in `linux-drm.md` ("sessions switched like Linux virtual
terminals", Ctrl+Alt+F1 NT desktop, Ctrl+Alt+F2 Linux). Option
`ENABLE_TM_LINUX_VT`. Code: `ntoskrnl/tmabi/tmabi_linux_vt.c`, with the
terminal side in `tmabi_linux_tty.c`.

## Why

Seat managers (seatd, logind) and the compositors and display managers on
top of them (Weston, KWin, SDDM) run a graphical session on a Linux virtual
console. They find the active console with `VT_GETSTATE` on `/dev/tty0`,
take it with `VT_SETMODE` (`VT_PROCESS`: the kernel asks before switching
away, with a signal, and says when the console is back, with another),
`KDSETMODE KD_GRAPHICS` and `KDSKBMODE K_OFF`, and switch with
`VT_ACTIVATE`. Ctrl+Alt+Fn is how users move between sessions. Without
consoles seatd cannot run and a compositor needs root and libseat's noop
backend.

## Sources

UAPI headers `linux/vt.h`, `linux/kd.h` (ioctl numbers, `struct vt_mode`,
`struct vt_stat`, `struct vt_setactivate`; logged in `docs/THIRD_PARTY.md`),
the man pages `ioctl_vt(2)` and `ioctl_console(2)`, seatd's terminal code
(MIT, read for which calls it makes), and behaviour observed on Linux 7.3
with `tests/linux-abi/l39_vt.c` (`tests/vt/run.sh` runs it on both). No
Linux source is used.

## Model

- 63 consoles, `/dev/tty1` to `/dev/tty63` (char 4:N, mode 0620, group tty)
  and `/dev/tty0` (4:0), which opens the active console. Console 1 is
  active at boot. Each console is a terminal like `/dev/pts/N` (line
  discipline, job control, controlling terminal); what is written to it is
  dropped, as on a Linux console with the dummy console driver, and nothing
  is typed into it yet. `/sys/class/tty/ttyN` (`dev`, `uevent`) and
  `/sys/class/tty/tty0/active`.
- **What the screen shows.** The NT desktop stands in for the kernel's own
  text console: every console shows the NT desktop, except the one a Linux
  program drew on. The DRM device (`linux-drm.md`) records the active
  console when a master sets a mode (`SETCRTC`) and shows its buffer only
  while that console is active. So a Linux session belongs to the console
  it was started on; Ctrl+Alt+Fn to another console brings the NT desktop
  back, and back to the session's console brings the session back. This
  also covers programs started without a seat manager (libseat noop).
- **Input.** Evdev devices get every key and movement, as on Linux; seat
  managers revoke them from a session that is switched away
  (`EVIOCREVOKE`). The NT side gets input only while the NT desktop is on
  the screen: `kbdclass` and `mouclass` ask the input tap before queuing
  packets for win32k, and while a Linux session shows they pass only key
  and button releases, so nothing stays pressed on the NT side.
- **Ctrl+Alt+F1 to F12** switch consoles when the active console's keyboard
  mode is `K_XLATE` or `K_UNICODE` (as Linux's keyboard handler). A
  compositor under a seat manager sets `K_OFF` and handles the keys itself
  (Weston calls libseat, seatd calls `VT_ACTIVATE`). Only the Ctrl+Alt
  combinations are taken, not Linux's Alt+Fn, since Alt+F4 belongs to the
  NT desktop.

## Linux rules matched (checked against Linux 7.3)

- `VT_ACTIVATE` and `VT_SETACTIVATE` are asynchronous; console 0 or above
  63 is `-ENXIO`. A console in `VT_PROCESS` mode gets its release signal and
  the switch waits for `VT_RELDISP` (0 refuses, anything else releases);
  the new console's process gets its acquire signal, answered with
  `VT_RELDISP VT_ACKACQ`. `VT_RELDISP` with no switch pending is 0 for
  `VT_ACKACQ`, else `-EINVAL`; on a `VT_AUTO` console `-EINVAL`.
- A `VT_AUTO` console in `KD_GRAPHICS` is not switched away from.
- If the process that set `VT_PROCESS` is gone, the console is reset
  (`VT_AUTO`, `KD_TEXT`, `K_UNICODE`) and the switch goes on.
- `VT_SETMODE` takes any signal numbers, keeps `frsig` at 0 and records the
  caller; only `VT_AUTO`/`VT_PROCESS` modes are accepted.
- `VT_GETSTATE` writes `v_active` and `v_state` (bit N: console N is open),
  not `v_signal`. `VT_OPENQRY` gives the first console nobody has open.
- `VT_DISALLOCATE`: busy consoles (open, active) are `-EBUSY`, and so is a
  console never allocated (Linux 7.3 answers that way too).
- `VT_LOCKSWITCH` stops all switching until `VT_UNLOCKSWITCH` (both need
  `CAP_SYS_TTY_CONFIG`).
- Changing ioctls (`VT_SETMODE`, `VT_RELDISP`, `VT_ACTIVATE`,
  `VT_WAITACTIVE`, `KDSETMODE`, `KDSKBMODE`) need the console to be the
  caller's controlling terminal or `CAP_SYS_TTY_CONFIG`, else `-EPERM`.
- `KDGKBTYPE` is `KB_101`; terminal settings start as Linux's console
  (`IUTF8` on). On a pseudo-terminal these ioctls are `-ENOTTY`.
- `/proc/PID/stat` now gives the controlling terminal (`tty_nr`) and its
  foreground group (`tpgid`) for consoles and pseudo-terminals.

## Text consoles (2026-11-28)

`tmabi_linux_vtcon.c`: consoles 2 to 63 show their own text when they are
active and in `KD_TEXT`; console 1 stays the NT desktop. Each console has a
cell buffer (the screen size divided by the 8x13 font: 160x61 on 1280x800,
also its `TIOCGWINSZ`), a parser for the Linux console's control sequences
(CR/LF/BS/TAB, `ESC 7/8/c/D/E/M`, CSI `A B C D E F G H J K L M P @ X d f
m r s u n c`, `?25h/l`, UTF-8 shown as Latin-1 or `?`) and is drawn by the
DRM device's copy thread, so it needs the UEFI frame buffer. Keys go to the
active console's terminal with a US layout when its keyboard mode is
`K_XLATE`/`K_UNICODE` (Shift, Ctrl, Alt as ESC prefix, Caps Lock, arrows and
editing keys, F1-F12 as the Linux console sends them). Cursor position and
device attribute reports are answered. Since a console is "Linux on the
screen", NT gets no keys while it shows.

The owner's cmd-on-F-keys idea builds on this: a console whose front end is
an NT console host instead of a Linux shell.

## Boot messages on console 1 (2026-11-29)

When the kernel is started with `NOGUIBOOT` (boot menu entry "TimeOS (boot
messages, no animation)"; BCD `DisableBootDisplay`), console 1 is a text
console from the moment the DRM device finds the frame buffer until the
NT desktop takes over: the kernel copies what is written to `/dev/console`
(Dinit's `[  OK  ] service` lines) onto it, adding a carriage return before
each line feed. The `boot-text-off` Dinit service (it writes `boot-text off`
to `/dev/tminit` once `linux-base` is up) or a 180-second limit ends it, and
console 1 is the NT desktop again. The option is read when the kernel parses
its load options (`TmInitNoGuiBoot`), since the loader block is gone by the
time the display is found. Test: `tests/alpine/boot-text.sh` (the screen
shows Dinit's list, then the NT desktop).

## Not yet

- cmd (the NT console host) as a console's front end; keymaps other than
  US; fonts other than the 8x13 Latin-1 one.
- `VT_RESIZE`, `VT_WAITEVENT`, LED and keymap ioctls (`-ENOTTY`, logged).
- elogind/logind for KDE and SDDM.

## Tests

- `tests/linux-abi/l39_vt.c` with `tests/vt/run.sh`: Linux 7.3 in QEMU and
  TimeOS, same checks, Ctrl+Alt+F2 typed through the QEMU monitor.
- `tests/alpine/console.sh` (`--uefi`): a shell on console 3, typed
  commands run, screendumps; NT key count unchanged while the console shows.
- `tests/ntkeys/ntkeys.c`: Win32 probe counting the Q presses win32k sees.
- `tests/alpine/seat.sh` (`tests/alpine/run.sh --script seat.sh --uefi`):
  Alpine's seatd and Weston as an ordinary user on console 2; Ctrl+Alt+F1
  (handled by Weston and seatd) brings the NT desktop back, Ctrl+Alt+F2
  (handled by the kernel) brings Weston back, checked by screendumps.
