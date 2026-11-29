# KDE Plasma at boot, with the NT desktop as a login choice

Status: proposal (2026-11-29), for owner approval. Sections 3 (file-backed
persistent root) and 4 (cgroups) are kernel work; AGENTS.md asks for owner
approval before cgroups are written.

## 1. Goal (owner decisions, 2026-11-29)

- At boot, SDDM (KDE's login manager) is on the screen. Its session list
  offers **Plasma (Wayland)** and **TimeOS NT desktop**. Only the chosen one
  runs, to save memory. Until the choice works, KDE first at boot.
- KDE is installed to disk once with apk (the persistent Linux root), not
  shipped in the boot image.
- SDDM is the login manager, so elogind (logind) is needed.

## 2. Where we are (2026-11-29)

Working in QEMU, as root, from a test script (`tests/alpine/kde.sh`, 16/16):
Mesa llvmpipe through GBM on `/dev/dri/card0` (kmscube, Weston's GL
renderer), DRM PRIME/dma-buf, KWin 6 compositing on the DRM device with an
EGL client and a terminal window, seatd, udev, D-Bus system bus, Dinit
supervising Linux and NT services. The NT desktop is already a Dinit service
(`nt-session`, `boot/tminit/tm-ntsession.c`): the kernel starts the NT
session manager when it is asked through `/dev/tminit`.

Missing for the goal, largest first: a root that can hold 2 GB of packages
without keeping them in memory (3), logind and the cgroups it needs (4, 5),
Plasma's own programs (6), SDDM with the two sessions and the boot target (7).

## 3. Persistent root step 2: file data paged from disk (kernel)

Today (`linux-persistent-root.md` step 1) the saved root is read entirely
into memory at boot: file data in kernel buffers, `mmap` through
pagefile-backed sections, and the live image has no page file. Plasma, Qt
and Mesa are about 1.5 to 2 GB installed; that does not fit, and most of it
is never read in a session.

Proposal: a regular file loaded from the store is **backed by its blob
file** on the store's disk instead of a memory copy.

- At boot only the index is read. Each regular file's inode records its
  blob (store disk, blob id, size); no data is read.
- `read`: from the blob file through NT's cache manager (`ZwReadFile` on a
  handle kept per inode while open, or the cache's copy interface). Pages
  are cached and dropped by NT under memory pressure.
- `mmap`: a section created on the blob file (`MmCreateSection` with the
  file object, `SEC_COMMIT`, read-only), so shared libraries and programs
  are demand-paged from disk and their clean pages can be discarded, as
  Linux does from its page cache. Private writable mappings are
  copy-on-write on top, as for any NT file section.
- First write (or `O_TRUNC`, or a shared writable mapping): the file
  becomes a memory file as today (its blob is read once), is marked dirty,
  and the next save writes it to a **new** blob, as step 1 already does.
  Files that are never written stay disk-backed forever.
- `apk add` writes new files: they are memory files until the next save,
  then the save turns them into disk-backed files (drop the memory copy
  once the blob is flushed), so installing 2 GB does not keep 2 GB in RAM.
- The store disk must stay mounted while the system runs; it is opened at
  boot and held open. FAT32 (works now) and NTFS. Plasma on FAT32 is fine
  for the store, since all Linux metadata is in the store's index.

Tests: `tests/persist/run.sh` (all existing checks), plus a new check that
memory use after loading a large saved root stays small, and that a program
and its libraries run from disk-backed files; then `apk add` of Plasma on the
persistent disk, reboot, Plasma's files still there and runnable.

### Page file

Disk-backed files cover programs and libraries; heaps, Qt/QML data and
llvmpipe's buffers are anonymous memory, which needs a page file (Linux:
swap) to leave RAM. On NT the session manager (`smss`) creates the page
file, but with KDE chosen at the login screen the NT session never starts.
So TimeOS creates the page file itself at boot (`NtCreatePagingFile` from
the kernel or a Dinit service) on the persistent disk, sized from
installed RAM, coordinated with the overcommit and OOM policy (AGENTS.md
section 9). Its own small design before code.

