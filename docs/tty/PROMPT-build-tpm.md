# Prompt: Build `tpm`, the TimeOS package manager

Paste this into your AI agent. Keep `AGENTS.md` and the `docs/design/` files in the repo; this prompt depends on them.

---

## 0. What you are building, and why it is security-critical

You are building **`tpm`**, the package manager for **TimeOS** (a fork of the LiberNT NT-compatible kernel with a Linux ABI personality). `tpm` installs pre-compiled Linux software into the TimeOS software directory, using **Arch Linux packages as the primary format**, with additional support for DEB, RPM, Nix, and plain tarballs, and with user-configurable sources including GitHub.

**A package manager installs and runs other people's code with high privilege.** A bug in `tpm` can compromise the whole system. Treat every package, archive, manifest, repository database, URL, and script as hostile input. Security and correctness come before features and speed.

You must **actually compile the code and run the tests**. Never claim something works without having built it and shown the output. Say plainly what you could not test.

## 1. Required reading before writing code

Read these in full and summarize them back in `docs/STATUS.md` (a few lines each):
1. `AGENTS.md` (git safety rules, working rules, design pillars, security model)
2. `docs/design/filesystem-layout.md` (Layout E: where software, settings, and user data go)
3. `docs/design/linux-compat-and-graphics.md` (what the Linux personality does and does not support yet)
4. `docs/design/abi-personality.md`

If any file is missing, stop and tell the owner.

## 2. Hard rules (from AGENTS.md)

- Push only to `origin` (`xaturingAI/LiberNT-testing`). Run `git remote -v` before every push. Never touch the original LiberNT repo: no upstream remote, no pull, fetch, merge, or rebase against it, no PRs to it.
- Work on branches named `tpm-stage-N-short-description`. PRs go only into this fork's main. Never force-push, never push to main directly.
- Commit small, one logical change each, with a message explaining what and why.
- Never commit secrets, tokens, test passwords, disk images, or build output.
- Put the code under `tools/tpm/` unless the owner says otherwise.
- **Licensing:** `pacman` and `libalpm` are GPL. Do **not** copy or closely paraphrase their source. Implement from the documented package formats, man pages, and observed behavior. Using BSD or MIT licensed libraries (for example libarchive) is fine. Every third-party dependency needs owner approval and a log entry in `docs/THIRD_PARTY.md` (name, version, license, why).
- Do not write your own cryptography. Use vetted libraries for hashing, TLS, and signature verification.
- If unsure whether an action could affect anything outside this fork, stop and ask.

## 3. Where this fits in TimeOS

The target layout is Layout E:

```
/Software/<Name>/<Version>-<platform>-<arch>/    Manifest, Files/, Services/
/Software/<Name>/Current-<platform>-<arch>       -> active version
/Software/<Name>/Previous-<platform>-<arch>      -> kept for rollback
/Settings/<Name>/                                 system-wide settings
/Users/<name>/Settings/<Name>/                    per-user settings
```

Rules that affect `tpm`:
- **The filesystem is the package database.** Installed means the version folder exists. No separate package database. Any index or cache `tpm` keeps must be disposable and rebuildable by scanning.
- **Linux packages install into** `/Software/<name>/<version>-linux-<arch>/Files/`, preserving the package's absolute paths inside `Files/` (`Files/usr/bin/...`, `Files/etc/...`). The Linux personality composes a normal FHS view from the active `Current-linux-*` links. `tpm` never writes into a global `/usr`.
- `/System` and `/Software` are read-only to everything except the package manager's privileged component. Installs go into a **staging area**, are verified, and are added with an **atomic link swap**. There is no "remount read-write, install, remount read-only" window.
- Upgrades and rollbacks are atomic link swaps (create a temporary link, then rename). Keep at least the last 3 versions.
- Use a lock file per package name and a global transaction lock.
- **Per-user views:** `/Users/<name>/Software`, `Games`, and `Settings` are views, not folders you install into. Always install into `/Software` (through the privilege broker). A program appears in the per-user `Games` view only if its `Manifest` has `category: game`. `tpm` must validate `category` against a fixed list (only `game` exists so far), leave it unset by default (do not guess from package names), and let the user set it, for example `tpm i <pkg> --category game`. See `docs/design/filesystem-layout.md`.
- Platform tags: `native`, `linux`, `windows`, `macos`. Dependencies resolve only within the same platform (plus `native`). A Linux package never resolves against a `-windows-` folder.

