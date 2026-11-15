# TMFS audit

Files reviewed: `tmfs.h` and all 12 `.c` files. I read `tmfs_dentry`, `tmfs_dir`, `tmfs_fd`, `tmfs_file`, `tmfs_init`, `tmfs_inode`, `tmfs_inode_ops`, `tmfs_path`, `tmfs_pipe`, and `tmfs_proc` in full. I read only parts of `tmfs_dev.c` (urandom, device creation calls) and `tmfs_pty.c` (open master, ioctl). The read/write/line-discipline code in `tmfs_pty.c` and the directory-creation code in `tmfs_dev.c` are **not reviewed**.

**How to read the labels:**
- **VERIFIED** means I compiled or linked it (against stub NT headers that follow the real API shapes) and saw the result.
- **READ** means I found it by reading the code. Nothing here was run on a real kernel.
- Line numbers refer to the files as you sent them.

## A. Blocks the build

| # | Where | Problem | How known |
|---|-------|---------|-----------|
| 1 | `tmfs_dentry.c:421` | Orphaned `{ ... }` fragment after `TmfsCreateFile` (a leftover copy of `TmfsDereferenceInode`). Syntax error. | VERIFIED |
| 2 | `tmfs_dentry.c:337` and `tmfs_path.c:248` | `TmfsDereferenceDentry` is defined twice: duplicate symbol at link time. | VERIFIED |
| 3 | `tmfs_path.c:33` | `RtlUnicodeStringToAnsiSize(Unicode, AnsiLength, TRUE)` has the wrong shape. In the WDK/ReactOS it is a one-argument macro that returns the size. Confirm against your headers. | VERIFIED against the real signature shape |
| 4 | `tmfs_pty.c:1088, 1108` | `__try/__except` only exists on MSVC/clang-cl. GCC ReactOS-style builds use `_SEH2_TRY`. `tmabi_linux.c` uses the same construct, so check your compiler. | VERIFIED (GCC rejects it) |
| 5 | `tmfs.h` | `TmfsCreatePath` is declared but defined nowhere. Any caller fails to link. | VERIFIED |

`tmfs_compile_fixes.patch` fixes 1 to 3 plus two pointer-truncation bugs (item 8). Apply it with `patch -p1` inside your tmfs directory. After the patch, all 12 files compile and link.

## B. Memory corruption and security (reachable from Linux user space)

6. **Kernel heap overflow through file size** (READ). `tmfs_file.c:270-273` and `tmfs_inode_ops.c:259` compute the new buffer capacity as a 32-bit `ULONG` while the file offset is 64-bit. `lseek` past 4 GB followed by `write` allocates a small buffer and then copies at the huge offset. `Inode->Size` is a 32-bit `ULONG` (`tmfs.h:245`). Fix: define a maximum file size, check for overflow in 64 bits, and return `EFBIG` before allocating.

7. **Global fd table** (READ). `tmfs_fd.c:24` is one static table for the whole system, so every Linux process shares file descriptors. `TmfsGetFileFromFd` (`tmfs_fd.c:210`) also returns the file with no reference taken, so a concurrent close is a use-after-free. This needs to become per-process (the natural home is the per-process Linux data), and `fork`, `dup2`, and close-on-exec need defined semantics.

8. **Pointer stored in an `NTSTATUS`** (VERIFIED by compiler warning). `tmfs_pty.c:575` and `tmfs_proc.c:161, 190` assign a dentry pointer to a 32-bit status variable, truncating it on x64, then cast it back. This crashes as soon as `TmfsOpenPtyMaster` runs. Fixed in the patch.

9. **Unlink, rmdir, and rename destroy dentries ignoring reference counts** (READ). See `tmfs_inode_ops.c:61`, `tmfs_dir.c:368`, and the rename path from `tmfs_inode_ops.c:137`. Open files hold dentry
pointers, so this is a use-after-free. `tmfs_file.c:57` and `:138` also change `RefCount` without the interlocked operations used elsewhere. In addition, renaming a file onto itself finds the entry as `ExistingEntry` and deletes it (data loss), and a failed rename after `TmfsRemoveDentry` leaves the dentry detached.

10. **`/dev/urandom` is predictable** (READ). `tmfs_dev.c:114` builds bytes from shifted interrupt time. Anything that uses it for keys, canaries, or hash seeds is weak. It needs a real CSPRNG seeded from hardware entropy (RDSEED/RDRAND, timing jitter).

11. **PTY ioctls: unprobed user pointers** (READ, but depends on what the syscall layer checks). `TIOCGWINSZ/SWINSZ/GPGRP/SPGRP` in `tmfs_pty.c` (lines ~1044 to 1082) write and read `Argp` directly with no probing or exception handling, unlike `TCGETS/TCSETS`.

