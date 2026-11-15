# Prompt: What is left for busybox and bash, plus tty1 to tty9 and a terminal chooser

Paste this into your AI agent. Keep `AGENTS.md` and the `docs/design/` files in the repo. This prompt also depends on `TMFS_AUDIT.md` and `tmfs_compile_fixes.patch`.

---

## 0. What you are doing, and why it is a big change

You are working on **TimeOS** (a fork of the LiberNT NT-compatible kernel with a Linux ABI personality). The owner wants three things:

1. **An audit:** exactly what is still missing before **busybox** and **bash** run correctly on TimeOS.
2. **Virtual terminals `tty1` to `tty9`**, like Unix, so a login shell can run on each one.
3. **A setting (TUI first, GUI later)** to choose which terminal program displays each tty. The long-term default is **kitty**. The Windows console window (`cmd`) must also work as a way to view a tty.

**This is a core kernel change plus new user-space programs.** It touches the Linux syscall layer, TMFS (devices, PTYs, pipes, fds), signals, process groups and sessions, and a Windows-side bridge. A mistake can hang the system, leak one process's terminal input to another, or let a Linux program corrupt kernel memory. Treat it as high risk.

Rules for how you work:
- Work in **small stages**, each ending with a report and a stop. Do not start a stage until the previous one is approved.
- **Never fake success.** Unknown ioctls return `-ENOTTY`, unknown syscalls return `-ENOSYS`, and both are logged. A stub that returns 0 makes shells misbehave in confusing ways.
- **Build it, run it, and show real output.** Never claim something works without having booted TimeOS in QEMU and run it. Say plainly what you could not test.
- Verify behavior against **real Linux**, not memory. Where this prompt states a Linux fact, treat it as a hint to check.

## 1. Required reading before you write any code

Read these in full and summarize them in `docs/STATUS.md` (a few lines each):
1. `AGENTS.md` (git safety rules, working rules, roadmap, security model)
2. `docs/design/linux-compat-and-graphics.md` (compatibility ladder, syscall groups, testing strategy)
3. `docs/design/filesystem-layout.md` (Layout E; where settings live)
4. `docs/design/abi-personality.md`
5. `TMFS_AUDIT.md` (known TMFS bugs, several of which block shells)
6. `docs/LINUX_COMPAT.md` (the syscall matrix, if it exists)

If a file is missing, stop and tell the owner.

## 2. Hard rules (from AGENTS.md)

- Push only to `origin` (`xaturingAI/LiberNT-testing`). Run `git remote -v` before every push. Never touch the original LiberNT repo: no upstream remote, no pull, fetch, merge, or rebase against it, no PRs to it.
- Work on branches named `tty-stage-N-short-description`. PRs go only into this fork's main. Never force-push, never push to main directly.
- Commit small, one logical change each, with a message explaining what and why.
- Never commit secrets, test passwords, disk images, or build output.
- **Licensing:** do not copy Linux kernel (GPLv2) source, or code from bash, busybox, kitty, or any other project, into the TimeOS tree. Running busybox, bash, and their test suites as **programs** under test is fine. New dependencies need owner approval and a line in `docs/THIRD_PARTY.md`.
- Every new feature is a **TUI kernel-config option** (default as noted below), per AGENTS.md. The default configuration must still boot.
- If unsure whether an action could affect anything outside this fork, stop and ask.

## 3. Concepts you must keep straight

These are easy to confuse. Write them down in the design doc in your own words.

