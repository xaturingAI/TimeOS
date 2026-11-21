/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_fork.c
 * PURPOSE:         Linux personality fork, wait4 and exit status tracking
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/linux-fork.md, sections 3, 4, 5 (fork-like clone only)
 * and 7. Written from fork(2), clone(2), wait4(2) and the design document.
 *
 * fork is the NT clone primitive (a process created with a parent and no
 * image section gets a copy-on-write copy of the parent's address space)
 * plus a copy of the Linux state and one thread that resumes after the
 * syscall instruction with rax = 0.
 *
 * Children are tracked in one global list. A record holds a reference to the
 * child's EPROCESS until the parent reaps it with wait4, or until the parent
 * exits. Orphans are not reparented yet.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_ECHILD           10
#define TM_EAGAIN           11
#define TM_ENOMEM           12
#define TM_EFAULT           14
#define TM_EINVAL           22
#define TM_ENOSYS           38
#define TM_EINTR            4

/* clone flags (include/uapi/linux/sched.h) */
#define TM_CSIGNAL              0x000000FF
#define TM_CLONE_PARENT_SETTID  0x00100000
#define TM_CLONE_CHILD_CLEARTID 0x00200000
#define TM_CLONE_CHILD_SETTID   0x01000000
#define TM_CLONE_VM             0x00000100
#define TM_CLONE_VFORK          0x00004000
#define TM_SIGCHLD              17

/* wait options (include/uapi/linux/wait.h) */
#define TM_WNOHANG          0x00000001
#define TM_WUNTRACED        0x00000002
#define TM_WSTOPPED         0x00000002
#define TM_WEXITED          0x00000004
#define TM_WNOWAIT          0x01000000
#define TM_WCONTINUED       0x00000008
#define TM_WNOTHREAD        0x20000000
#define TM_WALL             0x40000000
#define TM_WCLONE           0x80000000

#define TM_FORK_TAG         'kFmT'

typedef struct _TM_LINUX_CHILD_RECORD
{
    LIST_ENTRY Entry;
    PEPROCESS Parent;       /* identity only; records are removed when the parent exits */
    PEPROCESS Child;        /* referenced */
    ULONG Pid;
    BOOLEAN Exited;         /* WaitStatus is valid */
    LONG WaitStatus;        /* Linux wait status word */
    ULONG StopSignal;       /* stopped and not reported yet: the signal; else 0 */
    BOOLEAN ContinuePending;/* continued and not reported yet */
} TM_LINUX_CHILD_RECORD, *PTM_LINUX_CHILD_RECORD;

static FAST_MUTEX TmLinuxChildLock;
static LIST_ENTRY TmLinuxChildren;

/*
 * vfork (vfork(), and clone/clone3 with CLONE_VM | CLONE_VFORK, which glibc's
 * posix_spawn and busybox's spawn use). On Linux the child borrows the
 * parent's memory and the parent sleeps until the child calls execve or
 * exits. NT cannot share one address space between two processes, so the
 * child gets the usual copy-on-write copy, the parent sleeps the same way,
 * and when the child execs or exits, every page it changed is copied back
 * into the parent first. For the parent the result is what sharing gives
 * (posix_spawn's error code, busybox spawn's "failed" variable, anything
 * the child wrote on the parent's stack). Memory the child maps or unmaps
 * itself is not mirrored; vfork(2) does not allow that anyway.
 */
typedef struct _TM_LINUX_VFORK
{
    KEVENT Done;
    volatile LONG References;   /* the parent and the child */
    PEPROCESS Parent;           /* referenced */
} TM_LINUX_VFORK, *PTM_LINUX_VFORK;

#define TM_VFORK_TAG        'fVmT'
#define TM_VFORK_CHUNK      (16 * PAGE_SIZE)

static
VOID
TmLinuxVforkDereference(
    _In_ PTM_LINUX_VFORK Vfork)
{
    if (InterlockedDecrement(&Vfork->References) == 0)
    {
        ObDereferenceObject(Vfork->Parent);
        ExFreePoolWithTag(Vfork, TM_VFORK_TAG);
    }
}

/* Copy every page of the current process (the vfork child) that differs
 * from the parent's into the parent. The parent is asleep in vfork. */
static
VOID
TmLinuxVforkCopyBack(
    _In_ PEPROCESS Parent)
{
    PUCHAR Buffer = ExAllocatePoolWithTag(PagedPool, TM_VFORK_CHUNK, TM_VFORK_TAG);
    PUCHAR Teb = (PUCHAR)PsGetCurrentThread()->Tcb.Teb;
    ULONG_PTR Address = 0x10000;
    ULONG Pages = 0;

    if (Buffer == NULL)
    {
        DPRINT1("TMABI LINUX: vfork: no memory to give the parent the child's changes\n");
        return;
    }
    while (Address < (ULONG_PTR)MmHighestUserAddress)
    {
        MEMORY_BASIC_INFORMATION Info;
        ULONG_PTR End, Chunk;

        if (!NT_SUCCESS(ZwQueryVirtualMemory(NtCurrentProcess(), (PVOID)Address,
                                             MemoryBasicInformation, &Info, sizeof(Info), NULL)))
        {
            break;
        }
        End = (ULONG_PTR)Info.BaseAddress + Info.RegionSize;
        if (Info.State != MEM_COMMIT || Info.Type == MEM_IMAGE ||
            (Info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
            !(Info.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE |
                              PAGE_EXECUTE_WRITECOPY)))
        {
            Address = End;
            continue;
        }
        for (Chunk = (ULONG_PTR)Info.BaseAddress; Chunk < End; Chunk += TM_VFORK_CHUNK)
        {
            SIZE_T Length = min((SIZE_T)(End - Chunk), (SIZE_T)TM_VFORK_CHUNK);
            KAPC_STATE ApcState;
            SIZE_T Offset;

            /* The child's own TEB is not the parent's business */
            if (Teb != NULL && Chunk < (ULONG_PTR)Teb + 4 * PAGE_SIZE && Chunk + Length > (ULONG_PTR)Teb)
            {
                continue;
            }
            __try
            {
                RtlCopyMemory(Buffer, (PVOID)Chunk, Length);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                continue;
            }
            KeStackAttachProcess(&Parent->Pcb, &ApcState);
            for (Offset = 0; Offset < Length; Offset += PAGE_SIZE)
            {
                __try
                {
                    if (RtlCompareMemory((PVOID)(Chunk + Offset), Buffer + Offset, PAGE_SIZE) != PAGE_SIZE)
                    {
                        RtlCopyMemory((PVOID)(Chunk + Offset), Buffer + Offset, PAGE_SIZE);
                        Pages++;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    /* not there or not writable in the parent */
                }
            }
            KeUnstackDetachProcess(&ApcState);
        }
        Address = End;
    }
    ExFreePoolWithTag(Buffer, TM_VFORK_TAG);
    DPRINT("TMABI LINUX: vfork: %lu pages given back to the parent\n", Pages);
}

VOID
TmLinuxVforkRelease(
    _In_ PEPROCESS Process,
    _In_ BOOLEAN CopyBack)
{
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    PTM_LINUX_VFORK Vfork;

    if (Data == NULL)
    {
        return;
    }
    Vfork = InterlockedExchangePointer(&Data->Vfork, NULL);
    if (Vfork == NULL)
    {
        return;
    }
    if (CopyBack && Process == PsGetCurrentProcess())
    {
        TmLinuxVforkCopyBack(Vfork->Parent);
    }
    KeSetEvent(&Vfork->Done, IO_NO_INCREMENT, FALSE);
    TmLinuxVforkDereference(Vfork);
}

VOID
NTAPI
TmLinuxForkInitialize(VOID)
{
    ExInitializeFastMutex(&TmLinuxChildLock);
    InitializeListHead(&TmLinuxChildren);
}

/* The syscall entry code reserves this many parameter slots below the trap
 * frame; must match MAX_SYSCALL_PARAMS in ke/amd64/traphandler.c. */
#define TM_SYSCALL_PARAM_SLOTS  16

/*
 * Fill Context->Xmm6..Xmm15 with the values user mode had at the syscall.
 *
 * These registers are callee-saved in kernel code: a kernel function between
 * the syscall entry and here may be using one and will put the user's value
 * back when it returns. The values are recovered by unwinding the kernel
 * stack up to the syscall entry frame.
 */
VOID
TmLinuxCaptureUserXmm(
    _In_ PKTRAP_FRAME Frame,
    _Inout_ PCONTEXT Context)
{
    ULONG_PTR EntryRsp = (ULONG_PTR)Frame - TM_SYSCALL_PARAM_SLOTS * sizeof(ULONG64);
    CONTEXT Unwound;
    ULONG Step;

    RtlCaptureContext(&Unwound);
    for (Step = 0; Step < 64 && Unwound.Rsp < EntryRsp; Step++)
    {
        ULONG64 ImageBase, EstablisherFrame;
        PVOID HandlerData;
        PRUNTIME_FUNCTION FunctionEntry;

        FunctionEntry = RtlLookupFunctionEntry(Unwound.Rip, &ImageBase, NULL);
        if (FunctionEntry == NULL)
        {
            break;
        }
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, ImageBase, Unwound.Rip, FunctionEntry,
                         &Unwound, &HandlerData, &EstablisherFrame, NULL);
    }
    if (Unwound.Rsp != EntryRsp)
    {
        DPRINT1("TMABI LINUX: could not unwind to the syscall entry (rsp %p, wanted %p); "
                "xmm6-xmm15 may be wrong\n", (PVOID)Unwound.Rsp, (PVOID)EntryRsp);
    }
    RtlCopyMemory(&Context->Xmm6, &Unwound.Xmm6, 10 * sizeof(M128A));
}

/*
 * Is Process a zombie: ended, its parent not told by wait yet? Its Linux
 * data may already be freed (the process object is torn down while the
 * child record keeps it referenced), so the child records decide.
 */
BOOLEAN
TmLinuxIsZombie(
    _In_ PEPROCESS Process)
{
    PLIST_ENTRY Entry;
    BOOLEAN Zombie = FALSE;

    ExAcquireFastMutex(&TmLinuxChildLock);
    for (Entry = TmLinuxChildren.Flink; Entry != &TmLinuxChildren; Entry = Entry->Flink)
    {
        PTM_LINUX_CHILD_RECORD Record = CONTAINING_RECORD(Entry, TM_LINUX_CHILD_RECORD, Entry);

        if (Record->Child == Process && Record->Exited)
        {
            Zombie = TRUE;
            break;
        }
    }
    ExReleaseFastMutex(&TmLinuxChildLock);
    return Zombie;
}

/* Write one 32-bit value into another process. */
static
BOOLEAN
TmLinuxPokeProcess(
    _In_ PEPROCESS Process,
    _In_ PVOID Address,
    _In_ ULONG Value)
{
    KAPC_STATE ApcState;
    BOOLEAN Ok = TRUE;

    KeStackAttachProcess(&Process->Pcb, &ApcState);
    __try
    {
        ProbeForWrite(Address, sizeof(ULONG), 1);
        *(ULONG UNALIGNED *)Address = Value;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        Ok = FALSE;
    }
    KeUnstackDetachProcess(&ApcState);
    return Ok;
}

/*
 * fork(), vfork() and the fork-like forms of clone().
 *
 * ChildStack: 0 keeps the parent's stack pointer (fork).
 * Returns the child's process id in the parent, or a negative errno. The
 * child starts with rax = 0.
 */
LONG_PTR
TmLinuxSysFork(
    _In_ PKTRAP_FRAME Frame,
    _In_ ULONG CloneFlags,
    _In_ ULONG_PTR ChildStack,
    _In_opt_ PVOID ParentTidPtr,
    _In_opt_ PVOID ChildTidPtr)
{
    PEPROCESS Parent = PsGetCurrentProcess();
    PKTHREAD CurrentThread = KeGetCurrentThread();
    PTM_LINUX_PROCESS_DATA ParentData = Parent->AbiProcessData;
    PTM_LINUX_PROCESS_DATA ChildData = NULL;
    PTM_LINUX_CHILD_RECORD Record = NULL;
    PTM_LINUX_VFORK Vfork = NULL;
    PEPROCESS Child = NULL;
    PETHREAD ChildThread = NULL;
    HANDLE ProcessHandle = NULL, ThreadHandle = NULL;
    OBJECT_ATTRIBUTES ObjectAttributes;
    KPROCESSOR_MODE OldMode;
    INITIAL_TEB InitialTeb;
    CLIENT_ID ClientId;
    CONTEXT Context;
    NTSTATUS Status;
    ULONG ChildPid, ChildTid;
    BOOLEAN CwdReferenced = FALSE;
    BOOLEAN MountReferenced = FALSE;

    if (ParentData == NULL)
    {
        return -TM_EINVAL;
    }

    ChildData = ExAllocatePoolWithTag(NonPagedPool, sizeof(*ChildData), 'nLmT');
    Record = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Record), TM_FORK_TAG);
    if (CloneFlags & TM_CLONE_VFORK)
    {
        Vfork = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Vfork), TM_VFORK_TAG);
        if (Vfork != NULL)
        {
            KeInitializeEvent(&Vfork->Done, NotificationEvent, FALSE);
            Vfork->References = 2;
            Vfork->Parent = Parent;
            ObReferenceObject(Parent);
        }
    }
    if (ChildData == NULL || Record == NULL || ((CloneFlags & TM_CLONE_VFORK) && Vfork == NULL))
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    /*
     * The process and thread routines take kernel pointers and make kernel
     * handles only when the previous mode is kernel, as for a Zw call.
     */
    OldMode = CurrentThread->PreviousMode;
    CurrentThread->PreviousMode = KernelMode;

    /* 1. A copy-on-write clone of this address space. NT handles are not inherited. */
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = PspCreateProcess(&ProcessHandle,
                              PROCESS_ALL_ACCESS,
                              &ObjectAttributes,
                              NtCurrentProcess(),
                              0,
                              NULL,
                              NULL,
                              NULL,
                              FALSE,
                              NULL,
                              0);
    if (NT_SUCCESS(Status))
    {
        Status = ObReferenceObjectByHandle(ProcessHandle,
                                           PROCESS_ALL_ACCESS,
                                           PsProcessType,
                                           KernelMode,
                                           (PVOID *)&Child,
                                           NULL);
    }
    if (!NT_SUCCESS(Status))
    {
        CurrentThread->PreviousMode = OldMode;
        DPRINT1("TMABI LINUX: fork: cannot clone the process: 0x%lx\n", Status);
        goto Fail;
    }
    ChildPid = (ULONG)(ULONG_PTR)Child->UniqueProcessId;

    /* 2. Linux state: a copy, with its own descriptor table and no children */
    RtlCopyMemory(ChildData, ParentData, sizeof(*ChildData));
    TmLinuxSeccompReference(ChildData->SeccompFilter);   /* the child shares the parent's filters */
    TmLinuxGroupsReference(ChildData->Groups);
    ChildData->FdTable = NULL;
    ChildData->RealTimer = NULL;
    ChildData->ParentDeathSignal = 0;
    ChildData->ChildSubreaper = FALSE;
    ChildData->VirtTimer = NULL;
    ChildData->ProfTimer = NULL;
    ChildData->PosixTimers = NULL;
    ChildData->ChildProcesses = NULL;
    ChildData->Vfork = Vfork;
    ChildData->Mm = TmLinuxMmFork(ParentData->Mm);
    ChildData->ChildUserTime = 0;
    ChildData->ChildSystemTime = 0;
    ChildData->ChildMaxRssKb = 0;
    ChildData->ChildMinorFaults = 0;
    ChildData->PendingSignals = 0;
    ChildData->IsSessionLeader = FALSE;     /* in the parent's session, not leading one */
    ChildData->ParentProcessId = (PVOID)(ULONG_PTR)PsGetCurrentProcessId();
    {
        PTM_LINUX_THREAD_DATA Caller = PsGetCurrentThread()->AbiThreadData;

        if (Caller != NULL && Caller->ClearSighandOnFork)
        {
            ULONG Signal;

            for (Signal = 1; Signal < 65; Signal++)
            {
                if ((ULONG_PTR)ChildData->SignalHandlers[Signal] > 1)
                {
                    ChildData->SignalHandlers[Signal] = NULL;
                    ChildData->SignalFlags[Signal] = 0;
                    ChildData->SignalRestorers[Signal] = NULL;
                    ChildData->SignalActMasks[Signal] = 0;
                }
            }
        }
    }
    if (ParentData->FdTable != NULL)
    {
        Status = TmfsFdTableClone(ParentData->FdTable, &ChildData->FdTable);
        if (!NT_SUCCESS(Status))
        {
            CurrentThread->PreviousMode = OldMode;
            goto FailTerminate;
        }
    }
    if (ChildData->CurrentWorkingDirectory != NULL)
    {
        TmfsReferenceDentry(ChildData->CurrentWorkingDirectory);
        CwdReferenced = TRUE;
    }
    TmLinuxMountFork(ChildData);
    MountReferenced = TRUE;
    /* The child's thread starts with the calling thread's TLS pointer */
    Child->AbiFsBase = PsGetCurrentThread()->AbiFsBase;
    Child->AbiFsBaseValid = PsGetCurrentThread()->AbiFsBaseValid;
    Child->AbiProcessData = ChildData;
    TmLinuxProcForkProcess(Parent, Child);

    /*
     * 3. The child's registers: everything the parent had at the syscall
     * instruction, with rax = 0. rbx and r12-r15 are stored by the syscall
     * entry code (trap.S) in the trap frame's Rbx and home slots.
     */
    RtlZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    Context.Rip = Frame->Rip;
    /* KiInitializeContextThread starts a thread 40 bytes below the given rsp */
    Context.Rsp = (ChildStack != 0 ? ChildStack : Frame->Rsp) + 5 * sizeof(PVOID);
    Context.EFlags = (ULONG)Frame->EFlags;
    Context.Rax = 0;
    Context.Rcx = Frame->Rip;       /* clobbered by syscall on Linux too */
    Context.R11 = Frame->EFlags;
    Context.Rdx = Frame->Rdx;
    Context.Rbx = Frame->Rbx;
    Context.Rbp = Frame->Rbp;
    Context.Rsi = Frame->Rsi;
    Context.Rdi = Frame->Rdi;
    Context.R8 = Frame->R8;
    Context.R9 = Frame->R9;
    Context.R10 = Frame->R10;
    Context.R12 = Frame->P1Home;
    Context.R13 = Frame->P2Home;
    Context.R14 = Frame->P3Home;
    Context.R15 = Frame->P4Home;
    Context.SegCs = KGDT64_R3_CODE | RPL_MASK;
    Context.SegDs = KGDT64_R3_DATA | RPL_MASK;
    Context.SegEs = KGDT64_R3_DATA | RPL_MASK;
    Context.SegFs = KGDT64_R3_CMTEB | RPL_MASK;
    Context.SegGs = KGDT64_R3_DATA | RPL_MASK;
    Context.SegSs = KGDT64_R3_DATA | RPL_MASK;
    Context.MxCsr = Frame->MxCsr;

    /* SSE registers: xmm0-xmm5 were stored by the syscall entry code,
     * xmm6-xmm15 are found by unwinding (see TmLinuxCaptureUserXmm). The
     * x87 stack is not copied; no compiler keeps x87 values across a call. */
    Context.ContextFlags |= CONTEXT_FLOATING_POINT;
    Context.Xmm0 = Frame->Xmm0;
    Context.Xmm1 = Frame->Xmm1;
    Context.Xmm2 = Frame->Xmm2;
    Context.Xmm3 = Frame->Xmm3;
    Context.Xmm4 = Frame->Xmm4;
    Context.Xmm5 = Frame->Xmm5;
    TmLinuxCaptureUserXmm(Frame, &Context);

    /* 4. One suspended thread; it is released when the bookkeeping is done */
    RtlZeroMemory(&InitialTeb, sizeof(InitialTeb));
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = PspCreateThread(&ThreadHandle,
                             THREAD_ALL_ACCESS,
                             &ObjectAttributes,
                             ProcessHandle,
                             NULL,
                             &ClientId,
                             &Context,
                             &InitialTeb,
                             NULL,
                             THREAD_CREATE_FLAGS_CREATE_SUSPENDED,
                             NULL,
                             NULL,
                             NULL);
    if (NT_SUCCESS(Status))
    {
        Status = ObReferenceObjectByHandle(ThreadHandle,
                                           THREAD_ALL_ACCESS,
                                           PsThreadType,
                                           KernelMode,
                                           (PVOID *)&ChildThread,
                                           NULL);
    }
    CurrentThread->PreviousMode = OldMode;
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: fork: cannot create the child thread: 0x%lx\n", Status);
        goto FailTerminate;
    }
    ChildTid = ChildPid;    /* the first thread's Linux id is the process id */
    {
        /* Only the calling thread is copied: its signal mask */
        PTM_LINUX_THREAD_DATA Self = TmLinuxCurrentThreadData();
        PTM_LINUX_THREAD_DATA ThreadData = TmLinuxAllocateThreadData(ChildPid,
                                                                     Self != NULL ? Self->SignalMask : 0);

        if (ThreadData == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            ObDereferenceObject(ChildThread);
            ChildThread = NULL;
            goto FailTerminate;
        }
        if (CloneFlags & TM_CLONE_CHILD_CLEARTID)
        {
            ThreadData->ClearChildTid = ChildTidPtr;
        }
        if (Self != NULL)
        {
            /* fork keeps the alternate signal stack (sigaltstack(2)) */
            RtlCopyMemory(ThreadData->Comm, Self->Comm, sizeof(ThreadData->Comm));
            ThreadData->AltStackBase = Self->AltStackBase;
            ThreadData->AltStackSize = Self->AltStackSize;
            ThreadData->AltStackFlags = Self->AltStackFlags;
            if (!(CloneFlags & TM_CLONE_VM))
            {
                ThreadData->RseqArea = Self->RseqArea;
                ThreadData->RseqLength = Self->RseqLength;
                ThreadData->RseqSignature = Self->RseqSignature;
            }
        }
        ChildThread->AbiThreadData = ThreadData;
    }

    /* clone(): thread id words. A bad pointer is ignored, as on Linux. */
    if ((CloneFlags & TM_CLONE_CHILD_SETTID) && ChildTidPtr != NULL)
    {
        TmLinuxPokeProcess(Child, ChildTidPtr, ChildTid);
    }
    if ((CloneFlags & TM_CLONE_PARENT_SETTID) && ParentTidPtr != NULL)
    {
        __try
        {
            ProbeForWrite(ParentTidPtr, sizeof(ULONG), 1);
            *(ULONG UNALIGNED *)ParentTidPtr = ChildTid;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }

    /* 5. Remember the child for wait4. The record owns the process reference. */
    Record->Parent = Parent;
    Record->Child = Child;
    Record->Pid = ChildPid;
    Record->Exited = FALSE;
    Record->WaitStatus = 0;
    Record->StopSignal = 0;
    Record->ContinuePending = FALSE;
    ExAcquireFastMutex(&TmLinuxChildLock);
    InsertTailList(&TmLinuxChildren, &Record->Entry);
    ExReleaseFastMutex(&TmLinuxChildLock);

    DPRINT("TMABI LINUX: fork: pid %lu created child pid %lu (tid %lu)\n",
            (ULONG)(ULONG_PTR)PsGetCurrentProcessId(), ChildPid, ChildTid);

    /* System V shared memory attachments are inherited (tmabi_linux_shm.c) */
    TmLinuxShmFork((ULONG)(ULONG_PTR)PsGetCurrentProcessId(), ChildPid);
    PsResumeThread(ChildThread, NULL);
    ObDereferenceObject(ChildThread);
    ZwClose(ThreadHandle);
    ZwClose(ProcessHandle);

    if (Vfork != NULL)
    {
        /* Sleep until the child execs or exits; not woken by signals (they
         * are delivered afterwards), only by the end of this process */
        KeWaitForSingleObject(&Vfork->Done, Executive, KernelMode, FALSE, NULL);
        TmLinuxVforkDereference(Vfork);
    }
    return (LONG_PTR)ChildPid;

FailTerminate:
    /* The clone exists but will never run */
    if (Child != NULL)
    {
        if (Child->AbiProcessData == ChildData)
        {
            TmLinuxProcRemoveProcess(Child);
            Child->AbiProcessData = NULL;
        }
        if (ChildData->FdTable != NULL)
        {
            TmfsFdTableDestroy(ChildData->FdTable);
        }
        if (CwdReferenced)
        {
            TmfsDereferenceDentry(ChildData->CurrentWorkingDirectory);
        }
        if (MountReferenced)
        {
            TmLinuxMountRelease(ChildData);
        }
        PsTerminateProcess(Child, STATUS_UNSUCCESSFUL);
        ObDereferenceObject(Child);
    }
    if (ThreadHandle != NULL) ZwClose(ThreadHandle);
    if (ProcessHandle != NULL) ZwClose(ProcessHandle);
Fail:
    if (Vfork != NULL)
    {
        ObDereferenceObject(Vfork->Parent);
        ExFreePoolWithTag(Vfork, TM_VFORK_TAG);
    }
    if (ChildData != NULL) ExFreePoolWithTag(ChildData, 'nLmT');
    if (Record != NULL) ExFreePoolWithTag(Record, TM_FORK_TAG);
    return (Status == STATUS_INSUFFICIENT_RESOURCES || Status == STATUS_NO_MEMORY)
           ? -TM_ENOMEM : -TM_EAGAIN;
}

