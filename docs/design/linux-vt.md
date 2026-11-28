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

## Not yet

- Text on the consoles: the owner's plan to show cmd (and Linux logins) as
  text consoles on F1 to F9 builds on this; until then a console without a
  Linux session shows the NT desktop.
- `VT_RESIZE`, `VT_WAITEVENT`, LED and keymap ioctls (`-ENOTTY`, logged).
- elogind/logind for KDE and SDDM.

## Tests

- `tests/linux-abi/l39_vt.c` with `tests/vt/run.sh`: Linux 7.3 in QEMU and
  TimeOS, same checks, Ctrl+Alt+F2 typed through the QEMU monitor.
- `tests/alpine/seat.sh` (`tests/alpine/run.sh --script seat.sh --uefi`):
  Alpine's seatd and Weston as an ordinary user on console 2; Ctrl+Alt+F1
  (handled by Weston and seatd) brings the NT desktop back, Ctrl+Alt+F2
  (handled by the kernel) brings Weston back, checked by screendumps.
