# Design: ABI Personality Framework

**Status:** Proposal (not approved, not implemented)
**Suggested location:** `docs/design/abi-personality.md`
**Owner approval required before any implementation.**

## 1. Purpose

Today an NT-style kernel assumes every process speaks one ABI: the NT system call interface, with PE images, and Win32 layered on top in user space. We want a process to speak one of several ABIs (NT, Linux, later Mach-O and others) with each one a first-class citizen, not a translation hack.

An **ABI personality** is the bundle of everything that makes a process look like it belongs to a particular OS:

- how its executable is recognized and loaded
- how it enters the kernel (instruction, registers, syscall numbers)
- what its syscall table does
- its process, thread, signal, and exit semantics
- its view of the filesystem, devices, and identity
- its user-space runtime expectations (aux vector, TLS setup, etc.)

## 2. Important caveat for the implementing agent

This document uses generic NT terms (EPROCESS, ETHREAD, the system service table, the syscall entry stub). **LiberNT's actual names, structure layouts, and code paths must be confirmed by reading the source first.** Step 1 of the implementation plan is to write down the real equivalents in `docs/ARCHITECTURE_NOTES.md`. If this design conflicts with what the code actually does, stop and report rather than forcing it.

## 3. Goals and non-goals

**Goals**
- A registration interface so a personality is a self-contained module.
- Loader selection by file signature (magic bytes), not by file extension.
- Per-process syscall dispatch with minimal overhead for the existing NT path.
- Existing PE/Win32 behavior unchanged. No regressions.
- Linux personality as the first non-NT implementation.
- Clean separation: Linux code lives in its own directory and does not leak into NT paths.

**Non-goals (for the first version)**
- Mixed-ABI single processes (one process, two ABIs).
- Full Linux compatibility. The framework only needs to support the Phase 1 milestone.
- Cross-personality process creation semantics beyond the minimum (see section 9).

## 4. Core abstraction

