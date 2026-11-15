# Design: TimeOS Filesystem Layout (Layout E)

**Status:** Proposal (not approved, not implemented)
**Suggested location:** `docs/design/filesystem-layout.md` (replaces the earlier hybrid draft)
**Owner approval required before implementation.**

Same caveat as the other design docs: written without reading LiberNT's source. Confirm real behavior (reparse points, symlinks, case sensitivity, volume mounting) in the Phase 0 recon and report mismatches instead of forcing the design.

## 1. Principles

1. **Five places anyone can name:** System, Software, Settings, Users, Devices.
2. **The filesystem is the package database.** Installed means the folder exists in `/Software`. There is no separate database. Any index is a disposable cache that can be rebuilt by scanning.
3. **The folder name says what the software is for.** Platform and architecture are in the version folder name, so a plain listing tells Linux software from Windows software.
4. **One software folder.** No separate "Programs" and "Applications" directories.
5. **Settings layer cleanly:** program defaults, then system-wide, then per-user. Plain files all the way down.
6. **History belongs to the system.** Snapshots live under `/System/History`.
7. **Disks and hardware share one root:** `/Devices`.
8. **Native layout is real; personality views are synthesized.** Linux, Windows, and later macOS processes see the layout they expect. Nothing here is bent to match one ABI.
9. **Works on any capable filesystem.** Only directories, files, links, and atomic rename are required. Snapshots and clones are optional accelerators.
10. **Plain and readable.** Plain names, plain-text manifests, a README in every top-level folder.

## 2. Layout

```
/System/                        sealed, signed OS image (read-only)
  Generations/<N>/              each OS generation; boot picks one
  Current -> Generations/<N>
  History/                      read-only snapshots (OS, settings, data)
/Software/<Name>/
  <Version>-<platform>-<arch>/  one folder per installed build
    Manifest                    plain-text metadata (section 5)
    Files/                      immutable contents
    Services/                   service files (Dinit) shipped with the program
    Terminals/                  optional: terminal front-end definitions (see the tty design)
  Current-<platform>-<arch>  -> <Version>-<platform>-<arch>
  Previous-<platform>-<arch> -> older version kept for rollback
/Settings/                      system-wide configuration
  System/                       OS settings
  <Name>/                       per-program settings for all users
/Users/<name>/
  Documents  Desktop  Downloads  Music  Pictures  Projects ...   the user's own files
  Software/                     view of /Software (every installed program, read-only here)
  Games/                        view of /Software, only programs whose Manifest says category: game
  Settings/                     view of /Settings with this user's own settings layered on top
    <Name>/
  Data/<Name>/                  persistent application data
  Cache/<Name>/                 disposable
/Devices/
  Storage/<label>/              internal disks, USB, network shares (named, not lettered)
  Hardware/                     input, graphics, audio, processes, sockets (ephemeral)
```

The root contains only these five places and nothing else (no files, no stray folders). The root is synthesized and read-only.

Platforms in the tag: `native` (TimeOS native, visible to every personality), `linux`, `windows`, `macos`. Architectures: `x64`, `x86`, later `arm64`.

Example:

```
/Software/Firefox/
  128.0-linux-x64/
  128.0-windows-x64/
  127.0-linux-x64/
  Current-linux-x64   -> 128.0-linux-x64
  Previous-linux-x64  -> 127.0-linux-x64
  Current-windows-x64 -> 128.0-windows-x64
```

### The settings, data, cache rule (printed in the READMEs)
- **Cache:** safe to delete at any time, nothing is lost.
- **Settings:** safe to reset, loses preferences only.
- **Data:** deleting it loses user work. Never auto-delete.
- **User folders** (Documents and so on): the user's own files.

### The per-user views (Software, Games, Settings)

`Users/<name>/Software`, `Games`, and `Settings` are **views** produced by the namespace layer. They are not copies and not plain symbolic links (a plain link cannot filter or layer anything). They use no disk space.

