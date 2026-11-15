# Design: Linux fork, vfork, clone, execve, wait4 (ladder L2)

**Status:** Approved by the owner on 2026-11-12. Steps 1 to 3 of section 9
are implemented and booted: fork, fork-like clone, vfork as fork, wait4,
waitid, exit status (`ntoskrnl/tmabi/tmabi_linux_fork.c`, test
`tests/linux-abi/l2_fork.c`, 30 of 30 on TimeOS and on real Linux) and the
execve rewrite (`ntoskrnl/tmabi/tmabi_linux_exec.c`, test
`tests/linux-abi/l3_exec.c`, 12 of 12 on both). Steps 4 and 5 (signals across
processes, threads) are not started. Differences from the text below are
listed in sections 11 and 12.

## 1. Is fork the right way?

Yes. Every alternative still needs a call that returns twice or creates a
copy of the caller:

| Option | Why not |
|--------|---------|
| Only `posix_spawn`, no fork | busybox `sh`, bash, make, and most daemons call `fork` or `vfork` directly. Not "unmodified binaries". |
| `vfork` only (NOMMU-style busybox) | Needs a custom busybox build, breaks bash and everything else. Still needs the child to run on the parent's memory, which is half of fork anyway. |
| Emulate fork in user space (Cygwin style: create process, copy memory by hand) | Slow (copies everything), fragile, and impossible for static binaries that make raw syscalls. |
| **Kernel fork using the existing NT clone path** | **Recommended.** The memory manager already does copy-on-write cloning. |

What already exists in this tree (verified by reading the code):

- `nvs/proc/clone.c`: `MiCloneAddressSpace` clones a whole address space
  copy-on-write, with a COW fault handler (`MiCloneFault`) and rollback.
- `nvs/nt/ntprocess.c`: `MmInitializeProcessAddressSpace(Process, ProcessClone, ...)`
  uses it when a parent is given and no section.
- `ps/process.c`: `PspCreateProcess` takes that path when
  `NtCreateProcessEx` is called with a parent process and **no section handle**.
  This is NT's own fork primitive (what `RtlCloneUserProcess` uses on Windows).
- `tmfs/tmfs_fd.c`: `TmfsCopyFdTable` already clones a descriptor table with
  references.

So fork is mostly "call the NT primitive correctly, then copy the Linux state
and start one thread at the right place".

## 2. Why the old code had to be removed

The previous `TmLinuxFork` created the child's thread with
`PsCreateSystemThread`, starting at the parent's **user** RIP. A system thread
runs in kernel mode, so the child would have executed user code with kernel
privileges (or crashed the machine). It is disabled (`-ENOSYS`) as of
2026-11-09.

## 3. fork (syscall 57)

1. `NtCreateProcessEx(&Child, PROCESS_ALL_ACCESS, NULL, NtCurrentProcess(),
   0, NULL /* section */, NULL, NULL, 0)`: COW copy of the address space.
   Handles: not inherited (Linux processes do not use NT handles for files).
2. Personality: `TmAbiInitializeProcess` already copies the parent's
   personality. Allocate the child's `TM_LINUX_PROCESS_DATA`, copy the parent's,
   then fix: new fd table (`TmfsFdTableClone`), cwd reference +1, `ParentProcessId`,
   empty child list, pending signals cleared, `DynLinkContext` cloned or rebuilt.
3. Register state: the child must resume at the instruction after `syscall`
   with **every** register equal to the parent's except `rax = 0`.
   - Volatile registers come from the trap frame (now complete: `r10` is saved
     and Linux returns restore `rdi rsi rdx r8 r9 r10`, fixed 2026-11-10).
   - Non-volatile registers (`rbx rbp r12-r15`) are not in the syscall trap
     frame. Get them with `PsGetContextThread(current, UserMode context)`,
     which recovers them by unwinding, as NT does for `NtGetContextThread`.
   - `rcx`/`r11` are clobbered by `syscall` anyway.
