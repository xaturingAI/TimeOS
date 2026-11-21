/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_thread.c
 * PURPOSE:         Linux personality: threads (clone, clone3, thread exit)
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/linux-threads.md. Written from clone(2), clone3 in
 * clone(2), set_tid_address(2), gettid(2), tgkill(2) and exit(2).
 *
 * A Linux thread is an NT thread of the same process. Its Linux state
 * (thread id, signal mask, clear_child_tid) is a TM_LINUX_THREAD_DATA hung
 * off ETHREAD.AbiThreadData; its TLS pointer is ETHREAD.AbiFsBase.
 *
 * Flag values: Linux UAPI include/uapi/linux/sched.h and the clone_args
 * layout from the same header (values only, logged in docs/THIRD_PARTY.md).
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EAGAIN           11
#define TM_ENOMEM           12
#define TM_EFAULT           14
#define TM_EINVAL           22
#define TM_EPERM            1
#define TM_EBUSY            16
#define TM_ENOSYS           38
#define TM_E2BIG            7
#define TM_ESRCH            3

#define TM_CSIGNAL              0x000000FFULL
#define TM_CLONE_VM             0x00000100ULL
#define TM_CLONE_FS             0x00000200ULL
#define TM_CLONE_FILES          0x00000400ULL
#define TM_CLONE_SIGHAND        0x00000800ULL
#define TM_CLONE_PIDFD          0x00001000ULL
#define TM_CLONE_VFORK          0x00004000ULL
#define TM_CLONE_THREAD         0x00010000ULL
#define TM_CLONE_SYSVSEM        0x00040000ULL
#define TM_CLONE_SETTLS         0x00080000ULL
#define TM_CLONE_PARENT_SETTID  0x00100000ULL
#define TM_CLONE_CHILD_CLEARTID 0x00200000ULL
#define TM_CLONE_DETACHED       0x00400000ULL
#define TM_CLONE_CHILD_SETTID   0x01000000ULL

/* What glibc and musl pass for pthread_create, plus the optional ones */
#define TM_CLONE_THREAD_REQUIRED (TM_CLONE_VM | TM_CLONE_SIGHAND | TM_CLONE_THREAD)
#define TM_CLONE_THREAD_ALLOWED  (TM_CLONE_THREAD_REQUIRED | TM_CLONE_FS | TM_CLONE_FILES | \
                                  TM_CLONE_SYSVSEM | TM_CLONE_SETTLS | TM_CLONE_PARENT_SETTID | \
                                  TM_CLONE_CHILD_CLEARTID | TM_CLONE_DETACHED | \
                                  TM_CLONE_CHILD_SETTID)
#define TM_CLONE_FORK_ALLOWED    (TM_CSIGNAL | TM_CLONE_PARENT_SETTID | TM_CLONE_CHILD_CLEARTID | \
                                  TM_CLONE_CHILD_SETTID | TM_CLONE_VM | TM_CLONE_VFORK)

/* A new process may share memory only the vfork way (see tmabi_linux_fork.c) */
#define TM_CLONE_FORK_FLAGS_OK(Flags) \
    (!((Flags) & TM_CLONE_VM) || ((Flags) & TM_CLONE_VFORK))

#define TM_THREAD_TAG       'dTmT'

/* The syscall entry code reserves this many parameter slots below the trap
 * frame; must match MAX_SYSCALL_PARAMS in ke/amd64/traphandler.c. */
#define TM_SYSCALL_PARAM_SLOTS  16

PTM_LINUX_THREAD_DATA
TmLinuxAllocateThreadData(
    _In_ ULONG Tid,
    _In_ ULONG64 SignalMask)
{
    PTM_LINUX_THREAD_DATA Data = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Data), TM_THREAD_TAG);

    if (Data != NULL)
    {
        RtlZeroMemory(Data, sizeof(*Data));
        Data->Tid = Tid;
        Data->SignalMask = SignalMask;
    }
    return Data;
}

/*
 * The current thread's Linux data. The first thread of a process gets its
 * data here, on its first entry into the personality: its thread id is the
 * process id, as on Linux. NULL only if memory ran out.
 */
PTM_LINUX_THREAD_DATA
TmLinuxCurrentThreadData(VOID)
{
    PETHREAD Thread = PsGetCurrentThread();
    PTM_LINUX_THREAD_DATA Data = Thread->AbiThreadData;

    if (Data == NULL)
    {
        Data = TmLinuxAllocateThreadData((ULONG)(ULONG_PTR)PsGetCurrentProcessId(), 0);
        if (Data != NULL)
        {
            TmLinuxSignalLockProcessData();
            Thread->AbiThreadData = Data;
            TmLinuxSignalUnlockProcessData();
        }
    }
    return Data;
}

/*
 * Robust futexes (set_robust_list(2), and the kernel documentation of the
 * robust futex ABI): the thread keeps a list of the robust mutexes it
 * holds. When it ends, each futex word that still names it as owner gets
 * FUTEX_OWNER_DIED, and one waiter is woken, so the next locker learns of
 * it (EOWNERDEAD). struct robust_list_head: next (8), futex_offset (8),
 * list_op_pending (8). Bit 0 of an entry address marks a PI futex.
 */
#define TM_FUTEX_WAITERS        0x80000000
#define TM_FUTEX_OWNER_DIED     0x40000000
#define TM_FUTEX_TID_MASK       0x3FFFFFFF
#define TM_ROBUST_LIST_LIMIT    2048
#define TM_ROBUST_HEAD_SIZE     24