/*
 * A Linux process is about to end. WaitStatus is the Linux status word:
 * (code & 0xff) << 8 for exit, the signal number for a fatal signal.
 *
 * Releases the process's own children (nobody can reap them any more) and
 * turns the process into a zombie for its parent, with SIGCHLD.
 */
static
PEPROCESS
TmLinuxFindReaper(
    _In_ PEPROCESS Process)
{
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    HANDLE Ancestor = (Data != NULL) ? (HANDLE)Data->ParentProcessId : NULL;
    PEPROCESS Candidate;
    ULONG Depth;

    for (Depth = 0; Ancestor != NULL && Depth < 64; Depth++)
    {
        PTM_LINUX_PROCESS_DATA AncestorData;
        HANDLE Next = NULL;
        BOOLEAN Found = FALSE;

        if (!NT_SUCCESS(PsLookupProcessByProcessId(Ancestor, &Candidate)))
        {
            break;
        }
        TmLinuxSignalLockProcessData();
        AncestorData = Candidate->AbiProcessData;
        if (AncestorData != NULL && Candidate->AbiPersonality == Process->AbiPersonality && Candidate != Process)
        {
            Found = AncestorData->ChildSubreaper && !AncestorData->ExitRecorded;
            Next = (HANDLE)AncestorData->ParentProcessId;
        }
        TmLinuxSignalUnlockProcessData();
        if (Found)
        {
            return Candidate;
        }
        ObDereferenceObject(Candidate);
        Ancestor = Next;
    }
    Ancestor = TmLinuxGetInitProcessId();
    if (Ancestor != NULL && Ancestor != Process->UniqueProcessId &&
        NT_SUCCESS(PsLookupProcessByProcessId(Ancestor, &Candidate)))
    {
        if (Candidate->AbiProcessData != NULL)
        {
            return Candidate;
        }
        ObDereferenceObject(Candidate);
    }
    return NULL;
}