## 4. cgroups v2, the part logind needs (kernel)

elogind (Alpine's logind) tracks every login session as a cgroup and
programs find their session from `/proc/self/cgroup` (`sd_pid_get_session`,
used by KWin, SDDM, Plasma and polkit). Without a cgroup filesystem elogind
does not start.

Proposal: a cgroup v2 filesystem with **process grouping only, no resource
controllers** (controllers are a later step and map onto TimeOS jails, see
AGENTS.md section 7):

- `mount -t cgroup2 none /sys/fs/cgroup`; directories are groups, made with
  `mkdir`, removed with `rmdir` only when empty (`-EBUSY` otherwise).
- In each group: `cgroup.procs` and `cgroup.threads` (read: members; write
  a pid: move it), `cgroup.events` (`populated 0/1`, `frozen 0`; changes are
  seen with `poll` and inotify `IN_MODIFY`, which is how elogind learns a
  session ended), `cgroup.controllers` and `cgroup.subtree_control` (empty),
  `cgroup.type`, `cgroup.max.descendants`, `cgroup.max.depth`, `cgroup.stat`,
  `cgroup.kill` (write 1: SIGKILL every member, for "kill user processes").
- Every Linux process is in exactly one group (the root group at start);
  `fork`/`clone` put the child in the parent's group; `/proc/PID/cgroup` is
  `0::/path`; `clone3` `CLONE_INTO_CGROUP` later.
- Rules and errors from the kernel's cgroup v2 documentation
  (`Documentation/admin-guide/cgroup-v2.rst`, read for behaviour only) and
  checked against Linux 7.3 with a differential test (`l46_cgroup.c`), as for
  every other interface.
- Option `ENABLE_TM_LINUX_CGROUP` (menuconfig, default on).

The real list of what elogind uses comes from running Alpine's elogind under
`strace -f` in a Linux VM before writing code.

## 5. elogind

Alpine's elogind as a Dinit service after D-Bus. It needs, besides cgroups:
`/run/user/UID` tmpfs mounts, seats from udev (`/run/udev`, `ID_SEAT`), VT
handling (`VT_*`, already there), `PAM` with `pam_elogind` for logins, and
D-Bus activation. Test: `loginctl` lists seat0 and a session after a login on
a console.

## 6. Plasma under KWin

Run `plasmashell` (and `kded6`, `ksmserver`, `polkit-kde-agent`,
`xdg-desktop-portal-kde`) under KWin as root, before logind exists, to find
the missing system calls, `/proc` and `/sys` files early. This can start now,
in parallel with 3 and 4. Memory: the QEMU tests use 8 GB; real use needs a
measurement.

## 7. SDDM, the two sessions, and the boot target

- Dinit service `sddm` (after `elogind`, `dbus`, `udev-trigger`), on
  console 2 (`/dev/tty2`), started by the `boot` target.
- The boot target no longer waits for `nt-session` and `nt-services`: the
  NT session starts only when it is chosen.
- SDDM's session list: `/usr/share/wayland-sessions/plasma.desktop` (from
  Plasma) and `/usr/share/wayland-sessions/timeos-nt.desktop`, whose program
  starts the `nt-session` service with `dinitctl`, waits until it is
  running and switches to console 1 (the NT desktop). The SDDM greeter then
  ends.
- First version limit: once started, the NT desktop stays until reboot
  (ending an NT desktop session and freeing its memory is its own project).
  Going back to SDDM from the NT desktop: Ctrl+Alt+F2.
- Until SDDM works, the boot target starts Plasma for one user on console
  2 directly (owner's fallback: KDE first).

## 8. Order of work

1. Plasma under KWin as root (6): small changes, finds gaps early.
2. Persistent root step 2 (3): kernel, design above; then the page file.
3. cgroups (4), after owner approval of section 4, then elogind (5).
4. SDDM, the NT-desktop session entry, the boot target (7).

Each step has its own test in `tests/` and a STATUS entry; nothing is
committed before it boots and passes.
