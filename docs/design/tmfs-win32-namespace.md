# Design: showing Layout E in Win32 (TimeOS Files, explorer, filebrowser)

**Status:** Phase A implemented in this change; Phase B proposed.
**Owner decision:** virtual "TimeOS" folder, no drive letters (2026-11-09).

## 1. Problem

`explorer.exe` and `filebrowser.exe` both enter the shell through
`SHCreateFromDesktop()` (`base/shell/filebrowser/filebrowser.c:38`). What they
can show is whatever shell32's desktop namespace exposes: drive letters from
`GetLogicalDrives`, control panel, recycle bin, network places.

TMFS had no Win32 presence at all: no device object, no `IoRegisterFileSystem`,
no mount point. The five places existed only for kernel code calling
`TmfsLookupPath` directly.

## 2. Decision: two phases

Reading Layout E and *integrating with shell32* are different amounts of work.
Phase A gets a working, native view quickly; Phase B integrates with the
existing shell.

### Phase A (implemented): TMFS control device + TimeOS Files

A small control device exposes read-only queries. A native Win32 application,
`tmfiles.exe` ("TimeOS Files"), renders the layout directly. No drive letter,
no shell extension, no full filesystem driver.

Kernel side, `ntoskrnl/tmfs/tmfs_device.c`:

- Creates `\Device\TmFs` and the symlink `\??\TmFs` (so user mode opens
  `\\.\TmFs`).
- Registered from `Phase1Initialization` after `IoInitSystem`, via
  `IoCreateDriver`. TMFS itself is initialized just before that, also in
  phase 1. (It used to run in `ExpInitSystemPhase0`, where its pool
  allocation failed and the boot stopped with bugcheck 0x31. A TMFS failure
  is now logged and the system boots without it.)
- Handles `IRP_MJ_CREATE`, `IRP_MJ_CLOSE`, `IRP_MJ_DEVICE_CONTROL` only.
  Every other IRP completes with `STATUS_INVALID_DEVICE_REQUEST` and is
  logged.

ABI, `sdk/include/reactos/drivers/tmfs_ioctl.h`, all `METHOD_BUFFERED`:

| IOCTL | Request | Result |
|-------|---------|--------|
| `IOCTL_TMFS_QUERY_VERSION` | `TMFS_VERSION_INFO` | IOCTL and layout version |
| `IOCTL_TMFS_QUERY_CHILDREN` | `TMFS_QUERY_CHILDREN` (path, start, max) | `TotalEntries`, `ReturnedEntries`, up to 64 `TMFS_ENTRY_INFO` |
| `IOCTL_TMFS_QUERY_ENTRY` | `TMFS_QUERY_ENTRY` (path) | one `TMFS_ENTRY_INFO` |
| `IOCTL_TMFS_READ_FILE` | `TMFS_READ_FILE` (path, offset, length) | up to 4 KiB of file data |

Paths are relative to the TMFS root, `/` separated, empty means root. Entry
types are directories, files, devices, symlinks, other. Names are capped at
256 wide characters and paths at 512, so the structures have a fixed size and
no pointer marshalling is needed.

User side, `base/applications/tmfiles/main.c`:

- Up button and a path bar (`/System`, `/Users`, ...).
- Left pane: the real root directory listing (the five places, plus the
  temporary Linux FHS directories until the Linux view is synthesized).
- Right pane: name, type, size, POSIX mode, inode. Sorted by name.
- Double-click a folder to enter it; Up returns to the parent.
- Read-only. No delete, rename, or copy until the write path is designed.
- If the device is missing it says so plainly instead of showing an empty
  tree.

### Phase B (proposed): full FSD and a shell folder

Needed for `explorer.exe` and `filebrowser.exe` to show Layout E through
shell32 without a custom application.

1. **TMFS as an NT filesystem driver.** Add the IRP surface a browse needs:
   `IRP_MJ_QUERY_INFORMATION`, `IRP_MJ_QUERY_VOLUME_INFORMATION`,
   `IRP_MJ_DIRECTORY_CONTROL` (`IRP_MN_QUERY_DIRECTORY`), `IRP_MJ_READ`,
   `IRP_MJ_CLEANUP`. Then `IoRegisterFileSystem`. Model:
   `drivers/filesystems/npfs/` (in-memory, no disk).
2. **Mount without a drive letter.** Map `\??\TimeOS` to `\Device\TmFs`.
   Browsing works before the shell extension exists if a shell window is
   opened at that path.
3. **`CTimeOSFolder` namespace extension in shell32.** Model on `CNetFolder`
   (`dll/win32/shell32/shell32.cpp:321`) with the enumerator pattern from
   `dll/win32/shell32/shellrecyclebin/`. Enumerates exactly five children and
   delegates each bind to the mounted path, so folder handling is reused.

The Phase A control device stays either way: it is the interface TimeOS Files
uses, and it keeps working even if the FSD is unavailable.

## 3. What must never happen

- No fake success: a failed lookup becomes `STATUS_OBJECT_NAME_NOT_FOUND`, the
  same error as a missing path. No empty successful listing.
- No hidden-name leak: the native view must stop advertising the temporary
  Linux FHS directories once the Linux personality synthesizes its own view.
- No drive letter for the native layout.
- No write support through the control device. It is read-only until the
  package and permission model exists.

## 4. Verification

1. Kernel log shows `TMFS: Control device ready at \??\TmFs`.
2. `\??\TmFs` opens from a test program; the version IOCTL returns 1/1.
3. `tmfiles.exe` launched from `cmd` on the boot CD lists the root.
4. The root listing contains the five places and their READMEs.
5. Entering `/Users`, `/Devices`, `/Devices/Hardware` lists real children.
6. Opening `README` in `/System` shows the documented text.
7. A nonexistent path reports not found, not an empty folder.
8. `ENABLE_TM_LINUX_ABI=OFF` build boots and runs the app; PE path unaffected.

## 5. Scope note

This document covers visibility only. Package install and rollback, per-user
views, and the Linux and Windows personality views remain separate items from
section 12 of `docs/filesystem-layout.md`. The Linux ABI personality itself
still does not compile and is tracked separately in `docs/STATUS.md`.