- **A tty** is a kernel object: a terminal device with a line discipline (canonical mode, echo, `ISIG`), termios settings, a window size, a foreground process group, and a session. `/dev/tty1` to `/dev/tty9` are **virtual consoles**. `/dev/tty` means "my controlling terminal". `/dev/tty0` means "the currently active virtual console". `/dev/console` is the system console.
- **A PTY** (`/dev/ptmx` plus `/dev/pts/N`) is a tty whose "screen and keyboard" are a master file descriptor held by a program, such as a terminal emulator. GUI terminals like kitty use PTYs. They do **not** use `tty1` to `tty9`.
- **A terminal front end** is a program that draws a tty and sends keystrokes to it. Examples: the built-in kernel/framebuffer console, a Windows console window (`cmd`) via a bridge, kitty, foot, alacritty.
- **`bash` never runs "on top of cmd".** `cmd.exe` is a Windows program. A Linux process like bash only needs a tty. A `cmd` window can **display** a tty if a Windows-side **bridge program** connects the window to a PTY master (keys in, bytes out, resize events). Plan this bridge explicitly (Stage 7).
- **kitty is a GPU-accelerated graphical program** (it needs OpenGL and a Wayland or X11 session). It cannot be the default until the graphics work (G1 or later in `linux-compat-and-graphics.md`) exists. Design the setting so a default of `auto` picks the best front end that is actually available (kitty if present, else the Windows console bridge, else the built-in console).

## 3b. Paths: TimeOS has its own layout (Layout E), not the NT or Linux layout

TimeOS uses neither the NT layout nor the Linux layout. The **native** paths are:

```
/System/  /Software/<Name>/<Version>-<platform>-<arch>/  /Settings/
/Users/<name>/ (Documents ..., Software, Games, Settings, Data/<Name>, Cache/<Name>)
/Devices/Storage/<label>/   /Devices/Hardware/
```

`Users/<name>/Software`, `Games`, and `Settings` are **views** (not real folders): `Software` is `/Software` (read-only), `Games` is `Software` filtered by `category: game`, and `Settings` is `/Settings` with the user's own writable layer on top. Do not treat them as storage.

The Linux paths used in this prompt (`/dev/tty1`, `/bin/bash`, `/etc/passwd`, `/proc/self/status`, `/home/<user>`) are what a **Linux process sees through its personality view**. They are not native paths. **Every Linux-path acceptance test runs inside the Linux view.**

Proposed mapping (the design doc finalizes it):

| Thing | Native location | Linux view | Windows view |
|-------|-----------------|------------|--------------|
| tty devices | `/Devices/Hardware/Terminals/` with `tty1` to `tty9`, `console`, `ptmx`, `pts/N` | `/dev/tty1` to `/dev/tty9`, `/dev/console`, `/dev/ptmx`, `/dev/pts/N`; `/dev/tty0` and `/dev/tty` are synthesized per process | not needed |
| busybox, bash | `/Software/busybox/<ver>-linux-x64/Files/bin/busybox`, `/Software/bash/<ver>-linux-x64/Files/bin/bash` | `/bin/busybox`, `/bin/bash`, `/bin/sh` | n/a |
| accounts and shells | the account database plus `/Settings` | `/etc/passwd`, `/etc/group`, `/etc/shells` are **generated** (never a file Linux processes can edit) | n/a |
| home folder | `/Users/<name>` | `/home/<name>` (with `Software` and `Games` filtered to `-linux` and `native`) | `C:\Users\<name>` |
| tty settings | `/Settings/tty/tty.conf` (system) and the user layer, seen as `/Users/<name>/Settings/tty/tty.conf` | via `/etc` and `/home` | n/a |
| front-end definitions | `/Settings/tty/frontends.d/*.conf` and `/Software/<Name>/Current-*/Terminals/*.conf` shipped by a program | n/a | n/a |
| gettys, login services | `Services/` inside a program's version folder (Dinit service files) | n/a | n/a |
| Windows bridge | `/Software/tmtty-bridge/<ver>-windows-x64/` | n/a | `C:\Program Files\...` |

Rules:
- `/System` and `/Software` are read-only at runtime. Runtime state goes to `/Users/<name>/Data/<Name>/` and `/Devices/Hardware/` (ephemeral). Never design anything that writes into them.
- **Where the code stands today:** TMFS is the **temporary in-memory Linux root** (Phase 2 in `AGENTS.md`). It builds Linux-style `/dev`, `/proc`, and `/etc` directories directly, and some of its comments already name `/Devices/Hardware/...`. That is acceptable for bring-up. But: **do not hard-code Linux paths into anything new in the native layer.** Put device-node and directory creation behind one small interface so the Layout E mapping can replace it, and list every place that assumes a Linux-style root in your Stage 0 report.
- If this prompt and `docs/design/filesystem-layout.md` disagree about a path, the design document wins. Tell the owner.