VOID
NTAPI
TmLinuxRecordExit(
    _In_ PEPROCESS Process,
    _In_ LONG WaitStatus)
{
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;

    TmLinuxSignalMarkEnded(Process, FALSE);
    if (Data != NULL && InterlockedCompareExchange(&Data->ExitRecorded, 1, 0) == 0)
    {
        Data->ExitWaitStatus = WaitStatus;
    }
}

VOID
NTAPI
TmLinuxNoteProcessExit(
    _In_ PEPROCESS Process,
    _In_ LONG WaitStatus)
{
    PLIST_ENTRY Entry, Next;
    LIST_ENTRY Orphans;
    PEPROCESS ParentToSignal = NULL;

    InitializeListHead(&Orphans);

    /* SEM_UNDO adjustments are applied before a waiting parent can see
     * the exit (they were undone when wait returns, as on Linux) */
    TmLinuxSysvIpcExit((ULONG)(ULONG_PTR)Process->UniqueProcessId);
    TmLinuxSignalMarkEnded(Process, FALSE);

    ExAcquireFastMutex(&TmLinuxChildLock);
    for (Entry = TmLinuxChildren.Flink; Entry != &TmLinuxChildren; Entry = Next)
    {
        PTM_LINUX_CHILD_RECORD Record = CONTAINING_RECORD(Entry, TM_LINUX_CHILD_RECORD, Entry);

        Next = Entry->Flink;
        if (Record->Parent == Process)
        {
            RemoveEntryList(&Record->Entry);
            InsertTailList(&Orphans, &Record->Entry);
        }
        else if (Record->Child == Process && !Record->Exited)
        {
            Record->Exited = TRUE;
            Record->WaitStatus = WaitStatus;

            /* SIGCHLD, sent below once the list lock is released. The
             * parent is alive here: it removes its records under this lock
             * before it goes away. */
            if (ParentToSignal == NULL)
            {
                ParentToSignal = Record->Parent;
                ObReferenceObject(ParentToSignal);
            }
        }
    }
    ExReleaseFastMutex(&TmLinuxChildLock);

    if (ParentToSignal != NULL)
    {
        /* siginfo: the child, how it ended, its exit code or signal */
        TM_LINUX_SIGINFO Info;

        Info.Pid = (ULONG)(ULONG_PTR)Process->UniqueProcessId;
        Info.Uid = (Process == PsGetCurrentProcess()) ? TmLinuxCurrentUid() : 0;
        if ((WaitStatus & 0x7F) == 0)
        {
            Info.Code = TM_CLD_EXITED;
            Info.Status = (WaitStatus >> 8) & 0xFF;
        }
        else
        {
            Info.Code = TM_CLD_KILLED;
            Info.Status = WaitStatus & 0x7F;
        }
        TmLinuxSendSignalInfo(ParentToSignal, NULL, TM_SIGCHLD, &Info);
        ObDereferenceObject(ParentToSignal);
    }

    if (!IsListEmpty(&Orphans))
    {
        PEPROCESS Reaper = TmLinuxFindReaper(Process);
        TM_LINUX_SIGINFO ChildInfo;

        while (!IsListEmpty(&Orphans))
        {
            PTM_LINUX_CHILD_RECORD Record =
                CONTAINING_RECORD(RemoveHeadList(&Orphans), TM_LINUX_CHILD_RECORD, Entry);
            PTM_LINUX_PROCESS_DATA ChildData;
            LONG DeathSignal = 0;

            /* The child may be ending: its data is freed once its pointer is
             * cleared under the signal lock, so read it under that lock */
            TmLinuxSignalLockProcessData();
            ChildData = Record->Child->AbiProcessData;
            if (!Record->Exited && ChildData != NULL)
            {
                DeathSignal = ChildData->ParentDeathSignal;
            }
            TmLinuxSignalUnlockProcessData();
            if (DeathSignal != 0)
            {
                TmLinuxSendSignalInfo(Record->Child, NULL, (ULONG)DeathSignal, NULL);
            }
            if (Reaper == NULL)
            {
                ObDereferenceObject(Record->Child);
                ExFreePoolWithTag(Record, TM_FORK_TAG);
                continue;
            }
            Record->Parent = Reaper;
            TmLinuxSignalLockProcessData();
            ChildData = Record->Child->AbiProcessData;
            if (ChildData != NULL)
            {
                ChildData->ParentProcessId = Reaper->UniqueProcessId;
            }
            TmLinuxSignalUnlockProcessData();
            ExAcquireFastMutex(&TmLinuxChildLock);
            InsertTailList(&TmLinuxChildren, &Record->Entry);
            ExReleaseFastMutex(&TmLinuxChildLock);
            if (Record->Exited)
            {
                ChildInfo.Code = ((Record->WaitStatus & 0x7F) == 0) ? TM_CLD_EXITED : TM_CLD_KILLED;
                ChildInfo.Pid = Record->Pid;
                ChildInfo.Uid = 0;
                ChildInfo.Status = ((Record->WaitStatus & 0x7F) == 0) ? (Record->WaitStatus >> 8) & 0xFF
                                                                       : Record->WaitStatus & 0x7F;
                ChildInfo.Value = 0;
                TmLinuxSendSignalInfo(Reaper, NULL, TM_SIGCHLD, &ChildInfo);
            }
        }
        if (Reaper != NULL)
        {
            ObDereferenceObject(Reaper);
        }
    }
}