| Folder | What the user sees | Writes |
|--------|--------------------|--------|
| `Software/` | the whole `/Software` tree | read-only here. Installs and removals go through the package manager and the privilege broker |
| `Games/` | the same tree, filtered: `Software/<Name>` appears only if the program's active `Manifest` has `category: game` | read-only |
| `Settings/` | a **union**: the lower layer is `/Settings` (system-wide, read-only to the user), the upper layer is this user's own settings (writable). The user's file is shown where one exists, otherwise the system one | go to the user's layer (copy on first write). Deleting the user's file resets to the system default |

Rules:
1. The user's own settings files are stored **inside the user's folder**, so backing up or moving the folder keeps them. Proposed physical location: a hidden `Users/<name>/.TimeOS/Settings/<Name>/`. Open question 8 asks the owner to confirm.
2. **Personality views filter these by platform.** Without this, a Linux process could see `-windows-` folders through `/home/<user>/Software`. In the Linux view, `Software` and `Games` show only `-linux-*` and `native` programs. In the Windows view, only `-windows-*` and `native`.
3. A sandboxed program does not get these views unless its capabilities grant them.
4. If a disk is mounted by another operating system, the three folders appear as empty placeholders.
5. Writes through a view follow the rules of the layer they land in (section 11).

### Directory READMEs
Every top-level folder contains a short `README` saying what belongs there, whether it is writable, and whether it is snapshotted. Generated at install time, never relied on by code.

## 3. Settings layering

Effective settings for a program, lowest priority first:

1. Defaults shipped in the program's `Manifest` or `Files/`
2. `/Settings/<Name>/` (all users, set by an administrator)
3. The user's own layer, shown in `/Users/<name>/Settings/<Name>/` (see the per-user views in section 2)

Rules:
- Later layers override earlier ones, per key or per file as the program defines.
- Programs read through a small settings API or a merged view built by the personality. They never need to know the layers exist. Reading `Users/<name>/Settings/<Name>/` already returns the merged result.
- OS-level settings live in `/Settings/System/` with the same layering for per-user overrides.
- Writes from an unprivileged process go to the user layer. Writes to the system layer require the doas broker (see Security Model in AGENTS.md).
- Removing a program never touches Settings or Data. Deleting them is a separate, explicit step.

## 4. Operations (all done with files)

| Operation | What happens |
|-----------|--------------|
| Install | Copy into `/Software/<Name>/<Version>-<platform>-<arch>/`, verify manifest and signature, then create or update `Current-*` |
| Upgrade | Install the new version, then atomically replace `Current-*` and point `Previous-*` at the old target |
| Rollback | Atomically swap `Current-*` and `Previous-*` |
| Uninstall | Delete the version folder (and `Current-*` if it pointed there), optionally delete the program's Settings, Data, and Cache |
| Garbage collect | Remove version folders no link points to, older than the keep-N limit |
| OS update | Build `/System/Generations/N+1`, change `Current`, reboot. Rollback is selecting an older generation at boot |

Rules:
- Link replacement is create-temp-link then atomic rename. Never delete then create.
- Keep at least the last **3** versions per platform and architecture.
- A lock file per program name prevents concurrent installs from racing.
- Every operation is idempotent and safe to repeat after a crash.

## 5. Software manifest

Plain text, strictly validated, small. Example fields (final syntax to be decided):

```
name:         Firefox
version:      128.0
platform:     linux
arch:         x86_64
depends:      libfoo >= 2.0, libbar        # resolved within the same platform
tier:         untrusted-native             # requested sandbox tier
category:     game                         # optional; only `game` is defined so far. Drives the per-user Games view
capabilities: network, audio
files-root:   Files/
services:     Services/
signature:    <detached signature reference>
```

Rules:
- The manifest is untrusted input: strict parser, size limits, no code execution, fuzzed.
- The manifest is the source of truth for platform and architecture. The folder-name tag is a convenience for people and fast scans. `tm-verify` reports any mismatch.
- A program may request a sandbox tier and capabilities. The user can raise isolation but never silently lower it.
- `category` comes from a small fixed list and is validated. A missing category means "not a game". It is a convenience for views, never a security decision.
- Dependencies resolve by scanning `/Software` for the same platform (and `native`). A Linux program needing `libfoo` looks for `/Software/libfoo/*-linux-*`.