## 4. Stage 0: Audit "what is left" (report only, no code changes)

Produce `docs/BUSYBOX_BASH_GAPS.md`. This is the main deliverable the owner asked for.

### 4.1 Method (derive the list from evidence, do not guess)
On a **real Linux machine**, trace the programs and collect the exact requirements:

1. `strace -f -ff -o trace/busybox-sh busybox sh -c 'echo hi'` and the same for each busybox applet you plan to support (start with: `sh ash ls cat echo cp mv rm mkdir rmdir ln chmod chown touch grep sed awk wc sort uniq head tail cut tr find xargs sleep date uname env id whoami tty stty ps kill pwd readlink test true false`).
2. `bash --norc -c 'echo hi'`, then an **interactive** bash in a PTY (for example `script -qc 'bash --norc -i' /dev/null` driven by a test script) covering: pipelines, `&` background jobs, `jobs`, `fg`, `bg`, Ctrl-C, Ctrl-Z, `wait`, `trap`, `read -t`, command substitution `$(...)`, process substitution `<(...)`, globbing, `cd`, `ulimit`, history, and readline line editing and tab completion.
3. Repeat for **static musl** builds first, then **dynamic glibc** builds.
4. Extract: every **syscall with the flags and arguments actually used**, every **ioctl request**, every **signal**, every **file or path touched** (`/dev/tty`, `/dev/null`, `/dev/fd/*`, `/proc/self/*`, `/etc/passwd`, `/etc/nsswitch.conf`, locale files), and every **errno behavior** the program relies on (for example, `isatty()` depends on `TCGETS` returning `-ENOTTY` for a non-terminal).

### 4.2 Compare against TimeOS
For every item, record its status on TimeOS: `done`, `partial` (say what is missing), `stub`, `ENOSYS`, `wrong`, or `untested`. Check the **real code** (the dispatcher in `tmabi_linux.c`, TMFS) and then **run it** under QEMU where you can. Do not trust comments.

### 4.3 Report format
`docs/BUSYBOX_BASH_GAPS.md` must contain:
1. A table: `item | needed by (busybox/bash/readline/getty) | TimeOS status | evidence | blocking level` where blocking level is *blocks static busybox*, *blocks interactive shell*, *blocks job control*, *blocks dynamic glibc*, or *nice to have*.
2. A **prioritized work list** ordered by what unblocks the most, mapped to the stages below.
3. A **path assumptions** section: every place in TMFS and the Linux syscall layer that hard-codes a Linux-style path (`/dev`, `/proc`, `/etc`, `/bin`, ...) or assumes a Linux-style root, with file and line, so the Layout E mapping can replace them.
4. A list of things you could not determine.
5. The strace logs, saved under `docs/traces/`.

### 4.4 Starting hints (verify every one; they come from partial earlier reviews)
- `tmabi_linux.c`: `mprotect`, `munmap`, `nanosleep`, `fcntl`, `prctl`, and the signal syscalls were stubs that returned success. File-backed `mmap` was unsupported. `arch_prctl(ARCH_SET_FS)` handled its argument wrongly. `clock_gettime` used NT time. Some syscall numbers did not match x86-64 Linux (25, 230, 232, 270) and `case 72` appeared twice.
- `tmfs`: see `TMFS_AUDIT.md`. Items that directly block shells: pipes never closed so readers never see EOF (item 17), blocking pipes time out after 1 s (18), a **global** fd table shared by every process (7), wrong terminal ioctl numbers and a wrong `termios` size (12, 19), PTYs not wired up (20), timestamps wrong (16), predictable `/dev/urandom` (10).
- Apply `tmfs_compile_fixes.patch` first. Without it TMFS does not compile.

**Stage 0 gate:** stop and wait for owner approval of the gap report. Do not start Stage 1 on your own.

## 5. Later stages

Every stage ends with: `docs/STATUS.md` updated, a report (section 9), and a stop. Each stage has acceptance tests; automate them and run them in CI under QEMU. Regression tests accumulate: a later stage must not break an earlier one. Use **differential tests** where possible: run the same script on real Linux and TimeOS and compare output.