/*
 * A child was stopped (Signal != 0) or continued (Signal == 0). Records it
 * for wait4/waitid of the parent. Returns the parent, referenced, or NULL
 * (not started by fork, or the parent is gone); the caller sends SIGCHLD.
 */
PEPROCESS
NTAPI
TmLinuxNoteJobState(
    _In_ PEPROCESS Process,
    _In_ ULONG Signal)
{
    PLIST_ENTRY Entry;
    PEPROCESS Parent = NULL;

    ExAcquireFastMutex(&TmLinuxChildLock);
    for (Entry = TmLinuxChildren.Flink; Entry != &TmLinuxChildren; Entry = Entry->Flink)
    {
        PTM_LINUX_CHILD_RECORD Record = CONTAINING_RECORD(Entry, TM_LINUX_CHILD_RECORD, Entry);

        if (Record->Child == Process && !Record->Exited)
        {
            if (Signal != 0)
            {
                Record->StopSignal = Signal;
                Record->ContinuePending = FALSE;
            }
            else
            {
                Record->StopSignal = 0;
                Record->ContinuePending = TRUE;
            }
            Parent = Record->Parent;
            ObReferenceObject(Parent);
            break;
        }
    }
    ExReleaseFastMutex(&TmLinuxChildLock);
    return Parent;
}

