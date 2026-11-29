/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_signal.c
 * PURPOSE:         Linux personality: signals between processes
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/linux-fork.md section 8.
 *
 * A signal sent to a process (kill, SIGCHLD from a child that ended, SIGPIPE)
 * is decided on the sender's side where that is possible:
 *
 *   - SIGKILL, or a signal that is not blocked, has no handler and whose
 *     default action is to end the process: the target is terminated at
 *     once, with the signal number as its wait status;
 *   - a blocked signal becomes pending (signalfd and sigprocmask see it);
 *   - an ignored signal is dropped;
 *   - SIGSTOP, or a stop signal (SIGTSTP, SIGTTIN, SIGTTOU) with no handler,
 *     stops the target; SIGCONT continues it;
 *   - a signal with a handler becomes pending and the target's thread is
 *     alerted, which ends a blocking system call with -EINTR.
 *
 * Pending signals that are not blocked are delivered by the target itself:
 * on its way into and out of a system call (TmLinuxSignalsBeforeSyscall,
 * TmLinuxSignalsAfterSyscall), and, when it is running user code, on its
 * next return to user mode: the sender queues a kernel APC to the target's
 * thread (TmLinuxKickThread), which asks for a pass through KiDeliverApc
 * before user code runs again (KeTmRequestUserReturn); there
 * TmLinuxReturnToUser builds the handler frame from the interrupt's trap
 * frame and the exception frame KiInitiateUserApc saved, which together
 * hold every user register.
 *
 * Threads (docs/design/linux-threads.md): the mask and the rt_sigreturn
 * state are per thread. A signal sent to the process is pending on the
 * process and taken by the first thread that does not block it; the kick
 * goes to such a thread. tgkill/tkill make a signal pending on one thread.
 *
 * Limits: no queueing (one pending bit per signal, as for Linux standard
 * signals); stop signals
 * stop the whole process (job control: PsSuspendProcess, SIGCONT resumes it,
 * the parent gets a wait report and SIGCHLD); a sent signal's siginfo has
 * si_signo only (si_pid and si_uid are 0); no alternate signal stack.
 *
 * Signal numbers and SA_ flags: Linux UAPI arch/x86/include/uapi/asm/signal.h
 * (values only, logged in docs/THIRD_PARTY.md).
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EPERM            1
#define TM_ESRCH            3
#define TM_EINTR            4
#define TM_EAGAIN           11
#define TM_EFAULT           14
#define TM_EINVAL           22
#define TM_ENOMEM           12
#define TM_EPIPE            32
#define TM_ENOSYS           38

#define TM_SIGKILL          9
#define TM_SIGPIPE          13
#define TM_SIGCHLD          17
#define TM_SIGCONT          18
#define TM_SIGSTOP          19
#define TM_SIGTSTP          20
#define TM_SIGTTIN          21
#define TM_SIGTTOU          22
#define TM_SIGURG           23
#define TM_SIGWINCH         28

#define TM_SA_RESTART       0x10000000

#define TM_SIGBIT(Signal)   (1ULL << ((Signal) - 1))
#define TM_UNBLOCKABLE      (TM_SIGBIT(TM_SIGKILL) | TM_SIGBIT(TM_SIGSTOP))

/*
 * Guards Process->AbiProcessData against being replaced (execve) or freed
 * (process end) while another process looks at it.
 */
static FAST_MUTEX TmLinuxSignalLock;

/* The Linux personality as stored in EPROCESS, learned from the first Linux
 * process that makes a system call. Signals can also be sent from a
 * non-Linux context (an NT process ending a Linux child's parent...). */
static struct _TM_ABI_PERSONALITY *TmLinuxSignalPersonality;

/* The init process (Dinit), which kill(-1, ...) does not signal */
static HANDLE TmLinuxInitProcessId;

HANDLE
TmLinuxGetInitProcessId(VOID)
{
    return TmLinuxInitProcessId;
}

VOID
NTAPI
TmLinuxSetInitProcessId(
    _In_ HANDLE ProcessId)
{
    TmLinuxInitProcessId = ProcessId;
}

VOID
NTAPI
TmLinuxSignalInitialize(VOID)
{
    ExInitializeFastMutex(&TmLinuxSignalLock);
}

/* The only way AbiProcessData of a live Linux process may be changed. */
VOID
TmLinuxSignalSetProcessData(
    _Inout_ PEPROCESS Process,
    _In_opt_ PVOID NewData)
{
    ExAcquireFastMutex(&TmLinuxSignalLock);
    Process->AbiProcessData = NewData;
    ExReleaseFastMutex(&TmLinuxSignalLock);
}

/* For code that reads another process's Linux data (tmabi_linux_proc.c) */
VOID
TmLinuxSignalLockProcessData(VOID)
{
    ExAcquireFastMutex(&TmLinuxSignalLock);
}

VOID
TmLinuxSignalUnlockProcessData(VOID)
{
    ExReleaseFastMutex(&TmLinuxSignalLock);
}

/* TRUE if the default action leaves the process alone */
static
BOOLEAN
TmLinuxSignalDefaultIgnored(
    _In_ ULONG Signal)
{
    switch (Signal)
    {
        case TM_SIGCHLD:
        case TM_SIGCONT:
        case TM_SIGURG:
        case TM_SIGWINCH:
            return TRUE;
        default:
            return FALSE;
    }
}

/* TRUE if the default action stops the process */
static
BOOLEAN
TmLinuxSignalDefaultStops(
    _In_ ULONG Signal)
{
    return Signal == TM_SIGSTOP || Signal == TM_SIGTSTP || Signal == TM_SIGTTIN ||
           Signal == TM_SIGTTOU;
}

#define TM_STOP_SIGNALS     (TM_SIGBIT(TM_SIGSTOP) | TM_SIGBIT(TM_SIGTSTP) | \
                             TM_SIGBIT(TM_SIGTTIN) | TM_SIGBIT(TM_SIGTTOU))
#define TM_SA_NOCLDSTOP     0x00000001

/* Process-end bookkeeping for tmabi_linux_fork.c: Reaped FALSE marks the
 * process as ended (a zombie), TRUE as collected by wait */
VOID
TmLinuxSignalMarkEnded(
    _In_ PEPROCESS Process,
    _In_ BOOLEAN Reaped)
{
    PTM_LINUX_PROCESS_DATA Data;

    ExAcquireFastMutex(&TmLinuxSignalLock);
    Data = Process->AbiProcessData;
    if (Data != NULL)
    {
        Data->Exiting = TRUE;
        if (Reaped)
        {
            Data->Reaped = TRUE;
        }
    }
    ExReleaseFastMutex(&TmLinuxSignalLock);
}

/* For the terminal code: would this signal have no effect on the caller? */
BOOLEAN
TmLinuxSignalIgnoredOrBlocked(
    _In_ ULONG Signal)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;

    return Data == NULL || Data->SignalHandlers[Signal] == (PVOID)1 ||
           (ThreadData != NULL && (ThreadData->SignalMask & TM_SIGBIT(Signal)) != 0);
}

/*
 * Which thread of Target should take a process-directed signal Bit: the
 * first one that does not block it (referenced), or NULL. *AllBlock is TRUE
 * when every thread blocks it. A thread with no Linux data yet (a first
 * thread that has not made a system call) blocks nothing.
 */