static
VOID
TmLinuxRobustFutexDied(
    _In_ ULONG_PTR Address,
    _In_ ULONG Tid)
{
    ULONG Old, New;
    ULONG Tries;

    if (Address & 3)
    {
        return;
    }
    for (Tries = 0; Tries < 16; Tries++)
    {
        __try
        {
            ProbeForWrite((PVOID)Address, sizeof(ULONG), sizeof(ULONG));
            Old = *(volatile ULONG *)Address;
            if ((Old & TM_FUTEX_TID_MASK) != Tid)
            {
                return;
            }
            New = (Old & TM_FUTEX_WAITERS) | TM_FUTEX_OWNER_DIED;
            if ((ULONG)InterlockedCompareExchange((volatile LONG *)Address, (LONG)New, (LONG)Old) != Old)
            {
                continue;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return;
        }
        if (Old & TM_FUTEX_WAITERS)
        {
            TmLinuxFutexWake((PVOID)Address, 1);
        }
        return;
    }
}

/* The current thread is ending or execs: release its robust futexes */
static
VOID
TmLinuxWalkRobustList(
    _In_ PTM_LINUX_THREAD_DATA Data)
{
    ULONG_PTR HeadAddress = (ULONG_PTR)Data->RobustList;
    ULONG64 Head[3];
    ULONG_PTR Entry, Pending;
    LONG64 Offset;
    ULONG Count;

    Data->RobustList = NULL;
    if (HeadAddress == 0)
    {
        return;
    }
    __try
    {
        ProbeForRead((PVOID)HeadAddress, sizeof(Head), sizeof(ULONG64));
        RtlCopyMemory(Head, (PVOID)HeadAddress, sizeof(Head));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return;
    }
    Offset = (LONG64)Head[1];
    Pending = (ULONG_PTR)Head[2] & ~(ULONG_PTR)1;
    Entry = (ULONG_PTR)Head[0] & ~(ULONG_PTR)1;
    for (Count = 0; Entry != HeadAddress && Entry != 0 && Count < TM_ROBUST_LIST_LIMIT; Count++)
    {
        ULONG_PTR Next;

        __try
        {
            ProbeForRead((PVOID)Entry, sizeof(ULONG64), sizeof(ULONG64));
            Next = (ULONG_PTR)(*(volatile ULONG64 *)Entry) & ~(ULONG_PTR)1;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            break;
        }
        if (Entry != Pending)
        {
            TmLinuxRobustFutexDied((ULONG_PTR)((LONG64)Entry + Offset), Data->Tid);
        }
        Entry = Next;
    }
    if (Pending != 0)
    {
        TmLinuxRobustFutexDied((ULONG_PTR)((LONG64)Pending + Offset), Data->Tid);
    }
}

/* set_robust_list(head, len): len must be the size of robust_list_head */
LONG_PTR
TmLinuxSysSetRobustList(
    _In_opt_ PVOID Head,
    _In_ SIZE_T Length)
{
    PTM_LINUX_THREAD_DATA Data = TmLinuxCurrentThreadData();

    if (Length != TM_ROBUST_HEAD_SIZE)
    {
        return -TM_EINVAL;
    }
    if (Data == NULL)
    {
        return -TM_ENOMEM;
    }
    Data->RobustList = Head;
    return 0;
}

/* get_robust_list(tid, &head, &len): tid 0 is the caller; any thread of
 * any Linux process may be asked (everything runs as uid 0) */
LONG_PTR
TmLinuxSysGetRobustList(
    _In_ LONG Tid,
    _In_ PVOID UserHead,
    _In_ PVOID UserLength)
{
    PVOID Head = NULL;

    if (Tid < 0)
    {
        return -TM_ESRCH;
    }
    if (Tid == 0)
    {
        PTM_LINUX_THREAD_DATA Data = TmLinuxCurrentThreadData();

        if (Data == NULL)
        {
            return -TM_ENOMEM;
        }
        Head = Data->RobustList;
    }
    else
    {
        PEPROCESS Process;
        PETHREAD Thread;
        PTM_LINUX_THREAD_DATA Data;

        if (!TmLinuxLookupTid((ULONG)Tid, &Process, &Thread))
        {
            return -TM_ESRCH;
        }
        TmLinuxSignalLockProcessData();
        Data = Thread->AbiThreadData;
        Head = (Data != NULL) ? Data->RobustList : NULL;
        TmLinuxSignalUnlockProcessData();
        ObDereferenceObject(Thread);
        ObDereferenceObject(Process);
    }
    __try
    {
        ProbeForWrite(UserHead, sizeof(PVOID), 1);
        ProbeForWrite(UserLength, sizeof(SIZE_T), 1);
        *(PVOID UNALIGNED *)UserHead = Head;
        *(SIZE_T UNALIGNED *)UserLength = TM_ROBUST_HEAD_SIZE;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }
    return 0;
}

/* The current thread's clear_child_tid duty: 0 into the word, wake a waiter */
static
VOID
TmLinuxClearChildTid(
    _In_ PTM_LINUX_THREAD_DATA Data)
{
    PVOID Address = Data->ClearChildTid;
    BOOLEAN Written = FALSE;

    Data->ClearChildTid = NULL;
    if (Address == NULL)
    {
        return;
    }
    __try
    {
        ProbeForWrite(Address, sizeof(ULONG), sizeof(ULONG));
        *(volatile ULONG *)Address = 0;
        Written = TRUE;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    if (Written)
    {
        TmLinuxFutexWake(Address, 1);
    }
}

/*
 * execve in the current thread: what Linux does to the thread's state when
 * the old memory goes away (robust futexes released, clear_child_tid done,
 * the alternate signal stack forgotten). The mask stays.
 */
VOID
TmLinuxThreadExecReset(VOID)
{
    PTM_LINUX_THREAD_DATA Data = PsGetCurrentThread()->AbiThreadData;

    if (Data == NULL)
    {
        return;
    }
    TmLinuxWalkRobustList(Data);
    TmLinuxClearChildTid(Data);
    Data->AltStackBase = 0;
    Data->AltStackSize = 0;
    Data->AltStackFlags = 0;
    Data->RseqArea = NULL;
    Data->RseqLength = 0;
    Data->RseqSignature = 0;
    Data->RseqPending = 0;
    Data->Comm[0] = '\0';
}

/*
 * Personality hook: a thread is ending (exit, exit_group, a fatal signal,
 * NT termination), in its own context. Does the clear_child_tid part of
 * thread exit (the word is set to 0 and a futex waiter on it woken: that is
 * how pthread_join learns of it) and releases its robust futexes, then
 * frees the thread data.
 */
VOID
NTAPI
TmLinuxThreadExit(
    _Inout_ PETHREAD Thread)
{
    PTM_LINUX_THREAD_DATA Data;

    TmLinuxSignalLockProcessData();
    Data = Thread->AbiThreadData;
    Thread->AbiThreadData = NULL;
    TmLinuxSignalUnlockProcessData();

    if (Data == NULL)
    {
        return;
    }
    /* Gone from /proc/<pid>/task first: a joiner woken below must not
     * see it any more (the first thread's entry goes with the process) */
    if (Data->Tid != (ULONG)(ULONG_PTR)PsGetThreadProcess(Thread)->UniqueProcessId)
    {
        TmLinuxProcThread(PsGetThreadProcess(Thread), Data->Tid, FALSE);
    }
    if (Thread == PsGetCurrentThread())
    {
        TmLinuxWalkRobustList(Data);
        TmLinuxClearChildTid(Data);
    }
    ExFreePoolWithTag(Data, TM_THREAD_TAG);
}

/*
 * The thread of Process whose Linux id is Tid, referenced, or NULL.
 */
PETHREAD
TmLinuxLookupThread(
    _In_ PEPROCESS Process,
    _In_ ULONG Tid)
{
    PETHREAD Thread;

    for (Thread = PsGetNextProcessThread(Process, NULL);
         Thread != NULL;
         Thread = PsGetNextProcessThread(Process, Thread))
    {
        PTM_LINUX_THREAD_DATA Data;
        BOOLEAN Match;

        TmLinuxSignalLockProcessData();
        Data = Thread->AbiThreadData;
        /* A first thread that has not entered the personality yet has no
         * data; its id is the process id */
        Match = (Data != NULL) ? (Data->Tid == Tid)
                               : (Tid == (ULONG)(ULONG_PTR)Process->UniqueProcessId &&
                                  !PsIsThreadTerminating(Thread));
        TmLinuxSignalUnlockProcessData();
        if (Match)
        {
            return Thread;      /* the reference PsGetNextProcessThread took */
        }
    }
    return NULL;
}

/*
 * The process and thread a Linux thread id names (tkill): the process with
 * that id (its first thread), or the process of the NT thread with that id.
 * Both referenced; FALSE if there is no such Linux thread.
 */
BOOLEAN
TmLinuxLookupTid(
    _In_ ULONG Tid,
    _Out_ PEPROCESS *Process,
    _Out_ PETHREAD *Thread)
{
    PEPROCESS P = NULL;
    PETHREAD T = NULL;

    if (NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)Tid, &P)))
    {
        T = TmLinuxLookupThread(P, Tid);
    }
    else if (NT_SUCCESS(PsLookupThreadByThreadId((HANDLE)(ULONG_PTR)Tid, &T)))
    {
        P = PsGetThreadProcess(T);
        ObReferenceObject(P);
        ObDereferenceObject(T);
        T = TmLinuxLookupThread(P, Tid);
    }
    if (T == NULL)
    {
        if (P != NULL)
        {
            ObDereferenceObject(P);
        }
        return FALSE;
    }
    *Process = P;
    *Thread = T;
    return TRUE;
}