## 6. Personality views

Views are composed at process start from the active `Current-*` links for that process's platform and architecture.

### Linux view
| Linux path | Built from |
|------------|-----------|
| `/usr /bin /sbin /lib /lib64` | active `-linux-*` software (plus `native`) |
| `/etc` | `/Settings` merged with the user's settings |
| `/home` | `/Users` (its `Software` and `Games` views are filtered to `-linux-*` and `native`) |
| `/var`, `/opt` | per-program Data and Cache, and `/Software` for `/opt` |
| `/dev /mnt /media` | `/Devices/Hardware`, `/Devices/Storage` |
| `/proc /sys /run` | synthesized by the Linux personality |

A Linux process never sees `-windows-` folders or capitalized native names. Required files such as `/etc/passwd`, `/etc/os-release`, and the dynamic loader path must look correct or glibc and package managers break.

### Windows view
| Windows path | Built from |
|--------------|-----------|
| `C:\Windows` | `/System` |
| `C:\Program Files`, `C:\Program Files (x86)` | active `-windows-x64` and `-windows-x86` software |
| `C:\ProgramData` | `/Settings` |
| `C:\Users\<name>` | `/Users/<name>`, with `AppData\Roaming` to Settings, `AppData\Local` to Data and Cache |
| Other drive letters | `/Devices/Storage` volumes, assigned only when an app needs them |

Windows installers that write to `C:\Program Files` are redirected into the `-windows` version folder. Registry writes land in that program's Settings. A Windows process never sees `-linux-` folders.

### macOS view (later)
`/Applications`, `/Library`, `/System`, `/Users`, built from `-macos-*` software and Settings.

### Native view
The real layout above, filtered by capabilities.

### Performance and caching
- Composing a Linux root from thousands of small packages at process start is expensive. Generate one view per (platform, architecture, active link set) and cache it. Invalidate when any `Current-*` link changes.
- Keep a disposable index of manifests for fast dependency resolution. `tm-verify` rebuilds it by scanning. It is never the source of truth.

### Hidden paths must look nonexistent
Anything not mapped into a process's view returns the same "not found" error as a path that does not exist, never "permission denied". Listings, `/proc`, `/sys`, mount tables, and error messages must not leak hidden names. Path escapes (`..`, symlinks, hard links, handle passing, `openat` tricks) must be tested.

## 7. Per-program sandbox view

A sandboxed process can be given a minimal view:

```
/app/      its own read-only version folder
/data/     its private Users/<name>/Data/<Name>
/config/   its merged settings
/cache/    its private Cache
/shared/   only paths it was explicitly granted
```

Isolation comes from the namespace, not extra sandbox code. Sandbox tier and capabilities come from the `Manifest`.

Domains (separate software and data scopes such as work and untrusted) are not part of this layout. They can be added later as an optional layer without changing these five places.

## 8. Filesystem compatibility

Targets: btrfs, ZFS, XFS, NTFS.

| Capability | btrfs | ZFS | XFS | NTFS |
|------------|-------|-----|-----|------|
| Atomic rename | yes | yes | yes | yes |
| Symlinks | yes | yes | yes | reparse points, need a mapping layer |
| Snapshots | yes | yes | no | not portably |
| Cheap clones | yes | yes (newer OpenZFS) | yes (reflink) | no |
| Data checksums | yes | yes | metadata only | no |
| Case-sensitive | yes | yes | yes | per-directory |

Probe capabilities at mount time and degrade gracefully:
- **Snapshot-capable:** generations and `/System/History` use real snapshots.
- **No snapshots:** generations use link swaps and kept old versions. History is limited or hidden.
- **No reflink:** deduplication limited to hard links for immutable package files.
- **NTFS:** supported for data volumes and simple installs. The `/Software` store is marked case-sensitive. Unix permissions map to ACLs. Weakest option for a Linux-heavy system root.
- **Recommended system root:** btrfs or ZFS.
- **ZFS caution:** OpenZFS is CDDL. Check license compatibility with LiberNT before any in-kernel port. A user-space or out-of-tree module may be required.
- The capability matrix is generated at mount time and logged.

