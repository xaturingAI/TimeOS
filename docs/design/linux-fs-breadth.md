# Design: filesystem breadth for Linux packages (roadmap step 4)

Status: sections 2 and 3 **implemented** 2026-11-14. Sections 4 to 6 are a
**proposal for the owner** (AGENTS.md section 5: no big implementation before
approval; the mount table touches per-process namespaces and Layout E).

## 1. Why

Package managers, their install scripts and the programs they install expect
more of the filesystem than open/read/write: `apk` and `dpkg` take a lock file
with `fcntl`/`flock` before touching their database; sqlite (inside many
packages) needs POSIX record locks; `df`, installers and glibc's
`statvfs` call `statfs`; `mount`, `findmnt`, systemd, Flatpak and every
container tool read `/proc/self/mountinfo` and call `mount`; `tar`, `cp -a`,
`rsync` and `apk` copy extended attributes; desktop programs, `systemd` and
build tools watch files with `inotify`.

| Piece | State |
|---|---|
| File locks: `flock`, `fcntl` POSIX and OFD locks | **done** (section 2) |
| `statfs`, `fstatfs` | **done**, rewritten (section 3) |
| Mount table, `mount`, `umount2`, `/proc/self/mountinfo` | information step **done** (`/proc/*/mountinfo`, `mounts`); `mount`/`umount2` proposal (section 4) |
| Extended attributes | **done** 2026-11-14 (section 5) |
| `inotify` | **done** 2026-11-14 (section 6) |

## 2. File locks (implemented)

Code: `ntoskrnl/tmabi/tmabi_linux_lock.c`. Test: `tests/linux-abi/l11_locks.c`
(46 checks, same binary on Linux 7.3 is the reference).

Three kinds, one lock table (global list, one fast mutex, lazily created):

| Kind | Owner | Range | Conflicts with | Released by |
|---|---|---|---|---|
| `flock` | the open file (TMFS_FILE): shared by `dup` and `fork` | whole file | other `flock` locks only | `LOCK_UN`, last close of the open file |
| POSIX (`F_SETLK`...) | the process's descriptor table (threads share it; a forked child has its own) | byte range | POSIX and OFD locks | `F_UNLCK`, **closing any descriptor of that file in the process**, exit |
| OFD (`F_OFD_SETLK`...) | the open file | byte range | POSIX and OFD locks | `F_UNLCK`, last close of the open file |

- Ranges: `l_whence` `SEEK_SET`/`CUR`/`END`, negative `l_len` locks before
  `l_start`, `l_len` 0 to the end of the file and beyond. An owner's locks are
  split when part of a range is unlocked or changes type, and adjacent locks of
  the same type are merged (so `F_GETLK` reports what Linux reports).
- `F_GETLK` returns the first conflicting lock with its type, range and pid
  (`-1` for an OFD lock), or `F_UNLCK`.
- Waiting (`F_SETLKW`, `F_OFD_SETLKW`, `flock` without `LOCK_NB`): an
  alertable user-mode wait; a signal ends it with `-EINTR`. Any unlock on the
  inode wakes its waiters, who check again.
- Deadlock: `F_SETLKW` between POSIX owners follows "who waits for whom" up to
  10 steps, as Linux does, and fails with `-EDEADLK` on a cycle.
- `flock` conversions are not atomic (the old lock is dropped first), as on
  Linux.
- TMFS calls two hooks the module installs when the first lock is taken: one
  when a descriptor slot is released (`close`, `dup2` over it, close-on-exec,
  exit) for POSIX locks, one at the last close of an open file for `flock` and
  OFD locks. Without any lock the hooks are not installed.
- Errors as Linux: `-EAGAIN` (conflict, non-blocking), `-EBADF` (write lock on
  a read-only descriptor or read lock on a write-only one), `-EINVAL` (bad
  type, whence, negative start, `F_GETLK` with `F_UNLCK`, OFD lock with
  `l_pid` not 0), `-EFAULT`, `-ENOLCK` (out of memory).

Not done: leases (`F_SETLEASE`, `F_GETLEASE`) and `F_NOTIFY` (stay `-EINVAL`),
mandatory locking (removed from Linux too), `-ERESTARTSYS` (a signal handler
with `SA_RESTART` gets `-EINTR` instead of a restarted call), lock state in
`/proc/locks`.

## 3. statfs and fstatfs (implemented)

The old handlers wrote 32-bit values into `struct statfs`, whose fields are
8 bytes on x86-64 (so `f_bsize` landed in the top of `f_type`), ignored the
path (a missing path succeeded), and returned invented sizes. Now
(`tmabi_linux_fs.c`, checks in `l10_memfd.c`):