/*
 * exit(): ends the calling thread only. The last thread ending is the end of
 * the process, which keeps the tested process-exit path.
 */
VOID
TmLinuxSysExitThread(
    _In_ LONG Status)
{
    PEPROCESS Process = PsGetCurrentProcess();

    if (Process->ActiveThreads <= 1)
    {
        TmLinuxExit(Status);
        return;
    }
    /* clear_child_tid is done by TmLinuxThreadExit, for every way a thread ends */
    PspTerminateThreadByPointer(PsGetCurrentThread(), (NTSTATUS)(Status & 0xFF), TRUE);
}

/*
 * End every thread of the current process except the caller, and wait until
 * they are gone (execve: "all other threads are destroyed").
 */
VOID
TmLinuxEndOtherThreads(VOID)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PETHREAD Self = PsGetCurrentThread();
    PETHREAD Thread;

    if (Process->ActiveThreads <= 1)
    {
        return;
    }
    for (Thread = PsGetNextProcessThread(Process, NULL);
         Thread != NULL;
         Thread = PsGetNextProcessThread(Process, Thread))
    {
        if (Thread == Self)
        {
            continue;
        }
        PspTerminateThreadByPointer(Thread, STATUS_THREAD_IS_TERMINATING, FALSE);
    }
    for (Thread = PsGetNextProcessThread(Process, NULL);
         Thread != NULL;
         Thread = PsGetNextProcessThread(Process, Thread))
    {
        if (Thread != Self)
        {
            KeWaitForSingleObject(&Thread->Tcb, Executive, KernelMode, FALSE, NULL);
        }
    }
}

/*
 * A new thread in the calling process (clone with CLONE_VM | CLONE_THREAD):
 * the caller's registers at the system call, rax = 0, the given stack, the
 * given TLS pointer. Returns the new thread's id or a negative errno.
 */
