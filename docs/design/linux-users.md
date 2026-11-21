# Design: users, groups and permissions for Linux programs (roadmap step 6)

Status: **approved by the owner 2026-11-19**, as proposed, including the
proposed answers to the questions in section 5 (set-user-ID files have no
effect, with doas front ends; `S-1-22-1-<uid>` / `S-1-22-2-<gid>` SIDs; uid
kept in the user's settings, 1000 and up; the order in section 4).

Progress: **step 1 done** (2026-11-20, `ntoskrnl/tmabi/tmabi_linux_creds.c`,
test `l34_creds.c`). Steps 2 to 6 are open.

**Reference runs as root.** The host has no sudo or doas, but it has
`newuidmap` and subordinate ids (`/etc/subuid`), so
`unshare --map-root-user --map-auto` gives root of a user namespace with ids
0 to 65536 mapped. The credential and capability rules are the same there
as for real root, so that is the reference for steps 1 to 3. What it cannot
show (real root over the host's own files, devices) is noted per test.

## 1. Today

- Every Linux process is uid 0, gid 0: `getuid`, `geteuid`, `getgid`,
  `getegid` return 0; `setuid`, `setgid`, `setre*id`, `setres*id`,
  `getres*id`, `setgroups`, `getgroups`, `setfs*id`, `capget`, `capset`
  return `-ENOSYS` or are absent.
- TMFS inodes have an owner, a group and mode bits, and `chmod`/`chown`
  change them, but nothing checks them except the execute bit on `execve`
  and `faccessat(X_OK)`.
- No `/etc/passwd`, `/etc/group`, `/etc/shadow`; no login.

Package managers, daemons that drop privileges (`sshd`, `dbus-daemon`, `nginx`),
`su`, and every test suite that checks `EACCES` need this.

## 2. Rules from AGENTS.md section 7

- No setuid hack on NT: NT has tokens, SIDs and privileges.
- "root" is a set of capabilities, not a magic uid; Linux uid 0 maps to a
  **restricted, jail-scoped token**. Root inside a jail is root of that jail only.
- `doas` (ported from OpenBSD, BSD licence) talking to a small privilege
  **broker** is the single way to elevate.

## 3. Proposal

### 3.1 Credentials

A credential object per process (shared by its threads, copied on write as in
Linux): real, effective, saved and filesystem uid and gid; supplementary
groups (up to 65536, sorted); the five Linux capability sets (permitted,
effective, inheritable, bounding, ambient); securebits; `no_new_privs`.
Kept by the Linux personality, inherited by `fork` and `clone`, kept by
`execve` (see 3.4 for set-user-ID files).

System calls with Linux's exact rules (from `credentials(7)`,
`capabilities(7)`, the `setuid(2)` family; differential tests against Linux):
`get/set[re[s]]uid`, `get/set[re[s]]gid`, `setfsuid`, `setfsgid`,
`getgroups`, `setgroups`, `capget`, `capset`, `prctl` (`PR_SET/GET_NO_NEW_PRIVS`,
`PR_CAPBSET_READ/DROP`, `PR_CAP_AMBIENT`, `PR_SET/GET_KEEPCAPS`,
`PR_SET/GET_SECUREBITS`). The capability rules on uid changes (dropping
effective capabilities when the effective uid leaves 0, keeping them with
`KEEPCAPS`) as in `capabilities(7)`.

### 3.2 Permission checks

In the Linux personality's path walk and file operations, as Linux does:
owner, group (including supplementary groups) and other bits; search
permission on every directory of a path; `CAP_DAC_OVERRIDE`,
`CAP_DAC_READ_SEARCH`, `CAP_FOWNER`, `CAP_CHOWN`, `CAP_FSETID` exceptions;
the sticky bit on directories (`/tmp`); `access`/`faccessat` with the real
ids unless `AT_EACCESS`; new files owned by the filesystem uid and gid (or
the directory's group under a set-group-ID directory); `chown` rules
(clears set-user-ID and set-group-ID bits); `chmod` by the owner only;
`utimensat` rules. NT processes are not affected (they see the native
namespace with NT security).

### 3.3 Mapping to NT

Each credential maps to an NT token so that what a Linux process does through
NT (files outside TMFS later, the NT session, networking) is checked by NT:

- user SID `S-1-22-1-<uid>` and group SIDs `S-1-22-2-<gid>` (the "Unix user"
  and "Unix group" authorities that Samba and Windows NFS already use);
- uid 0 is **not** SYSTEM: its token has no NT privileges beyond those of the
  jail it runs in (AGENTS.md section 7);
- a TimeOS user `/Users/<name>` has a uid (1000 and up) recorded in its
  settings, and its NT account maps to that uid.

### 3.4 Set-user-ID programs

Proposed: `execve` of a set-user-ID or set-group-ID file does **not** change
the ids (as if every filesystem were mounted `nosuid`), and `AT_SECURE`
stays 0. Programs that rely on it (`su`, `passwd`, `sudo`, `ping` with
capabilities, `newuidmap`) get doas-based replacements: `su` and `sudo` as
small front ends that ask the broker, `passwd` through the broker. This
follows "doas is the single way to request elevation". Alternative (not
recommended): honour the bits inside a jail only.

### 3.5 Accounts files

`/etc/passwd`, `/etc/group` and `/etc/shadow` in the Linux view are generated
from the TimeOS users (Layout E `/Users`, `/Settings/System`) plus system
accounts (`root` 0, `nobody` 65534, service accounts that packages create
with `useradd`/`adduser`, kept in `/Settings/System/linux-accounts`).
`/etc/shadow` holds `!` for TimeOS users: authentication goes through the
broker against the NT account, not through Linux password hashes (a PAM
module talking to the broker comes with login, later).

### 3.6 The broker and doas

Separate design (`docs/design/doas-broker.md`, to be written): a minimal,
privilege-separated service (Dinit-supervised) that reads `doas.conf`,
authenticates the caller, and starts the command with the target credential
and token in the caller's jail. `doas` (OpenBSD source, logged in
`THIRD_PARTY.md`) is a small client.

## 4. Order of work (each step tested on TimeOS and real Linux)

1. Credentials and the id system calls (3.1) with `l34_creds.c`
   (differential; reference: root of a user namespace with a full id range,
   see above). **Done.**
2. Permission checks in TMFS (3.2) with a matrix test (owner, group, other,
   each capability, sticky directories, `EACCES` vs `EPERM`).
3. Capabilities and `prctl` (3.1).
4. Accounts files generated at boot (3.5); `id`, `whoami`, `ls -l` names.
5. NT token mapping (3.3) with the jail work.
6. Broker and doas (3.6); set-user-ID policy (3.4).

## 5. Questions for the owner

1. Approve set-user-ID files having no effect (3.4), with doas front ends for
   `su`/`sudo`/`passwd`?
2. Approve the `S-1-22-1-<uid>` / `S-1-22-2-<gid>` SID scheme (3.3)?
3. Where is a TimeOS user's uid recorded (proposed: in the user's settings,
   assigned at account creation, 1000 and up)?
4. Approve the order (credentials and permission checks first, before the
   NT token and the broker)?