/*
 * Common part of wait4 and waitid: find a child of the caller that has
 * ended. Pid > 0: that child; Pid == -1: any child.
 *
 * Returns the child's pid (and its wait status), 0 if children exist but
 * none has ended and NoHang is set, or a negative errno. With Reap the
 * zombie is released; without it (WNOWAIT) it stays for a later call.
 */
#define TM_WAIT_EXITED      1
#define TM_WAIT_STOPPED     2
#define TM_WAIT_CONTINUED   4

static
LONG_PTR
TmLinuxWaitForChild(
    _In_ LONG Pid,
    _In_ BOOLEAN NoHang,
    _In_ BOOLEAN Reap,
    _In_ ULONG Kinds,
    _Out_ PLONG WaitStatus,
    _Out_opt_ PTM_LINUX_USAGE Usage)
{
    PEPROCESS Process = PsGetCurrentProcess();
    LARGE_INTEGER Delay;
    BOOLEAN Interrupted = FALSE;

    *WaitStatus = 0;
    if (Usage != NULL)
    {
        RtlZeroMemory(Usage, sizeof(*Usage));
    }
    for (;;)
    {
        PTM_LINUX_CHILD_RECORD Found = NULL;
        BOOLEAN HaveChild = FALSE;
        PLIST_ENTRY Entry;
        ULONG ChildPid = 0;

        ExAcquireFastMutex(&TmLinuxChildLock);
        for (Entry = TmLinuxChildren.Flink; Entry != &TmLinuxChildren; Entry = Entry->Flink)
        {
            PTM_LINUX_CHILD_RECORD Record = CONTAINING_RECORD(Entry, TM_LINUX_CHILD_RECORD, Entry);

            if (Record->Parent != Process || (Pid > 0 && Record->Pid != (ULONG)Pid))
            {
                continue;
            }
            HaveChild = TRUE;

            /*
             * A child that died without its status being recorded (the
             * kernel terminated it before the exit hook could run) still has
             * to be reapable. Its NT exit status is 128 + signal for the
             * fatal signals raised by the personality.
             */
            if (!Record->Exited && Record->Child->Pcb.Header.SignalState != 0)
            {
                NTSTATUS ExitStatus = Record->Child->ExitStatus;

                Record->Exited = TRUE;
                Record->WaitStatus = (ExitStatus > 128 && ExitStatus <= 128 + 64)
                                     ? (LONG)(ExitStatus - 128)
                                     : (LONG)((ExitStatus & 0xFF) << 8);
            }
            if (Record->Exited && (Kinds & TM_WAIT_EXITED))
            {
                Found = Record;
                break;
            }
            if (Record->StopSignal != 0 && (Kinds & TM_WAIT_STOPPED))
            {
                /* Status word of a stopped child: (signal << 8) | 0x7f */
                *WaitStatus = (LONG)((Record->StopSignal << 8) | 0x7F);
                ChildPid = Record->Pid;
                if (Reap)
                {
                    Record->StopSignal = 0;     /* reported */
                }
                break;
            }
            if (Record->ContinuePending && (Kinds & TM_WAIT_CONTINUED))
            {
                *WaitStatus = 0xFFFF;
                ChildPid = Record->Pid;
                if (Reap)
                {
                    Record->ContinuePending = FALSE;
                }
                break;
            }
        }
        if (Found != NULL)
        {
            *WaitStatus = Found->WaitStatus;
            ChildPid = Found->Pid;
            if (Reap)
            {
                RemoveEntryList(&Found->Entry);
            }
        }
        ExReleaseFastMutex(&TmLinuxChildLock);

        if (ChildPid != 0 && Found == NULL)
        {
            return (LONG_PTR)ChildPid;      /* a stop or continue report */
        }
        if (Found != NULL)
        {
            if (Reap)
            {
                TM_LINUX_USAGE ChildUsage;
                PTM_LINUX_PROCESS_DATA ParentData = Process->AbiProcessData;
                PTM_LINUX_PROCESS_DATA ChildData;

                TmLinuxProcessUsage(Found->Child, &ChildUsage);
                /* The child's own exit path frees its data after clearing the
                 * pointer under the signal lock: read it under that lock (it
                 * was read without, and a reap racing the child's exit read
                 * freed memory: kernel page fault in the suite) */
                TmLinuxSignalLockProcessData();
                ChildData = Found->Child->AbiProcessData;
                if (ChildData != NULL)
                {
                    ChildUsage.UserTime += ChildData->ChildUserTime;
                    ChildUsage.SystemTime += ChildData->ChildSystemTime;
                    ChildUsage.MinorFaults += ChildData->ChildMinorFaults;
                    ChildUsage.MaxRssKb = max(ChildUsage.MaxRssKb, ChildData->ChildMaxRssKb);
                }
                TmLinuxSignalUnlockProcessData();
                if (ParentData != NULL)
                {
                    ParentData->ChildUserTime += ChildUsage.UserTime;
                    ParentData->ChildSystemTime += ChildUsage.SystemTime;
                    ParentData->ChildMinorFaults += ChildUsage.MinorFaults;
                    ParentData->ChildMaxRssKb = max(ParentData->ChildMaxRssKb, ChildUsage.MaxRssKb);
                }
                if (Usage != NULL)
                {
                    *Usage = ChildUsage;
                }
                TmLinuxSignalMarkEnded(Found->Child, TRUE);
                /* A reaped process is gone from /proc at once, as on Linux;
                 * NT may destroy the process object a little later */
                TmLinuxProcRemoveProcess(Found->Child);
                ObDereferenceObject(Found->Child);
                ExFreePoolWithTag(Found, TM_FORK_TAG);
            }
            return (LONG_PTR)ChildPid;
        }
        if (!HaveChild)
        {
            return -TM_ECHILD;
        }
        if (NoHang)
        {
            return 0;
        }
        if (Interrupted)
        {
            return -TM_EINTR;
        }
        Delay.QuadPart = -100000;   /* 10 ms */
        if (KeDelayExecutionThread(UserMode, TRUE, &Delay) != STATUS_SUCCESS)
        {
            /* A signal: look once more, a child may have ended with it
             * (Ctrl-C ends the job and interrupts the shell together) */
            Interrupted = TRUE;
        }
    }
}