### Stage 1: Design documents (documents only)
Write `docs/design/tty-and-terminals.md`, with risks and open questions, covering:
1. **Kernel tty layer:** `termios` with the exact Linux 36-byte layout and ioctl numbers copied from the Linux UAPI headers (log the source), line discipline (`ICANON`, `ECHO*`, `ISIG`, `IXON`, `OPOST/ONLCR`, `VMIN/VTIME`), signal generation for Ctrl-C, Ctrl-Z, Ctrl-\, EOF with Ctrl-D, `SIGHUP`, `SIGTTIN/SIGTTOU`, `SIGWINCH`, sessions, foreground process groups, controlling terminals (`TIOCSCTTY`, `TIOCNOTTY`, `setsid`, `setpgid`, `tcsetpgrp`), `TIOCGWINSZ/TIOCSWINSZ`.
2. **Virtual consoles:** `/dev/tty0` to `/dev/tty9`, `/dev/tty`, `/dev/console`, ownership and modes (`tty` group, mode 0620), the number of consoles as a TUI kernel option (`TM_TTY_COUNT`, default 9), VT ioctls (`VT_ACTIVATE`, `VT_WAITACTIVE`, `VT_GETSTATE`, `KDSETMODE`) at the level `chvt`, `openvt`, and getty need.
3. **Persistence model (proposed, owner to decide):** each `ttyN` is persistent and owned by the system. A front end is only a **viewer** that can attach, detach, or be changed without killing the session (like `tmux`/`screen`). A per-tty setting `on_close = detach | hangup` decides what happens when the viewer window is closed (default `detach`).
4. **Front-end abstraction:** a small interface (attach to ttyN, deliver keys and resize events, receive output). Front ends: `native` (built-in console), `conhost` (Windows console window via a bridge program), `kitty` and other GUI terminals (later), `custom`.
5. **Front-end definitions as plain files** (so adding kitty later means dropping in a file, no code change), for example `/Settings/tty/frontends.d/kitty.conf`, or a `Terminals/kitty.conf` file shipped inside the program's own version folder (the filesystem is the database, like `Services/`). Fields: name, platform, argv template with placeholders, required capabilities (for example "wayland"), and a priority for `auto`. Files in `/Settings/tty/frontends.d/` override package-shipped ones.
6. **Settings (follow Layout E layering):** system default in `/Settings/tty/tty.conf`, per-user override seen at `/Users/<name>/Settings/tty/tty.conf` (the `Settings` folder is a union view: a write there lands in the user's own layer, and deleting the user's file restores the system default). Example shape (final syntax is yours to propose, plain text, strict parser, unknown keys are errors):
   ```ini
   [defaults]
   frontend = auto              # first available of: kitty, conhost, native
   on_close = detach
   [tty1]
   frontend = native
   command  = /bin/login        # a path as seen in the Linux view
   [tty2]
   frontend = conhost
   [tty3]
   frontend = kitty             # ignored with a clear message until kitty exists
   ```
7. **The chooser:** a command-line tool (`tm-ttyconfig set tty3 frontend=kitty`, `list`, `check`) and a **TUI** on top of it. A GUI comes later and calls the same tool. It validates that the chosen front end exists, writes atomically (temp file plus rename), and system-level changes go through the privilege broker (doas), never by making the tool setuid.
8. **Windows console bridge** (`tmtty-bridge.exe`): a Windows program that connects a console window to a PTY master. Investigate what LiberNT's console host supports (virtual-terminal sequence processing, a pseudo-console API, raw key events, resize notification). If it is not good enough, say so and propose the fallback (the `native` front end drawing into its own window or framebuffer).
9. **getty and login:** what starts a login on each tty, and who respawns it. Until Dinit works, propose a minimal launcher; once Dinit works, one service per tty (`getty@tty1` to `getty@tty9`). An `autologin` option for development, **off by default** in release builds.
10. **Security model** (section 7 below), including how each risk is handled.
11. **Test plan** and the milestone list in section 6.

**Gate:** stop for owner approval of the design.