Each personality implements a descriptor. Pseudocode (adapt to LiberNT's C conventions):

```c
typedef struct ABI_PERSONALITY {
    ULONG                  Version;        // framework ABI version
    const char            *Name;           // "nt", "linux", "macho"
    ULONG                  Id;             // stable numeric id

    // Image recognition and loading
    BOOLEAN (*Probe)(const UCHAR *Header, SIZE_T Length);   // magic check
    NTSTATUS (*LoadImage)(PABI_LOAD_CONTEXT Ctx);           // map image, build stack, set entry
    NTSTATUS (*Exec)(PABI_EXEC_CONTEXT Ctx);                // execve-style replace (if supported)

    // Process and thread lifecycle hooks
    NTSTATUS (*ProcessCreate)(PEPROCESS Process, PABI_CREATE_CONTEXT Ctx);
    void     (*ProcessDestroy)(PEPROCESS Process);
    NTSTATUS (*ThreadCreate)(PETHREAD Thread);
    void     (*ThreadDestroy)(PETHREAD Thread);

    // System call entry
    void     (*SyscallDispatch)(PKTRAP_FRAME Frame);        // called from the common entry stub

    // Exceptions and signals
    NTSTATUS (*DeliverException)(PETHREAD Thread, PEXCEPTION_RECORD Rec, PKTRAP_FRAME Frame);

    // Environment
    NTSTATUS (*BuildNamespace)(PEPROCESS Process, PNAMESPACE_VIEW *View);  // see filesystem design
    ULONG    Flags;                                         // capabilities, e.g. ABI_FLAG_NO_WIN32
} ABI_PERSONALITY, *PABI_PERSONALITY;
```

Registration:

```c
NTSTATUS AbiRegisterPersonality(PABI_PERSONALITY P);
PABI_PERSONALITY AbiLookupById(ULONG Id);
PABI_PERSONALITY AbiProbeImage(const UCHAR *Header, SIZE_T Length);
```

The kernel keeps a small static table. The NT personality is registered at boot and is the default. Others are registered at boot or as loadable modules (static linking first, loadable later).

## 5. Where the personality lives on a process

Add one field to the process structure:

```c
PABI_PERSONALITY AbiPersonality;   // never NULL; defaults to NT personality
PVOID            AbiProcessData;   // personality-private per-process state
```

And one to the thread if needed (`AbiThreadData`) for things like Linux TID, robust futex list, and signal mask.

Rules:
- Set once at process creation, after image probing.
- Inherited by children by default (for fork-like creation), replaced on exec.
- Never changed on a running process except via exec.

## 6. System call dispatch

This is the performance and risk center.

**Approach: one common entry, per-process dispatch.**

1. The existing architecture-specific syscall entry stub stays the single entry point.
2. On entry, read the current thread's process personality pointer.
3. Fast path: if the personality is NT, jump into the existing NT dispatch with no added work beyond one pointer compare.
4. Otherwise call `Personality->SyscallDispatch(Frame)`.

Considerations the implementer must handle:
- **Different entry instructions and conventions.** Linux x86-64 uses `syscall` with the number in RAX and arguments in RDI, RSI, RDX, R10, R8, R9. NT uses a different register convention. Because both use the `syscall` instruction on x86-64, the common stub must dispatch before assuming anything about registers.
- **Return convention.** Linux returns negative errno in RAX. NT returns NTSTATUS. Each personality owns its own return format.
- **Frame preservation.** Linux expects `syscall` to clobber only RCX, R11, and RAX. Verify the NT stub does not corrupt additional registers on the Linux path.
- **User-mode stack and TLS.** Linux uses FS base for TLS (set via `arch_prctl`). Make sure context switch preserves it per thread.
- **Signals.** Linux signals are delivered by building a signal frame on the user stack and returning to a handler, then `rt_sigreturn`. This differs from NT's APC and exception model. The Linux personality owns this entirely; do not try to unify it with NT exceptions in v1.

## 7. Image loading and selection

Selection flow when creating a process from a file:

1. Read the first page of the file.
2. Ask each registered personality's `Probe` in priority order.
   - `MZ` header with valid PE: NT personality.
   - `\x7FELF`: Linux personality.
   - Mach-O magic: Mach-O personality (later).
   - Script `#!` lines: resolved by exec logic inside the active personality.
3. First match wins. If none match, fail with a clear error.

Each personality's `LoadImage` is responsible for mapping segments, setting up the initial stack, and computing the entry point. The Linux personality must build the auxiliary vector (AT_PHDR, AT_ENTRY, AT_RANDOM, AT_PAGESZ and others) correctly or glibc will misbehave later.

## 8. Identity and namespace

The personality's `BuildNamespace` hook produces the process's filesystem and device view. For v1 this is minimal:

- NT personality: unchanged existing object namespace behavior.
- Linux personality: a root containing the temporary in-memory Linux layout from Phase 2.

The full per-process namespace design is out of scope here. Keep the hook so the later work has a place to plug in.

## 9. Cross-personality concerns (decide before building)

These need explicit owner decisions. The agent should list options and recommend, not decide silently.

1. **Can a Linux process launch a Windows EXE, and vice versa?** Proposed v1 answer: yes, via exec, and the new process takes the personality of the new image. Stdio handles are inherited.
2. **Shared object visibility.** Can a Linux process hold an NT handle? Proposed v1: no. Defer until the unified handle table design exists.
3. **Process listing.** A single process table across all personalities, with the personality shown as an attribute.
4. **Security identity mapping.** Linux UID/GID versus NT SIDs. Proposed v1: Linux processes run with a fixed mapped identity; real mapping later with the capability model.

## 10. Implementation plan

Each step is its own branch and PR into this fork. Do not start a step until the previous one is merged and the owner approves.

1. **Recon (no code).** Document how LiberNT currently: enters syscalls, selects the service table, creates processes, loads PE images, and handles thread context and FS/GS base. Record names and file paths.
2. **Framework skeleton.** Add the descriptor, registry, and the `AbiPersonality` field. Register an NT personality that wraps existing behavior. **Acceptance:** system boots and existing PE programs run identically. No Linux code yet.
3. **Dispatch hook.** Add the personality check in the syscall entry with the NT fast path. **Acceptance:** no measurable slowdown on an NT syscall microbenchmark (record numbers before and after).
4. **Loader selection.** Route process creation through `AbiProbeImage`. **Acceptance:** PE images still load; unknown formats fail cleanly.
5. **Minimal Linux personality.** Register `linux`, with `Probe` for ELF, a static ELF loader, and a dispatcher implementing only `write` (1) and `exit_group` (231). **Acceptance:** a static no-libc hello world prints and exits, and exit codes propagate.
6. **Expand to busybox.** This leaves the scope of this document; proceed per Phase 2 of AGENTS.md.

## 11. Testing

- Boot smoke test in QEMU after every step (CI).
- A regression suite of PE test programs that must pass unchanged.
- For Linux: compare behavior of each test against real Linux output (`strace` and exit codes).
- Negative tests: corrupt ELF, truncated PE, wrong architecture, empty file. None may crash the kernel.
- Fault tests: invalid syscall numbers and bad user pointers on the Linux path must return `-ENOSYS` / `-EFAULT`, never fault the kernel. Every user pointer access must be validated and probed.

## 12. Risks

| Risk | Mitigation |
|------|-----------|
| Syscall stub changes break NT processes | Fast path kept identical; benchmark and regression tests per step |
| Register or TLS state corrupted across context switch | Explicit per-thread save/restore tests for FS base and extended state |
| Kernel crash from bad user pointers in new syscalls | Mandatory probe-and-copy helpers; fuzz the dispatcher |
| Scope creep into full Linux compat inside this framework | Framework steps (2 to 4) must be merged before any Linux syscall work |
| Hidden dependencies on NT-only assumptions in LiberNT | Recon step 1, report findings before coding |
| License contamination (GPL code copied in) | Implement from specs and headers only, log sources in `docs/THIRD_PARTY.md` |

## 13. Open questions for the owner

1. Static linking of personalities only in v1, or loadable modules from the start?
2. Is 32-bit support (x86 Linux, WOW64-style) in scope, or x86-64 only?
3. Are other architectures (ARM64) planned? This affects how the entry stub is abstracted.
4. Preferred name for the project, for use in code prefixes (the examples use `Abi*`).