4. Thread: create the child's first thread with that `CONTEXT` through the
   normal user-thread path (`PspCreateThread` with a context and a dummy
   `INITIAL_TEB`). `PspUserThreadStartup` now skips the ntdll startup APC for
   Linux processes (fixed 2026-11-10), so the thread goes straight to user
   mode at the given RIP.
5. TLS: copy `FsBase`; the context-switch hook (added 2026-11-10) loads it
   into `MSR_FS_BASE` for the child.
6. Parent returns the child's PID. The PID is the NT process id (what
   `getpid` already returns).

## 4. vfork (58), and clone with CLONE_VM | CLONE_VFORK (2026-11-13)

Phase 1 was "same as fork". That is not enough: glibc's `posix_spawn` (and
so `system` and `popen`) and busybox's `spawn()` run the child with
`CLONE_VM | CLONE_VFORK` and learn of a failed `execve` through a variable
the child writes in the borrowed memory. With a private copy the parent
never saw it: `posix_spawn` of a missing program "succeeded".

What is done now (`tmabi_linux_fork.c`, `TM_LINUX_VFORK`):

1. The child is the usual copy-on-write clone (NT cannot give two
   processes one address space).
2. The parent sleeps until the child calls `execve` (at its point of no
   return) or exits; a signal does not end the sleep (it is delivered
   afterwards), the end of the parent does.
3. Before the parent is let go, every writable page of the child that
   differs from the parent's is copied into the parent (the child's own
   TEB excepted). So the parent sees exactly what it would have seen with
   shared memory: the error variable, and whatever the child wrote on the
   parent's stack.

Limits: mappings the child creates or removes are not mirrored (vfork(2)
forbids that anyway). The comparison costs time proportional to the
writable memory of the process at each spawn (a few megabytes for a shell).
A child killed by a signal releases the parent without copying.

`CLONE_VM` without `CLONE_VFORK` or `CLONE_THREAD` stays `-ENOSYS`.

## 5. clone (56)

- Flags equivalent to fork (`SIGCHLD`, no `CLONE_VM`): same as fork, plus
  `CLONE_CHILD_SETTID`, `CLONE_CHILD_CLEARTID`, `CLONE_PARENT_SETTID`.
- `CLONE_VM | CLONE_THREAD | ...` (pthreads): new thread in the **same**
  process with the given stack and TLS. Needs FS base per **thread**, not per
  process: move `FsBase` into per-thread Linux data. This is needed for
  glibc and musl threads (L3), not for busybox, so it comes second.
- Anything else (`CLONE_NEWNS`, etc.): `-EINVAL` until namespaces (L8).

## 6. execve (59), rewrite

The current code modifies the caller's argv/envp arrays in place, and
reads them after the new image is already mapped. New order:

1. Copy filename, argv and envp into kernel memory (bounded: 2 MB total, like
   Linux `ARG_MAX` rules).
2. Resolve and read the ELF from TMFS (or the NT file system later).
3. Tear down the user address space: unmap all user VADs (keep the PEB/TEB
   the NT side needs).
4. Load the ELF with `TmAbiLinuxLoadImage` (already keeps fds, cwd and
   identity across exec, closes `O_CLOEXEC`).
5. Build the stack with the shared argv builder (`TmLinuxBuildArgBlock`
   style, written for process start on 2026-11-10).
6. Set `Frame->Rip`/`Rsp`, clear all other registers, reset signal handlers
   to default except ignored ones, reset `FsBase` to 0.
7. Point of no return is step 3: before it, failures return `-errno` to the
   caller; after it, failure kills the process with `SIGSEGV` (same as Linux).

## 7. exit, wait4, SIGCHLD

- Exit status encoding: `wait4` must return Linux status words
  (`(code & 0xff) << 8` for exit, signal number for kill). Store it in the
  child's Linux data at exit; NT exit status keeps the raw value.
- The parent keeps a list of children (already exists:
  `ChildProcesses`). A child that exits becomes a zombie until reaped:
  keep a reference to its `EPROCESS` until `wait4` collects it.
- `wait4(-1)`, `wait4(pid)`, `WNOHANG`; wait on the child process objects
  (`KeWaitForMultipleObjects`, alertable so signals interrupt with `-EINTR`).
