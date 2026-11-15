# Design note: terminals, bring-up version (2026-11-12)

Status: **implemented as a first step, for owner review.** This is the
smallest piece of the terminal plan in `docs/tty/PROMPT-busybox-bash-tty.md`
that gives Linux programs an interactive terminal. It does not replace the
full design asked for there (`tty1`-`tty9`, front-end settings, kitty); it is
the kernel half those will sit on.

## What there is

```
 NT side                              kernel                          Linux side
 +---------------------------+        +---------------------------+   +-------------------+
 | tmterm.exe (console       | ioctl  | terminal object           |   | busybox sh, ...   |
 | window = screen+keyboard) |------->|  line discipline (termios)|<->| fd 0,1,2 =        |
 | IOCTL_TMFS_TTY_*          |        |  session, foreground group|   | /dev/pts/N        |
 +---------------------------+        +---------------------------+   +-------------------+
```

- **Kernel terminal** (`ntoskrnl/tmabi/tmabi_linux_tty.c`): one object per
  front end, shaped like a Linux pty. Line discipline: canonical mode with
  erase, kill, word erase, end of file; echo (with `^X` for control
  characters); CR/NL translation; raw mode with `VMIN`/`VTIME`; Ctrl-C,
  Ctrl-\ and Ctrl-Z send `SIGINT`, `SIGQUIT`, `SIGTSTP` to the foreground
  process group; window size and `SIGWINCH`; hang-up (`SIGHUP`) when the
  front end goes away.
- **Linux interface**: `TCGETS`/`TCSETS*` (and the `termios2` forms),
  `TIOCGWINSZ`/`TIOCSWINSZ`, `TIOCGPGRP`/`TIOCSPGRP`, `TIOCSCTTY`,
  `TIOCNOTTY`, `TIOCGSID`, `FIONREAD`, `TIOCOUTQ`, `TCFLSH`; unknown requests
  `-ENOTTY`. `/dev/tty` is the caller's controlling terminal; each terminal
  has a node `/dev/pts/N`, and `/proc/self/fd/N` names it, so `tty` and
  `ttyname()` work.
- **Job control**: a background process that reads gets `SIGTTIN`; one
  that changes the settings, or writes with `TOSTOP`, gets `SIGTTOU`.
- **Front end** (`base/applications/tmterm/tmterm.c`): an NT console program.
  It asks for a terminal (`IOCTL_TMFS_TTY_OPEN` on `\\.\TmFs`), starts a
  Linux program, which then runs on the terminal as session leader, and
  carries bytes both ways. The console of this system does not interpret
  escape sequences, so `tmterm` carries out the common ones itself (cursor
  movement, erase, colours) and answers the cursor position query. With
  `--script FILE` it types a file instead of a keyboard and logs the screen,
  for tests.

## Why this shape

- The line discipline lives in the kernel because that is what Linux
  programs expect: `stty`, `read`, Ctrl-C and job control work the same with
  any front end.
- The front end talks to the kernel through the existing TMFS control device
  (one handle = one terminal; closing it hangs up). No new NT object type.
- The front end decides nothing about Linux semantics. Replacing `tmterm`
  with a GUI terminal or a `tty1`-`tty9` console means writing another
  front end on the same four ioctls.

## Not done (next steps of the tty plan)

- `/dev/tty1`-`/dev/tty9` and the persistent-terminal model; `/dev/ptmx`
  for Linux terminal programs (the TMFS pty code exists but is not wired to
  this terminal object).
- Settings (`/Settings/tty/tty.conf`), front-end definitions, kitty.
- `XON`/`XOFF`, packet mode, `TIOCSTI`, break handling.
- A getty/login on a terminal at boot (Dinit service).

## Tests

`tests/linux-abi/term_script.txt`, typed by `tmterm --script` into busybox
`sh`; `run.sh` compares the screen against `term_expected.txt`, which comes
from the same script run on real Linux in a pseudo-terminal
(`tests/linux-abi/term_host.py`).