static
PETHREAD
TmLinuxSignalTaker(
    _In_ PEPROCESS Target,
    _In_ ULONG64 Bit,
    _Out_ PBOOLEAN AllBlock)
{
    PETHREAD Thread;

    *AllBlock = TRUE;
    for (Thread = PsGetNextProcessThread(Target, NULL);
         Thread != NULL;
         Thread = PsGetNextProcessThread(Target, Thread))
    {
        PTM_LINUX_THREAD_DATA ThreadData;
        BOOLEAN Takes;

        if (PsIsThreadTerminating(Thread))
        {
            continue;
        }
        ExAcquireFastMutex(&TmLinuxSignalLock);
        ThreadData = Thread->AbiThreadData;
        Takes = (ThreadData == NULL || (ThreadData->SignalMask & Bit) == 0);
        ExReleaseFastMutex(&TmLinuxSignalLock);
        if (Takes)
        {
            *AllBlock = FALSE;
            return Thread;      /* the reference PsGetNextProcessThread took */
        }
    }
    return NULL;
}

/*
 * Stop (Stop == TRUE) or continue a process, and tell its parent: a report
 * for wait4/waitid and SIGCHLD, unless the parent set SA_NOCLDSTOP.
 * Called without TmLinuxSignalLock held.
 */
static
VOID
TmLinuxJobControl(
    _In_ PEPROCESS Target,
    _In_ BOOLEAN Stop,
    _In_ ULONG Signal)
{
    PTM_LINUX_PROCESS_DATA Data;
    PEPROCESS Parent;
    BOOLEAN Changed = FALSE, NoReport = FALSE;

    ExAcquireFastMutex(&TmLinuxSignalLock);
    Data = Target->AbiProcessData;
    if (Data != NULL && Data->JobStopped != Stop)
    {
        Data->JobStopped = Stop;
        Changed = TRUE;
    }
    ExReleaseFastMutex(&TmLinuxSignalLock);
    if (!Changed)
    {
        return;
    }

    Parent = TmLinuxNoteJobState(Target, Stop ? Signal : 0);
    if (Parent != NULL)
    {
        ExAcquireFastMutex(&TmLinuxSignalLock);
        Data = Parent->AbiProcessData;
        NoReport = (Data == NULL || (Data->SignalFlags[TM_SIGCHLD] & TM_SA_NOCLDSTOP) != 0);
        ExReleaseFastMutex(&TmLinuxSignalLock);
        if (!NoReport)
        {
            TM_LINUX_SIGINFO Info;

            Info.Code = Stop ? TM_CLD_STOPPED : TM_CLD_CONTINUED;
            Info.Pid = (ULONG)(ULONG_PTR)Target->UniqueProcessId;
            Info.Uid = 0;
            Info.Status = (LONG)Signal;
            TmLinuxSendSignalInfo(Parent, NULL, TM_SIGCHLD, &Info);
        }
        ObDereferenceObject(Parent);
    }

    /* Last: stopping the caller itself takes effect at once */
    if (Stop)
    {
        DPRINT("TMABI LINUX: signal %lu stops pid %lu\n", Signal,
               (ULONG)(ULONG_PTR)Target->UniqueProcessId);
        PsSuspendProcess(Target);
    }
    else
    {
        PsResumeProcess(Target);
    }
}

/*
 * Send a signal to a Linux process (the caller's own process included).
 * The caller holds a reference on Target. Signal 0 only checks that the
 * process exists. Returns 0 or a negative errno.
 */
#define TAG_TM_SIGNAL_KICK  'kSmT'

static
VOID
NTAPI
TmLinuxKickRoutine(
    _In_ PKAPC Apc,
    _Inout_ PKNORMAL_ROUTINE *NormalRoutine,
    _Inout_ PVOID *NormalContext,
    _Inout_ PVOID *SystemArgument1,
    _Inout_ PVOID *SystemArgument2)
{
    UNREFERENCED_PARAMETER(NormalRoutine);
    UNREFERENCED_PARAMETER(NormalContext);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    ExFreePoolWithTag(Apc, TAG_TM_SIGNAL_KICK);
    KeTmRequestUserReturn();
}

static
VOID
NTAPI
TmLinuxKickRundown(
    _In_ PKAPC Apc)
{
    ExFreePoolWithTag(Apc, TAG_TM_SIGNAL_KICK);
}

/*
 * Make a thread look at its pending signals soon. A kernel APC reaches the
 * thread wherever it is: running user code on another processor (an
 * interprocessor interrupt), ready to run, or waiting in the kernel. It
 * makes the thread pass through TmLinuxReturnToUser before it runs user
 * code again. In an alertable wait the same request ends the wait like an
 * alert (STATUS_USER_APC, -EINTR).
 */
static
VOID
TmLinuxKickThread(
    _In_ PETHREAD Thread)
{
    PKAPC Apc = ExAllocatePoolWithTag(NonPagedPool, sizeof(KAPC), TAG_TM_SIGNAL_KICK);

    if (Apc == NULL)
    {
        return;     /* the alert below still ends a blocking system call */
    }
    KeInitializeApc(Apc, &Thread->Tcb, OriginalApcEnvironment, TmLinuxKickRoutine,
                    TmLinuxKickRundown, NULL, KernelMode, NULL);
    if (!KeInsertQueueApc(Apc, NULL, NULL, IO_NO_INCREMENT))
    {
        ExFreePoolWithTag(Apc, TAG_TM_SIGNAL_KICK);
    }
}

/* Alert the thread that is to take a pending signal (TargetThread, or for
 * a process-directed signal one that does not block it): ends a blocking
 * system call with -EINTR, and interrupts user code, so the signal is
 * delivered */
static
VOID
TmLinuxWakeForSignal(
    _In_ PEPROCESS Target,
    _In_opt_ PETHREAD TargetThread,
    _In_ ULONG Signal)
{
    PETHREAD Thread = TargetThread;
    BOOLEAN AllBlock;

    if (Thread == NULL)
    {
        Thread = TmLinuxSignalTaker(Target, TM_SIGBIT(Signal), &AllBlock);
        if (Thread == NULL)
        {
            return;
        }
    }
    if (Thread != PsGetCurrentThread())
    {
        /* (the caller's own thread delivers on the way out of this call) */
        KeAlertThread(&Thread->Tcb, UserMode);
        TmLinuxKickThread(Thread);
    }
    if (TargetThread == NULL)
    {
        ObDereferenceObject(Thread);
    }
}

static
LONG_PTR
TmLinuxSendSignalEx(
    _In_ PEPROCESS Target,
    _In_opt_ PETHREAD TargetThread,
    _In_ ULONG Signal,
    _In_opt_ const TM_LINUX_SIGINFO *Info,
    _In_ BOOLEAN WakeNow);

/* A signal from the kernel itself (si_code SI_KERNEL) */
LONG_PTR
TmLinuxSendSignal(
    _In_ PEPROCESS Target,
    _In_ ULONG Signal)
{
    return TmLinuxSendSignalEx(Target, NULL, Signal, NULL, TRUE);
}

LONG_PTR
TmLinuxSendSignalInfo(
    _In_ PEPROCESS Target,
    _In_opt_ PETHREAD TargetThread,
    _In_ ULONG Signal,
    _In_opt_ const TM_LINUX_SIGINFO *Info)
{
    return TmLinuxSendSignalEx(Target, TargetThread, Signal, Info, TRUE);
}

/* siginfo for a signal sent by the current process (kill, SI_USER) */
static
VOID
TmLinuxSenderInfo(
    _Out_ PTM_LINUX_SIGINFO Info,
    _In_ LONG Code)
{
    Info->Code = Code;
    Info->Pid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
    Info->Uid = TmLinuxCurrentUid();    /* the sender's real uid */
    Info->Status = 0;
}

/* WakeNow FALSE: a caught signal is only marked pending; the caller wakes
 * the target later with TmLinuxWakeForSignal. TargetThread: a signal for
 * that thread only (tgkill); NULL: for the process. */