### Stage 2: Prerequisite fixes (kernel, high risk)
Fix only what the gap report marks as blocking, in this order, one subsystem per PR:
1. TMFS: apply the compile patch, file-size cap, pool-tag fixes, real timestamps (Unix epoch), pipe close and EOF, blocking pipe reads and writes (with `O_NONBLOCK` support), per-process fd table with reference counting (needs its own short design doc first).
2. Syscalls: replace success-faking stubs with real implementations or `-ENOSYS`: `mprotect`, `munmap`, `fcntl` (`F_GETFD/SETFD/GETFL/SETFL/DUPFD/DUPFD_CLOEXEC`), `nanosleep`/`clock_nanosleep`, `prctl`, `arch_prctl`, `getrandom` backed by a real CSPRNG, `/dev/urandom` likewise.
3. Process model: `fork`/`clone`/`execve`/`wait4` (with `WUNTRACED`, `WNOHANG`), `setsid`, `setpgid`, `getpgid`, `getsid`, `kill` to process groups, exit status encoding.
4. Signals: `rt_sigaction`, `rt_sigprocmask`, `rt_sigreturn`, `sigaltstack`, `SIGCHLD`, `SIGINT`, `SIGTSTP`, `SIGCONT`, `SIGHUP`, `SIGWINCH`, delivery to process groups.

**Acceptance:** static busybox `sh -c 'echo hi; ls /; cat /proc/self/status'` runs and exits 0, and the earlier regression tests still pass.

### Stage 3: tty core and PTYs
Implement the kernel tty layer from the approved design, wire up `/dev/ptmx` and `/dev/pts/N` (open master creates the pair, `grantpt`, `unlockpt`, `ptsname` equivalents via ioctls), correct `termios`, line discipline, window size, and `isatty` behavior.

**Acceptance (automated):** `stty -a` output matches real Linux for the defaults. A test harness opens a PTY, runs `busybox sh` as a session leader on the slave, types commands through the master, and checks output. `tty` prints the right pts path. Differential comparison with real Linux for a scripted session.

### Stage 4: Job control
`setsid` plus `TIOCSCTTY`, foreground process group, Ctrl-C → `SIGINT` to the foreground group, Ctrl-Z → `SIGTSTP`, `fg`, `bg`, `jobs`, `SIGTTIN/SIGTTOU`, `SIGHUP` when the controlling terminal goes away, orphaned process group rules.

**Acceptance:** scripted busybox `sh` session: `sleep 100 &`, `jobs`, `fg`, Ctrl-Z, `bg`, Ctrl-C, all behave like real Linux. Pipelines work and `cmd1 | cmd2` ends with correct exit codes.

### Stage 5: tty1 to tty9
Implement the virtual consoles per the design, their device nodes, the active-console concept, VT ioctls, and a minimal launcher (or Dinit service) that starts a login or shell on each and respawns it. Console switching for the `native` front end.

**Acceptance:** `ls -l /dev/tty*` shows tty0 to tty9 with correct ownership and modes. `tty` prints `/dev/ttyN` on ttyN. Nine independent sessions run at once with no input or output crossing between them. `chvt` switches. A killed shell is respawned.

### Stage 6: Front-end selection (config and TUI)
The config file, the front-end definition files, `tm-ttyconfig` (CLI), the TUI on top of it, validation, atomic writes, layering, and `auto` selection with graceful fallback and clear messages. Kitty is only a definition file that is reported as "not available" until it exists.

**Acceptance:** changing a tty's front end in the TUI takes effect (re-attach, not reboot). A broken or missing front end falls back and says why. Malformed config is rejected without changing anything. Per-user override works.

### Stage 7: Windows console bridge
Build `tmtty-bridge.exe` and the `conhost` front end. Keys, arrow keys, function keys, Ctrl combinations, Unicode, and resize must work. Closing the window follows `on_close`.

**Acceptance:** `ls --color`, `vi`, and `top` (busybox applets) render correctly in a `cmd` window. Resizing updates `stty size` and delivers `SIGWINCH`. Ctrl-C in the window interrupts the Linux foreground job and does not kill the bridge.

### Stage 8: bash, static
Build bash statically against musl. Run interactively on tty1 and in a `conhost` window.

