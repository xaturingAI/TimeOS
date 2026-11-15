# Design: Linux threads, futex, per-thread signals (proposal)

Status: **approved by the owner on 2026-11-12** ("if a package needs musl
then it can use it; glibc with the dynamic loading"): both C libraries are
targets. Section 6 records the decisions made while implementing.

Why now: dynamically linked programs (glibc and musl), bash with some
builtins, coreutils' `sort --parallel`, Dinit's helpers, and every desktop
program create threads or at least call `futex`. Static busybox does not, so
it works today without them.

## 1. What a Linux thread is, and what TimeOS has

A Linux thread is a task made with `clone(CLONE_VM | CLONE_FS | CLONE_FILES |
CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM | CLONE_SETTLS |
CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID, stack, &ptid, &ctid, tls)` (the
glibc and musl `pthread_create` flags). It shares the address space, file
descriptors, working directory and signal handlers; it has its own thread id
(`gettid`), FS base (TLS), signal mask and pending signals.

NT already has exactly the "same address space, own registers" part: an NT
thread in the same process. So a Linux thread is an **NT thread of the same
EPROCESS**, not a new process. Process-wide Linux state stays in
`TM_LINUX_PROCESS_DATA`; per-thread state moves to a new
`TM_LINUX_THREAD_DATA` hung off the ETHREAD.

## 2. Changes

### 2.1 Per-thread data (`ETHREAD.AbiThreadData`, new field)

- Thread id (the NT thread id; the main thread's equals the process id, as
  on Linux: the process id is given to the first thread).
- FS base. Today `EPROCESS.AbiFsBase` is per process and restored on context
  switch (`ke/amd64/thrdini.c`); it moves to the thread, which is also what
  the NT side does for its own TEB.
- Signal mask, pending signals (thread-directed), `SuspendMask`,
  `SigreturnState`, `clear_child_tid` address.

Process-wide: handlers, process-directed pending signals, job-control
state, descriptors, cwd, umask.

### 2.2 `clone` with `CLONE_VM | CLONE_THREAD`

`PspCreateThread` in the calling process with the caller's user context
(same capture as fork: trap frame + callee-saved registers), `rsp` = the
given stack, `rax` = 0, FS base = `tls`. Write the thread id to `ptid`/`ctid`
as asked. Other flag combinations: only the ones glibc and musl use; the rest
`-EINVAL` (unsupported mixes) or `-ENOSYS` (namespaces), logged.

Thread exit (`exit`, not `exit_group`): write 0 to `clear_child_tid` and
`FUTEX_WAKE` it (this is how `pthread_join` works), then end the NT thread.
`exit_group` ends every thread (already: `PsTerminateProcess`).

### 2.3 `futex`

The core of all Linux locking. Needed operations, in order: `FUTEX_WAIT`,
`FUTEX_WAKE` (with `FUTEX_PRIVATE_FLAG`), `FUTEX_WAIT_BITSET` (with absolute
`CLOCK_MONOTONIC`/`CLOCK_REALTIME` timeouts), `FUTEX_WAKE_BITSET`,
`FUTEX_REQUEUE`/`FUTEX_CMP_REQUEUE`, `FUTEX_WAKE_OP`. Priority-inheritance
futexes (`FUTEX_LOCK_PI`) later.

Implementation: a hash table of wait queues keyed by (address space, user
address); for shared futexes (no PRIVATE flag) keyed by (section/page,
offset) once shared file mappings exist. `FUTEX_WAIT` reads the word under
the bucket lock, compares, queues, waits alertably (so signals interrupt it:
`-EINTR`), then dequeues. `FUTEX_WAKE` wakes up to N waiters with a matching
bitset. No polling (today's code polls).

### 2.4 Signals with threads

- `kill`/`tgkill`/`tkill`: process-directed signals go to any thread that
  does not block them (prefer the one in a system call); thread-directed ones
  to that thread.
- Fatal signals and stops act on the whole process (already: whole-process
  terminate and suspend).
- The delivery hooks (`TmLinuxSignalsBeforeSyscall`/`AfterSyscall`) take the
  thread's mask and pending set.

### 2.5 What changes elsewhere

- `fork` from a threaded process copies only the calling thread (Linux rule).
- `execve` from a threaded process ends the other threads first.
- `/proc/<pid>/task/<tid>/`, `Threads:` in `status`.
- `set_robust_list` (glibc calls it at start): store the head; on thread
  death walk it (robust mutexes). Until then `-ENOSYS` stays (glibc copes).

## 3. Order of work (each a reviewable step with tests)

1. `futex` proper (wait queues, wake, bitset, timeouts, requeue). Test:
   freestanding program with two processes sharing a page? No shared memory
   yet, so step 1 is tested together with step 2.
2. Per-thread data, FS base per thread, `clone` threads, `gettid`, thread
   exit with `clear_child_tid`. Test: freestanding `l5_threads.c` (create,
   join through futex, TLS per thread, exit codes), and static musl
   `pthread` test on real Linux and TimeOS.
3. Thread-directed signals, `tgkill`, `tkill`, `rt_sigtimedwait` per thread.
4. `fork`/`execve` rules for threaded processes, `/proc` task directories.

## 4. Risks

- The FS base move touches the context-switch code (`thrdini.c`) and the
  syscall return path; WoW64 and NT threads must stay as they are.
- NT thread creation charges quota and makes a TEB; Linux threads do not
  need the TEB but NT code paths expect one. Keep it (as for the main
  thread now).
- Two processors are already in use (QEMU `-smp 2`); every lock order in
  the Linux personality has to hold with real parallel threads of one
  process. The single-thread assumptions are marked in the code ("one
  thread per process is assumed").

## 5. Open questions for the owner

1. Approve this plan and the order?
2. musl first or glibc first for the thread tests (static musl is simpler;
   glibc needs dynamic loading, ladder L3)?

## 6. Decisions made while implementing (2026-11-12)

- **Thread data**: `ETHREAD` gets three appended fields (`AbiThreadData`,
  `AbiFsBase`, `AbiFsBaseValid`), like the `EPROCESS` ones; no existing
  offset moves. `TM_LINUX_THREAD_DATA` holds the Linux thread id, the
  `clear_child_tid` address, the signal mask, thread-directed pending
  signals, the `rt_sigsuspend` mask and the `rt_sigreturn` register block.
  The first thread of a process gets its data when it first enters the
  Linux personality; `clone` threads get it before they start.
- **Thread ids**: the first thread's Linux id is the process id (as on
  Linux, so `gettid() == getpid()` in a single-threaded program); other
  threads use their NT thread id (same number space as process ids, so no
  collision).
- **FS base** (TLS) is per thread: the context switch, the interrupt return
  and the Linux system call return load it from the thread. The process
  fields stay for compatibility and are no longer read.
- **Thread exit**: a new personality hook `ThreadExit`, called from
  `PspExitThread` for every thread however it ends, releases the thread
  data. For `exit` (not `exit_group`) the `clear_child_tid` word is set to 0
  and woken with a futex wake, which is how `pthread_join` learns of it.
- **futex**: one global hash of wait queues keyed by (process, address) for
  private futexes; shared futexes are keyed the same way until shared
  memory exists (they then work between threads, not between processes).
  Waiters sleep on a per-waiter event, alertably, so signals end the wait
  with `-EINTR`. Operations: `WAIT`, `WAKE`, `WAIT_BITSET`, `WAKE_BITSET`,
  `REQUEUE`, `CMP_REQUEUE`, `WAKE_OP`; `FUTEX_CLOCK_REALTIME`; absolute
  timeouts for the bitset forms. PI futexes stay `-ENOSYS`.
- **Signals**: the mask and `rt_sigreturn` state move to the thread. A
  process-directed signal is pending on the process and is taken by the
  first thread that does not block it; the kick goes to such a thread. A
  default action (end, stop) applies when at least one thread does not
  block the signal. `tgkill`/`tkill` direct a signal at one thread.
- **exec** in a threaded process ends the other threads first; **fork**
  copies only the calling thread (its mask, its FS base).
- **Every return to user mode loads the thread's FS base.** That is the
  context switch, the Linux system call return, and every trap exit built
  from `ExitTrap` (`sdk/include/asm/trapamd64.inc`). The HAL builds its clock
  and profile interrupt entries from the same macro but was compiled without
  `ENABLE_ABI_PERSONALITY`, so those three entries returned to user mode
  without the reload. Kernel code that runs in between can load the FS
  selector (the kernel's exception unwinding, `RtlRestoreContext`, does), which
  resets the base to 0; glibc then faulted on `%fs:0x28`, the
  stack-protector canary (found 2026-11-13 with a per-CPU record of the last
  FS write, rare: about one run in three, in the spawn stress loop). The HAL
  now gets the define too (`hal/halx86/CMakeLists.txt`). Any new trap entry
  must use the macro, with the define.
- **Tests**: `tests/linux-abi/l5_threads.c` (freestanding: raw `clone` and
  `futex`, exact checks, run on real Linux as the reference) and a static
  glibc `pthread` program. A musl test follows when LinuxBase provides a
  musl toolchain (no `musl-gcc` on the build host).