/*
 * wait4(). pid > 0: that child. pid == -1 or 0: any child (process groups
 * are not tracked per child yet, so 0 is treated as -1). pid < -1: -ECHILD.
 * WUNTRACED reports stopped children, WCONTINUED continued ones.
 * rusage describes the child that was collected (zeros for stop and
 * continue reports).
 */
LONG_PTR
TmLinuxSysWait4(
    _In_ LONG Pid,
    _In_opt_ PVOID UserStatus,
    _In_ ULONG Options,
    _In_opt_ PVOID UserRusage)
{
    LONG WaitStatus;
    LONG_PTR Result;
    TM_LINUX_USAGE Usage;
    LONG64 Rusage[18];

    if (Options & ~(TM_WNOHANG | TM_WUNTRACED | TM_WCONTINUED | TM_WNOTHREAD | TM_WALL | TM_WCLONE))
    {
        return -TM_EINVAL;
    }
    if (Pid < -1)
    {
        DPRINT1("TMABI LINUX: wait4(pid=%ld): waiting for a process group is not supported\n", Pid);
        return -TM_ECHILD;
    }

    Result = TmLinuxWaitForChild(Pid > 0 ? Pid : -1, (Options & TM_WNOHANG) != 0, TRUE,
                                 TM_WAIT_EXITED |
                                 ((Options & TM_WUNTRACED) ? TM_WAIT_STOPPED : 0) |
                                 ((Options & TM_WCONTINUED) ? TM_WAIT_CONTINUED : 0),
                                 &WaitStatus, &Usage);
    if (Result <= 0)
    {
        return Result;
    }

    __try
    {
        if (UserStatus != NULL)
        {
            ProbeForWrite(UserStatus, sizeof(LONG), 1);
            *(LONG UNALIGNED *)UserStatus = WaitStatus;
        }
        if (UserRusage != NULL)
        {
            TmLinuxFillRusage(&Usage, Rusage);
            ProbeForWrite(UserRusage, sizeof(Rusage), 1);
            RtlCopyMemory(UserRusage, Rusage, sizeof(Rusage));
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }
    return Result;
}

/*
 * waitid(). P_ALL and P_PID; WEXITED with WNOHANG and WNOWAIT. P_PGID and
 * P_PIDFD are not supported. siginfo: si_signo, si_code (CLD_EXITED or
 * CLD_KILLED), si_pid and si_status are filled in; si_uid is 0.
 */
LONG_PTR
TmLinuxSysWaitid(
    _In_ LONG IdType,
    _In_ LONG Id,
    _In_opt_ PVOID UserInfo,
    _In_ ULONG Options,
    _In_opt_ PVOID UserRusage)
{
    LONG Info[32];      /* siginfo_t is 128 bytes */
    LONG WaitStatus;
    LONG_PTR Result;
    TM_LINUX_USAGE Usage;
    LONG64 Rusage[18];

    if (Options & ~(TM_WNOHANG | TM_WSTOPPED | TM_WEXITED | TM_WCONTINUED | TM_WNOWAIT |
                    TM_WNOTHREAD | TM_WALL | TM_WCLONE))
    {
        return -TM_EINVAL;
    }
    if (!(Options & (TM_WEXITED | TM_WSTOPPED | TM_WCONTINUED)))
    {
        return -TM_EINVAL;
    }
    if (IdType == 3 /* P_PIDFD */)
    {
        Id = TmLinuxPidfdPid(Id);
        if (Id < 0)
        {
            return Id;      /* -EBADF */
        }
        IdType = 1;
    }
    if (IdType != 0 /* P_ALL */ && IdType != 1 /* P_PID */)
    {
        DPRINT1("TMABI LINUX: waitid(idtype=%ld) not supported: -EINVAL\n", IdType);
        return -TM_EINVAL;
    }
    if (IdType == 1 && Id <= 0)
    {
        return -TM_EINVAL;
    }

    RtlZeroMemory(Info, sizeof(Info));
    Result = TmLinuxWaitForChild(IdType == 1 ? Id : -1, (Options & TM_WNOHANG) != 0,
                                 !(Options & TM_WNOWAIT),
                                 ((Options & TM_WEXITED) ? TM_WAIT_EXITED : 0) |
                                 ((Options & TM_WSTOPPED) ? TM_WAIT_STOPPED : 0) |
                                 ((Options & TM_WCONTINUED) ? TM_WAIT_CONTINUED : 0),
                                 &WaitStatus, &Usage);
    if (Result < 0)
    {
        return Result;
    }
    if (Result > 0)
    {
        Info[0] = TM_SIGCHLD;                       /* si_signo */
        Info[4] = (LONG)Result;                     /* si_pid, offset 16 */
        if (WaitStatus == 0xFFFF)
        {
            Info[2] = 6;                            /* CLD_CONTINUED */
            Info[6] = 18;                           /* SIGCONT */
        }
        else if ((WaitStatus & 0xFF) == 0x7F)
        {
            Info[2] = 5;                            /* CLD_STOPPED */
            Info[6] = (WaitStatus >> 8) & 0xFF;
        }
        else if (WaitStatus & 0x7F)
        {
            Info[2] = 2;                            /* si_code = CLD_KILLED */
            Info[6] = WaitStatus & 0x7F;            /* si_status = signal, offset 24 */
        }
        else
        {
            Info[2] = 1;                            /* si_code = CLD_EXITED */
            Info[6] = (WaitStatus >> 8) & 0xFF;     /* si_status = exit code */
        }
    }

    __try
    {
        if (UserInfo != NULL)
        {
            ProbeForWrite(UserInfo, sizeof(Info), 1);
            RtlCopyMemory(UserInfo, Info, sizeof(Info));
        }
        if (UserRusage != NULL)
        {
            TmLinuxFillRusage(&Usage, Rusage);
            ProbeForWrite(UserRusage, sizeof(Rusage), 1);
            RtlCopyMemory(UserRusage, Rusage, sizeof(Rusage));
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }
    return 0;
}