**Acceptance:** everything in 4.1 item 2 works. Run bash's own test suite and busybox's own test suite as programs under test, record pass rates in `docs/BUSYBOX_BASH_GAPS.md`, and file the failures as the next work list.

### Stage 9: bash and busybox, dynamic glibc
Dynamic linking depends on the loader, file-backed `mmap`, and `mprotect`. Report the dependency and its status first. Then run the Stage 8 tests with dynamically linked binaries.

### Stage 10 (blocked on graphics): kitty
Only after a Wayland or X11 session and OpenGL (software rendering is acceptable) work. Add kitty as a front end definition, test it, and make it the `auto` default. If the graphics milestone is not reached, report that and stop.

## 6. Milestones the owner will check

| # | Milestone |
|---|-----------|
| M0 | Gap report approved |
| M1 | Static busybox `sh` runs scripts |
| M2 | Interactive busybox `sh` on a PTY with job control |
| M3 | tty1 to tty9 exist and run independent logins |
| M4 | Terminal chooser (CLI and TUI) works with fallback |
| M5 | A `cmd` window shows a tty correctly |
| M6 | Static bash interactive, readline and job control |
| M7 | Bash and busybox dynamically linked |
| M8 | kitty is the default front end (needs graphics) |

## 7. Security requirements (check each one)

- **`TIOCSTI`** (inject input into a terminal) is a classic privilege-escalation tool. Do not implement it, or make it fail with `-EPERM` for everyone except a privileged caller on their own tty.
- **Terminal ownership:** `/dev/ttyN` and `/dev/pts/N` are owned by the logged-in user, mode 0620 (group `tty`), and reset on logout so the next user cannot read the previous session. A process must not read another user's terminal.
- **Controlling terminal theft:** `TIOCSCTTY` must only succeed for a session leader without a controlling terminal, and stealing needs privilege.
- **Config and front-end commands are code execution.** Commands are **argument lists, never run through a shell**. System-level config and front-end definitions are writable only through the privilege broker. A user's config can only launch programs **as that user**. Never launch a front end as root.
- **Input handling:** the bridge and the tty layer must treat all escape sequences as untrusted. Bound every buffer, and fuzz the line discipline and the bridge parser.
- **`autologin`** is off by default in release builds and shows a visible notice when on.
- **Auditing:** session start and end, front-end changes, and privilege uses are logged (never log keystrokes or passwords).
- **Resource limits:** cap the number of PTYs, buffer sizes, and pending input per tty so one process cannot exhaust kernel memory.

## 8. Rules for large changes

1. Every commit builds and boots in QEMU. A commit that breaks boot is fixed or reverted before you continue.
2. Feature-flag each new capability in the TUI kernel config (default **off** until its stage is approved; `TM_TTY_COUNT` default 9).
3. Keep the existing NT/PE path working. No regressions in Windows programs, and no removal of existing behavior without approval.
4. Kernel safety: validate and probe every user pointer (including every ioctl argument), free everything on error paths, and never hold a lock across a blocking call.
5. Separate refactors from behavior changes, and put design decisions in `docs/design/` before coding them.
6. Record baselines (boot time, `fork+exec` time, pipe throughput) before you change anything and report regressions over 10 percent.
7. State how to turn each feature off and what it leaves behind.

## 9. How to report at the end of each stage

1. What you changed (files and functions) and why.
2. Exact test commands and real output (QEMU logs).
3. Pass and fail counts, with the regression result.
4. What is broken or incomplete.
5. Risks you noticed.
6. Proposed next step and any decisions the owner must make.

## 10. Stop and ask the owner when

- The real code does not match this prompt or the design docs.
- A stage needs a kernel behavior change outside its scope.
- You want to import code or add a dependency.
- A design choice affects security, persistence of ttys, or the config format.
- You are about to run anything unsandboxed that came from outside the repo.
- Any git action you are not certain stays inside the fork.

## 11. First task

Do **Stage 0 only**. Do not write kernel or tool code. Deliver `docs/BUSYBOX_BASH_GAPS.md` with the traces, plus a short list of questions for the owner, including: confirm that "bash on top of cmd" means "a `cmd` window displaying a tty through a bridge", and whether ttys should persist when their window closes.