static
LONG_PTR
TmLinuxSendSignalEx(
    _In_ PEPROCESS Target,
    _In_opt_ PETHREAD TargetThread,
    _In_ ULONG Signal,
    _In_opt_ const TM_LINUX_SIGINFO *Info,
    _In_ BOOLEAN WakeNow)
{
    PTM_LINUX_PROCESS_DATA Data;
    PTM_LINUX_THREAD_DATA ThreadData = NULL;
    BOOLEAN Kill = FALSE, Wake = FALSE, Stop = FALSE, Continue = FALSE;
    BOOLEAN AllBlock = FALSE;

    if (Signal > 64)
    {
        return -TM_EINVAL;
    }

    /* Blocked means: by the target thread, or by every thread */
    if (Signal != 0 && TargetThread == NULL)
    {
        PETHREAD Taker = TmLinuxSignalTaker(Target, TM_SIGBIT(Signal), &AllBlock);

        if (Taker != NULL)
        {
            ObDereferenceObject(Taker);
        }
    }

    ExAcquireFastMutex(&TmLinuxSignalLock);
    if (TargetThread != NULL)
    {
        ThreadData = TargetThread->AbiThreadData;
        AllBlock = (ThreadData != NULL && (ThreadData->SignalMask & TM_SIGBIT(Signal)) != 0);
    }
    Data = Target->AbiProcessData;
    if (Data == NULL || Target->AbiPersonality != TmLinuxSignalPersonality || Data->Reaped)
    {
        /* Not a Linux process, or one that is gone; a zombie whose data is
         * already freed still takes the signal, with no effect */
        ExReleaseFastMutex(&TmLinuxSignalLock);
        return (Data == NULL && Target->AbiPersonality == TmLinuxSignalPersonality && TmLinuxIsZombie(Target)) ?
               0 : -TM_ESRCH;
    }
    if (Data->Exiting)
    {
        /* A zombie: the signal is accepted and has no effect, as on Linux */
        ExReleaseFastMutex(&TmLinuxSignalLock);
        return 0;
    }
    if (Signal != 0)
    {
        ULONG64 Bit = TM_SIGBIT(Signal);
        PVOID Handler = Data->SignalHandlers[Signal];
        BOOLEAN Blocked = AllBlock && (Bit & TM_UNBLOCKABLE) == 0;
        volatile ULONG64 *Pending = (ThreadData != NULL) ? &ThreadData->PendingSignals
                                                         : &Data->PendingSignals;
        PTM_LINUX_SIGINFO PendingInfo = (ThreadData != NULL) ? &ThreadData->PendingInfo[Signal]
                                                             : &Data->PendingInfo[Signal];
        TM_LINUX_SIGINFO KernelInfo = { TM_SI_KERNEL, 0, 0, 0 };

        /* The first sender of a signal that is not pending yet is kept */
        if (!(*Pending & Bit))
        {
            *PendingInfo = (Info != NULL) ? *Info : KernelInfo;
        }

        /* A stop signal cancels a pending SIGCONT and the other way round */
        if (Signal == TM_SIGCONT)
        {
            InterlockedAnd64((PLONG64)&Data->PendingSignals, ~(LONG64)TM_STOP_SIGNALS);
            Continue = Data->JobStopped;
        }
        else if (TmLinuxSignalDefaultStops(Signal))
        {
            InterlockedAnd64((PLONG64)&Data->PendingSignals, ~(LONG64)TM_SIGBIT(TM_SIGCONT));
        }

        if (Signal == TM_SIGKILL)
        {
            Kill = TRUE;
        }
        else if (Signal == TM_SIGSTOP)
        {
            Stop = TRUE;
        }
        else if (Blocked)
        {
            InterlockedOr64((PLONG64)Pending, (LONG64)Bit);
        }
        else if (Handler == (PVOID)1 || (Handler == NULL && TmLinuxSignalDefaultIgnored(Signal)))
        {
            /* dropped (SIGCONT has continued the process above) */
        }
        else if (Handler == NULL && TmLinuxSignalDefaultStops(Signal))
        {
            Stop = TRUE;
        }
        else if (Handler == NULL)
        {
            Kill = TRUE;
        }
        else
        {
            InterlockedOr64((PLONG64)Pending, (LONG64)Bit);
            Wake = TRUE;
        }
    }
    ExReleaseFastMutex(&TmLinuxSignalLock);

    if (Continue)
    {
        TmLinuxJobControl(Target, FALSE, Signal);
    }
    if (Stop)
    {
        TmLinuxJobControl(Target, TRUE, Signal);
        return 0;
    }

    if (Kill)
    {
        DPRINT("TMABI LINUX: signal %lu ends pid %lu\n", Signal,
               (ULONG)(ULONG_PTR)Target->UniqueProcessId);
        TmLinuxRecordExit(Target, (LONG)Signal);
        PsTerminateProcess(Target, (NTSTATUS)(128 + Signal));
    }
    else if (Wake && WakeNow)
    {
        /* End a blocking system call in the target. Its waits are alertable
         * user-mode waits and return STATUS_ALERTED. */
        TmLinuxWakeForSignal(Target, TargetThread, Signal);
    }
    return 0;
}

/*
 * Send a signal to every Linux process of a process group, as one event:
 *   1. members that catch it get it marked pending (not woken yet);
 *   2. members it ends or stops are ended or stopped;
 *   3. the members of step 1 are woken.
 * So a shell that waits for a job ended by Ctrl-C already has its own
 * SIGINT pending when it learns of the job's end, as on Linux, where all
 * members receive the signal before any of them runs again. (Without this,
 * on two processors the shell saw its child die of SIGINT, with no SIGINT
 * of its own, and exited before its trap ran.)
 * The caller's own process comes last. Returns how many got it.
 */
static
ULONG
TmLinuxSignalGroupCount(
    _In_ ULONG Group,
    _In_ ULONG Signal,
    _In_opt_ const TM_LINUX_SIGINFO *Info)
{
    PEPROCESS Self = PsGetCurrentProcess();
    PEPROCESS Target;
    BOOLEAN SignalSelf = FALSE;
    ULONG Sent = 0, Step;

    for (Step = 0; Step < 3; Step++)
    {
        for (Target = PsGetNextProcess(NULL); Target != NULL; Target = PsGetNextProcess(Target))
        {
            PTM_LINUX_PROCESS_DATA Data;
            ULONG TargetGroup = 0;
            BOOLEAN Catches = FALSE;

            if (TmLinuxSignalPersonality == NULL || Target->AbiPersonality != TmLinuxSignalPersonality)
            {
                continue;
            }
            ExAcquireFastMutex(&TmLinuxSignalLock);
            Data = Target->AbiProcessData;
            if (Data != NULL)
            {
                /* A process that never joined a group is alone in its own */
                TargetGroup = (Data->ProcessGroupId != NULL)
                              ? (ULONG)(ULONG_PTR)Data->ProcessGroupId
                              : (ULONG)(ULONG_PTR)Target->UniqueProcessId;
                Catches = (Signal != 0 && Signal != TM_SIGKILL && Signal != TM_SIGSTOP &&
                           (ULONG_PTR)Data->SignalHandlers[Signal] > 1);
            }
            ExReleaseFastMutex(&TmLinuxSignalLock);
            if (TargetGroup != Group)
            {
                continue;
            }
            if (Target == Self)
            {
                SignalSelf = TRUE;
                continue;
            }
            if (Step == 0 && Catches)
            {
                if (TmLinuxSendSignalEx(Target, NULL, Signal, Info, FALSE) == 0)
                {
                    Sent++;
                }
            }
            else if (Step == 1 && !Catches)
            {
                if (TmLinuxSendSignalEx(Target, NULL, Signal, Info, TRUE) == 0)
                {
                    Sent++;
                }
            }
            else if (Step == 2 && Catches)
            {
                TmLinuxWakeForSignal(Target, NULL, Signal);
            }
        }
    }
    if (SignalSelf && TmLinuxSendSignalEx(Self, NULL, Signal, Info, TRUE) == 0)
    {
        Sent++;
    }
    return Sent;
}