## 4. Command-line interface

Single-letter subcommands, plus long aliases:

| Command | Meaning |
|---------|---------|
| `tpm i <pkg...>` (`install`) | Install packages and their dependencies |
| `tpm u` (`update`) | Refresh repository databases (does not change installed software) |
| `tpm g` (`upgrade`) | Upgrade installed packages to newer versions |
| `tpm r <pkg...>` (`remove`) | Remove packages (keeps settings and data unless asked) |
| `tpm l` (`list`) | List known (available) packages |
| `tpm l i` | List installed packages |
| `tpm s <term>` (`search`) | Search available packages |
| `tpm info <pkg>` | Show details: version, source, dependencies, files, signature status |
| `tpm verify` | Check installed packages (files, links, manifests, tags) and report |
| `tpm rollback <pkg>` | Swap `Current` and `Previous` |
| `tpm clean` | Remove old cached downloads and unused old versions beyond the keep limit |
| `tpm config` | Show the effective configuration and where each value came from |

Global options: `--root <dir>` (operate on a different root, essential for testing), `--dry-run` (show what would happen and change nothing), `--yes` (skip ordinary confirmations only; see section 7, it never skips security warnings), `--verbose`, `--quiet`.

Behavior requirements:
- Show a clear plan before any change (packages to install, upgrade, remove, sizes, sources) and ask for confirmation.
- Exit codes: 0 success, nonzero for any failure, distinct codes for "nothing to do", "user declined", "verification failed", and "authentication failed".
- Clear, specific error messages. Never print partial success for a failed transaction.
- Open question for the owner (see section 12): confirm `tpm l` means available packages and `tpm l i` means installed.

## 5. Configuration

A plain-text, human-editable config file with a strict parser (INI-style; small and readable, similar in spirit to `pacman.conf`).

**Location (follow Layout E settings layering):**
1. Built-in defaults
2. `/Settings/tpm/tpm.conf` (system-wide; writes require authentication)
3. `/Users/<name>/Settings/tpm/tpm.conf` (per user)

Later layers override earlier ones. `tpm config` must show the effective value and which layer set it. Settings and the cache are never deleted by removing `tpm` itself.

**Options and sources (example shape, final syntax is yours to propose):**

```ini
[options]
architecture   = x86_64
keep_versions  = 3
download_jobs  = 2
cache_dir      = /Users/%user%/Cache/tpm
sig_policy     = required          # for official repos

[source.core]
type     = arch
servers  = https://mirror.example.org/$repo/os/$arch
sig      = required

[source.aur]
type     = aur
trust    = untrusted               # always shows strong warnings

[source.github]
type     = github
trust    = untrusted

[source.mysite]
type     = custom                  # any URL the user sets
url      = https://packages.example.net/repo
trust    = user
```

Rules:
- Multiple mirrors per source with ordered fallback. HTTPS required by default (a config flag is needed to allow plain HTTP, with a warning).
- A source has a **trust level** that controls how loudly `tpm` warns (section 7).
- Any secret (for example a GitHub API token) is stored with owner-only permissions, never logged, never printed, never passed on the command line.
- Unknown keys are an error, not silently ignored. Config parsing is fuzzed (section 9).
- Open question for the owner: "the dir for tpm" is interpreted here as the Settings directory for `tpm` (`/Settings/tpm`). Confirm.

## 6. Package formats and sources