- Layout from UAPI `asm-generic/statfs.h` (15 longs, 120 bytes).
- `statfs` looks the path up (following links): `-ENOENT`, `-EFAULT` as Linux.
- Type: `TMPFS_MAGIC` for the in-memory root (it is TimeOS's tmpfs),
  `PROC_SUPER_MAGIC` under `/proc`, `SYSFS_MAGIC` under `/sys`; for
  descriptors also `PIPEFS_MAGIC`, `SOCKFS_MAGIC`, `DEVPTS_SUPER_MAGIC`
  (terminals), `ANON_INODE_FS_MAGIC` (epoll, eventfd, timerfd, signalfd).
- Sizes for tmpfs as Linux's tmpfs default: half of RAM in 4 KiB blocks, free
  = available memory capped at that, inodes the same count. Other types report
  0 blocks, as Linux does for proc and pipefs.
- `f_flags` is `ST_VALID` only: mount flags come with the mount table.

## 4. Mount table (approved 2026-11-14; steps 1, 2, 5 and tmpfs/proc instances implemented)

Implemented: `ntoskrnl/tmfs/tmfs_mount.c` (native `TmNs` namespace object),
`ntoskrnl/tmfs/tmfs_path.c` (crossing mounts, `..` through mounts, the
caller's root), `ntoskrnl/tmabi/tmabi_linux_mount.c` (`mount`, `umount2`,
`chroot`, `pivot_root`, `unshare(CLONE_NEWNS)`). Test `tests/linux-abi/l18_mount.c`.
Differences from this proposal, chosen to fit TMFS's single tree:

- A bind mount is keyed by the mount point *dentry*: it applies wherever that
  directory is reachable, also through another bind (Linux keys it by
  (mount, dentry)). Lookups return the mount they ended in, and the cwd keeps
  it, so `getcwd`, `umount2`, `MS_MOVE` and mount listings use the path the
  caller used.
- tmpfs instances are detached directories in the same TMFS superblock (no
  second superblock yet); `size=`/`nr_inodes=` are accepted but not enforced
  (logged). `proc`, `sysfs`, `devtmpfs`, `devpts` instances are binds of the
  existing trees (one PID namespace, so they show the same content).
- No propagation between namespaces: the propagation type is recorded and
  shown in mountinfo only. `MS_RDONLY`, `MS_NOEXEC`, `MS_NOSYMFOLLOW` (new
  mounts and remounts) are refused with `-EINVAL` rather than faked; a bind
  ignores them as Linux does. `st_dev` is still one device for everything.
- `pivot_root` is refused in the initial namespace.


### 4.1 Model

A **mount namespace** object holds a tree of mounts. Each mount: id, parent
id, mount point (a dentry in the parent mount), root (a dentry of the mounted
filesystem), filesystem type, source string, flags (`ro`, `nosuid`, `nodev`,
`noexec`, `relatime`/`noatime`), propagation (private first; shared/slave
later for containers).

Proposed as a **native TimeOS object** (`TmNs`, AGENTS.md pillar 2), not
something inside the Linux personality: the Linux `mount` calls are one way
to change it, and the Layout E personality views (section 6 of
`filesystem-layout.md`) are built as an initial mount tree of the same kind
(binds of `/Software/<Name>/Current-linux-x64/Files/usr` and the like onto
`/usr`, `/Settings` onto `/etc`, `/Users` onto `/home`). The Windows view
could use it later for its synthesized `C:`.

Path lookup (`TmfsLookupPathAnsi`) crosses a mount when it enters a dentry
that is a mount point in the caller's namespace (a per-dentry "mounted on"
count keeps the common path fast), and `..` at a mount root goes to the mount
point. `st_dev` becomes per mount (today one device for everything).

### 4.2 Filesystem types, in order

1. **The existing tree as mounts** (read-only information first): `/` tmpfs,
   `/proc` proc, `/dev` devtmpfs, `/dev/pts` devpts, `/dev/shm` tmpfs, `/sys`
   sysfs if present. `/proc/self/mounts`, `/proc/self/mountinfo` and the
   `/proc/mounts` link list them; `statfs` takes `f_flags` from them.
2. **Bind mounts** (`MS_BIND`, `MS_REC`): another subtree at a mount point.
   No new filesystem code; needed by bubblewrap, chroot set-ups, `apk` in a
   rootfs.
3. **tmpfs instances** (`mount -t tmpfs`): a new TMFS superblock each, with
   `size=`, `nr_inodes=`, `mode=`. Needs TMFS to support more than one
   superblock (today one global superblock).