/* For the terminal code: a signal for a whole process group */
VOID
TmLinuxSignalGroup(
    _In_ ULONG Group,
    _In_ ULONG Signal)
{
    TmLinuxSignalGroupCount(Group, Signal, NULL);    /* from the terminal: SI_KERNEL */
}

/*
 * kill(). pid > 0: that process. pid == 0: the caller's process group.
 * pid < -1: process group -pid. pid == -1: every Linux process except the
 * caller and init.
 */
LONG_PTR
TmLinuxSysKill(
    _In_ LONG Pid,
    _In_ LONG Signal)
{
    PEPROCESS Self = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA SelfData = Self->AbiProcessData;
    PEPROCESS Target;
    LONG_PTR Result;
    TM_LINUX_SIGINFO Info;

    if (Signal < 0 || Signal > 64)
    {
        return -TM_EINVAL;
    }
    TmLinuxSenderInfo(&Info, TM_SI_USER);

    if (Pid > 0)
    {
        if ((HANDLE)(LONG_PTR)Pid == PsGetCurrentProcessId())
        {
            return TmLinuxSendSignalInfo(Self, NULL, (ULONG)Signal, &Info);
        }
        if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(LONG_PTR)Pid, &Target)))
        {
            return -TM_ESRCH;
        }
        Result = TmLinuxSendSignalInfo(Target, NULL, (ULONG)Signal, &Info);
        ObDereferenceObject(Target);
        return Result;
    }

    if (Pid == -1)
    {
        /* Every Linux process except the caller and init, as on Linux
         * (everything is uid 0, so the caller may signal all of them). NT
         * processes are not touched. -ESRCH if there was none. */
        ULONG Sent = 0;

        for (Target = PsGetNextProcess(NULL); Target != NULL; Target = PsGetNextProcess(Target))
        {
            if (Target == Self || TmLinuxSignalPersonality == NULL ||
                Target->AbiPersonality != TmLinuxSignalPersonality ||
                (TmLinuxInitProcessId != NULL && Target->UniqueProcessId == TmLinuxInitProcessId))
            {
                continue;
            }
            if (TmLinuxSendSignalInfo(Target, NULL, (ULONG)Signal, &Info) == 0)
            {
                Sent++;
            }
        }
        return Sent != 0 ? 0 : -TM_ESRCH;
    }

    /* A process group */
    {
        ULONG_PTR Group = (Pid == 0)
                          ? (SelfData != NULL ? (ULONG_PTR)SelfData->ProcessGroupId : 0)
                          : (ULONG_PTR)(-(LONG_PTR)Pid);

        if (Group == 0)
        {
            /* The caller never joined a group: it is alone in its own */
            return TmLinuxSendSignalInfo(Self, NULL, (ULONG)Signal, &Info);
        }
        return TmLinuxSignalGroupCount((ULONG)Group, (ULONG)Signal, &Info) != 0 ? 0 : -TM_ESRCH;
    }
}

/*
 * Apply a new alternate stack (stack_t values) for the current thread, at
 * user stack pointer Sp: the rules of sigaltstack(2). 0 or a negative errno.
 */
static
LONG_PTR
TmLinuxSetAltStack(
    _In_ PTM_LINUX_THREAD_DATA ThreadData,
    _In_ ULONG64 Sp,
    _In_ ULONG64 Base,
    _In_ LONG Flags,
    _In_ ULONG64 Size)
{
    ULONG Mode = (ULONG)Flags & ~TM_SS_AUTODISARM;

    if (TmLinuxOnAltStack(ThreadData, Sp))
    {
        return -1;      /* EPERM: cannot change the stack it runs on */
    }
    if (Mode != 0 && Mode != TM_SS_ONSTACK && Mode != TM_SS_DISABLE)
    {
        return -TM_EINVAL;
    }
    if (Mode == TM_SS_DISABLE)
    {
        ThreadData->AltStackBase = 0;
        ThreadData->AltStackSize = 0;
        ThreadData->AltStackFlags = 0;
        return 0;
    }
    if (Size < TM_MINSIGSTKSZ)
    {
        return -TM_ENOMEM;
    }
    ThreadData->AltStackBase = Base;
    ThreadData->AltStackSize = Size;
    ThreadData->AltStackFlags = (ULONG)Flags & TM_SS_AUTODISARM;
    return 0;
}

/*
 * sigaltstack(ss, old_ss). stack_t: ss_sp (8), ss_flags (int, padded to 8),
 * ss_size (8). old_ss gets SS_ONSTACK while running on it, SS_DISABLE when
 * there is none.
 */
LONG_PTR
TmLinuxSysSigaltstack(
    _In_ PKTRAP_FRAME Frame,
    _In_opt_ PVOID UserNew,
    _In_opt_ PVOID UserOld)
{
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;
    ULONG64 New[3], Old[3];
    LONG_PTR Result = 0;

    if (ThreadData == NULL)
    {
        return -TM_EINVAL;
    }
    Old[0] = ThreadData->AltStackBase;
    Old[1] = (ThreadData->AltStackSize == 0) ? TM_SS_DISABLE
             : ((TmLinuxOnAltStack(ThreadData, Frame->Rsp) ? TM_SS_ONSTACK : 0) |
                ThreadData->AltStackFlags);
    Old[2] = ThreadData->AltStackSize;

    if (UserNew != NULL)
    {
        __try
        {
            ProbeForRead(UserNew, sizeof(New), 1);
            RtlCopyMemory(New, UserNew, sizeof(New));
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -TM_EFAULT;
        }
        Result = TmLinuxSetAltStack(ThreadData, Frame->Rsp, New[0], (LONG)New[1], New[2]);
        if (Result != 0)
        {
            return Result;
        }
    }
    if (UserOld != NULL)
    {
        __try
        {
            ProbeForWrite(UserOld, sizeof(Old), 1);
            RtlCopyMemory(UserOld, Old, sizeof(Old));
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -TM_EFAULT;
        }
    }
    return 0;
}

/*
 * tgkill(tgid, tid, sig), and tkill(tid, sig) as Tgid 0: a signal for one
 * thread. Its default action (end, stop) still acts on the whole process.
 */
LONG_PTR
TmLinuxSysTgkill(
    _In_ LONG Tgid,
    _In_ LONG Tid,
    _In_ LONG Signal)
{
    PEPROCESS Target = NULL;
    PETHREAD Thread = NULL;
    LONG_PTR Result;

    if (Tid <= 0 || Tgid < 0 || Signal < 0 || Signal > 64)
    {
        return -TM_EINVAL;
    }
    if (Tgid > 0)
    {
        if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(LONG_PTR)Tgid, &Target)))
        {
            return -TM_ESRCH;
        }
        Thread = TmLinuxLookupThread(Target, (ULONG)Tid);
        if (Thread == NULL)
        {
            ObDereferenceObject(Target);
            return -TM_ESRCH;
        }
    }
    else if (!TmLinuxLookupTid((ULONG)Tid, &Target, &Thread))
    {
        return -TM_ESRCH;
    }

    {
        TM_LINUX_SIGINFO Info;

        TmLinuxSenderInfo(&Info, TM_SI_TKILL);
        Result = TmLinuxSendSignalEx(Target, Thread, (ULONG)Signal, &Info, TRUE);
    }
    ObDereferenceObject(Thread);
    ObDereferenceObject(Target);
    return Result;
}