### Priority 1: Arch Linux packages (`.pkg.tar.zst`, also `.pkg.tar.xz`)
- Parse repository databases (`<repo>.db`, a compressed tar of per-package `desc` files) and refresh with `tpm u`.
- Read `.PKGINFO` for metadata and dependencies. Read `.MTREE` to verify file contents. Handle `backup=` files, `provides`, `conflicts`, `replaces`, `optdepends`, epochs, and `arch=any`.
- **Version comparison** must match Arch's behavior exactly. Do not copy pacman's `vercmp`; write your own implementation and test it against `vercmp` output on a real Arch machine (store the results as fixtures).
- **Signature verification is required** for official sources: verify detached `.sig` files and database signatures against a configured keyring. A package that fails verification is never installed. Tampered, unsigned, expired-key, and wrong-repo cases must all fail closed.
- **Dependency resolution:** versioned dependencies, virtual packages via `provides`, conflicts, replacements, cycle detection, and a clear explanation when resolution fails. Resolve within the same source family (do not mix Arch libraries with Debian binaries silently; see below).
- **Install mapping:** extract into staging, verify, then move to `/Software/<pkgname>/<pkgver>-<pkgrel>-linux-<arch>/Files/`. The `:` in epoch versions (`1:2.3-1`) is not valid in some filesystems, so map it to a safe character and record the real version in the `Manifest`.
- **Config files (`backup=`):** the packaged default goes in `Files/etc/...`. If the user has modified settings, they live in the Settings layer and are never overwritten. There is no `.pacnew` file; layering replaces it.
- **Install scriptlets (`.INSTALL`) and libalpm hooks** run arbitrary code. They must never run on the host with full privilege. Run them **only inside a sandbox** (a jail with the package's own Linux view and restricted capabilities) once the Linux personality and jails support it. Until then, **do not run them**: record that they were skipped, list them for the user, and mark the package as "scripts not run." Show the script contents to the user for packages from untrusted sources.
- Many packages need post-transaction actions (`ldconfig`, icon cache, font cache, user and group creation, tmpfiles). Track these as a documented, prioritized gap list in `docs/TPM_STATUS.md` instead of silently skipping them.

### Priority 2: Plain tarballs (`.tar.gz`, `.tar.xz`, `.tar.zst`)
- Install from a URL or local file with metadata the user supplies (name, version, platform, arch). No dependency resolution. Generate the `Manifest`. Show the file list before installing.

### Priority 3: DEB and RPM
- DEB: `ar` archive with `control.tar.*` and `data.tar.*`. RPM: header plus compressed `cpio` payload. Parse metadata and dependencies, install the same way, with per-format version comparison rules.
- **Dependencies resolve only within the same source family** (arch, deb, rpm). The `Manifest` records the family. Mixing families causes ABI mismatches (different libc versions), so warn clearly if the user forces a cross-family dependency.
- Scriptlets follow the same rule as Arch scriptlets: sandbox or skip and report.

### Priority 4: Nix packages (stretch)
- Nix store paths are hardcoded into binaries, so this needs a `/nix/store` presented in the Linux view. Design it, document the limits, and do not start implementing until the owner approves a design doc.

### Priority 5: AUR
- The AUR contains build recipes (`PKGBUILD`), not binaries. Building runs arbitrary shell code. See section 7 for the mandatory warnings and sandboxing.

## 7. Authentication and warnings (mandatory)

### Authentication
- **Reads** (`search`, `list`, `info`, `verify`, `config`, `--dry-run`) need no privilege.
- **Anything that changes `/Software`, `/Settings` (system layer), or links requires authentication first.** Ask for the root password **before** making any change and, preferably, before downloading anything, so the user does not wait and then fail.
- `tpm` itself runs unprivileged. The privileged work is done by a **small, separate privileged component** (the privilege broker described in `AGENTS.md`, similar to `doas`). `tpm` requests an operation, the broker authenticates and performs only the allowed operation. Do not make `tpm` a setuid program that does everything.
- Password handling rules: read from the terminal with echo off, never accept a password on the command line or in an environment variable, never store or log it, clear it from memory after use, rate-limit failed attempts, and abort after a small number of failures. The credential cache is **off by default**; if enabled in config, keep it short and per terminal session.
- The authentication backend must be pluggable. Until the TimeOS broker exists, provide a development backend that delegates to the host's `doas` or `sudo` for testing. Make it impossible to use the development backend on a TimeOS release build (a build flag).
- Tests: wrong password, no password, cancelled prompt, repeated failures, and a check that nothing was changed when authentication failed.

### Trust levels and warnings
| Source trust | When it applies | What `tpm` does |
|--------------|-----------------|-----------------|
| `official` | Signed repository with a configured keyring | Normal plan and confirmation |
| `user` | A custom URL the user configured | A one-time warning when first used, signature status shown, confirmation each install |
| `untrusted` | **GitHub, AUR**, and any source marked untrusted | **Strong warning every time. `--yes` never skips it.** |

**GitHub packages (extra warning, required):**
- Before installing, display: the full `owner/repo`, the release tag or commit, the asset name, its size, and its **SHA-256 (computed by `tpm`)**. State plainly that the software is unreviewed and unsigned (unless a verifiable signature exists), and that it can run any code with the user's access.
- Require the user to **type the full `owner/repo` name** to confirm. A plain "y" is not enough. `--yes` does not bypass this.
- Two modes, both warned:
  1. **Pre-built release assets:** pick the asset matching platform and architecture. A Windows `.exe` goes to a `-windows-x64` folder. A Linux binary or archive goes to `-linux-x64`. Verify checksums if the release provides them.
  2. **Compile from source:** fetch the repository **pinned to an exact commit hash**, show the build files and build commands (for example `Makefile`, `build.sh`, `CMakeLists.txt`, `Cargo.toml`) before running anything, and build **only inside a sandbox** (a jail, not root, restricted filesystem, resource limits, network off unless the user explicitly allows it for fetching dependencies). Never build as root.
- Record the repo, commit or tag, asset, checksum, and install time in the `Manifest`. GitHub packages are **never upgraded silently**: an upgrade shows the warning again, plus what changed.
- Optional GitHub API token handled as a secret (section 5). Respect rate limits. Handle redirects safely.

**AUR packages (same level as GitHub, my addition for owner approval):**
- Show the full `PKGBUILD` and any `.install` file, require typing the package name to confirm, build only in a sandbox as a non-root user, and never auto-upgrade.

**Custom URL sources:** show the host, whether TLS is verified, and whether signatures exist. Plain HTTP requires an explicit config flag and a warning.

## 8. Safety requirements for every install

1. **Download:** HTTPS with certificate verification, timeouts, size limits, resumable downloads into the cache, and checksum or signature verification before anything is extracted.
2. **Archive extraction (a frequent attack surface):** extract into a private staging directory. Reject absolute paths, `..` components, symlinks that escape the staging root, hardlinks to outside files, device nodes, and files with unexpected names. Strip or map setuid and setgid bits (never preserve them blindly). Enforce limits on total size, file count, path length, and compression ratio (zip-bomb protection).
3. **Manifest:** treated as untrusted input. Strict parser, size limits, no code execution, fuzzed.
4. **Transactions:** all-or-nothing. Resolve fully, download fully, verify fully, then install. Crash at any step leaves the previous state intact and `tpm verify` can detect and repair leftovers.
5. **Atomic activation:** the `Current-*` link changes by temporary link plus rename. `fsync` the data and the directory before activating.
6. **File conflicts:** two packages providing the same path are reported and the install is refused unless the owner of the path is being replaced or an explicit override is given.
7. **Removal:** deleting a version folder only if nothing is linked to it. Removing a package never deletes Settings or Data without a separate explicit confirmation.
8. **Logging:** every transaction (who, when, what, from where, signature status, checksums) is written to an append-only log under the system history area. Never log secrets.
9. **Least privilege:** do as much work as possible (download, parse, resolve, extract to staging) unprivileged. Only the final move into `/Software` and the link swap are privileged.
10. **Low memory:** stream decompression and extraction (no loading whole archives into memory), bounded memory for database parsing, and no unbounded growth. The owner wants a small footprint. Measure peak memory for `i`, `u`, `g`, and `s` on a small and a large package set and report the numbers. Propose memory budgets for owner approval before optimizing.

## 9. Testing (compile it and run it)

**Build:** the tool must build reproducibly from a clean checkout with documented commands. Build a **static binary against musl** so it can run in the Linux personality before dynamic linking works. Propose the implementation language (C or Rust are both reasonable; the owner decides) with reasons for your recommendation, and get approval before writing code.

**Develop and test on a host first.** The Linux personality in TimeOS is still immature, so do not wait for it. Build and test `tpm` on a normal Linux host against a fake root (`--root /tmp/tpmroot`) laid out like Layout E. Only after it passes there, run it inside TimeOS under QEMU once the Linux personality is far enough along (static dynamic-link-free binaries, file I/O, pipes, `fork`/`exec` at minimum). Report clearly which environment each result came from.

**Test suites (all must run in CI):**
1. **Unit tests:** version comparison (against fixtures generated by real Arch `vercmp`), dependency resolver (virtual packages, conflicts, replacements, cycles, missing dependencies, wrong-platform dependencies), config parser, manifest parser, database parser.
2. **Real-package tests:** install a small set of real Arch packages (a static tool such as `busybox`, then something with dependencies) from a **local test mirror** you build. Verify file contents against `.MTREE`.
3. **Hostile archive tests:** path traversal, absolute paths, symlink escapes, hardlink tricks, device nodes, setuid bits, oversized files, huge file counts, zip bombs, truncated archives, corrupt compression. None may write outside the staging area or crash `tpm`.
4. **Signature tests:** valid, tampered package, tampered database, missing signature, expired key, unknown key, wrong repository.
5. **Crash-injection tests:** kill `tpm` at every step of install, upgrade, remove, and rollback, then verify the previous state is intact and recoverable.
6. **Authentication tests:** section 7.
7. **Warning tests:** a GitHub or AUR install must **fail** without the typed confirmation, and `--yes` must not bypass it.
8. **Fuzzing:** the parsers (`.PKGINFO`, `desc`, database, DEB `control`, RPM headers, config, Manifest) and the archive extractor.
9. **Dry-run test:** `--dry-run` changes nothing on disk (compare directory trees before and after).
10. **Resource tests:** peak memory and disk use on the package sets from section 8.10.
11. **Integration with the layout:** after an install, the Linux view composition picks up the new package; after a rollback, it picks up the old one. (This part may need to wait for the namespace work.)

Show real command output for every test run. If something could not be tested (for example sandboxed scriptlets because jails don't exist yet), say so explicitly and list it in `docs/TPM_STATUS.md`.

## 10. Stages

Do the stages in order. At the end of each stage, update `docs/STATUS.md` and `docs/TPM_STATUS.md` (what was done, what works, what is broken, what is next), then stop and wait for owner approval.

- **Stage 0: Design (documents only).** Write `docs/design/tpm.md` covering the architecture, implementation language recommendation, config format, manifest format, transaction model, privileged-component interface, sandbox plan, and test plan. Include every open question. No code.
- **Stage 1: Core store operations.** Manifest handling, staging, atomic link swap, lock files, install/uninstall/rollback of a `native` test package using plain files, `tpm verify`, `--root` and `--dry-run`. Acceptance: crash-injection tests pass with no database.
- **Stage 2: Archive handling.** Safe extraction and all hostile archive tests.
- **Stage 3: Arch repository support.** Database parsing, `tpm u`, `tpm s`, `tpm l`, `tpm info`, signature verification, version comparison.
- **Stage 4: Dependency resolution and install.** `tpm i`, `tpm r`, `tpm g`, with a local test mirror and real packages.
- **Stage 5: Config and sources.** The config file, layering, multiple mirrors, trust levels.
- **Stage 6: Authentication.** The pluggable authentication interface and the development backend. Real broker integration waits for the TimeOS security work.
- **Stage 7: GitHub sources.** Pre-built release assets first, with all warnings and typed confirmation. Compile-from-source only after a sandbox exists, or in a clearly marked "host only, unsandboxed, disabled by default" mode.
- **Stage 8: AUR, tarballs, DEB, RPM.** In that order, each with its own tests.
- **Stage 9: Run inside TimeOS.** Build static with musl, boot QEMU, install a package, and run it. Report what the Linux personality is missing, feeding the compatibility doc.
- **Stage 10 (later): Nix, scriptlet sandboxing, hooks, sysusers and tmpfiles support.**

## 11. Stop and ask the owner when

- A design choice affects security, the `Manifest` format, or the layout.
- You need a third-party dependency or code from another project.
- A stage would require changing the kernel or the Linux personality (report it as a dependency instead).
- You are about to run any package script, build recipe, or downloaded binary outside a sandbox.
- Any git action you are not certain stays inside the fork.
- You are unsure what the owner meant.

## 12. Open questions to put in the Stage 0 design doc

1. Implementation language (C, Rust, or other).
2. Does `tpm l` list available packages and `tpm l i` list installed ones?
3. Is the config location `/Settings/tpm/tpm.conf` with a user layer correct?
4. Folder tag for `arch=any` packages (for example `any` instead of `x64`).
5. How to map the epoch `:` in versions to a safe folder character.
6. Should AUR get the same strong warnings as GitHub (recommended: yes)?
7. Is a short, optional credential cache acceptable, or never?
8. Which keyring and signing keys does the owner trust for Arch repositories, and how are they bootstrapped on a fresh TimeOS install?
9. Should `tpm` run Arch libalpm-style hooks, and if so which ones first?

## 13. First task

Start with **Stage 0 only**. Do not write `tpm` code yet. Deliver `docs/design/tpm.md`, a summary of what you read, and the answers or proposals for each open question in section 12. Wait for approval before Stage 1.