static
LONG_PTR
TmLinuxCreateThread(
    _In_ PKTRAP_FRAME Frame,
    _In_ ULONG64 Flags,
    _In_ ULONG_PTR Stack,
    _In_opt_ PVOID ParentTidPtr,
    _In_opt_ PVOID ChildTidPtr,
    _In_ ULONG64 Tls)
{
    PKTHREAD CurrentThread = KeGetCurrentThread();
    PTM_LINUX_THREAD_DATA Self = TmLinuxCurrentThreadData();
    PTM_LINUX_THREAD_DATA Data;
    PETHREAD NewThread = NULL;
    HANDLE ThreadHandle = NULL;
    OBJECT_ATTRIBUTES ObjectAttributes;
    KPROCESSOR_MODE OldMode;
    INITIAL_TEB InitialTeb;
    CLIENT_ID ClientId;
    CONTEXT Context;
    NTSTATUS Status;
    ULONG Tid;

    if ((Flags & ~TM_CLONE_THREAD_ALLOWED) ||
        (Flags & TM_CLONE_THREAD_REQUIRED) != TM_CLONE_THREAD_REQUIRED)
    {
        DPRINT1("TMABI LINUX: clone thread flags 0x%llx not supported: -EINVAL\n", Flags);
        return -TM_EINVAL;
    }
    if (Self == NULL)
    {
        return -TM_ENOMEM;
    }
    if (Stack == 0 || Stack >= (ULONG_PTR)MmUserProbeAddress ||
        ((Flags & TM_CLONE_SETTLS) && Tls >= (ULONG64)MmUserProbeAddress))
    {
        return -TM_EINVAL;
    }

    Data = TmLinuxAllocateThreadData(0, Self->SignalMask);
    if (Data == NULL)
    {
        return -TM_ENOMEM;
    }
    TmLinuxThreadComm(Self, Data->Comm);

    /* The registers, as for fork (tmabi_linux_fork.c) */
    RtlZeroMemory(&Context, sizeof(Context));
    Context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT;
    Context.Rip = Frame->Rip;
    /* KiInitializeContextThread starts a thread 40 bytes below the given rsp */
    Context.Rsp = Stack + 5 * sizeof(PVOID);
    Context.EFlags = (ULONG)Frame->EFlags;
    Context.Rax = 0;
    Context.Rcx = Frame->Rip;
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
    Context.Xmm0 = Frame->Xmm0;
    Context.Xmm1 = Frame->Xmm1;
    Context.Xmm2 = Frame->Xmm2;
    Context.Xmm3 = Frame->Xmm3;
    Context.Xmm4 = Frame->Xmm4;
    Context.Xmm5 = Frame->Xmm5;
    TmLinuxCaptureUserXmm(Frame, &Context);

    RtlZeroMemory(&InitialTeb, sizeof(InitialTeb));
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    OldMode = CurrentThread->PreviousMode;
    CurrentThread->PreviousMode = KernelMode;
    Status = PspCreateThread(&ThreadHandle,
                             THREAD_ALL_ACCESS,
                             &ObjectAttributes,
                             NtCurrentProcess(),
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
                                           (PVOID *)&NewThread,
                                           NULL);
    }
    CurrentThread->PreviousMode = OldMode;
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: clone: cannot create a thread: 0x%lx\n", Status);
        if (ThreadHandle != NULL)
        {
            ZwClose(ThreadHandle);
        }
        ExFreePoolWithTag(Data, TM_THREAD_TAG);
        return (Status == STATUS_INSUFFICIENT_RESOURCES || Status == STATUS_NO_MEMORY)
               ? -TM_ENOMEM : -TM_EAGAIN;
    }

    Tid = (ULONG)(ULONG_PTR)ClientId.UniqueThread;
    Data->Tid = Tid;
    if (Flags & TM_CLONE_CHILD_CLEARTID)
    {
        Data->ClearChildTid = ChildTidPtr;
    }
    NewThread->AbiFsBase = (Flags & TM_CLONE_SETTLS) ? Tls : PsGetCurrentThread()->AbiFsBase;
    NewThread->AbiFsBaseValid = TRUE;
    TmLinuxSignalLockProcessData();
    NewThread->AbiThreadData = Data;
    TmLinuxSignalUnlockProcessData();

    /* The thread id words; a bad pointer is ignored, as on Linux */
    __try
    {
        if ((Flags & TM_CLONE_PARENT_SETTID) && ParentTidPtr != NULL)
        {
            ProbeForWrite(ParentTidPtr, sizeof(ULONG), 1);
            *(volatile ULONG UNALIGNED *)ParentTidPtr = Tid;
        }
        if ((Flags & TM_CLONE_CHILD_SETTID) && ChildTidPtr != NULL)
        {
            ProbeForWrite(ChildTidPtr, sizeof(ULONG), 1);
            *(volatile ULONG UNALIGNED *)ChildTidPtr = Tid;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }

    DPRINT("TMABI LINUX: clone: pid %lu new thread %lu\n",
           (ULONG)(ULONG_PTR)PsGetCurrentProcessId(), Tid);

    TmLinuxProcThread(PsGetCurrentProcess(), Tid, TRUE);
    PsResumeThread(NewThread, NULL);
    ObDereferenceObject(NewThread);
    ZwClose(ThreadHandle);
    return (LONG_PTR)Tid;
}

/*
 * clone(flags, stack, parent_tid, child_tid, tls) (x86-64 argument order).
 * Threads: CLONE_VM | CLONE_SIGHAND | CLONE_THREAD with the optional flags
 * glibc and musl use. Processes: the fork-like forms, and the vfork form
 * CLONE_VM | CLONE_VFORK (posix_spawn). Everything else (CLONE_VM without
 * CLONE_VFORK or a thread, namespaces, CLONE_PIDFD) is refused loudly.
 */
LONG_PTR
TmLinuxSysClone(
    _In_ PKTRAP_FRAME Frame)
{
    ULONG64 Flags = Frame->Rdi;
    ULONG ExitSignal = (ULONG)(Flags & TM_CSIGNAL);

    if (Flags & TM_CLONE_THREAD)
    {
        return TmLinuxCreateThread(Frame, Flags, (ULONG_PTR)Frame->Rsi, (PVOID)Frame->Rdx,
                                   (PVOID)Frame->R10, Frame->R8);
    }
    if ((Flags & ~TM_CLONE_FORK_ALLOWED) || !TM_CLONE_FORK_FLAGS_OK(Flags) ||
        (ExitSignal != 0 && ExitSignal != 17))
    {
        DPRINT1("TMABI LINUX: clone(flags=0x%llx) not supported: -ENOSYS\n", Flags);
        return -TM_ENOSYS;
    }
    return TmLinuxSysFork(Frame, (ULONG)Flags, (ULONG_PTR)Frame->Rsi,
                          (PVOID)Frame->Rdx, (PVOID)Frame->R10);
}