4. **proc instances**, `MS_RDONLY`, `MS_REMOUNT`, `MS_NOSUID`/`NODEV`/
   `NOEXEC` enforced (`-EROFS`, `-EACCES`/`-EPERM`).
5. **Namespaces**: `unshare(CLONE_NEWNS)`, `clone(CLONE_NEWNS)` copy the
   tree; `pivot_root` (155), `chroot` (161). Part of ladder L8 with user
   namespaces and jails.
6. **overlay**: upper/lower/work, whiteouts, copy-up. Also the writable layer
   over the sealed system (Layout E section 4). The largest piece.

System calls: `mount` (165), `umount2` (166, `MNT_DETACH`, `MNT_FORCE`
refused). The new mount API (`fsopen`, `fsmount`, `move_mount`, `open_tree`,
`fsconfig`, `mount_setattr`, 428-442) stays `-ENOSYS` first: util-linux
falls back to `mount(2)` on `-ENOSYS`.

Who may mount: today everything is uid 0. With the security model (AGENTS.md
section 7) mounting needs the jail-scoped "root" capability; inside a jail
only that jail's namespace changes.

### 4.3 Tests

`l12_mount.c` (needs root on the reference machine, or run in `unshare -rm`
on Linux): mountinfo format field by field, bind mount visible at the new
place and gone after `umount2`, `MS_RDONLY` gives `-EROFS`, tmpfs `size=`
limit gives `-ENOSPC`, namespaces separate after `unshare(CLONE_NEWNS)`,
escape tests (`..` at a mount root, symlinks across mounts).

## 5. Extended attributes (implemented 2026-11-14)

`setxattr`, `getxattr`, `listxattr`, `removexattr` and the `l`/`f` forms
(188-199) on TMFS inodes: a small list per inode; namespaces `user.`,
`trusted.`, `security.` (`system.posix_acl_*` gives `-EOPNOTSUPP` until ACLs
exist); `XATTR_CREATE`/`XATTR_REPLACE`; tmpfs limits (value up to 64 KiB);
`-ENODATA`, `-ERANGE` as Linux. Today these calls are `-ENOSYS`; programs
treat that like `-EOPNOTSUPP` and go on.

Question for the owner: Layout E pillar 6 wants queryable, indexed metadata
(Haiku BFS). Proposed: plain per-inode attributes now, stored so that an
index can be added later (names interned per superblock); no index yet.

Implemented as proposed, without the index: `ntoskrnl/tmfs/tmfs_xattr.c`
keeps a list per inode (name and value in one allocation, 1 MiB per inode);
`ntoskrnl/tmabi/tmabi_linux_xattr.c` has the twelve calls with Linux's
checks in Linux's order (flags, name, size, value, then the path). Test
`tests/linux-abi/l15_gaps.c`.

## 6. inotify (implemented 2026-11-14)

`inotify_init1` (294), `inotify_add_watch` (254), `inotify_rm_watch` (255): a
special file (like eventfd) holding watches on inodes; TMFS operations
(create, unlink, rename, write, truncate, attribute change, open, close)
report events to watches on the inode and its parent directory; `read`
returns `struct inotify_event` records; poll/epoll readiness; `IN_Q_OVERFLOW`
when the queue (16384 events) is full; `/proc/sys/fs/inotify/*` limits.
Needs event hooks in TMFS, similar to the lock hooks.

Implemented in `ntoskrnl/tmabi/tmabi_linux_inotify.c`. The events are
reported by the Linux calls themselves (`open`, `*at`, `write`, `read`,
`truncate`, `chmod`/`chown`/`utimensat`, xattrs, `link`), not from inside
TMFS: the kernel's own `/proc` refreshes would otherwise produce events
nobody asked for. The close events come from a new TMFS hook
(`TmfsNotifyCloseHook`, called at an open file's last reference). One lock
for all instances; a counter makes every report a no-op while nobody
watches. A watch holds a reference on its inode. Identical consecutive
events are merged and the queue ends with one `IN_Q_OVERFLOW`, as Linux
does. Differences: `IN_DELETE_SELF` is sent at the unlink that drops the
last link even if the file is still open (Linux waits for the last close);
no `IN_ACCESS` from `pread` or `getdents`; `IN_EXCL_UNLINK` accepted but not
applied; no `/proc/sys/fs/inotify`.

## 7. Order proposed

1. (done) locks, `statfs`.
2. Mount table step 1 (information only) and `/proc/self/mountinfo`: cheap,
   many programs read it.
3. Extended attributes (small, independent).
4. Bind mounts, then tmpfs instances (needs several TMFS superblocks).
5. `inotify`.
6. Namespaces with the jail work (L8), then overlay with Layout E.