## 9. Repair and verification

- A `tm-verify` tool rescans `/Software`, `/Settings`, and `/Users`, repairs or reports broken links, removes dangling links, checks manifests and signatures, checks folder-name tags against manifests, and rebuilds the manifest index and view caches.
- Runs automatically after an unclean shutdown, and on demand.
- Never deletes user data. It reports and asks.

## 10. History

- `/System/History` holds read-only snapshots of the OS, settings, and user data. On snapshot-capable filesystems these are real snapshots.
- Per-user access: each user can browse only their own data from History. System and settings history require administrator rights. Optionally expose a user's own history as a view inside their Users folder pointing into History.
- Snapshots are taken before installs, upgrades, and OS updates, and on a schedule.

## 11. Security notes

- `/System` and `/Software` are read-only to everything except the package manager and OS updater.
- `/Settings` (system layer) writes require the doas broker.
- Manifests, signatures, and archive extraction are attack surfaces. Path traversal tests (`..`, absolute paths, symlinks inside packages) are mandatory.
- Untrusted-tier software should not share deduplicated storage with trusted software if side-channel risk matters. Decide before enabling cross-program deduplication.
- Cross-program sharing goes through explicit capabilities, not shared folders.

## 12. Implementation plan

Each step is its own branch and PR into this fork.

1. **Recon:** how LiberNT mounts volumes, which filesystems exist, how links and reparse points work, how the object namespace is built. Report only.
2. **Layout on a temporary root:** create the folder structure and READMEs on the in-memory root from Phase 2. No packages yet.
3. **Minimal package tool:** install, activate, upgrade, rollback, uninstall for the `native` platform, with plain files only. **Acceptance:** all operations work with no database and survive a simulated crash mid-operation.
4. **`tm-verify`:** detect and repair deliberately corrupted links and mismatched tags.
5. **Settings layering:** system and user layers and the merged view.
6. **Linux view** composed from `-linux-*` links (depends on the namespace design). **Windows view** after that.
7. **Filesystem capability probing and snapshot-based generations and History** on btrfs first.
8. **Other filesystems:** XFS, ZFS, NTFS, each with the degraded behavior above.

## 13. Testing

- Crash-injection tests on every package operation: kill at each step, then verify recovery.
- Malicious package tests: path traversal, oversized or malformed manifests, symlink tricks.
- Dependency resolution by directory scan, including missing, cyclic, and wrong-platform dependencies (a Linux package must never resolve against a `-windows-` folder).
- Tag-versus-manifest mismatch detection.
- Large-scale test: thousands of small packages, measure view composition time and cache invalidation.
- Cross-filesystem matrix in QEMU for each target filesystem.
- Linux view test: boot busybox, then bash, using only active links with no database present.

## 14. Open questions for the owner

1. Native TimeOS software uses the platform tag `native`. Is that the right name?
2. Link names use `Current-<platform>-<arch>` so 32-bit and 64-bit builds can coexist. Is that acceptable, or should arch be dropped when only one exists?
3. Per-user History: gated by permissions inside `/System/History`, or exposed as a view inside each user's folder?
4. `/Devices` holds `Storage` and `Hardware` subfolders. Keep both, or put disks directly in `/Devices`?
5. Keep the last 3 versions per platform and architecture, or a different number?
6. Windows registry storage: per-program in Settings, per-user, or both?
7. Should capitalized folder names (`System`, `Software`) be the final style, or lowercase?
8. **`Users/<name>/Settings` as a union view.** I read your description as: the folder shows the main `/Settings` tree with the user's own settings layered on top, and the user's files are stored in the user's folder. Is that right? If so, is a hidden `Users/<name>/.TimeOS/Settings/` the right place for them, or somewhere visible?
9. **`Games`:** is `category: game` in the Manifest the only rule, or should users also be able to add or hide games themselves?
10. Should `Software` and `Games` in the *native* view show every platform (Linux, Windows, native) together, or only the ones the user has enabled?