- On exit send `SIGCHLD` to the parent.
- Orphans: reparent to PID 1 equivalent (whoever is the session's init; for
  now, nobody reaps and the zombie is released when the parent exits).

## 8. Signals (implemented 2026-11-12)

Code: `ntoskrnl/tmabi/tmabi_linux_signal.c` (sending, delivery, job control,
`rt_sigreturn`), `tmabi_linux_process.c` (the frame), `ke/amd64/trap.S` (the
return path). Tests: `tests/linux-abi/l4_signal.c` (frames), the `kill`,
`trap`, `wait` checks of `bb_test.sh`, and the terminal session
(`term_script.txt`) for job control.

### Sending

`kill`, `SIGCHLD` from a child that ended or stopped, `SIGPIPE`, and the
terminal's Ctrl-C/Ctrl-Z/`SIGTTIN`/`SIGTTOU`/`SIGHUP`/`SIGWINCH` all go
through one function. What happens is decided on the sender's side:

| Target's situation | What the sender does |
|--------------------|----------------------|
| `SIGKILL`; or not blocked, no handler, default action "terminate" | Records the signal as the wait status and terminates the target at once |
| `SIGSTOP`; or not blocked, no handler, `SIGTSTP`/`SIGTTIN`/`SIGTTOU` | Stops the target (`PsSuspendProcess`), wait report and `SIGCHLD` to the parent unless it set `SA_NOCLDSTOP` |
| `SIGCONT` | Continues a stopped target (`PsResumeProcess`), wait report and `SIGCHLD`; then as below if it has a handler |
| Blocked | Sets the pending bit (seen by `signalfd`, delivered when unblocked) |
| Ignored (`SIG_IGN`, or default action "ignore") | Nothing |
| Has a handler | Sets the pending bit and alerts the target's thread, which ends a blocking system call with `-EINTR` |
| Ended, not yet reaped (zombie) | Nothing, returns 0; reaped: `-ESRCH` |

A process group is signalled as one event: members that catch the signal
get it marked pending first, then the members it ends or stops are ended or
stopped, then the catchers are woken. Without that, on two processors a
shell saw its job die of `SIGINT` before its own `SIGINT` arrived and exited
instead of running its trap.

`kill(-1, sig)` reaches every Linux process except the caller and init
(Dinit, recorded when the kernel starts it).

### Delivery and the frame

The target delivers its own pending signals before a system call is
dispatched (the handler runs first and the call is made again afterwards)
and after it (with `SA_RESTART` for `read`, `write`, `readv`, `writev`,
`wait4`, `waitid`).

The frame is the Linux x86-64 `rt_sigframe`: return address, `ucontext`
(`uc_mcontext` = `struct sigcontext` with every general register, `uc_sigmask`),
`siginfo`, and a 512-byte `fxsave`-layout FPU area with `xmm0`-`xmm15` and
`mxcsr`. Handlers can read and change it (`l4_signal` moves `rip`).

`rt_sigreturn` restores everything a Linux system call preserves: the
general registers through the trap frame (the entry code already keeps
`rbx`, `r12`-`r15` there for `fork`), `xmm0`-`xmm5` and `mxcsr` through the
trap frame, and `xmm6`-`xmm15` through a per-process block that the Linux
return path loads when the trap frame is marked `0x4D`. Before this, a
handler that used SSE registers (any C code may) corrupted the interrupted
program: busybox `sh` crashed at random after `SIGCHLD` handlers started
running. The system call entry now clears the marker byte for every call,
NT ones included, so an NT system call can never take the Linux return path
(a stale `0x4D` in an NT trap frame crashed the kernel once during this
work).

### Delivery at any time (2026-11-12)

A signal sent to a process that is running user code (a loop with no system
calls) now interrupts it, as on Linux:

1. The sender marks the signal pending and queues a small kernel APC to the
   target's thread (`TmLinuxKickThread`). A kernel APC reaches the thread
   wherever it is: on another processor through an interprocessor
   interrupt, at its next context switch if it is waiting to run, or in the
   kernel during a wait.
