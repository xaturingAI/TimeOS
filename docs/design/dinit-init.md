# Design: Dinit as the TimeOS init and service manager

**Status (2026-11-12):** stages 0 and 2 are implemented and booted behind
`ENABLE_TM_DINIT` (off by default). With `TM_INIT_MODE=DINIT` Dinit is the
first user process and starts the NT session as one of its services. Stage 1
is partly done: Dinit starts a program as a `process` service with readiness
notification; stopping a service and reacting to its exit are not verified.
Stage 3 (one Dinit service per NT service) is a proposal and needs owner
approval before coding.

**Update (2026-11-29):** stage 1 now runs real services (udevd, D-Bus,
seatd, from `alpine-session`) and stage 3 is implemented: the owner chose
"a Linux process runs the `.exe`" (option 1 below, `linux-pe-exec.md`), both
service views (one `nt-svc@NAME` per NT service, tagged, plus a full list
with `tmctl services --all`), a Task Manager "Services" tab on the same
back end, and boot messages when the boot animation is off. See "Stage 3 as
built" at the end of section 3.

Dinit (https://github.com/davmac314/dinit, Apache-2.0, version 0.23.0) runs on
TimeOS as an unmodified Linux ELF program. This document covers where it sits
in the boot, how it relates to the NT session and NT services, and what the
Linux personality still has to provide before it can do real work.

## 1. The NT boot path today (read from the code)

| Step | Who | What | Source |
|------|-----|------|--------|
| 1 | FreeLoader | Loads the kernel, HAL, boot drivers, the SYSTEM hive | `boot/freeldr` |
| 2 | Kernel phase 0 and 1 | Executive, object manager, I/O, boot and system drivers. TimeOS adds: personality registry (`TmAbiInitialize`), TMFS and its Layout E folders | `ntoskrnl/ex/init.c` |
| 3 | Kernel | `ExpLoadInitialProcess` starts `\SystemRoot\System32\smss.exe`, waits 5 seconds, bugchecks if it died | `ntoskrnl/ex/init.c` |
| 4 | `smss.exe` | Page files, registry hives, environment, KnownDLLs, `autochk`. Session 0: `csrss.exe` and `wininit.exe`. Session 1: `csrss.exe` and `winlogon.exe` | `base/system/smss` |
| 5 | `wininit.exe` | Starts `services.exe` (Service Control Manager) and `lsass.exe` | `base/system/wininit/wininit.c` |
| 6 | `services.exe` | Reads `HKLM\SYSTEM\CurrentControlSet\Services`, records boot and system driver state, starts every auto-start service and driver in group order | `base/system/services/services.c` |
| 7 | `winlogon.exe` | Waits for LSASS, logon, then `userinit.exe` and the shell | `base/system/winlogon` |

Two facts shape the design:

- NT services are not plain processes. A service process registers with the
  Service Control Manager over RPC and receives start, stop and status
  requests from it. Starting `foo.exe` by hand does not start the service.
- `smss.exe` owns session creation. Win32 does not exist until it has started
  `csrss.exe`.

## 2. Target

```
kernel
  dinit                      first user process, Linux personality
    nt-session               smss.exe -> csrss, wininit, winlogon
      nt-scm                 services.exe (the Service Control Manager)
        nt-svc@<name>        one Dinit service per NT service, driven through the SCM
    linux-base               mounts, /run, udev, syslog
      <linux services>       ordinary Dinit services
    boot                     waits for nt-session and linux-base
```

Dinit is the one place that knows what is running. NT keeps the Service
Control Manager, because NT services need it. Dinit does not replace it. It
supervises it and drives it.

## 3. Stages

### Stage 0: companion (implemented)

The kernel starts `smss.exe` exactly as before. When `ENABLE_TM_DINIT` is on,
it then:

1. writes the service descriptions from `boot/tminit/dinit.d/` (compiled into
   the kernel as a generated header) into `/etc/dinit.d` of the in-memory root;
2. in `TM_INIT_MODE=COMPANION`, creates a process from
   `\SystemRoot\TimeOS\linux\sbin\dinit` with the command line
   `dinit --system --services-dir /etc/dinit.d`.

Nothing here can stop the boot. Every failure is logged with a `TMINIT:`
prefix and the NT session continues. Code: `ntoskrnl/tmabi/tmabi_init.c`,
called from `Phase1InitializationDiscard` right after `smss.exe` is created
and before the 5 second check on it, so both come up together.

`TM_INIT_MODE=NT` builds and ships Dinit and seeds the service directory, but
does not start it.

In every mode the kernel also copies the staged programs into the in-memory
root before Dinit starts, so that `execve` finds them:

| Boot image | Linux root |
|------------|------------|
| `\SystemRoot\TimeOS\linux\sbin\*` (`dinit`, `shutdown`, `tm-ntsession`) | `/usr/sbin/` |
| `\SystemRoot\TimeOS\linux\bin\*` (`dinitctl`, `dinit-check`, `dinit-monitor`) | `/usr/bin/` |

This is the "copy at boot" option of section 6. It costs about 16 MiB of
non-paged memory for the six programs (static glibc) and is replaced by a
read-only view of the software store once that exists.

Why the service files are compiled into the kernel: the root is in memory, and
a Linux process can only open files that are in TMFS. There is no path from a
Linux process to the NT boot volume yet. This goes away with the Layout E
store on disk (Phase 8).

### Stage 1: Dinit supervises Linux services (needs ladder L2 and part of L4)

**2026-11-28: real services at boot.** With busybox and the LinuxBase
packages `alpine` and `alpine-session` in the image, `linux-base`
(`with-busybox/linux-base`) waits for:

```
alpine-session   scripted: the Alpine root (eudev, dbus, seatd preinstalled at
                 build time) unpacked, /run/dbus, /run/udev, machine-id
udevd            process: eudev's udevd           depends-on alpine-session
udev-trigger     scripted: trigger + settle         depends-on udevd
dbus             process: the D-Bus system bus     depends-on alpine-session
seatd            process: seatd -g seat            depends-on alpine-session
```

Each is a `waits-for` of `linux-base`, so a missing piece does not hold up
the boot. Logs go to `/tmp/<service>.log`. `tests/alpine/boot-services.sh`
checks `dinitctl` status, a udev-tagged keyboard, a call on the system bus
and the seatd socket (10/10). Two things had to be fixed on the way:
`pipe2` ignored `O_CLOEXEC`, so no `process` service ever finished starting
(Dinit waits for its close-on-exec status pipe to close at `exec`); and
installing the packages at boot took over five minutes (eudev's hardware
database), so they are installed on the build host instead.

Dinit needs these from the Linux personality. Status as of this document:

| Interface | Used by Dinit for | Status (2026-11-11) |
|-----------|-------------------|--------|
| `epoll_create1`, `epoll_ctl`, `epoll_wait` | The event loop | done or partial, booted |
| `signalfd4` | `SIGCHLD`, `SIGTERM`, `SIGINT` in the event loop | partial, booted; `SIGCHLD` from an ended service reaches it (2026-11-12) |
| `timerfd_create`, `timerfd_settime` | Start, stop and restart timeouts | partial, booted |
| `socket`, `bind`, `listen`, `accept4`, `connect` on `AF_UNIX` | The `dinitctl` control socket | partial, booted: `dinitctl list` and `status` work |
| `openat` relative to a directory fd | Loading service files | fixed, booted |
| `fork` (glibc: `clone`) | Starting every service that is a program | partial; booted under Dinit (`nt-session`, 2026-11-12) |
| `execve` | Starting every service that is a program | static ELF from the in-memory root; booted under Dinit. A missing program gives Dinit the right error (`No such file or directory`) |
| `waitid`, `waitpid` | Reaping services | partial; booted under Dinit: the scripted service `busybox-install` runs, ends, and is listed as started (2026-11-12) |
| `socketpair` | Passing the control socket to a service | not implemented |
| `kill` to another process | Stopping services; `dinitctl shutdown` reaching Dinit | implemented 2026-11-12 (`tmabi_linux_signal.c`), tested with busybox; `dinitctl stop` itself not tried yet |
| `pipe2`, `dup2`, `setsid` | Service setup, exec status pipe, readiness pipe (`pipefd:3`) | booted under Dinit |
| `setpgid`, `tcsetpgrp` | Services with a console (`run-on-console`) | present, not exercised by Dinit yet |
| `prctl(PR_SET_CHILD_SUBREAPER)` | Adopting orphaned service children | `-EINVAL` (Dinit carries on) |
| `reboot`, `sync` | Shutdown (only as process 1) | not implemented |

Per-call detail is in `docs/LINUX_COMPAT.md`, section "Dinit set".

The first five rows were driven by a syscall trace of this exact Dinit binary
on real Linux with the three service files in `boot/tminit/dinit.d` (37
distinct calls, no `fork`, because all three services are `internal`). The
rest comes from reading the Dinit sources and must be traced the same way once a
service that runs a program exists.

Verification: `tests/tminit/run.sh` boots the ISO, waits for Dinit, runs
`dinitctl -s list` and `dinitctl -s status boot` from the NT side, and passes
only if `boot` is listed as started. The expected output from real Linux is in
`tests/tminit/expected-list.txt`.

First real Linux service (2026-11-12): with `TM_BUSYBOX_BINARY` set, the
image carries busybox, `boot/tminit/with-busybox/busybox-install` (a
`scripted` service running `busybox --install /bin`) is seeded, and
`linux-base` waits for it. From then on a service can be a shell script.

Also needed: Linux process id 1 for Dinit. Dinit decides it is the system
init when `getpid()` returns 1. The Linux personality should give the first
Linux process pid 1 in its own pid view. Until then `--system` is passed.

### Stage 2: Dinit is the boot manager and starts the NT session (implemented)

`TM_INIT_MODE=DINIT`. Boot order:

```
kernel phase 1
  seed /etc/dinit.d, copy programs to /usr/sbin and /usr/bin
  start Dinit                                   first user process
  wait for "nt-session start" on /dev/tminit    at most 30 seconds
Dinit
  linux-base  (internal)
  nt-session  (process: /usr/sbin/tm-ntsession -r 3)
      open /dev/tminit, write "nt-session start"
kernel phase 1
  start smss.exe exactly as without Dinit       same code, same thread
      -> csrss, wininit (services.exe, lsass), winlogon
tm-ntsession
  reads "nt-session running", writes a newline to descriptor 3 (ready)
  stays alive while smss.exe does; exits 1 if it ends
Dinit
  nt-session STARTED, then boot STARTED
```

Pieces:

- **`/dev/tminit`** (`TMFS_DEV_TMINIT`, handlers in `ntoskrnl/tmabi/tmabi_init.c`),
  mode 0600. Not a Linux interface: it exists only on TimeOS.
  - `write("nt-session start\n")`: ask for the NT session. Succeeds without
    effect if it was already requested or is running. Any other text:
    `-EINVAL`.
  - `read()`: one line, `nt-session idle`, `nt-session requested`,
    `nt-session running` or `nt-session exited`. The file position is ignored.
- **`tm-ntsession`** (`boot/tminit/tm-ntsession.c`): a static Linux program
  without libc (six system calls: `open`, `write`, `read`, `lseek`,
  `nanosleep`, `exit_group`). It is TimeOS code, not part of Dinit.
- **Service files by mode:** `boot/tminit/dinit.d/` holds the services common
  to all modes (`boot`, `linux-base`); `boot/tminit/mode-dinit/nt-session` is
  the `process` service above and `boot/tminit/mode-companion/nt-session` the
  `internal` marker used by COMPANION and NT.

**The fallback.** If Dinit cannot be started, or does not ask within 30
seconds, the kernel logs it and starts `smss.exe` itself. A broken Dinit,
service file or helper costs 30 seconds, not the boot. This was seen working
on the first test boot, when `/usr/sbin` was missing and the helper could not
be executed.

**What Dinit controls and what it does not.** Dinit decides *when* the NT
session starts (after any service `nt-session` depends on) and reports its
state. It cannot stop or restart it: `smss.exe` is a critical NT process and
its exit is a bugcheck, as before. `restart = false` is set for that reason.

**Why not `execve` of `smss.exe` from a Linux process** (the earlier proposal
here): it needs a personality switch inside `execve`, the NT volume in the
Linux view, and an `smss.exe` that accepts a parent. None of that is needed to
give Dinit the ordering. The helper keeps `smss.exe` and its start code
untouched. `execve` of PE images is still wanted later (stage 3 helper,
mixed scripts) and stays on the list, but nothing in the boot depends on it.

Verification: `tests/tminit/run.sh` detects the mode from the log. In DINIT
mode it passes only if Dinit was created before `smss.exe`, the kernel logged
`Dinit asked for the NT session` (not the fallback line), `dinitctl list`
shows `nt-session (pid: N)` as started and `boot` as started.

Not done in this stage:

- Linux process id 1 for Dinit (see stage 1); `--system` is still passed.
- `dinitctl shutdown` and the `shutdown` program: need `kill` to another
  process and `reboot`.
- `dinitctl stop nt-session` kills only the helper (once `kill` works). It
  must not be offered as a way to stop NT; make the service unstoppable or
  map stop to an NT shutdown request when shutdown is designed.

### Stage 3: NT services as Dinit services (needs stage 2)

**What NT starts today** (from `boot/bootdata/hivesys.inf`, the system hive
of the boot image; read 2026-11-12):

| Start value | Who starts it | Entries |
|-------------|---------------|---------|
| 0, boot drivers | FreeLoader loads, kernel starts | `acpi`, `pci`, `Disk`, `partmgr`, `MountMgr`, `fltmgr`, `storport`, `storahci`, `stornvme`, `LSI_SAS`, `RamDisk`, `Mup`, `Ndis`, `swenum`, USB (`usbxhci`, `usbhub`, `usbccgp`, `usbstor`), SD (`sdbus`, `sdhc`, `sdport`, `sffdisk`, `sffp_sd`) |
| 1, system drivers | kernel, `IoInitSystem` | `ConDrv`, `Fs_Rec`, `Ntfs`, `Null`, `Nwifi` |
| 2, auto-start services | `services.exe` | `Rpcss`, `DcomLaunch`, `EventLog`, `SamSs` (in `lsass.exe`), `Schedule`, `Seclogon`, `Spooler`, `Themes`, `W32Time`, `WlanSvc`, `lanmanserver`, `lanmanworkstation`, `winmgmt`, `wuauserv` |
| 3, on demand | `services.exe` when asked | `PlugPlay`, `AudioSrv`, `BFE`, `BITS`, `MSIServer`, `tcpsvcs`, `telnetd`; drivers `fastfat`, `ExFat`, `hidusb`, `kbdhid`, `mouhid` |

The 14 auto-start services are what stage 3 would turn into `nt-svc@<name>`
Dinit services. Six of them declare `DependOnService = RPCSS`, which becomes
`depends-on = nt-svc@Rpcss`. Most run inside shared `svchost.exe` processes,
which is one more reason they can only be started through the Service
Control Manager. Drivers (start values 0, 1 and driver entries of 3) stay
with the kernel.

A small native helper, `tm-ntsvc` (PE, talks to the Service Control Manager
with the normal `OpenSCManager`, `StartService`, `ControlService`,
`QueryServiceStatus` calls):

```
tm-ntsvc start <name>    start and wait until SERVICE_RUNNING
tm-ntsvc stop <name>     stop and wait until SERVICE_STOPPED
tm-ntsvc watch <name>    stay running while the service runs, exit when it stops
```

With that, an NT service is an ordinary Dinit service and needs no change to
Dinit itself:

```
# /etc/dinit.d/nt-svc@Dhcp
type = process
command = /System/NT/System32/tm-ntsvc.exe watch $1
stop-command = /System/NT/System32/tm-ntsvc.exe stop $1
depends-on = nt-scm
```

Dinit can only run that command if a Linux process can start a PE program.
Two ways, to be decided when stage 3 is approved:

1. `execve` of a PE image from a Linux process (personality switch), with the
   NT volume visible in the Linux view. General, and more kernel work.
2. Extend `/dev/tminit` the way stage 2 did: `write("nt-service start
   <name>")`, state by `read`, with a small NT-side agent that performs the
   Service Control Manager calls. Less kernel work, but a second private
   protocol to maintain.

`tm-ntsvc watch` starts the service, then blocks. Dinit sees a process, can
restart it, order it against Linux services, and report it in
`dinitctl list`.

To keep one owner per service, the Service Control Manager must stop
auto-starting services on its own. Proposed: a registry value read by
`services.exe` (`ScmAutoStartServices` is skipped when Dinit is the owner),
and a generator that writes one `nt-svc@<name>` file per auto-start service
from the registry, including `depends-on` lines from `DependOnService` and
`DependOnGroup`. Boot-start and system-start **drivers** stay with the kernel
and the SCM. Dinit does not load drivers.

Changes to Dinit itself are expected to be small and are kept as patches on
top of the pinned upstream version, not as a fork:

- nothing for stages 0 to 2 (stage 2 was done with a helper beside Dinit,
  `tm-ntsession`, and an unmodified Dinit);
- stage 3, optional: a `nt-service` service type that calls the helper
  internally, if the three-line service files above turn out to be too clumsy.

### Stage 3 as built (2026-11-29)

- `tm-ntsvc.exe` (`base/applications/cmdutils/tm-ntsvc/`): `start`, `stop`,
  `watch`, `status`, plus `list` (one line per service and driver, tab
  separated: kind, name, state, start type, display name) and `list-auto`
  (the auto-start services). Its output is binary (no CR) so Linux tools can
  read it.
- `/etc/dinit.d/nt-svc` is a Dinit template: `nt-svc@EventLog` runs
  `/System/NT/system32/tm-ntsvc.exe watch EventLog` (with `$1`), stop
  command `tm-ntsvc.exe stop`, depends on `nt-session`. `/System/NT` links
  to the system root's `Windows` folder.
- `nt-services` (scripted, `/usr/sbin/tm-nt-services`) asks `tm-ntsvc
  list-auto` (retrying until the SCM answers) and starts one
  `nt-svc@NAME` per auto-start service with `dinitctl start --no-wait`.
  It waits for `linux-base` (the script needs `/bin/sh` from
  `busybox-install`), and the `boot` service waits for it, so `dinitctl
  list` shows every NT service next to the Linux ones.
- `tmctl services` (`/usr/bin/tmctl`) prints Dinit's services with tags:
  `[Linux]` for Linux services, `[NT]` for `nt-svc@` ones; `--all` adds
  every service and driver the SCM knows (`[NT-scm]`, `[NT-driver]`) and
  `--tsv` gives tab-separated output for programs. `tmctl start|stop|status`
  pass through to `dinitctl`.
- Task Manager has a fourth tab, "Services" (`taskmgr /services` opens it):
  name, type tag and state from `tmctl services --all --tsv`, with Refresh,
  Start and Stop buttons that call `tmctl`. It runs `tmctl` with the
  staged busybox sh through a pipe.
- Not done: the SCM still auto-starts its services itself; Dinit watches
  them (one owner is the next step: `ScmAutoStartServices` skipped when
  Dinit owns NT services). `depends-on` lines from `DependOnService` are not
  generated yet.

### Boot messages instead of the boot animation (2026-11-29)

The boot menu has a second entry, "TimeOS (boot messages, no animation)"
(BCD `DisableBootDisplay`, the kernel option `NOGUIBOOT`; the same for
FreeLoader's `bootcd.ini`). With it the kernel shows console 1 as a Linux
text console from the moment the display is found and copies what Dinit
writes to the console (`[  OK  ] service`, `[STOPPD] service`) onto it,
like a Linux system booting without a splash screen. When the `boot-text-off`
service runs (it waits for `linux-base` and `nt-services`), or after 180 seconds, the screen
goes to the NT desktop. Test: `tests/alpine/boot-text.sh`.

## 4. Build

| Piece | Where |
|-------|-------|
| Dinit sources (feed, pinned to `v0.23.0`) | `submodules/dinit` |
| Dinit build configuration | `boot/tminit/mconfig.TimeOS` |
| Build script (host `g++`, static, sources copied out of tree first; also builds `tm-ntsession` with host `gcc`) | `boot/tminit/build-dinit.sh` |
| NT session helper | `boot/tminit/tm-ntsession.c` |
| CMake target `tm_dinit`, staging into the image | `boot/tminit/CMakeLists.txt` |
| Service descriptions | `boot/tminit/dinit.d/` (all modes), `boot/tminit/mode-dinit/`, `boot/tminit/mode-companion/`, `boot/tminit/with-busybox/` (only with `TM_BUSYBOX_BINARY`; a file there replaces one of the same name) |
| Kernel start code | `ntoskrnl/tmabi/tmabi_init.c` |
| Options | `ENABLE_TM_DINIT`, `TM_INIT_MODE` (`NT`, `COMPANION`, `DINIT`) in `sdk/cmake/rosconfig.def` (menu "Compatibility layers") and `sdk/cmake/config.cmake`; `TM_DINIT_PREBUILT_DIR` for non-Linux hosts; `TM_BUSYBOX_BINARY` (path of a static busybox to ship, empty by default) |

Dinit is linked statically against the host's glibc and libstdc++ because the
personality has no dynamic loader yet (L3). Static glibc is LGPL: shipping the
binary means the Dinit objects or sources must stay available for relinking.
They are (Apache-2.0, in the tree). A musl toolchain would avoid the question
and give a smaller binary; switch when one is part of the build environment.

Features turned off in `mconfig.TimeOS` until the kernel has them: cgroups,
capabilities, ioprio, OOM score adjustment, utmpx, initgroups.

In the image the programs are staged under `\SystemRoot\TimeOS\linux\`. The
final home is `/Software/Dinit/<version>-linux-x64/Files/usr/...`, which is
what `BINDIR=/usr/bin` and `SBINDIR=/usr/sbin` in the configuration are for.

## 5. Owner decisions (2026-11-12)

1. **Sources:** Dinit is a feed, like Mesa: `src-git dinit ...;v0.23.0` in
   `feeds.conf.default`, checked out to `submodules/dinit` by
   `scripts/feeds update dinit` (`configure.sh` does it when the option is
   on). The sources are not modified; the TimeOS build configuration is
   `boot/tminit/mconfig.TimeOS`.
2. **NT services:** the Service Control Manager stays and Dinit drives it
   (stage 3 as written above).
3. **fork:** `docs/design/linux-fork.md` approved; step 1 is done.

4. **Dinit as the boot manager** (2026-11-12): asked for by the owner.
   Done as stage 2 above (`TM_INIT_MODE=DINIT`).

Still open:

- musl or glibc for the shipped Dinit.
- Programs in the Linux root: copy at boot was implemented because it was the
  recommendation in section 6 and nothing could run without one of the two.
  Say so if the read-only view is wanted first instead.
- The default of `TM_INIT_MODE` is still `COMPANION`. `DINIT` passed the same
  tests; switching the default is a one-line change in `sdk/cmake/config.cmake`
  and `sdk/cmake/rosconfig.def`.
- Stage 3: approve or change the plan, and pick how a Linux process starts a
  PE helper. (Decided 2026-11-29: a Linux process runs the `.exe`.)

## 6. A read-only Linux `/usr`: where it matters (owner question, 2026-11-12)

The plan is to show the Linux programs shipped with the system as a read-only
`/usr` (and `/bin`, `/sbin`, `/lib` pointing into it). That matches AGENTS.md
(sealed system, software folders are immutable, `/usr` comes from `-linux`
software). What it means in practice:

**No problem**

- Running programs, Dinit, shells, compilers: they only read `/usr`.
- Configuration and state: they live in `/etc`, `/var`, `/run`, `/tmp`,
  `/home`, which are separate writable places in the layout.
- Mainstream precedent: Fedora Silverblue, openSUSE MicroOS, NixOS, Android
  and ChromeOS all run a read-only `/usr`.

**Needs something extra, at a known point on the ladder**

| When | What wants to write | Answer |
|------|---------------------|--------|
| L4 (compiler) | `make install`, `pip install` into `/usr/local` | Make `/usr/local` a writable place of its own, or install to `/opt` or the home folder |
| L6, L7 (Alpine, Debian, Arch root; `apk`, `apt`, `pacman`) | The package manager rewrites `/usr`, `/lib`, `/etc` and its database under `/var/lib` | A distribution root must be writable as a whole. It is a separate tree (a jail root on a real file system), not the system `/usr`. The read-only system view and a writable distro root are two different roots |
| L6+ | `ldconfig` writes `/etc/ld.so.cache`; `/usr/lib/locale`, font and icon caches, `*.pyc` next to Python modules | `/etc` is writable so the linker cache is fine. The others fall back or are skipped when the directory is read-only; some tools print warnings |
| L8 (Flatpak, containers) | Nothing in `/usr`; they bring their own roots and need writable `/var` | No conflict |
| Updates | Replacing a system program | By design this is a new software folder plus an atomic link switch, never a write into the running `/usr` |

**Real risks**

- Programs that test `access("/usr/...", W_OK)` or open with `O_RDWR` must get
  `-EROFS` (30), not `-EACCES`: installers and package managers tell "read-only
  system" from "no permission" by that code. The view has to return it for
  every write-type call (open for write, unlink, rename, mkdir, chmod, utimes).
- `/etc` must not be read-only too. Much more software writes there.
- Until a real file system exists, "read-only view" and "copy at boot" behave
  the same to programs. The difference is memory (a copy holds every program
  in RAM twice) and work (the view is new code in the path lookup; the copy
  is a loop at boot that is thrown away later).

**Recommendation:** read-only view for the system `/usr`, with `/usr/local`
writable, and keep in mind that distribution roots (L6) are a different,
writable root. If the goal is only to see Dinit start a real service soon,
copy-at-boot of the few staged programs gets there faster and costs nothing
later, because programs cannot tell the difference.