/*
 * clone3(struct clone_args *, size). struct clone_args (u64 each): flags,
 * pidfd, child_tid, parent_tid, exit_signal, stack, stack_size, tls,
 * set_tid, set_tid_size, cgroup. The stack is given as lowest address and
 * size. Sizes from 64 (version 0) up are accepted; fields past what is
 * known must be zero.
 */
static
PCSTR
TmLinuxThreadExeName(VOID)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;

    return (Data != NULL) ? Data->ExePath : "?";
}

LONG_PTR
TmLinuxSysClone3(
    _In_ PKTRAP_FRAME Frame)
{
    BOOLEAN ClearSighand = FALSE;
    PVOID UserArgs = (PVOID)Frame->Rdi;
    SIZE_T Size = (SIZE_T)Frame->Rsi;
    ULONG64 Args[11];
    ULONG64 Flags, ExitSignal, StackTop;
    SIZE_T Known = sizeof(Args), i;

    if (Size < 64 || Size > PAGE_SIZE)
    {
        return Size > PAGE_SIZE ? -TM_E2BIG : -TM_EINVAL;
    }
    RtlZeroMemory(Args, sizeof(Args));
    __try
    {
        ProbeForRead(UserArgs, Size, 1);
        RtlCopyMemory(Args, UserArgs, min(Size, Known));
        for (i = Known; i < Size; i++)
        {
            if (((PUCHAR)UserArgs)[i] != 0)
            {
                return -TM_E2BIG;
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }

    Flags = Args[0];
    ExitSignal = Args[4];
    if (ExitSignal & ~TM_CSIGNAL)
    {
        return -TM_EINVAL;
    }
    if (Args[8] != 0 || Args[9] != 0 || Args[10] != 0 || (Flags & TM_CLONE_PIDFD))
    {
        static LONG Logged;

        if (InterlockedExchange(&Logged, 1) == 0)
        {
            DPRINT1("TMABI LINUX: clone3 with set_tid, cgroup or pidfd not supported: -ENOSYS (%s)\n",
                    TmLinuxThreadExeName());
        }
        return -TM_ENOSYS;
    }
    if ((Args[5] == 0) != (Args[6] == 0))
    {
        return -TM_EINVAL;
    }
    StackTop = Args[5] + Args[6];

    if (Flags & TM_CLONE_THREAD)
    {
        if (ExitSignal != 0)
        {
            return -TM_EINVAL;
        }
        return TmLinuxCreateThread(Frame, Flags, (ULONG_PTR)StackTop, (PVOID)Args[3],
                                   (PVOID)Args[2], Args[7]);
    }
    if (Flags & 0x100000000ULL)
    {
        if (Flags & TM_CLONE_SIGHAND)
        {
            return -TM_EINVAL;
        }
        Flags &= ~0x100000000ULL;
        ClearSighand = TRUE;
    }
    if ((Flags & ~TM_CLONE_FORK_ALLOWED) || (Flags & TM_CSIGNAL) || !TM_CLONE_FORK_FLAGS_OK(Flags) ||
        (ExitSignal != 0 && ExitSignal != 17))
    {
        static LONG Logged;

        if (InterlockedExchange(&Logged, 1) == 0)
        {
            DPRINT1("TMABI LINUX: clone3(flags=0x%llx) not supported: -ENOSYS (%s)\n", Flags,
                    TmLinuxThreadExeName());
        }
        return -TM_ENOSYS;
    }
    {
        PTM_LINUX_THREAD_DATA Self = PsGetCurrentThread()->AbiThreadData;
        LONG_PTR Result;

        if (Self != NULL)
        {
            Self->ClearSighandOnFork = ClearSighand;
        }
        Result = TmLinuxSysFork(Frame, (ULONG)(Flags | ExitSignal), (ULONG_PTR)StackTop,
                                (PVOID)Args[3], (PVOID)Args[2]);
        if (Self != NULL)
        {
            Self->ClearSighandOnFork = FALSE;
        }
        return Result;
    }
}

/* set_tid_address(tidptr): remembered for thread exit; returns the thread id */
LONG_PTR
TmLinuxSysSetTidAddress(
    _In_opt_ PVOID TidPtr)
{
    PTM_LINUX_THREAD_DATA Data = TmLinuxCurrentThreadData();

    if (Data == NULL)
    {
        return -TM_ENOMEM;
    }
    Data->ClearChildTid = TidPtr;
    return (LONG_PTR)Data->Tid;
}

LONG_PTR
TmLinuxSysGettid(VOID)
{
    PTM_LINUX_THREAD_DATA Data = TmLinuxCurrentThreadData();

    return (Data != NULL) ? (LONG_PTR)Data->Tid : (LONG_PTR)(ULONG_PTR)PsGetCurrentProcessId();
}

#define TM_RSEQ_SIZE            32
#define TM_RSEQ_CPU_UNREGISTERED ((ULONG)-1)

static
BOOLEAN
TmLinuxRseqWriteCpu(
    _In_ PVOID Area,
    _In_ ULONG Cpu)
{
    ULONG Words[2];
    ULONG Ids[2];

    Words[0] = Cpu;
    Words[1] = Cpu;
    Ids[0] = 0;
    Ids[1] = (Cpu == TM_RSEQ_CPU_UNREGISTERED) ? 0 : Cpu;
    return TmLinuxCopyToUser(Area, Words, sizeof(Words), 4) == 0 &&
           TmLinuxCopyToUser((PUCHAR)Area + 20, Ids, sizeof(Ids), 4) == 0;
}

LONG_PTR
TmLinuxSysRseq(
    _In_ PVOID Area,
    _In_ ULONG Length,
    _In_ LONG Flags,
    _In_ ULONG Signature)
{
    PTM_LINUX_THREAD_DATA Data = TmLinuxCurrentThreadData();

    if (Data == NULL)
    {
        return -TM_ENOMEM;
    }
    if (Flags & 1)
    {
        if (Flags & ~1)
        {
            return -TM_EINVAL;
        }
        if (Data->RseqArea == NULL || Data->RseqArea != Area || Data->RseqLength != Length)
        {
            return -TM_EINVAL;
        }
        if (Data->RseqSignature != Signature)
        {
            return -TM_EPERM;
        }
        TmLinuxRseqWriteCpu(Area, TM_RSEQ_CPU_UNREGISTERED);
        Data->RseqArea = NULL;
        Data->RseqLength = 0;
        Data->RseqSignature = 0;
        InterlockedExchange(&Data->RseqPending, 0);
        return 0;
    }
    if (Flags != 0)
    {
        return -TM_EINVAL;
    }
    if (Data->RseqArea != NULL)
    {
        if (Data->RseqArea != Area || Data->RseqLength != Length)
        {
            return -TM_EINVAL;
        }
        if (Data->RseqSignature != Signature)
        {
            return -TM_EPERM;
        }
        return -TM_EBUSY;
    }
    if (Length < TM_RSEQ_SIZE || ((ULONG_PTR)Area & (TM_RSEQ_SIZE - 1)))
    {
        return -TM_EINVAL;
    }
    if (!TmLinuxRseqWriteCpu(Area, KeGetCurrentProcessorNumber()))
    {
        return -TM_EFAULT;
    }
    Data->RseqLength = Length;
    Data->RseqSignature = Signature;
    Data->RseqArea = Area;
    return 0;
}

VOID
TmLinuxRseqResume(
    _Inout_ PKTRAP_FRAME Frame)
{
    PTM_LINUX_THREAD_DATA Data = PsGetCurrentThread()->AbiThreadData;
    ULONG64 CsPointer = 0, Zero = 0;
    struct
    {
        ULONG Version;
        ULONG Flags;
        ULONG64 StartIp;
        ULONG64 PostCommitOffset;
        ULONG64 AbortIp;
    } Cs;
    ULONG AbortSignature;
    BOOLEAN Bad = FALSE;

    if (Data == NULL || Data->RseqArea == NULL)
    {
        return;
    }
    InterlockedExchange(&Data->RseqPending, 0);
    if (TmLinuxCopyFromUser(&CsPointer, (PUCHAR)Data->RseqArea + 8, sizeof(CsPointer), 8) != 0)
    {
        Bad = TRUE;
    }
    else if (CsPointer != 0)
    {
        if (TmLinuxCopyFromUser(&Cs, (PVOID)(ULONG_PTR)CsPointer, sizeof(Cs), 8) != 0 || Cs.Version != 0 ||
            Cs.StartIp + Cs.PostCommitOffset < Cs.StartIp ||
            (Cs.AbortIp - Cs.StartIp) < Cs.PostCommitOffset)
        {
            Bad = TRUE;
        }
        else if (Frame->Rip - Cs.StartIp < Cs.PostCommitOffset)
        {
            if (Cs.AbortIp < 4 ||
                TmLinuxCopyFromUser(&AbortSignature, (PVOID)(ULONG_PTR)(Cs.AbortIp - 4), sizeof(AbortSignature), 1) != 0 ||
                AbortSignature != Data->RseqSignature)
            {
                Bad = TRUE;
            }
            else
            {
                Frame->Rip = Cs.AbortIp;
            }
        }
        if (!Bad && TmLinuxCopyToUser((PUCHAR)Data->RseqArea + 8, &Zero, sizeof(Zero), 8) != 0)
        {
            Bad = TRUE;
        }
    }
    if (!Bad && !TmLinuxRseqWriteCpu(Data->RseqArea, KeGetCurrentProcessorNumber()))
    {
        Bad = TRUE;
    }
    if (Bad)
    {
        TmLinuxSendSignalInfo(PsGetCurrentProcess(), PsGetCurrentThread(), 11, NULL);
    }
}

VOID
TmLinuxRseqAfterSyscall(VOID)
{
    PTM_LINUX_THREAD_DATA Data = PsGetCurrentThread()->AbiThreadData;

    if (Data != NULL && Data->RseqArea != NULL)
    {
        TmLinuxRseqWriteCpu(Data->RseqArea, KeGetCurrentProcessorNumber());
    }
}

#define TAG_TM_RSEQ_KICK    'kRmT'

static
VOID
NTAPI
TmLinuxRseqKick(
    _In_ PKAPC Apc,
    _Inout_ PKNORMAL_ROUTINE *NormalRoutine,
    _Inout_ PVOID *NormalContext,
    _Inout_ PVOID *SystemArgument1,
    _Inout_ PVOID *SystemArgument2)
{
    PTM_LINUX_THREAD_DATA Data = PsGetCurrentThread()->AbiThreadData;

    UNREFERENCED_PARAMETER(NormalRoutine);
    UNREFERENCED_PARAMETER(NormalContext);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    ExFreePoolWithTag(Apc, TAG_TM_RSEQ_KICK);
    if (Data != NULL)
    {
        InterlockedExchange(&Data->RseqKickQueued, 0);
        KeTmRequestUserReturn();
    }
}

static
VOID
NTAPI
TmLinuxRseqKickRundown(
    _In_ PKAPC Apc)
{
    ExFreePoolWithTag(Apc, TAG_TM_RSEQ_KICK);
}

static
VOID
TmLinuxRseqQueueKick(
    _In_ PKTHREAD Thread,
    _In_ PTM_LINUX_THREAD_DATA Data)
{
    Data->RseqPending = 1;
    if (InterlockedCompareExchange(&Data->RseqKickQueued, 1, 0) == 0)
    {
        PKAPC Apc = ExAllocatePoolWithTag(NonPagedPool, sizeof(KAPC), TAG_TM_RSEQ_KICK);

        if (Apc == NULL)
        {
            InterlockedExchange(&Data->RseqKickQueued, 0);
            return;
        }
        KeInitializeApc(Apc, Thread, OriginalApcEnvironment, TmLinuxRseqKick, TmLinuxRseqKickRundown,
                        NULL, KernelMode, NULL);
        if (!KeInsertQueueApc(Apc, NULL, NULL, IO_NO_INCREMENT))
        {
            ExFreePoolWithTag(Apc, TAG_TM_RSEQ_KICK);
            InterlockedExchange(&Data->RseqKickQueued, 0);
        }
    }
}

VOID
TmLinuxRseqKickThread(
    _In_ PETHREAD Thread)
{
    PTM_LINUX_THREAD_DATA Data = Thread->AbiThreadData;


    if (Data != NULL && Data->RseqArea != NULL)
    {
        TmLinuxRseqQueueKick(&Thread->Tcb, Data);
    }
}

VOID
NTAPI
TmLinuxRseqNotePreempt(
    _In_ PKTHREAD Thread)
{
    PETHREAD EThread = CONTAINING_RECORD(Thread, ETHREAD, Tcb);
    PTM_LINUX_THREAD_DATA Data = EThread->AbiThreadData;
    PKTRAP_FRAME Frame;

    if (Data == NULL || Data->RseqArea == NULL || Thread->InitialStack == NULL)
    {
        return;
    }
    Frame = KeGetTrapFrame(Thread);
    if ((Frame->SegCs & MODE_MASK) != UserMode || Frame->FaultIndicator == 0x4C || Frame->FaultIndicator == 0x4D)
    {
        return;
    }
    TmLinuxRseqQueueKick(Thread, Data);
}

LONG_PTR
TmLinuxSysGetcpu(
    _Out_opt_ PULONG UserCpu,
    _Out_opt_ PULONG UserNode)
{
    ULONG Cpu = KeGetCurrentProcessorNumber(), Node = 0;

    if (UserCpu != NULL && TmLinuxCopyToUser(UserCpu, &Cpu, sizeof(Cpu), 4) != 0)
    {
        return -TM_EFAULT;
    }
    if (UserNode != NULL && TmLinuxCopyToUser(UserNode, &Node, sizeof(Node), 4) != 0)
    {
        return -TM_EFAULT;
    }
    return 0;
}

static
LONG_PTR
TmLinuxAffinityThread(
    _In_ LONG Tid,
    _Out_ PETHREAD *Thread,
    _Out_ PEPROCESS *Process)
{
    if (Tid < 0)
    {
        return -3;
    }
    if (Tid == 0)
    {
        *Thread = PsGetCurrentThread();
        *Process = PsGetCurrentProcess();
        ObReferenceObject(*Thread);
        ObReferenceObject(*Process);
        return 0;
    }
    return TmLinuxLookupTid((ULONG)Tid, Process, Thread) ? 0 : -3;
}

LONG_PTR
TmLinuxSysSchedAffinity(
    _In_ LONG Tid,
    _In_ SIZE_T Length,
    _Inout_ PVOID UserMask,
    _In_ BOOLEAN Set)
{
    PETHREAD Thread;
    PEPROCESS Process;
    ULONG64 Mask = 0;
    LONG_PTR Result;

    if (Set)
    {
        SIZE_T Take = min(Length, sizeof(Mask));

        if (Take != 0 && TmLinuxCopyFromUser(&Mask, UserMask, Take, 1) != 0)
        {
            return -TM_EFAULT;
        }
        Mask &= (ULONG64)KeActiveProcessors;
        if (Mask == 0)
        {
            return -TM_EINVAL;
        }
    }
    else if (Length < sizeof(Mask) || (Length & (sizeof(ULONG64) - 1)))
    {
        return -TM_EINVAL;
    }
    Result = TmLinuxAffinityThread(Tid, &Thread, &Process);
    if (Result != 0)
    {
        return Result;
    }
    if (Set)
    {
        KeSetAffinityThread(&Thread->Tcb, (KAFFINITY)Mask);
        Result = 0;
    }
    else
    {
        Mask = (ULONG64)(Thread->Tcb.Affinity & KeActiveProcessors);
        Result = (TmLinuxCopyToUser(UserMask, &Mask, sizeof(Mask), 1) == 0) ? (LONG_PTR)sizeof(Mask) : -TM_EFAULT;
    }
    ObDereferenceObject(Thread);
    ObDereferenceObject(Process);
    return Result;
}

VOID
TmLinuxThreadComm(
    _In_opt_ PTM_LINUX_THREAD_DATA Thread,
    _Out_writes_(16) PCHAR Comm)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PCSTR Name, p;
    ULONG i;

    if (Thread != NULL && Thread->Comm[0] != '\0')
    {
        RtlCopyMemory(Comm, Thread->Comm, 16);
        return;
    }
    if (Data != NULL && Data->Comm[0] != '\0')
    {
        RtlCopyMemory(Comm, Data->Comm, 16);
        return;
    }
    Name = (Data != NULL) ? Data->ExePath : "";
    for (p = Name; *p != '\0'; p++)
    {
        if (*p == '/')
        {
            Name = p + 1;
        }
    }
    for (i = 0; i < 15 && Name[i] != '\0'; i++)
    {
        Comm[i] = Name[i];
    }
    Comm[i] = '\0';
}

#define TM_PR_SET_PDEATHSIG         1
#define TM_PR_GET_PDEATHSIG         2
#define TM_PR_GET_DUMPABLE          3
#define TM_PR_SET_DUMPABLE          4
#define TM_PR_SET_NAME              15
#define TM_PR_GET_NAME              16
#define TM_PR_GET_SECCOMP           21
#define TM_PR_SET_SECCOMP           22
#define TM_PR_SET_TIMERSLACK        29
#define TM_PR_GET_TIMERSLACK        30
#define TM_PR_SET_MM                35
#define TM_PR_SET_CHILD_SUBREAPER   36
#define TM_PR_GET_CHILD_SUBREAPER   37
#define TM_PR_SET_NO_NEW_PRIVS      38
#define TM_PR_GET_NO_NEW_PRIVS      39
#define TM_PR_SET_MM_ARG_START      8
#define TM_PR_SET_MM_ARG_END        9
#define TM_PR_SET_MM_ENV_START      10
#define TM_PR_SET_MM_ENV_END        11

LONG_PTR
TmLinuxSysPrctl(
    _In_ LONG Option,
    _In_ ULONG64 Arg2,
    _In_ ULONG64 Arg3,
    _In_ ULONG64 Arg4,
    _In_ ULONG64 Arg5)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PTM_LINUX_THREAD_DATA Thread = PsGetCurrentThread()->AbiThreadData;
    CHAR Name[16];
    LONG Value;
    ULONG i;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    switch (Option)
    {
        case TM_PR_SET_PDEATHSIG:
            if (Arg2 > 64)
            {
                return -TM_EINVAL;
            }
            Data->ParentDeathSignal = (LONG)Arg2;
            return 0;
        case TM_PR_GET_PDEATHSIG:
            Value = Data->ParentDeathSignal;
            return TmLinuxCopyToUser((PVOID)(ULONG_PTR)Arg2, &Value, sizeof(Value), 4);
        case TM_PR_GET_DUMPABLE:
            return Data->NotDumpable ? 0 : 1;
        case TM_PR_SET_DUMPABLE:
            if (Arg2 > 1)
            {
                return -TM_EINVAL;
            }
            Data->NotDumpable = (BOOLEAN)(Arg2 == 0);
            return 0;
        case TM_PR_SET_NAME:
            RtlZeroMemory(Name, sizeof(Name));
            for (i = 0; i < 15; i++)
            {
                if (TmLinuxCopyFromUser(&Name[i], (PUCHAR)(ULONG_PTR)Arg2 + i, 1, 1) != 0)
                {
                    return -TM_EFAULT;
                }
                if (Name[i] == '\0')
                {
                    break;
                }
            }
            Name[15] = '\0';
            if (Thread != NULL)
            {
                RtlCopyMemory(Thread->Comm, Name, sizeof(Name));
                if (Thread->Tid == (ULONG)(ULONG_PTR)PsGetCurrentProcessId())
                {
                    RtlCopyMemory(Data->Comm, Name, sizeof(Name));
                }
            }
            return 0;
        case TM_PR_GET_NAME:
            TmLinuxThreadComm(Thread, Name);
            return TmLinuxCopyToUser((PVOID)(ULONG_PTR)Arg2, Name, sizeof(Name), 1);
        case TM_PR_GET_SECCOMP:
            return TmLinuxPrctlSeccomp(FALSE, 0, 0);
        case TM_PR_SET_SECCOMP:
            return TmLinuxPrctlSeccomp(TRUE, Arg2, Arg3);
        case TM_PR_SET_TIMERSLACK:
            Data->TimerSlack = Arg2;
            return 0;
        case TM_PR_GET_TIMERSLACK:
            return (LONG_PTR)((Data->TimerSlack != 0) ? Data->TimerSlack : 50000);
        case TM_PR_SET_MM:
            if (Arg4 != 0 || Arg5 != 0 || Arg3 > (ULONG64)(ULONG_PTR)MmHighestUserAddress)
            {
                return -TM_EINVAL;
            }
            switch (Arg2)
            {
                case TM_PR_SET_MM_ARG_START: Data->MmArgStart = Arg3; return 0;
                case TM_PR_SET_MM_ARG_END: Data->MmArgEnd = Arg3; return 0;
                case TM_PR_SET_MM_ENV_START: Data->MmEnvStart = Arg3; return 0;
                case TM_PR_SET_MM_ENV_END: Data->MmEnvEnd = Arg3; return 0;
                default:
                    DPRINT1("TMABI LINUX: prctl(PR_SET_MM, %I64u) not supported: -EINVAL\n", Arg2);
                    return -TM_EINVAL;
            }
        case TM_PR_SET_CHILD_SUBREAPER:
            Data->ChildSubreaper = (BOOLEAN)(Arg2 != 0);
            return 0;
        case TM_PR_GET_CHILD_SUBREAPER:
            Value = Data->ChildSubreaper ? 1 : 0;
            return TmLinuxCopyToUser((PVOID)(ULONG_PTR)Arg2, &Value, sizeof(Value), 4);
        case TM_PR_SET_NO_NEW_PRIVS:
            if (Arg2 != 1 || Arg3 != 0 || Arg4 != 0 || Arg5 != 0)
            {
                return -TM_EINVAL;
            }
            Data->NoNewPrivs = TRUE;
            return 0;
        case TM_PR_GET_NO_NEW_PRIVS:
            if (Arg2 != 0 || Arg3 != 0 || Arg4 != 0 || Arg5 != 0)
            {
                return -TM_EINVAL;
            }
            return Data->NoNewPrivs ? 1 : 0;
        case 7:     /* PR_GET_KEEPCAPS */
        case 8:     /* PR_SET_KEEPCAPS */
            return TmLinuxPrctlKeepCaps(Option, Arg2);
        default:
            DPRINT1("TMABI LINUX: prctl option %ld not supported: -EINVAL\n", Option);
            return -TM_EINVAL;
    }
}