2. The APC routine asks for a pass through `KiInitiateUserApc` before user
   code runs again (`KeTmRequestUserReturn` sets the thread's
   `UserApcPending`; every return to user mode already checks it). The APC
   interrupt itself now checks it on its way out, which it did not before.
3. `KiInitiateUserApc` saves the callee-saved registers in a
   `KEXCEPTION_FRAME` and calls `KiDeliverApc` with it. For a Linux process,
   `KiDeliverApc` clears the request and calls `TmLinuxReturnToUser`. The
   interrupt's trap frame (volatile registers, `rbp`, `rip`, `rsp`, flags,
   `xmm0`-`xmm5`, `mxcsr`) and the exception frame (`rbx`, `rsi`, `rdi`,
   `r12`-`r15`, `xmm6`-`xmm15`) together are the whole user context; the
   handler frame is built from them, and both are changed to enter the
   handler. If the thread was in a system call, the frame is the system
   call's and delivery works as on its normal way out.

`rt_sigreturn` from such a frame must give back `rcx` and `r11` too, which
`sysret` cannot: the Linux return path now leaves with `iretq` after
`rt_sigreturn` (marker `0x4D`).

Two old assumptions had to go:

- Interrupt entry from user mode now clears the marker byte (an interrupt
  frame sits at the same place on the kernel stack as a system call frame
  and must not look like a Linux one).
- `KiSystemServiceExit`, when a user APC is pending, rewrote the volatile
  registers of the trap frame for NT's user APC dispatcher. For a Linux
  system call that destroyed `rdx`, `r8`-`r10` and `xmm0`-`xmm5`, which Linux
  keeps; it showed up as busybox ending its test early. Linux frames now
  skip that rewrite.

In an alertable wait the request ends the wait like an alert
(`STATUS_USER_APC`, `-EINTR`), which is what a pending signal should do.

**CPU exceptions** use the same builder: `KiDispatchException` has both
frames, so a `SIGSEGV`, `SIGFPE`, `SIGILL`, `SIGBUS` or `SIGTRAP` handler
gets the full context and Linux's `siginfo` (`si_code`, `si_addr`) and
`sigcontext` (`trapno`, `err`, `cr2`), and `rt_sigreturn` restores all of it
(a handler can skip the faulting instruction). A fault whose signal is
blocked, ignored or has no handler ends the process with that signal.

Tests (`tests/linux-abi/l4_signal.c`, same results on real Linux): a child
signals the parent while it spins on a memory flag with known values in
all 15 general registers, `xmm0`-`xmm15` and `mxcsr`; all come back. Faults:
read of an unmapped page, write to a read-only page, division by zero,
`ud2`.

### Not done

- Alternate signal stacks (`sigaltstack`, `SA_ONSTACK`), real-time signal
  queues, `siginfo` beyond `si_signo`, threads (one thread per process is
  assumed everywhere).

## 8b. Prerequisites already done (2026-11-10, verified by booting busybox)

- Linux threads start directly at the given RIP (no ntdll startup APC).
- Syscall return preserves every register except `rax rcx r11`; `r10` saved
  at entry.
- FS base stored in `EPROCESS.AbiFsBase` and restored on every return to user
  mode and on context switch. Fork copies it.
- CPU exceptions become Linux signals.
- `mprotect`/`munmap` are real (fork tests will need them).

## 9. Implementation order (each a branch and PR)

1. fork (sections 3) + wait4 + exit status (7). **Test:** L0-style test that
   forks, child writes to a pipe and exits 7, parent reads and `wait4`s status
   `7 << 8`. Differential against real Linux.
2. execve rewrite (6). **Test:** busybox `sh -c "ls /"` runs `ls` as a child.
3. vfork = fork (4). **Test:** busybox `sh -c "ls / | grep System"`.
4. Cross-process signals and SIGCHLD (8). **Test:** `sleep 5 & kill %1`.
5. clone threads (5) with per-thread FS base. **Test:** musl and glibc
   pthread create/join.

## 10. Risks

