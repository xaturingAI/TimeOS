# Design: NT drives in the Linux tree

Status: implemented (`ntoskrnl/tmfs/tmfs_host.c`), test `tests/hostfs/run.sh`.
Owner decision (2026-11-20): drives appear the Layout E way,
`/Devices/Storage/<label>` (AGENTS.md section 6), with `/mnt/<letter>` links
for familiarity; and `cmd` opened by hand starts the TimeOS terminal with the
user's login shell in the folder it was opened in.

## What a Linux program sees

- `/Devices/Storage/<label>` for every drive letter with a file system: the
  volume label, or `Drive-X` without one; a second drive with the same label
  gets `-X` added. Found at boot and again (at most every 10 s) when a name
  is missing in `/mnt` or `/Devices/Storage`, so drives that come later show.
- `/mnt/<letter>`: a symbolic link to it, made at every boot and not saved
  by the persistent store.
- Modes as vfat shows a drive: 0755, read-only files 0555; owner root.
  `statfs` gives the drive's file system (msdos, ntfs, exfat, iso9660, udf).

## How it works

TMFS entries of a drive are marked `Host`; the drive root holds its NT path
(`\??\X:`). An entry's NT path is made from the names up to the root, so a
renamed folder needs no fix-ups.

- **Lookup** of a name in a drive folder asks the drive every time: the full
  path for existence (`ZwQueryFullAttributesFile`), then the folder for the
  name's real case (checked, since a file system may ignore the name filter:
  ReactOS fastfat returned the first entry). The entry gets the real case,
  so `/mnt/c/WINDOWS` and `/mnt/c/Windows` are one entry. A name that is gone
  is dropped from the cache.
- **Opening a folder** lists the drive again: new names are added, gone ones
  dropped (this is how `ls` sees changes made from Windows).
- **File data** is read into memory by the first open, written back when a
  writer's last reference closes and on `fsync`, and dropped when nobody has
  the file open. Everything that works on TMFS files (exec, mmap, sendfile,
  splice) works on drive files. Loads and write-backs are serialized.
- **Create, mkdir, unlink, rmdir, rename** happen on the drive first, then in
  the cache. Rename between a drive and the rest of the tree, or two drives:
  `-EXDEV` (`mv` copies then). `rmdir` asks the drive whether the folder is
  empty.
- **utimensat** sets the drive's times.
- **Refused**, because FAT and NTFS without reparse handling cannot hold
  them: symbolic links, hard links, FIFOs, sockets, device nodes (`-EPERM`),
  chmod and chown (`-EPERM`, like vfat), extended attributes
  (`-EOPNOTSUPP`), `RENAME_EXCHANGE` (`-EINVAL`).

## Limits

- Files above 256 MB: `-EFBIG` (the whole file is read at open). Reading and
  writing in place, without loading, is the next step; it also lifts the
  memory cost of large files.
- No locking against Windows programs: a file changed from Windows while a
  Linux program has it open is overwritten by the write-back.
- Names Windows cannot hold (`\ : * ? " < > |`, control characters) give
  `-EINVAL` on create and are never found.
- NTFS symbolic links and junctions are shown as what they point to (the
  reparse point is followed by NT).

## The terminal

`cmd.exe` with no arguments, input and output on a console, runs
`tmterm.exe` (same console, same folder) and exits with its code; anything
else is the classic cmd, and `cmd /k` opens the classic prompt by hand.
tmterm turns its current folder `X:\a\b` into `/mnt/x/a/b`, `cd`s there (or
to `$HOME`) and `exec`s the login shell from `/etc/passwd` with `-l`. If
tmterm cannot start a terminal it exits with 1000 and cmd goes on as the
classic prompt.

## Verification

`tests/hostfs/run.sh`: one boot with a FAT32 disk labelled TMDATA. 23 checks
from Linux (folder and link, reading a file made on the host, case-
insensitive lookup, names with spaces, statfs type, write, append, mkdir,
rename, non-empty rmdir refused, unlink, a 1 MB file compared, move out of
the drive, symlink and chmod refused, touch -d, rm -r); then, on the host
with mtools, the files Linux wrote and deleted. The same boot runs tmterm's
default shell in the launcher's folder: it must be bash 5 and print
`/mnt/<letter>`.