/*
 * setpgid(pid, pgid). pid 0 is the caller; otherwise it must be a child of
 * the caller. pgid 0 means "a group of its own" (the target's pid). Session
 * rules beyond that are not checked.
 */
LONG_PTR
TmLinuxSysSetpgid(
    _In_ LONG Pid,
    _In_ LONG Pgid)
{
    PEPROCESS Self = PsGetCurrentProcess();
    PEPROCESS Target = Self;
    PTM_LINUX_PROCESS_DATA Data;
    LONG_PTR Result = 0;

    if (Pid < 0 || Pgid < 0)
    {
        return -TM_EINVAL;
    }
    if (Pid != 0 && (HANDLE)(LONG_PTR)Pid != PsGetCurrentProcessId())
    {
        if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(LONG_PTR)Pid, &Target)))
        {
            return -TM_ESRCH;
        }
    }
    if (Pgid == 0)
    {
        Pgid = (LONG)(ULONG_PTR)Target->UniqueProcessId;
    }

    ExAcquireFastMutex(&TmLinuxSignalLock);
    Data = Target->AbiProcessData;
    if (Data == NULL || Target->AbiPersonality != TmLinuxSignalPersonality ||
        (Target != Self && Data->ParentProcessId != (PVOID)PsGetCurrentProcessId()))
    {
        Result = -TM_ESRCH;
    }
    else if (Data->IsSessionLeader)
    {
        Result = -1;    /* EPERM: a session leader stays in its group */
    }
    else
    {
        Data->ProcessGroupId = (PVOID)(ULONG_PTR)Pgid;
    }
    ExReleaseFastMutex(&TmLinuxSignalLock);

    if (Target != Self)
    {
        ObDereferenceObject(Target);
    }
    return Result;
}

/* The lowest signal pending for the current thread (on it or on its
 * process) that it does not block, or 0 */
static
ULONG
TmLinuxNextDeliverable(
    _In_ PTM_LINUX_PROCESS_DATA Data,
    _In_ PTM_LINUX_THREAD_DATA ThreadData)
{
    ULONG64 Ready = (Data->PendingSignals | ThreadData->PendingSignals) &
                    (~ThreadData->SignalMask | TM_UNBLOCKABLE);
    ULONG Signal;

    if (Ready == 0)
    {
        return 0;
    }
    for (Signal = 1; Signal <= 64; Signal++)
    {
        if (Ready & TM_SIGBIT(Signal))
        {
            return Signal;
        }
    }
    return 0;
}

BOOLEAN
TmLinuxSignalPendingForCurrent(VOID)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;

    if (PsIsThreadTerminating(PsGetCurrentThread()))
    {
        return TRUE;
    }
    if (Data == NULL || ThreadData == NULL)
    {
        return FALSE;
    }
    return (BOOLEAN)(((Data->PendingSignals | ThreadData->PendingSignals) &
                      (~ThreadData->SignalMask | TM_UNBLOCKABLE)) != 0);
}

LONG_PTR
TmLinuxSetTemporaryMask(
    _In_ PVOID UserMask,
    _In_ SIZE_T MaskSize)
{
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;
    ULONG64 NewMask;

    if (ThreadData == NULL || MaskSize != sizeof(ULONG64))
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(&NewMask, UserMask, sizeof(NewMask), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (!ThreadData->SuspendMaskSaved)
    {
        ThreadData->SuspendMask = ThreadData->SignalMask;
        ThreadData->SuspendMaskSaved = TRUE;
    }
    ThreadData->SignalMask = NewMask & ~TM_UNBLOCKABLE;
    return 0;
}

/* Take a pending signal for the current thread: from its own set first,
 * then from the process's. FALSE if another thread took it first. */
BOOLEAN
TmLinuxTakePendingSignal(
    _In_ PTM_LINUX_PROCESS_DATA Data,
    _In_ PTM_LINUX_THREAD_DATA ThreadData,
    _In_ ULONG Signal,
    _Out_opt_ PTM_LINUX_SIGINFO Info)
{
    LONG64 Bit = (LONG64)TM_SIGBIT(Signal);
    TM_LINUX_SIGINFO Taken;
    BOOLEAN Took;

    /* Read first: a new sender writes the record only while the bit is clear */
    Taken = (ThreadData->PendingSignals & Bit) ? ThreadData->PendingInfo[Signal]
                                               : Data->PendingInfo[Signal];
    Took = (InterlockedAnd64((PLONG64)&ThreadData->PendingSignals, ~Bit) & Bit) != 0;
    if (!Took)
    {
        Took = (InterlockedAnd64((PLONG64)&Data->PendingSignals, ~Bit) & Bit) != 0;
    }
    if (Took && Taken.Code == TM_SI_TIMER)
    {
        TmLinuxPosixTimerDelivered(Data, &Taken);
    }
    if (Info != NULL)
    {
        *Info = Taken;
    }
    return Took;
}

/* A POSIX timer was set again or deleted: its signal, if still pending,
 * is dropped, as Linux does */
VOID
TmLinuxCancelTimerSignal(
    _In_ PEPROCESS Process,
    _In_ ULONG ThreadId,
    _In_ ULONG Signal,
    _In_ LONG TimerId)
{
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    PETHREAD Thread = NULL;
    ULONG64 Bit = TM_SIGBIT(Signal);

    if (Data == NULL || Signal == 0 || Signal > 64)
    {
        return;
    }
    if (ThreadId != 0 && !NT_SUCCESS(PsLookupThreadByThreadId(UlongToHandle(ThreadId), &Thread)))
    {
        Thread = NULL;
    }
    ExAcquireFastMutex(&TmLinuxSignalLock);
    if ((Data->PendingSignals & Bit) && Data->PendingInfo[Signal].Code == TM_SI_TIMER &&
        (LONG)Data->PendingInfo[Signal].Pid == TimerId)
    {
        InterlockedAnd64((PLONG64)&Data->PendingSignals, ~(LONG64)Bit);
    }
    if (Thread != NULL && PsGetThreadProcess(Thread) == Process && Thread->AbiThreadData != NULL)
    {
        PTM_LINUX_THREAD_DATA ThreadData = Thread->AbiThreadData;

        if ((ThreadData->PendingSignals & Bit) && ThreadData->PendingInfo[Signal].Code == TM_SI_TIMER &&
            (LONG)ThreadData->PendingInfo[Signal].Pid == TimerId)
        {
            InterlockedAnd64((PLONG64)&ThreadData->PendingSignals, ~(LONG64)Bit);
        }
    }
    ExReleaseFastMutex(&TmLinuxSignalLock);
    if (Thread != NULL)
    {
        ObDereferenceObject(Thread);
    }
}

/* Is the signal pending for the process, or for the given thread? */
BOOLEAN
TmLinuxSignalQueued(
    _In_ PEPROCESS Process,
    _In_opt_ PETHREAD Thread,
    _In_ ULONG Signal)
{
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    PTM_LINUX_THREAD_DATA ThreadData = (Thread != NULL) ? Thread->AbiThreadData : NULL;

    if (Data == NULL || Signal == 0 || Signal > 64)
    {
        return FALSE;
    }
    if (Data->PendingSignals & TM_SIGBIT(Signal))
    {
        return TRUE;
    }
    return (BOOLEAN)(ThreadData != NULL && (ThreadData->PendingSignals & TM_SIGBIT(Signal)) != 0);
}

/*
 * Deliver every pending, unblocked signal of the current process: build the
 * handler frame, drop the signal if it is ignored, or end the process.
 * Returns TRUE if at least one handler frame was built. *Ended is set when
 * a signal ended the process (it stops running when it leaves the kernel).
 */
static
BOOLEAN
TmLinuxDeliverPending(
    _In_ PEPROCESS Process,
    _In_ PTM_LINUX_PROCESS_DATA Data,
    _In_ PTM_LINUX_THREAD_DATA ThreadData,
    _Inout_ PKTRAP_FRAME Frame,
    _Inout_opt_ PKEXCEPTION_FRAME ExceptionFrame,
    _Out_ PBOOLEAN Ended)
{
    BOOLEAN Delivered = FALSE;
    ULONG64 SavedMask;
    ULONG Signal;

    *Ended = FALSE;
    while ((Signal = TmLinuxNextDeliverable(Data, ThreadData)) != 0)
    {
        PVOID Handler = Data->SignalHandlers[Signal];
        TM_LINUX_SIGINFO Info;

        if (!TmLinuxTakePendingSignal(Data, ThreadData, Signal, &Info))
        {
            continue;
        }

        if (Handler == (PVOID)1 || (Handler == NULL && TmLinuxSignalDefaultIgnored(Signal)))
        {
            continue;
        }
        if (Handler == NULL && TmLinuxSignalDefaultStops(Signal))
        {
            TmLinuxJobControl(Process, TRUE, Signal);   /* returns once continued */
            continue;
        }
        if (Handler == NULL)
        {
            TmLinuxRecordExit(Process, (LONG)Signal);
            PsTerminateProcess(Process, (NTSTATUS)(128 + Signal));
            *Ended = TRUE;
            return Delivered;
        }

        /* The handler returns to the current mask, except after
         * rt_sigsuspend: then to the mask from before that call. Only the
         * first frame built (the last handler to return) restores it. */
        SavedMask = ThreadData->SignalMask;
        if (ThreadData->SuspendMaskSaved)
        {
            SavedMask = ThreadData->SuspendMask;
            ThreadData->SuspendMaskSaved = FALSE;
        }
        if (NT_SUCCESS(TmLinuxDeliverSignalAt(Process, Signal, &SavedMask, Frame,
                                              ExceptionFrame, NULL, &Info)))
        {
            Delivered = TRUE;
        }
    }
    return Delivered;
}

/*
 * Called before a system call is dispatched. If a signal with a handler is
 * waiting, the handler runs first and the system call is made again when it
 * returns (the saved instruction pointer is moved back onto the two-byte
 * "syscall" instruction; rax still holds the call number). Returns TRUE if
 * the system call must not be dispatched now.
 */
BOOLEAN
TmLinuxSignalsBeforeSyscall(
    _Inout_ PKTRAP_FRAME Frame)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;
    ULONG64 SavedRip;
    BOOLEAN Ended;

    if (TmLinuxSignalPersonality == NULL)
    {
        TmLinuxSignalPersonality = Process->AbiPersonality;
    }
    if (Data == NULL || ThreadData == NULL || TmLinuxNextDeliverable(Data, ThreadData) == 0)
    {
        return FALSE;
    }
    if (Frame->Rax == 15)
    {
        /* rt_sigreturn: let the handler that is returning finish first */
        return FALSE;
    }

    KeTestAlertThread(UserMode);
    SavedRip = Frame->Rip;
    Frame->Rip -= 2;
    if (TmLinuxDeliverPending(Process, Data, ThreadData, Frame, NULL, &Ended) || Ended)
    {
        /* A handler runs first, or the process is ending: either way this
         * system call is not carried out now */
        return TRUE;
    }
    /* Only ignored signals were pending: go on as if nothing happened */
    Frame->Rip = SavedRip;
    return FALSE;
}