12. **`TERMIO` does not match Linux's `struct termios`** (READ, from my memory of the kernel ABI, please verify against `asm-generic/termbits.h`). The kernel struct is 36 bytes (four 32-bit flag words, `c_line`, then `c_cc[19]`). `TERMIO` is 48 bytes with `c_cc[32]` starting one byte too early. `TCGETS` would overrun the user buffer by 12 bytes.

13. **Pool tag mismatches** (READ). `tmfs_inode.c:145` frees an inode with tag `'I'` but it was allocated as `'IfmT'`. `Inode->Data` is always freed with `'DfmT'` (`tmfs_inode.c:126`), yet pipes store a `'PpmT'` pipe struct there (`tmfs_pipe.c:88`) and `/proc` files store `'PpmT'` content. Pipe files are allocated with `'FpmT'` (`tmfs_pipe.c:91, 109`) but freed in `TmfsCloseFile` with `'FfmT'`. Special pool and checked builds will bugcheck on these.

14. **No resource limits, and all file data is in NonPagedPool** (READ). `MaxInodes` is set in `tmfs_init.c` but never enforced. A Linux process can exhaust nonpaged pool and crash the machine. Use PagedPool and quotas.

15. **Read versus write race** (READ). `TmfsReadFile` copies from `Inode->Data` without a lock while `TmfsWriteFile` can reallocate and free it.

## C. Correctness problems that will break real Linux software

16. **Timestamps are seconds since boot, not Unix time** (READ). `tmfs_inode.c:64` and the other `KeQueryInterruptTime()/10000000` uses give times near 1970. `make`, `tar`, `ld.so.cache` checks, and `tpm` all depend on correct times. Use the system time and subtract 11644473600 seconds.
16b. **Directory link counts are wrong** (READ). `tmfs_dentry.c:213` increments the parent's `Nlink` for every child. On Unix only subdirectories count. GNU `find` uses link counts to skip directories, so it can miss entries.


17. **Pipes never get closed** (READ). `TmfsCloseFile` (`tmfs_file.c:126`) handles PTYs but never calls `TmfsClosePipeEnd`, so readers never see EOF. Shell pipelines will hang, and the buffer leaks. `TmfsCreatePipe` also never drops its own inode reference.

18. **Blocking pipes time out after one second** (READ). `tmfs_pipe.c:184` returns `STATUS_PIPE_EMPTY` after a 1 s wait (and writes return `STATUS_PIPE_BUSY`). A blocking read must block until data, EOF, or a signal. Only `O_NONBLOCK` should return immediately.

19. **Wrong terminal ioctl numbers** (READ, from my memory of the Linux headers, please verify). `tmfs_pty.c:1066` labels `0x5409` as `TIOCGPGRP`, but the real number is `0x540F` (`0x5409` is `TCSBRK`). `TIOCSPGRP` is `0x5410` (`0x540A` is `TCXONC`). `0x540E` is `TIOCSCTTY`, but line 1130 treats it as `TIOCPKT` (which is `0x5420`). `TIOCGWINSZ` (`0x5413`) and `TIOCSWINSZ` (`0x5414`) are correct.

20. **PTYs are not wired up** (READ). `TmfsOpenFile` only sets `IsPtyMaster` and leaves `PtyContext` NULL (`tmfs_file.c:82`). I found no caller of `TmfsOpenPtyMaster` or `TmfsOpenPtySlave` in the files you sent.

21. **Symlinks** (READ). `TmfsLookupPath` does not follow symlinks, and `TmfsOpenFile` rejects them. Symlinked libraries (`libc.so.6`) can only be opened if the layer above resolves them.

22. **Debug output** (READ). `tmfs_path.c:223` uses `DPRINT1` on every failed lookup. If your `debug.h` is like ReactOS's, `DPRINT1` prints regardless of `NDEBUG`, so every missed library probe writes to the serial port.

23. **`TmfsCleanup` is marked `CODE_SEG("INIT")`** (`tmfs_init.c:95`). The INIT section is freed after boot, so calling cleanup later crashes.

24. **`/proc`:** `TmfsCreateProcFilesystem` is not declared in `tmfs.h`, files are static snapshots (not generated on read), and `_snprintf` returning -1 on truncation is used as a length. `TmfsReadDirectory` keeps a raw `DirCurrent` pointer between calls, which dangles if the directory changes.

## Suggested fix order

1. Apply the compile patch (A and item 8).
2. File size cap and overflow checks (item 6).
3. Free everything with the tag it was allocated with, and give pipes a proper close path (13, 17).
4. Real timestamps (16).
5. Make the fd table per-process and take references (7).
6. Reference-count-safe unlink, rmdir, and rename (9).
7. Blocking pipes, correct ioctl numbers, correct `termios` layout (18, 19, 12).
8. CSPRNG for `/dev/urandom` (10).