- `PsGetContextThread` unwinding for the current thread inside a syscall:
  must be verified on this NVS build; if it does not recover non-volatiles,
  the fallback is to save `rbx rbp r12-r15` in the Linux syscall entry path
  (a few `mov`s in `KiSystemCallEntry64`, Linux personality only).
- Fork cost: `MiCloneAddressSpace` walks every PTE. Measure fork+exec latency
  against Linux in the same VM (AGENTS.md section 9 test 7).
- Handles: an NT process clone may inherit kernel handles; Linux children
  must not see the parent's NT handles. Use `InheritObjectTable = FALSE`.

## 11. What step 1 actually does (2026-11-12)

- Non-volatile registers: the unwinding idea in section 3 was not needed.
  The syscall entry code (`ke/amd64/trap.S`) stores `rbx` in the trap frame's
  `Rbx` field and `r12`-`r15` in its home slots, for every syscall. The fork
  code reads them from there.
- `PspCreateProcess` refused to clone a parent without an image section. A
  Linux process started by the kernel (Dinit) has none, so that check now lets
  non-NT personalities through.
- The process and thread are created with the thread's previous mode set to
  kernel for the duration (as a `Zw` call does), so the handles are kernel
  handles and never appear in the Linux process.
- `exit` (60) was terminating a "system thread" and never ended the process.
  It now ends the process, like `exit_group`, because a process has one thread.
- SIGCHLD: becomes pending in the parent when the parent has it blocked
  (signalfd users such as Dinit). A SIGCHLD handler is not run (section 8).
- wait4: `pid` 0 is treated as -1; `pid < -1` is `-ECHILD`; rusage is zeros;
  it polls every 10 ms. A child killed by the kernel is still reapable (its
  status is taken from the NT exit status).
- Orphans are released when their parent exits; they are not reparented.
- SSE registers: fixed on 2026-11-12. The syscall entry stores `xmm0`-`xmm5`
  in the trap frame and the Linux return path loads them back, so every Linux
  syscall now preserves them. For fork, `xmm0`-`xmm5` come from the trap
  frame and `xmm6`-`xmm15` are recovered by unwinding the kernel stack to the
  syscall entry; `KiInitializeContextThread` passes the floating-point part
  of the context through for Linux processes. The x87 stack is not copied.
- Not measured yet: fork cost (section 10).

## 12. What the execve rewrite does (2026-11-12)

Follows section 6. Details that are not in it:

- Tear-down walks the user address space with `ZwQueryVirtualMemory` and
  frees or unmaps every allocation except the block holding the current
  thread's TEB and the kernel's shared data page.
- The image is checked with the personality's own probe (ELF64, x86-64,
  `ET_EXEC` or `ET_DYN`) before the tear-down, so a non-ELF file gives
  `-ENOEXEC` and the caller survives. Other errors: `-ENOENT`, `-EACCES`
  (directory, or no execute bit), `-EFAULT`, `-E2BIG`.
- Limits: 256 arguments, 256 KiB of argument plus environment strings (the
  initial stack is 1 MiB), 64 MiB image.
- The stack builder used at process start (`TmLinuxSetupStack`) now takes an
  optional argv and environment block; process start from the NT side still
  passes a command line and gets the default environment.
- Not supported: `#!` scripts (`-ENOEXEC`; shells handle that themselves),
  images outside TMFS, `execveat`.
- Callee-saved registers (`rbx`, `r12`-`r15`) keep the old program's values
  across execve instead of being zeroed. No program may rely on them.

Related fixes made with it:

- A Linux process started from an NT process now gets an empty address space
  (`PSP_CREATE_FLAGS_EMPTY_ADDRESS_SPACE`) instead of a clone of the NT
  parent's. Such a process has no PEB; `NtCreateUserProcess` says so with
  `PS_CREATE_OUTPUT_TM_FOREIGN_ABI` and kernel32 `CreateProcess` skips the
  Win32-only steps (console inheritance, the notification to csrss).
- The process manager calls the personality's `ProcessDestroy` when the last
  thread exits (`TmAbiProcessExit` in `PspExitProcess`). That hook is now the
  only place Linux per-process state is released, so a process ended by a
  signal or by the kernel closes its descriptors and is reapable.
