# Design: a persistent Linux root (step 1: save and load TMFS)

Status: step 1 implemented (`ntoskrnl/tmfs/tmfs_store.c`), test
`tests/persist/run.sh`. Steps 2 to 4 are proposals.

## 1. Problem

The Linux root is TMFS, an in-memory tree built at every boot from the boot
image (TimeOS programs, `/etc` files, LinuxBase `.cpio` packages). Anything
installed or changed (`apk add`, `/etc/passwd`, a user's files) is gone at
the next boot. The image itself boots from a RAM disk, so the system volume
is not a place to keep anything either.

What exists to build on (checked 2026-11-20 in QEMU, see section 7):

- A FAT32 partition on an IDE disk is mounted by fastfat and is writable from
  the kernel (`\Device\HarddiskN\PartitionM\...`), and from cmd as `C:`.
- ext4 (Ext2Fsd) and btrfs (WinBtrfs) partitions were not mounted: no drive
  letter; btrfs logs `IOCTL_MOUNTDEV_QUERY_DEVICE_NAME returned c0000010` on
  AHCI. Not investigated further; FAT is enough for step 1.

## 2. Step 1: save the tree to files on any writable volume

TMFS stays the live filesystem (in memory). A store module saves it to a
folder and loads it at the next boot. It is filesystem-neutral: it needs only
files and folders, so FAT32 works, and so would NTFS, ext or btrfs once those
mount. All Linux metadata (modes, owners, times, symlinks, hard links,
FIFOs) is in the store's own index, never in the host filesystem's metadata.

### Choosing the disk

The store is used only if a partition has a top-level folder named
`TimeOS-Linux`. Creating that folder is the user's choice of disk (the same
idea as a live USB's persistence partition). Without it nothing is written
anywhere. The kernel looks at `\Device\Harddisk0..15\Partition1..15` and uses
the first match.

### Layout

```
TimeOS-Linux\
  index.a, index.b       the tree; two slots written in turn
  data\XX\<16 hex>       data of one regular file (XX = low byte of the id)
```

Index: a 64-byte header (magic `TMLXIDX1`, version 1, sequence number, next
blob id, entry count, body size, CRC32 of the body, CRC32 of the header),
then one entry per name in pre-order. An entry holds: parent entry index,
Linux `st_mode`, uid, gid, size, blob id, atime/mtime/ctime as Unix time,
hard-link target (index of the inode's first entry), name, and symlink
target. Fixed part 72 bytes, records padded to 8.

Not saved: `/proc`, `/sys`, `/dev`, `/run`, `/tmp`, `/Devices`, `/System`
(made at every boot); generated files (`DevType != 0`); memfds; device nodes;
extended attributes (step 2). Device nodes made by mknod are saved (with their
number); the ones TMFS makes in `/dev` are not.

### Crash safety

- Changed file data is always written to a **new** blob id; a blob is never
  overwritten.
- The index is the commit point. It goes to the slot the last save did not
  use, so a crash while writing it leaves the previous index intact. At load,
  the valid slot (magic, version, sizes, both CRCs) with the highest sequence
  wins.
- Blobs that the new index no longer names are deleted only after it is
  flushed. Blobs left by a crash (written, never named) are deleted at the
  first save after the next boot.

Each blob and index file is flushed (`ZwFlushBuffersFile`) before the next
step. FAT is not journaled, so a crash can still damage the FAT itself; the
store then loses at most what that damage hits, and a damaged index is
rejected by its CRC.

### When it saves

- Every 5 seconds, by a system thread, when something changed. A save walks
  the tree and builds the index in memory; it writes nothing if no file's
  data changed and the index is byte-identical to the last one.
- `sync`, `syncfs`, `fsync`, `fdatasync`: a full save (one consistent index),
  then return. `fsync` returns `-EIO` if the save fails. Without a store
  these stay no-ops, as on tmpfs.
- NT shutdown: the TMFS control device gets `IRP_MJ_SHUTDOWN`
  (`IoRegisterShutdownNotification`, called before the file systems shut
  down), saves once more and stops the store.

What changed is tracked by a per-inode `StoreDirty` flag, set by
`TmfsWriteFile` and `TmfsTruncateFile`. A file with a shared mapping
(`MAP_SHARED`) is rewritten at every save that writes anything, since stores
through the mapping are not seen. Metadata changes (rename, chmod, chown,
unlink, utimes) need no tracking: they change the index.

### Boot order

In `TmInitStartServiceManager`:

1. `TmfsStoreLoad()`: find the folder, read the best index, rebuild the
   tree. A saved name replaces whatever the boot made at that path
   (`/etc/passwd`, for example); directories are kept and get the saved
   attributes.
2. TimeOS's own programs (`/usr/sbin/dinit`, `/bin/busybox`, the musl
   loader) and the seeded `/etc/dinit.d` services are copied as before. They
   are marked as boot content (`StoreSkip`) and not saved, so they always
   match the kernel that boots. If the user changes one, it is saved and the
   saved copy wins from then on.
3. LinuxBase packages are unpacked only when no saved root was loaded. Once
   one exists it holds them, so a package the user removed stays removed.
4. `TmfsStoreStart()` starts the writer thread.

To start over from the image, delete `index.a` and `index.b` (or the whole
folder's contents).

## 3. Limits of step 1

- **Everything is still in memory.** The whole root is loaded at boot into
  non-paged pool and kept there. Fine for a base system plus some packages;
  not for hundreds of MB (Mesa, a desktop). Step 2 fixes this.
- **Each save writes the whole index** (about 100 bytes per name). An `fsync`
  per file in a loop of thousands is slow. A journal of index changes would
  fix it if it matters (measure apk first).
- **Deletions of files the kernel makes at boot** (`/etc/os-release`, for
  example) do not persist: they are made again before the store loads, and
  the store records only what exists.
- **A newer TimeOS image does not update the saved LinuxBase packages**: the
  saved root is the installed system. Updating it is the job of the package
  tool (Layout E, `docs/filesystem-layout.md` section 12).
- **No xattrs**, so `security.capability` on binaries is lost.
- Times are kept to the second (TMFS has no nanoseconds).

## 4. Step 2 (proposal): load file data on first open

Load only the index at boot; read a regular file's blob the first time it is
opened (`TmfsOpenFile` already has a refresh hook for `/proc`). Clean files
could later be dropped from memory under pressure and read again. This
removes the memory limit for packages that are installed but not used.

## 5. Step 3 (proposal): real Linux filesystems

Mount ext4 and btrfs partitions (fix why Ext2Fsd and WinBtrfs do not mount
here), and allow the store on them. Later, a native ext4 or btrfs root
instead of TMFS-plus-store, per `docs/filesystem-layout.md` section 8.

## 6. Step 4 (proposal): installed system

An installer that partitions a disk, puts TimeOS on it, and creates the
store folder, so the machine boots from disk instead of the RAM disk image.

## 7. Verification

- `tests/persist/run.sh`: three boots with the same FAT32 data disk.
  Boot 1 writes files of every kind (2.5 MB file across copy chunks, nested
  directories with modes, symlink, hard link, chown, utimensat, an empty
  file, an `/etc/passwd` edit, a `/tmp` file that must not survive), calls
  `sync`, then writes one more file without `sync` that the 5-second writer
  must save. Boot 2 checks all of it, then deletes, rewrites with `fsync`
  and renames. Boot 3 checks the changes. Every boot ends with an NT
  shutdown, which must log `TMFS store: saved at shutdown: 0x0`.
- Disk probe (2026-11-20): FAT32 on IDE mounted and written from cmd and
  verified on the host with mtools; ext4 on IDE and btrfs on AHCI not
  mounted.