/* System calls that are made again after a handler installed with
 * SA_RESTART: read, write, readv, writev, wait4, waitid. */
static
BOOLEAN
TmLinuxSyscallRestartable(
    _In_ ULONG Number)
{
    return Number == 0 || Number == 1 || Number == 19 || Number == 20 ||
           Number == 61 || Number == 247;
}

/*
 * Called after a system call was dispatched, with its result in Frame->Rax.
 */
VOID
TmLinuxSignalsAfterSyscall(
    _Inout_ PKTRAP_FRAME Frame,
    _In_ ULONG Number)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;
    BOOLEAN Ended;
    ULONG Signal;

    if (Data == NULL || ThreadData == NULL)
    {
        return;
    }
    TmLinuxRseqAfterSyscall();

    /* write() (and sendfile, splice, tee, vmsplice) to a pipe or socket
     * nobody reads raises SIGPIPE */
    if ((Number == 1 || Number == 20 || Number == 40 || Number == 275 || Number == 276 ||
         Number == 278 || (Number == 44 && !(Frame->R10 & 0x4000)) ||
         (Number == 46 && !(Frame->Rdx & 0x4000))) && (LONG_PTR)Frame->Rax == -TM_EPIPE)
    {
        TM_LINUX_SIGINFO Info;

        TmLinuxSenderInfo(&Info, TM_SI_USER);   /* as Linux does for SIGPIPE */
        TmLinuxSendSignalInfo(Process, NULL, TM_SIGPIPE, &Info);
        if (Process->AbiProcessData != Data)
        {
            return;
        }
    }

    Signal = TmLinuxNextDeliverable(Data, ThreadData);

    if ((LONG_PTR)Frame->Rax == -TM_ERESTARTSYS)
    {
        if (Signal != 0 && (ULONG_PTR)Data->SignalHandlers[Signal] > 1 &&
            !(Data->SignalFlags[Signal] & TM_SA_RESTART))
        {
            Frame->Rax = (ULONG64)-TM_EINTR;
        }
        else
        {
            /* Stopped and continued, or the handler restarts: again */
            Frame->Rax = Number;
            Frame->Rip -= 2;
        }
    }

    if (Signal == 0)
    {
        if (ThreadData->SuspendMaskSaved)
        {
            ThreadData->SignalMask = ThreadData->SuspendMask;
            ThreadData->SuspendMaskSaved = FALSE;
        }
        return;
    }

    KeTestAlertThread(UserMode);

    if (Number != 15 && (LONG_PTR)Frame->Rax == -TM_EINTR &&
        TmLinuxSyscallRestartable(Number) &&
        (ULONG_PTR)Data->SignalHandlers[Signal] > 1 &&
        (Data->SignalFlags[Signal] & TM_SA_RESTART))
    {
        Frame->Rax = Number;
        Frame->Rip -= 2;
    }

    TmLinuxDeliverPending(Process, Data, ThreadData, Frame, NULL, &Ended);

    if (ThreadData->SuspendMaskSaved)
    {
        ThreadData->SignalMask = ThreadData->SuspendMask;
        ThreadData->SuspendMaskSaved = FALSE;
    }
}

/*
 * On the way back to user mode after a kick (TmLinuxKickThread), from
 * KiDeliverApc at PASSIVE_LEVEL. TrapFrame is the frame user mode returns
 * through: an interrupt frame when user code was interrupted (then
 * ExceptionFrame holds the callee-saved user registers and both are what
 * the CPU gets back), or the system call frame when the thread was in a
 * system call (delivered as on the system call's own way out).
 */
VOID
TmLinuxReturnToUser(
    _Inout_ PKEXCEPTION_FRAME ExceptionFrame,
    _Inout_ PKTRAP_FRAME TrapFrame)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;
    BOOLEAN Ended;

    if (Data == NULL || ThreadData == NULL || Process->AbiPersonality != TmLinuxSignalPersonality)
    {
        return;
    }
    if (ThreadData->RseqPending)
    {
        TmLinuxRseqResume(TrapFrame);
    }
    if (TmLinuxNextDeliverable(Data, ThreadData) == 0)
    {
        return;
    }
    KeTestAlertThread(UserMode);
    if (TrapFrame->FaultIndicator == 0x4C || TrapFrame->FaultIndicator == 0x4D)
    {
        TmLinuxDeliverPending(Process, Data, ThreadData, TrapFrame, NULL, &Ended);
    }
    else
    {
        TmLinuxDeliverPending(Process, Data, ThreadData, TrapFrame, ExceptionFrame, &Ended);
    }
}

/*
 * rt_sigsuspend(mask): replace the signal mask and wait until a signal ends
 * the process or runs a handler. Always returns -EINTR; the old mask comes
 * back when the handler returns.
 */
LONG_PTR
TmLinuxSysRtSigsuspend(
    _In_ PVOID UserMask,
    _In_ SIZE_T MaskSize)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;
    ULONG64 NewMask;
    LARGE_INTEGER Delay;

    if (Data == NULL || ThreadData == NULL || MaskSize != sizeof(ULONG64))
    {
        return -TM_EINVAL;
    }
    __try
    {
        ProbeForRead(UserMask, sizeof(ULONG64), 1);
        NewMask = *(ULONG64 UNALIGNED *)UserMask;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }

    ThreadData->SuspendMask = ThreadData->SignalMask;
    ThreadData->SuspendMaskSaved = TRUE;
    ThreadData->SignalMask = NewMask & ~TM_UNBLOCKABLE;

    for (;;)
    {
        ULONG Signal = TmLinuxNextDeliverable(Data, ThreadData);
        NTSTATUS Status;

        if (Signal != 0)
        {
            PVOID Handler = Data->SignalHandlers[Signal];

            if (Handler == (PVOID)1 || (Handler == NULL && TmLinuxSignalDefaultIgnored(Signal)))
            {
                /* Ignored signals do not end the wait */
                TmLinuxTakePendingSignal(Data, ThreadData, Signal, NULL);
                continue;
            }
            break;      /* delivered by TmLinuxSignalsAfterSyscall */
        }

        Delay.QuadPart = -100000;   /* 10 ms */
        Status = KeDelayExecutionThread(UserMode, TRUE, &Delay);
        if (Status == STATUS_USER_APC)
        {
            break;      /* the process is being terminated */
        }
    }
    return -TM_EINTR;
}

/* Linux siginfo_t (128 bytes) for a signal taken without a handler frame */
static
VOID
TmLinuxBuildSiginfo(
    _In_ ULONG Signal,
    _In_ const TM_LINUX_SIGINFO *Sent,
    _Out_writes_bytes_(128) PUCHAR Out)
{
    RtlZeroMemory(Out, 128);
    *(PLONG)Out = (LONG)Signal;
    *(PLONG)(Out + 8) = Sent->Code;
    *(PULONG)(Out + 16) = Sent->Pid;
    *(PULONG)(Out + 20) = Sent->Uid;
    if (Signal == 17 && Sent->Code >= TM_CLD_EXITED && Sent->Code <= TM_CLD_CONTINUED)
    {
        *(PLONG)(Out + 24) = Sent->Status;
    }
    else if (Sent->Code < 0)
    {
        *(PULONG64)(Out + 24) = Sent->Value;
    }
}

/*
 * rt_sigtimedwait(set, info, timeout, sigsetsize): take a pending signal of
 * the set without running its handler. The set should be blocked by the
 * caller, as on Linux. -EAGAIN when the timeout passes, -EINTR when
 * another signal runs a handler.
 */
LONG_PTR
TmLinuxSysRtSigtimedwait(
    _In_ PVOID UserSet,
    _In_opt_ PVOID UserInfo,
    _In_opt_ PVOID UserTimeout,
    _In_ SIZE_T SetSize)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;
    ULONG64 Set;
    LONG64 Timeout[2];
    ULONG64 Deadline = 0;
    BOOLEAN HasDeadline = FALSE;
    LONG_PTR Result = -TM_EINTR;
    TM_LINUX_SIGINFO Taken;

    if (Data == NULL || ThreadData == NULL || SetSize != sizeof(ULONG64))
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(&Set, UserSet, sizeof(Set), 1) != 0)
    {
        return -TM_EFAULT;
    }
    Set &= ~TM_UNBLOCKABLE;
    if (UserTimeout != NULL)
    {
        if (TmLinuxCopyFromUser(Timeout, UserTimeout, sizeof(Timeout), 1) != 0)
        {
            return -TM_EFAULT;
        }
        if (Timeout[0] < 0 || Timeout[1] < 0 || Timeout[1] >= 1000000000)
        {
            return -TM_EINVAL;
        }
        HasDeadline = TRUE;
        if ((ULONG64)Timeout[0] > 0x7FFFFFFFFFFULL)
        {
            HasDeadline = FALSE;
        }
        else
        {
            Deadline = KeQueryInterruptTime() + (ULONG64)Timeout[0] * 10000000ULL +
                       ((ULONG64)Timeout[1] + 99) / 100;
        }
    }

    for (;;)
    {
        ULONG64 Wanted = (Data->PendingSignals | ThreadData->PendingSignals) & Set;
        LARGE_INTEGER Delay;
        ULONG Signal;
        NTSTATUS Status;

        if (Wanted != 0)
        {
            for (Signal = 1; Signal <= 64; Signal++)
            {
                if ((Wanted & TM_SIGBIT(Signal)) &&
                    TmLinuxTakePendingSignal(Data, ThreadData, Signal, &Taken))
                {
                    Result = (LONG_PTR)Signal;
                    break;
                }
            }
            if (Result > 0)
            {
                break;
            }
            continue;
        }

        Signal = TmLinuxNextDeliverable(Data, ThreadData);
        if (Signal != 0)
        {
            PVOID Handler = Data->SignalHandlers[Signal];

            if (Handler == (PVOID)1 || (Handler == NULL && TmLinuxSignalDefaultIgnored(Signal)))
            {
                TmLinuxTakePendingSignal(Data, ThreadData, Signal, NULL);
                continue;
            }
            Result = -TM_EINTR;
            break;
        }

        if (HasDeadline)
        {
            ULONG64 Now = KeQueryInterruptTime();

            if (Now >= Deadline)
            {
                Result = -TM_EAGAIN;
                break;
            }
            Delay.QuadPart = -(LONG64)min(Deadline - Now, 100000ULL);
        }
        else
        {
            Delay.QuadPart = -100000;
        }

        Status = KeDelayExecutionThread(UserMode, TRUE, &Delay);
        if (Status == STATUS_USER_APC)
        {
            Result = -TM_EINTR;
            break;
        }
    }

    if (Result > 0 && UserInfo != NULL)
    {
        UCHAR Out[128];

        TmLinuxBuildSiginfo((ULONG)Result, &Taken, Out);
        if (TmLinuxCopyToUser(UserInfo, Out, sizeof(Out), 1) != 0)
        {
            return -TM_EFAULT;
        }
    }
    return Result;
}

/* rt_sigpending(set, sigsetsize): pending signals that the thread blocks */
LONG_PTR
TmLinuxSysRtSigpending(
    _In_ PVOID UserSet,
    _In_ SIZE_T SetSize)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;
    ULONG64 Pending;

    if (Data == NULL || ThreadData == NULL || SetSize > sizeof(ULONG64))
    {
        return -TM_EINVAL;
    }
    Pending = (Data->PendingSignals | ThreadData->PendingSignals) & ThreadData->SignalMask;
    if (SetSize != 0 && TmLinuxCopyToUser(UserSet, &Pending, SetSize, 1) != 0)
    {
        return -TM_EFAULT;
    }
    return 0;
}

/*
 * rt_sigqueueinfo(tgid, sig, info) and rt_tgsigqueueinfo(tgid, tid, sig,
 * info): send with the caller's siginfo (si_code, si_pid, si_uid, si_value).
 * Only negative codes other than SI_TKILL may go to another process.
 */
LONG_PTR
TmLinuxSysRtSigqueueinfo(
    _In_ LONG Tgid,
    _In_ LONG Tid,
    _In_ LONG Signal,
    _In_ PVOID UserInfo)
{
    UCHAR Raw[32];
    TM_LINUX_SIGINFO Info;
    PEPROCESS Target;
    PETHREAD Thread = NULL;
    LONG_PTR Result;

    if (Signal < 0 || Signal > 64 || Tgid <= 0 || (Tid != -1 && Tid <= 0))
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(Raw, UserInfo, sizeof(Raw), 1) != 0)
    {
        return -TM_EFAULT;
    }
    RtlZeroMemory(&Info, sizeof(Info));
    Info.Code = *(PLONG)(Raw + 8);
    Info.Pid = *(PULONG)(Raw + 16);
    Info.Uid = *(PULONG)(Raw + 20);
    Info.Value = *(PULONG64)(Raw + 24);

    if ((Info.Code >= 0 || Info.Code == TM_SI_TKILL) &&
        (HANDLE)(LONG_PTR)Tgid != PsGetCurrentProcessId())
    {
        return -TM_EPERM;
    }
    if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(LONG_PTR)Tgid, &Target)))
    {
        return -TM_ESRCH;
    }
    if (Tid != -1)
    {
        Thread = TmLinuxLookupThread(Target, (ULONG)Tid);
        if (Thread == NULL)
        {
            ObDereferenceObject(Target);
            return -TM_ESRCH;
        }
    }
    Result = TmLinuxSendSignalEx(Target, Thread, (ULONG)Signal, &Info, TRUE);
    if (Thread != NULL)
    {
        ObDereferenceObject(Thread);
    }
    ObDereferenceObject(Target);
    return Result;
}

/*
 * rt_sigreturn: back to where the signal arrived, from the ucontext at the
 * stack pointer (it may have been changed by the handler).
 *
 * A frame built at a system call (TM_SIGFRAME_FULL_MAGIC) gives back every
 * register: the general ones through the trap frame (rbx and r12-r15 in the
 * slots the entry code uses for them), xmm0-xmm5 and mxcsr through the trap
 * frame, xmm6-xmm15 through SigreturnState, which the Linux return path
 * loads when FaultIndicator is 0x4D (ke/amd64/trap.S). That path returns
 * with iretq, so rcx and r11 come back too (a frame built while user code
 * was interrupted needs them).
 *
 * Returns the restored rax, so the dispatcher's store of the result keeps it.
 */
LONG_PTR
TmLinuxSysRtSigreturn(
    _Inout_ PKTRAP_FRAME Frame)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;
    ULONG_PTR Uc = (ULONG_PTR)Frame->Rsp;
    ULONG64 Gregs[TM_SC_COUNT];
    ULONG64 UcStack[3];
    __declspec(align(16)) UCHAR FpState[TM_FPSTATE_SIZE];
    BOOLEAN HaveFp = FALSE;
    ULONG64 Mask;

    if (Data == NULL || ThreadData == NULL)
    {
        return -TM_EINVAL;
    }
    __try
    {
        ProbeForRead((PVOID)Uc, TM_UC_SIZE, 8);
        RtlCopyMemory(Gregs, (PVOID)(Uc + TM_UC_MCONTEXT), sizeof(Gregs));
        RtlCopyMemory(UcStack, (PVOID)(Uc + 16), sizeof(UcStack));
        Mask = *(PULONG64)(Uc + TM_UC_SIGMASK);
        if (Gregs[TM_SC_FPSTATE] != 0)
        {
            ProbeForRead((PVOID)Gregs[TM_SC_FPSTATE], TM_FPSTATE_SIZE, 1);
            RtlCopyMemory(FpState, (PVOID)Gregs[TM_SC_FPSTATE], TM_FPSTATE_SIZE);
            HaveFp = TRUE;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        /* A broken frame cannot be returned through: SIGSEGV, as on Linux */
        TmLinuxRecordExit(Process, 11);
        PsTerminateProcess(Process, (NTSTATUS)(128 + 11));
        return -TM_EFAULT;
    }

    /* Code and stack must stay in user space */
    if (Gregs[TM_SC_RIP] >= (ULONG64)MmUserProbeAddress ||
        Gregs[TM_SC_RSP] >= (ULONG64)MmUserProbeAddress)
    {
        TmLinuxRecordExit(Process, 11);
        PsTerminateProcess(Process, (NTSTATUS)(128 + 11));
        return -TM_EFAULT;
    }

    ThreadData->SignalMask = Mask & ~TM_UNBLOCKABLE;

    Frame->R8 = Gregs[TM_SC_R8];
    Frame->R9 = Gregs[TM_SC_R9];
    Frame->R10 = Gregs[TM_SC_R10];
    Frame->Rdi = Gregs[TM_SC_RDI];
    Frame->Rsi = Gregs[TM_SC_RSI];
    Frame->Rbp = Gregs[TM_SC_RBP];
    Frame->Rdx = Gregs[TM_SC_RDX];
    Frame->Rsp = Gregs[TM_SC_RSP];
    Frame->Rip = Gregs[TM_SC_RIP];
    /* User-changeable flags only (CF PF AF ZF SF TF DF OF), IF always on */
    Frame->EFlags = (ULONG)((Gregs[TM_SC_EFLAGS] & 0xDD5) | 0x202);

    /* The alternate stack settings saved in uc_stack come back (that is how
     * SS_AUTODISARM is undone), judged at the restored stack pointer: refused,
     * as on Linux, when the interrupted code was running on that stack */
    TmLinuxSetAltStack(ThreadData, Frame->Rsp, UcStack[0], (LONG)UcStack[1], UcStack[2]);

    if (Gregs[TM_SC_RESERVED1] == TM_SIGFRAME_FULL_MAGIC)
    {
        ULONG Mxcsr;

        Frame->Rbx = Gregs[TM_SC_RBX];
        Frame->Rcx = Gregs[TM_SC_RCX];
        Frame->R11 = Gregs[TM_SC_R11];
        Frame->P1Home = Gregs[TM_SC_R12];
        Frame->P2Home = Gregs[TM_SC_R13];
        Frame->P3Home = Gregs[TM_SC_R14];
        Frame->P4Home = Gregs[TM_SC_R15];
        if (HaveFp)
        {
            RtlCopyMemory(&Frame->Xmm0, FpState + TM_FPSTATE_XMM, 6 * sizeof(M128A));
            RtlCopyMemory(ThreadData->SigreturnState, FpState + TM_FPSTATE_XMM + 6 * 16, 160);
            Mxcsr = *(PULONG)(FpState + TM_FPSTATE_MXCSR) & 0xFFFF;     /* no reserved bits */
            Frame->MxCsr = Mxcsr;
            ((PULONG)ThreadData->SigreturnState)[40] = Mxcsr;
            Frame->P5 = (ULONG64)ThreadData->SigreturnState;
            Frame->FaultIndicator = 0x4D;   /* full restore on the way out */
        }
    }

    /* A handler that returns to a system call that was going to be made
     * again (TmLinuxSignalsBeforeSyscall) still has rax = call number */
    return (LONG_PTR)Gregs[TM_SC_RAX];
}
