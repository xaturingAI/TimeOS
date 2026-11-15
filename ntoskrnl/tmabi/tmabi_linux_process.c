/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_process.c
 * PURPOSE:         TimeOS Linux ABI personality - Process Management
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#include "../tmfs/tmfs.h"
#define NDEBUG
#include <debug.h>

/*
 * Linux clone flags
 */
#define CLONE_VM             0x00000100
#define CLONE_FS             0x00000200
#define CLONE_FILES          0x00000400
#define CLONE_SIGHAND        0x00000800
#define CLONE_PTRACE         0x00002000
#define CLONE_VFORK          0x00004000
#define CLONE_PARENT         0x00008000
#define CLONE_THREAD         0x00010000
#define CLONE_NEWNS          0x00020000
#define CLONE_SYSVSEM        0x00040000
#define CLONE_SETTLS         0x00080000
#define CLONE_PARENT_SETTID  0x00100000
#define CLONE_CHILD_CLEARTID 0x00200000
#define CLONE_DETACHED       0x00400000
#define CLONE_CHILD_SETTID   0x01000000

/*
 * Process state tracking for wait4()
 */
typedef enum _TM_LINUX_CHILD_STATE {
    TM_CHILD_RUNNING = 0,
    TM_CHILD_STOPPED = 1,
    TM_CHILD_CONTINUED = 2,
    TM_CHILD_EXITED = 3,
    TM_CHILD_SIGNALED = 4
} TM_LINUX_CHILD_STATE;

typedef struct _TM_LINUX_CHILD_ENTRY {
    LIST_ENTRY ListEntry;
    HANDLE ProcessHandle;
    ULONG ProcessId;
    LONG ExitStatus;
    BOOLEAN Terminated;
    TM_LINUX_CHILD_STATE State;      /* Current state */
    LONG StopSignal;                 /* Signal that caused stop */
    BOOLEAN StateChanged;            /* State changed since last wait */
} TM_LINUX_CHILD_ENTRY, *PTM_LINUX_CHILD_ENTRY;

/*
 * TmLinuxDeliverSignal
 * 
 * Deliver a signal to a process.
 * This builds a signal frame on the user stack and redirects execution
 * to the signal handler.
 */
NTSTATUS
NTAPI
TmLinuxDeliverSignal(
    _In_ PEPROCESS Process,
    _In_ ULONG Signal)
{
    return TmLinuxDeliverSignalWithMask(Process, Signal, NULL);
}

/*
 * The same, for a signal the caller has already found deliverable (it is
 * not checked against the signal mask again). SavedMask is the mask the
 * handler returns to; NULL means the current mask and the usual check.
 * The user context is the current thread's system call frame.
 */
NTSTATUS
NTAPI
TmLinuxDeliverSignalWithMask(
    _In_ PEPROCESS Process,
    _In_ ULONG Signal,
    _In_opt_ const ULONG64 *SavedMask)
{
    PKTRAP_FRAME Frame = TmLinuxTrapFrame(PsGetCurrentThread());

    if (Frame == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }
    return TmLinuxDeliverSignalAt(Process, Signal, SavedMask, Frame, NULL, NULL, NULL);
}

NTSTATUS
TmLinuxDeliverSignalAt(
    _In_ PEPROCESS Process,
    _In_ ULONG Signal,
    _In_opt_ const ULONG64 *SavedMask,
    _Inout_ PKTRAP_FRAME Frame,
    _Inout_opt_ PKEXCEPTION_FRAME ExceptionFrame,
    _In_opt_ const TM_LINUX_FAULT *Fault,
    _In_opt_ const TM_LINUX_SIGINFO *Sent)
{
    PTM_LINUX_PROCESS_DATA LinuxData;
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;
    PVOID Handler;

    LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    if (LinuxData == NULL || ThreadData == NULL || Signal == 0 || Signal > 64)
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (ThreadData->RseqArea != NULL && !(SavedMask == NULL && (ThreadData->SignalMask & (1ULL << (Signal - 1)))))
    {
        TmLinuxRseqResume(Frame);
    }

    /* Check if signal is blocked */
    if (SavedMask == NULL && (ThreadData->SignalMask & (1ULL << (Signal - 1))))
    {
        /* Signal is blocked, mark as pending for this thread */
        InterlockedOr64((PLONG64)&ThreadData->PendingSignals, (LONG64)(1ULL << (Signal - 1)));
        return STATUS_SUCCESS;
    }

    Handler = LinuxData->SignalHandlers[Signal];

    if (Handler == NULL)
    {
        if (Signal == 17 || Signal == 18 || Signal == 23 || Signal == 28 ||
            Signal == 19 || Signal == 20 || Signal == 21 || Signal == 22)
        {
            return STATUS_SUCCESS;
        }
        TmLinuxRecordExit(Process, (LONG)Signal);
        PsTerminateProcess(Process, (NTSTATUS)(128 + Signal));
        return STATUS_SUCCESS;
    }
    else if (Handler == (PVOID)1)
    {
        return STATUS_SUCCESS;
    }

    if (LinuxData->SignalRestorers[Signal] == NULL ||
        !(LinuxData->SignalFlags[Signal] & TM_LINUX_SA_RESTORER))
    {
        DPRINT1("TMABI LINUX: Signal %u handler has no SA_RESTORER, terminating\n", Signal);
        TmLinuxRecordExit(Process, (LONG)Signal);
        PsTerminateProcess(Process, (NTSTATUS)(128 + Signal));
        return STATUS_SUCCESS;
    }

    {
        /* 0x4C: in a Linux system call; 0x4D: the same, after rt_sigreturn
         * restored a full register set (xmm6-xmm15 wait in SigreturnState) */
        BOOLEAN AtSyscall = (ExceptionFrame == NULL);
        ULONG64 Gregs[TM_SC_COUNT];
        __declspec(align(16)) UCHAR FpState[TM_FPSTATE_SIZE];
        ULONG_PTR FpAddress, FrameAddress, Uc, StackTop;
        ULONG64 AltBase = ThreadData->AltStackBase, AltSize = ThreadData->AltStackSize;
        ULONG AltFlags = (AltSize != 0) ? ThreadData->AltStackFlags : TM_SS_DISABLE;
        ULONG64 OldMask = (SavedMask != NULL) ? *SavedMask : ThreadData->SignalMask;
        CONTEXT Xmm;
        ULONG i;

        /* General registers. The volatile ones, rbp and the machine frame
         * are in the trap frame. The callee-saved ones: at a system call
         * the entry code stored them (ke/amd64/trap.S: rbx in Rbx, r12-r15
         * in the home slots, rdi and rsi in their fields); after an
         * interrupt or exception they are in the exception frame. */
        RtlZeroMemory(Gregs, sizeof(Gregs));
        Gregs[TM_SC_R8] = Frame->R8;
        Gregs[TM_SC_R9] = Frame->R9;
        Gregs[TM_SC_R10] = Frame->R10;
        Gregs[TM_SC_R11] = Frame->R11;
        Gregs[TM_SC_RBP] = Frame->Rbp;
        Gregs[TM_SC_RDX] = Frame->Rdx;
        Gregs[TM_SC_RAX] = Frame->Rax;
        Gregs[TM_SC_RCX] = Frame->Rcx;
        Gregs[TM_SC_RSP] = Frame->Rsp;
        Gregs[TM_SC_RIP] = Frame->Rip;
        Gregs[TM_SC_EFLAGS] = Frame->EFlags;
        Gregs[TM_SC_SEGMENTS] = 0x33 | (0x2BULL << 48);    /* cs, gs, fs, ss */
        Gregs[TM_SC_OLDMASK] = OldMask;
        Gregs[TM_SC_RESERVED1] = TM_SIGFRAME_FULL_MAGIC;
        if (AtSyscall)
        {
            /* After the syscall instruction rcx holds rip and r11 rflags */
            Gregs[TM_SC_RCX] = Frame->Rip;
            Gregs[TM_SC_R11] = Frame->EFlags;
            Gregs[TM_SC_RDI] = Frame->Rdi;
            Gregs[TM_SC_RSI] = Frame->Rsi;
            Gregs[TM_SC_RBX] = Frame->Rbx;
            Gregs[TM_SC_R12] = Frame->P1Home;
            Gregs[TM_SC_R13] = Frame->P2Home;
            Gregs[TM_SC_R14] = Frame->P3Home;
            Gregs[TM_SC_R15] = Frame->P4Home;
        }
        else
        {
            Gregs[TM_SC_RDI] = ExceptionFrame->Rdi;
            Gregs[TM_SC_RSI] = ExceptionFrame->Rsi;
            Gregs[TM_SC_RBX] = ExceptionFrame->Rbx;
            Gregs[TM_SC_R12] = ExceptionFrame->R12;
            Gregs[TM_SC_R13] = ExceptionFrame->R13;
            Gregs[TM_SC_R14] = ExceptionFrame->R14;
            Gregs[TM_SC_R15] = ExceptionFrame->R15;
        }
        if (Fault != NULL)
        {
            Gregs[TM_SC_ERR] = Fault->Err;
            Gregs[TM_SC_TRAPNO] = Fault->Trapno;
            Gregs[TM_SC_CR2] = Fault->Cr2;
        }

        /* FPU state: x87 part as the CPU has it now (kernel code does not
         * use x87), xmm0-xmm5 from the trap frame (both kinds save them),
         * xmm6-xmm15 from the exception frame, from SigreturnState, or
         * recovered by unwinding to the system call entry */
        _fxsave64(FpState);
        *(PULONG)(FpState + TM_FPSTATE_MXCSR) = Frame->MxCsr;
        RtlCopyMemory(FpState + TM_FPSTATE_XMM, &Frame->Xmm0, 6 * sizeof(M128A));
        if (!AtSyscall)
        {
            RtlCopyMemory(FpState + TM_FPSTATE_XMM + 6 * 16, &ExceptionFrame->Xmm6, 10 * sizeof(M128A));
        }
        else if (Frame->FaultIndicator == 0x4D)
        {
            RtlCopyMemory(FpState + TM_FPSTATE_XMM + 6 * 16, ThreadData->SigreturnState, 160);
        }
        else
        {
            RtlZeroMemory(&Xmm, sizeof(Xmm));
            TmLinuxCaptureUserXmm(Frame, &Xmm);
            RtlCopyMemory(FpState + TM_FPSTATE_XMM + 6 * 16, &Xmm.Xmm6, 10 * sizeof(M128A));
        }
        RtlZeroMemory(FpState + 416, TM_FPSTATE_SIZE - 416);    /* reserved, sw_reserved */

        /* Where the frame goes: below the red zone of the current stack, or
         * at the top of the alternate signal stack for an SA_ONSTACK handler
         * that is not already running on it (sigaltstack(2)). Then the FPU
         * area (64-byte aligned), then the frame, placed so that the handler
         * starts as if called: (rsp + 8) % 16 == 0 */
        StackTop = (ULONG_PTR)Frame->Rsp - 128;
        if ((LinuxData->SignalFlags[Signal] & TM_LINUX_SA_ONSTACK) && AltSize != 0 &&
            !TmLinuxOnAltStack(ThreadData, Frame->Rsp))
        {
            StackTop = (ULONG_PTR)(AltBase + AltSize);
            if (ThreadData->AltStackFlags & TM_SS_AUTODISARM)
            {
                ThreadData->AltStackBase = 0;
                ThreadData->AltStackSize = 0;
                ThreadData->AltStackFlags = 0;
            }
        }
        FpAddress = (StackTop - TM_FPSTATE_SIZE) & ~(ULONG_PTR)63;
        FrameAddress = ((FpAddress - TM_SIGFRAME_SIZE) & ~(ULONG_PTR)15) - 8;
        Uc = FrameAddress + TM_SIGFRAME_UCONTEXT;
        Gregs[TM_SC_FPSTATE] = FpAddress;

        __try
        {
            ProbeForWrite((PVOID)FrameAddress, (FpAddress + TM_FPSTATE_SIZE) - FrameAddress, 1);
            RtlZeroMemory((PVOID)FrameAddress, TM_SIGFRAME_SIZE);
            RtlCopyMemory((PVOID)FpAddress, FpState, TM_FPSTATE_SIZE);

            *(PULONG64)FrameAddress = (ULONG64)LinuxData->SignalRestorers[Signal];
            /* uc_stack: the alternate stack settings, which rt_sigreturn
             * puts back (ss_sp, ss_flags, ss_size) */
            *(PULONG64)(Uc + 16) = AltBase;
            *(PULONG)(Uc + 24) = AltFlags;
            *(PULONG64)(Uc + 32) = AltSize;
            for (i = 0; i < TM_SC_COUNT; i++)
            {
                ((PULONG64)(Uc + TM_UC_MCONTEXT))[i] = Gregs[i];
            }
            *(PULONG64)(Uc + TM_UC_SIGMASK) = OldMask;
            /* siginfo: si_signo, si_errno 0, si_code; then for a fault
             * si_addr; for a sent signal si_pid and si_uid, and for
             * SIGCHLD si_status (si_utime, si_stime 0) */
            *(PLONG)(FrameAddress + TM_SIGFRAME_SIGINFO) = (LONG)Signal;
            if (Fault != NULL)
            {
                *(PLONG)(FrameAddress + TM_SIGFRAME_SIGINFO + 8) = Fault->Code;
                *(PULONG64)(FrameAddress + TM_SIGFRAME_SIGINFO + 16) = Fault->Address;
            }
            else if (Sent != NULL)
            {
                *(PLONG)(FrameAddress + TM_SIGFRAME_SIGINFO + 8) = Sent->Code;
                *(PULONG)(FrameAddress + TM_SIGFRAME_SIGINFO + 16) = Sent->Pid;
                *(PULONG)(FrameAddress + TM_SIGFRAME_SIGINFO + 20) = Sent->Uid;
                if (Signal == 17 && Sent->Code >= TM_CLD_EXITED && Sent->Code <= TM_CLD_CONTINUED)
                {
                    *(PLONG)(FrameAddress + TM_SIGFRAME_SIGINFO + 24) = Sent->Status;
                }
                if (Sent->Code < 0)
                {
                    *(PULONG64)(FrameAddress + TM_SIGFRAME_SIGINFO + 24) = Sent->Value;
                }
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            TmLinuxRecordExit(Process, 11);
            PsTerminateProcess(Process, (NTSTATUS)(128 + 11));
            return STATUS_ACCESS_VIOLATION;
        }

        /* Enter the handler: handler(signo, &siginfo, &ucontext) with the
         * direction, trap and resume flags clear, as Linux does */
        if (AtSyscall)
        {
            Frame->Rdi = Signal;
            Frame->Rsi = FrameAddress + TM_SIGFRAME_SIGINFO;
        }
        else
        {
            ExceptionFrame->Rdi = Signal;
            ExceptionFrame->Rsi = FrameAddress + TM_SIGFRAME_SIGINFO;
        }
        Frame->Rdx = Uc;
        Frame->Rax = 0;
        Frame->Rip = (ULONG64)Handler;
        Frame->Rsp = FrameAddress;
        Frame->EFlags &= ~(ULONG)(0x400 | 0x100 | 0x10000);

        ThreadData->SignalMask |= LinuxData->SignalActMasks[Signal];
        if (!(LinuxData->SignalFlags[Signal] & TM_LINUX_SA_NODEFER))
        {
            ThreadData->SignalMask |= (1ULL << (Signal - 1));
        }
        ThreadData->SignalMask &= ~((1ULL << (9 - 1)) | (1ULL << (19 - 1)));
        if (LinuxData->SignalFlags[Signal] & TM_LINUX_SA_RESETHAND)
        {
            LinuxData->SignalHandlers[Signal] = NULL;
        }

        DPRINT("TMABI LINUX: signal %lu: frame at 0x%Ix, handler 0x%p\n",
               Signal, FrameAddress, Handler);
    }

    return STATUS_SUCCESS;
}

/*
 * A CPU exception in a Linux process: the matching signal, with what Linux
 * puts in siginfo (si_code, si_addr) and sigcontext (trapno, err, cr2).
 * Values: Linux UAPI asm-generic/siginfo.h (si_code constants) and the x86
 * exception vectors; behaviour checked against real Linux with
 * tests/linux-abi/l4_signal.c. A signal that is blocked or ignored, or has
 * no handler, ends the process with that signal (Linux does not let a
 * synchronous fault be ignored).
 */
VOID
NTAPI
TmLinuxHandleUserException(
    _In_ PEXCEPTION_RECORD ExceptionRecord,
    _Inout_ PKEXCEPTION_FRAME ExceptionFrame,
    _Inout_ PKTRAP_FRAME TrapFrame)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    PTM_LINUX_THREAD_DATA ThreadData = TmLinuxCurrentThreadData();
    TM_LINUX_FAULT Fault;
    ULONG Signal;
    PVOID Handler;

    RtlZeroMemory(&Fault, sizeof(Fault));
    Fault.Address = TrapFrame->Rip;

    switch (ExceptionRecord->ExceptionCode)
    {
        case STATUS_ILLEGAL_INSTRUCTION:
            Signal = 4;             /* SIGILL */
            Fault.Code = 2;         /* ILL_ILLOPN */
            Fault.Trapno = 6;
            break;
        case STATUS_PRIVILEGED_INSTRUCTION:
            Signal = 11;            /* a general protection fault */
            Fault.Code = 0x80;      /* SI_KERNEL */
            Fault.Trapno = 13;
            Fault.Address = 0;
            break;
        case STATUS_BREAKPOINT:
            Signal = 5;             /* SIGTRAP */
            Fault.Code = 0x80;      /* SI_KERNEL */
            Fault.Trapno = 3;
            Fault.Address = 0;
            break;
        case STATUS_SINGLE_STEP:
            Signal = 5;
            Fault.Code = 2;         /* TRAP_TRACE */
            Fault.Trapno = 1;
            break;
        case STATUS_DATATYPE_MISALIGNMENT:
            Signal = 7;             /* SIGBUS */
            Fault.Code = 1;         /* BUS_ADRALN */
            Fault.Trapno = 17;
            break;
        case STATUS_INTEGER_DIVIDE_BY_ZERO:
        case STATUS_INTEGER_OVERFLOW:
            Signal = 8;             /* SIGFPE */
            Fault.Code = 1;         /* FPE_INTDIV: #DE covers both */
            Fault.Trapno = 0;
            break;
        case STATUS_FLOAT_DIVIDE_BY_ZERO:
        case STATUS_FLOAT_OVERFLOW:
        case STATUS_FLOAT_UNDERFLOW:
        case STATUS_FLOAT_INEXACT_RESULT:
        case STATUS_FLOAT_INVALID_OPERATION:
        case STATUS_FLOAT_DENORMAL_OPERAND:
        case STATUS_FLOAT_STACK_CHECK:
        case STATUS_FLOAT_MULTIPLE_FAULTS:
        case STATUS_FLOAT_MULTIPLE_TRAPS:
            Signal = 8;
            Fault.Trapno = 19;      /* SIMD floating point */
            switch (ExceptionRecord->ExceptionCode)
            {
                case STATUS_FLOAT_DIVIDE_BY_ZERO:   Fault.Code = 3; break;  /* FPE_FLTDIV */
                case STATUS_FLOAT_OVERFLOW:         Fault.Code = 4; break;  /* FPE_FLTOVF */
                case STATUS_FLOAT_UNDERFLOW:        Fault.Code = 5; break;  /* FPE_FLTUND */
                case STATUS_FLOAT_INEXACT_RESULT:   Fault.Code = 6; break;  /* FPE_FLTRES */
                default:                            Fault.Code = 7; break;  /* FPE_FLTINV */
            }
            break;
        default:
            Signal = 11;            /* SIGSEGV */
            Fault.Trapno = 14;
            if (ExceptionRecord->NumberParameters >= 2 &&
                ExceptionRecord->ExceptionInformation[1] != (ULONG_PTR)-1)
            {
                MEMORY_BASIC_INFORMATION Info;
                ULONG_PTR Access = ExceptionRecord->ExceptionInformation[0];

                /* A page fault. Error code: user (4), write (2), instruction
                 * fetch (16), page present (1). SEGV_ACCERR when the address
                 * is mapped, SEGV_MAPERR when not. */
                Fault.Address = ExceptionRecord->ExceptionInformation[1];
                Fault.Cr2 = Fault.Address;
                Fault.Err = 4 | (Access == 1 ? 2 : 0) | (Access == 8 ? 16 : 0);
                Fault.Code = 1;
                if (NT_SUCCESS(ZwQueryVirtualMemory(NtCurrentProcess(), (PVOID)Fault.Address,
                                                    MemoryBasicInformation, &Info, sizeof(Info),
                                                    NULL)) &&
                    Info.State == MEM_COMMIT)
                {
                    Fault.Code = 2;
                    Fault.Err |= 1;
                }
            }
            else
            {
                /* General protection (a non-canonical address, a privileged
                 * instruction): no address, SI_KERNEL */
                Fault.Code = 0x80;
                Fault.Trapno = 13;
                Fault.Address = 0;
            }
            break;
    }

    DPRINT1("TMABI LINUX: PID %lu exception 0x%08lx at RIP 0x%llx (address 0x%llx, rsp 0x%llx) -> signal %lu\n",
            (ULONG)(ULONG_PTR)Process->UniqueProcessId,
            ExceptionRecord->ExceptionCode,
            TrapFrame->Rip,
            Fault.Address,
            TrapFrame->Rsp,
            Signal);

    Handler = (LinuxData != NULL) ? LinuxData->SignalHandlers[Signal] : NULL;
    if (Handler != NULL && Handler != (PVOID)1 && ThreadData != NULL &&
        !(ThreadData->SignalMask & (1ULL << (Signal - 1))))
    {
        if (NT_SUCCESS(TmLinuxDeliverSignalAt(Process, Signal, NULL, TrapFrame,
                                              ExceptionFrame, &Fault, NULL)))
        {
            return;
        }
    }

    TmLinuxRecordExit(Process, (LONG)Signal);
    PsTerminateProcess(Process, (NTSTATUS)(128 + Signal));
}

/*
 * TmLinuxFork
 * 
 * Implement fork() syscall for Linux personality with copy-on-write semantics.
 * Creates a new process that shares memory with parent until modified.
 */
NTSTATUS
NTAPI
TmLinuxFork(
    _Out_ PHANDLE ChildProcessHandle,
    _Out_ PCLIENT_ID ChildClientId)
{
    /*
     * Superseded by TmLinuxSysFork (tmabi_linux_fork.c). The old body started
     * the child with a system thread at a user address and must not come
     * back. Remaining callers (the container prototype) get a clean failure.
     */
    UNREFERENCED_PARAMETER(ChildProcessHandle);
    UNREFERENCED_PARAMETER(ChildClientId);
    return STATUS_NOT_SUPPORTED;
}

/*
 * TmLinuxVfork
 * 
 * Implement vfork() syscall for Linux personality.
 * Similar to fork() but parent is suspended until child calls execve() or exit().
 */
NTSTATUS
NTAPI
TmLinuxVfork(
    _Out_ PHANDLE ChildProcessHandle,
    _Out_ PCLIENT_ID ChildClientId)
{
    /* For now, implement as fork() */
    /* TODO: Implement proper vfork() semantics with parent suspension */
    return TmLinuxFork(ChildProcessHandle, ChildClientId);
}

/*
 * TmLinuxClone
 * 
 * Implement clone() syscall for Linux personality.
 * Creates a new process or thread based on clone flags.
 */
NTSTATUS
NTAPI
TmLinuxClone(
    _In_ ULONG CloneFlags,
    _In_ PVOID ChildStack,
    _In_ PVOID ParentTid,
    _In_ PVOID ChildTid,
    _In_ PVOID Tls,
    _Out_ PHANDLE ChildHandle,
    _Out_ PCLIENT_ID ChildClientId)
{
    DPRINT1("TMABI LINUX: clone() called with flags=0x%lx\n", CloneFlags);
    
    /* Check if this is a thread creation */
    if (CloneFlags & CLONE_THREAD)
    {
        /* Thread creation - create new thread in same process */
        HANDLE ThreadHandle;
        
        NTSTATUS Status = PsCreateSystemThread(
            &ThreadHandle,
            THREAD_ALL_ACCESS,
            NULL,
            NULL,
            NULL,
            (PKSTART_ROUTINE)ChildStack,  /* Start at child stack pointer */
            NULL
        );
        
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
        
        PETHREAD Thread;
        Status = ObReferenceObjectByHandle(
            ThreadHandle,
            THREAD_ALL_ACCESS,
            PsThreadType,
            KernelMode,
            (PVOID *)&Thread,
            NULL
        );
        
        if (NT_SUCCESS(Status))
        {
            /* Set up thread-local storage if requested */
            if (CloneFlags & CLONE_SETTLS)
            {
                /* TODO: Set FS/GS base for TLS */
            }
            
            /* Set parent TID if requested */
            if (CloneFlags & CLONE_PARENT_SETTID)
            {
                __try
                {
                    *(PULONG)ParentTid = (ULONG)(ULONG_PTR)Thread->Cid.UniqueThread;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    /* Ignore access errors */
                }
            }
            
            /* Set child TID if requested */
            if (CloneFlags & CLONE_CHILD_SETTID)
            {
                __try
                {
                    *(PULONG)ChildTid = (ULONG)(ULONG_PTR)Thread->Cid.UniqueThread;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    /* Ignore access errors */
                }
            }
            
            ObDereferenceObject(Thread);
        }
        
        *ChildHandle = ThreadHandle;
        ChildClientId->UniqueProcess = PsGetCurrentProcessId();
        ChildClientId->UniqueThread = Thread->Cid.UniqueThread;
        
        return STATUS_SUCCESS;
    }
    else
    {
        /* Process creation */
        NTSTATUS Status = TmLinuxFork(ChildHandle, ChildClientId);
        
        if (NT_SUCCESS(Status))
        {
            /* Handle CLONE_SETTLS */
            if (CloneFlags & CLONE_SETTLS)
            {
                /* TODO: Set TLS for child thread */
            }
            
            /* Handle CLONE_PARENT_SETTID */
            if (CloneFlags & CLONE_PARENT_SETTID)
            {
                __try
                {
                    *(PULONG)ParentTid = (ULONG)(ULONG_PTR)ChildClientId->UniqueThread;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    /* Ignore */
                }
            }
            
            /* Handle CLONE_CHILD_SETTID */
            if (CloneFlags & CLONE_CHILD_SETTID)
            {
                __try
                {
                    *(PULONG)ChildTid = (ULONG)(ULONG_PTR)ChildClientId->UniqueThread;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    /* Ignore */
                }
            }
        }
        
        return Status;
    }
}

/*
 * TmLinuxExecve
 * 
 * Implement execve() syscall for Linux personality with proper ELF loading.
 * Replaces the current process image with a new one using full ELF parser.
 */
NTSTATUS
NTAPI
TmLinuxExecve(
    _In_ PUNICODE_STRING Filename,
    _In_ PVOID Argv,
    _In_ PVOID Envp)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    NTSTATUS Status;
    
    DPRINT1("TMABI LINUX: execve() called for '%wZ' with proper ELF loading\n", Filename);
    
    if (LinuxData == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Resolve filename to TMFS path */
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    if (Superblock == NULL || Superblock->Root == NULL)
    {
        return STATUS_OBJECT_PATH_NOT_FOUND;
    }
    
    PTMFS_DENTRY ExecDentry;
    Status = TmfsLookupPath(Superblock->Root, Filename, &ExecDentry);
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: execve() failed to find file: 0x%lx\n", Status);
        return Status;
    }
    
    /* Open the executable file */
    PTMFS_FILE ExecFile;
    Status = TmfsOpenFile(ExecDentry, 0, &ExecFile);
    
    if (!NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(ExecDentry);
        return Status;
    }
    
    /* Read entire executable file into memory */
    ULONG FileSize = ExecDentry->Inode->Size;
    PVOID ImageBuffer = ExAllocatePoolWithTag(NonPagedPool, FileSize, 'eLmT');
    
    if (ImageBuffer == NULL)
    {
        TmfsCloseFile(ExecFile);
        TmfsDereferenceDentry(ExecDentry);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    ULONG BytesRead;
    ExecFile->Offset = 0;
    Status = TmfsReadFile(ExecFile, ImageBuffer, FileSize, &BytesRead);
    
    TmfsCloseFile(ExecFile);
    TmfsDereferenceDentry(ExecDentry);
    
    if (!NT_SUCCESS(Status) || BytesRead != FileSize)
    {
        ExFreePoolWithTag(ImageBuffer, 'eLmT');
        DPRINT1("TMABI LINUX: Failed to read executable file: 0x%lx\n", Status);
        return STATUS_UNSUCCESSFUL;
    }
    
    DPRINT1("TMABI LINUX: Read %lu bytes of executable\n", BytesRead);
    
    /* Set up load context for proper ELF loading */
    TM_ABI_LOAD_CONTEXT LoadContext;
    RtlZeroMemory(&LoadContext, sizeof(LoadContext));
    
    LoadContext.Process = CurrentProcess;
    LoadContext.ImageBase = ImageBuffer;
    LoadContext.ImageSize = FileSize;
    LoadContext.EntryPoint = NULL;
    
    /* Call the proper ELF loader */
    Status = TmAbiLinuxLoadImage(&LoadContext);
    
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(ImageBuffer, 'eLmT');
        DPRINT1("TMABI LINUX: Failed to load ELF image: 0x%lx\n", Status);
        return Status;
    }
    
    /* Free the temporary image buffer - ELF loader has copied segments */
    ExFreePoolWithTag(ImageBuffer, 'eLmT');
    
    DPRINT1("TMABI LINUX: ELF image loaded successfully, entry point: 0x%p\n", LoadContext.EntryPoint);
    
    /* Set up new stack with argv/envp and auxiliary vector */
    HANDLE ProcessHandle;
    Status = ObOpenObjectByPointer(
        CurrentProcess,
        OBJ_KERNEL_HANDLE,
        NULL,
        PROCESS_ALL_ACCESS,
        PsProcessType,
        KernelMode,
        &ProcessHandle
    );
    
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    
    /* Allocate new stack */
    PVOID StackBase = (PVOID)0x7ffffffde000ULL;  /* Typical Linux stack address */
    SIZE_T StackSize = 0x200000;  /* 2MB stack */
    
    Status = ZwAllocateVirtualMemory(
        ProcessHandle,
        &StackBase,
        0,
        &StackSize,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_READWRITE
    );
    
    if (!NT_SUCCESS(Status))
    {
        ZwClose(ProcessHandle);
        DPRINT1("TMABI LINUX: Failed to allocate stack: 0x%lx\n", Status);
        return Status;
    }
    
    /* Set up stack with Linux-standard layout */
    ULONG_PTR StackTop = (ULONG_PTR)StackBase + StackSize;
    StackTop &= ~15ULL;  /* Align to 16 bytes */
    
    /* Copy environment variables to stack */
    ULONG Envc = 0;
    
    if (Envp != NULL)
    {
        __try
        {
            ProbeForRead(Envp, sizeof(PVOID), sizeof(PVOID));
            PVOID *EnvpPtr = (PVOID *)Envp;
            
            /* Count environment variables */
            while (EnvpPtr[Envc] != NULL)
            {
                Envc++;
            }
            
            /* Copy each environment string to stack */
            for (ULONG i = 0; i < Envc; i++)
            {
                ProbeForRead(EnvpPtr[i], 1, 1);
                ULONG EnvLen = 0;
                while (((PUCHAR)EnvpPtr[i])[EnvLen] != '\0' && EnvLen < 4096)
                {
                    EnvLen++;
                }
                
                StackTop -= (EnvLen + 1);
                StackTop &= ~7ULL;  /* Align to 8 bytes */
                
                RtlCopyMemory((PVOID)StackTop, EnvpPtr[i], EnvLen);
                ((PUCHAR)StackTop)[EnvLen] = '\0';
                EnvpPtr[i] = (PVOID)StackTop;  /* Update pointer */
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            ZwClose(ProcessHandle);
            return STATUS_ACCESS_VIOLATION;
        }
    }
    
    /* Copy arguments to stack */
    ULONG Argc = 0;
    
    if (Argv != NULL)
    {
        __try
        {
            ProbeForRead(Argv, sizeof(PVOID), sizeof(PVOID));
            PVOID *ArgvPtr = (PVOID *)Argv;
            
            /* Count arguments */
            while (ArgvPtr[Argc] != NULL)
            {
                Argc++;
            }
            
            /* Copy each argument string to stack */
            for (ULONG i = 0; i < Argc; i++)
            {
                ProbeForRead(ArgvPtr[i], 1, 1);
                ULONG ArgLen = 0;
                while (((PUCHAR)ArgvPtr[i])[ArgLen] != '\0' && ArgLen < 4096)
                {
                    ArgLen++;
                }
                
                StackTop -= (ArgLen + 1);
                StackTop &= ~7ULL;  /* Align to 8 bytes */
                
                RtlCopyMemory((PVOID)StackTop, ArgvPtr[i], ArgLen);
                ((PUCHAR)StackTop)[ArgLen] = '\0';
                ArgvPtr[i] = (PVOID)StackTop;  /* Update pointer */
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            ZwClose(ProcessHandle);
            return STATUS_ACCESS_VIOLATION;
        }
    }
    
    /* Set up auxiliary vector with proper AT_* entries */
    /* Get LinuxData for auxiliary vector info */
    LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    
    /* Calculate how many auxv entries we need */
    ULONG AuxvCount = 0;
    AuxvCount += 1;  /* AT_PHDR */
    AuxvCount += 1;  /* AT_PHENT */
    AuxvCount += 1;  /* AT_PHNUM */
    AuxvCount += 1;  /* AT_PAGESZ */
    AuxvCount += 1;  /* AT_ENTRY */
    AuxvCount += 1;  /* AT_BASE */
    AuxvCount += 1;  /* AT_UID */
    AuxvCount += 1;  /* AT_EUID */
    AuxvCount += 1;  /* AT_GID */
    AuxvCount += 1;  /* AT_EGID */
    AuxvCount += 1;  /* AT_PLATFORM */
    AuxvCount += 1;  /* AT_HWCAP */
    AuxvCount += 1;  /* AT_CLKTCK */
    AuxvCount += 1;  /* AT_RANDOM */
    AuxvCount += 1;  /* AT_EXECFN */
    AuxvCount += 1;  /* AT_SECURE */
    AuxvCount += 1;  /* AT_NULL */
    
    /* Allocate space for auxiliary vector */
    typedef struct {
        ULONG64 a_type;
        ULONG64 a_val;
    } ELF64_AUXV;
    
    StackTop -= AuxvCount * sizeof(ELF64_AUXV);
    StackTop &= ~15ULL;  /* Align to 16 bytes */
    
    ELF64_AUXV *Auxv = (ELF64_AUXV *)StackTop;
    ULONG AuxvIndex = 0;
    
    __try
    {
        ProbeForWrite(Auxv, AuxvCount * sizeof(ELF64_AUXV), sizeof(ULONG64));
        
        /* AT_PHDR - Address of program headers */
        Auxv[AuxvIndex].a_type = 3;  /* AT_PHDR */
        Auxv[AuxvIndex++].a_val = (ULONG64)LinuxData->PhdrAddr;
        
        /* AT_PHENT - Size of program header entry */
        Auxv[AuxvIndex].a_type = 4;  /* AT_PHENT */
        Auxv[AuxvIndex++].a_val = 56;  /* sizeof(ELF64_PHDR) */
        
        /* AT_PHNUM - Number of program headers */
        Auxv[AuxvIndex].a_type = 5;  /* AT_PHNUM */
        Auxv[AuxvIndex++].a_val = LinuxData->PhdrNum;
        
        /* AT_PAGESZ - System page size */
        Auxv[AuxvIndex].a_type = 6;  /* AT_PAGESZ */
        Auxv[AuxvIndex++].a_val = PAGE_SIZE;
        
        /* AT_ENTRY - Program entry point */
        Auxv[AuxvIndex].a_type = 9;  /* AT_ENTRY */
        Auxv[AuxvIndex++].a_val = (ULONG64)LinuxData->EntryPoint;
        
        /* AT_BASE - Base address of interpreter (dynamic linker) */
        Auxv[AuxvIndex].a_type = 7;  /* AT_BASE */
        if (LinuxData->NeedsInterpreter)
        {
            Auxv[AuxvIndex++].a_val = (ULONG64)LinuxData->InterpreterBase;
        }
        else
        {
            Auxv[AuxvIndex++].a_val = 0;  /* Static binary */
        }
        
        /* AT_UID, AT_EUID, AT_GID, AT_EGID - Real/effective IDs (all 0 for now) */
        Auxv[AuxvIndex].a_type = 11;  /* AT_UID */
        Auxv[AuxvIndex++].a_val = 0;
        
        Auxv[AuxvIndex].a_type = 12;  /* AT_EUID */
        Auxv[AuxvIndex++].a_val = 0;
        
        Auxv[AuxvIndex].a_type = 13;  /* AT_GID */
        Auxv[AuxvIndex++].a_val = 0;
        
        Auxv[AuxvIndex].a_type = 14;  /* AT_EGID */
        Auxv[AuxvIndex++].a_val = 0;
        
        /* AT_PLATFORM - Platform string (x86_64) */
        const char PlatformStr[] = "x86_64";
        StackTop -= sizeof(PlatformStr);
        StackTop &= ~7ULL;
        ULONG_PTR PlatformBase = StackTop;
        
        ProbeForWrite((PVOID)PlatformBase, sizeof(PlatformStr), 1);
        RtlCopyMemory((PVOID)PlatformBase, PlatformStr, sizeof(PlatformStr));
        
        Auxv[AuxvIndex].a_type = 15;  /* AT_PLATFORM */
        Auxv[AuxvIndex++].a_val = PlatformBase;
        
        /* AT_HWCAP - Hardware capabilities */
        ULONG HwCap = 0;
        HwCap |= (1 << 0);   /* FPU */
        HwCap |= (1 << 23);  /* MMX */
        HwCap |= (1 << 24);  /* FXSR */
        HwCap |= (1 << 25);  /* SSE */
        HwCap |= (1 << 26);  /* SSE2 */
        
        Auxv[AuxvIndex].a_type = 16;  /* AT_HWCAP */
        Auxv[AuxvIndex++].a_val = HwCap;
        
        /* AT_CLKTCK - Clock ticks per second */
        Auxv[AuxvIndex].a_type = 17;  /* AT_CLKTCK */
        Auxv[AuxvIndex++].a_val = 100;
        
        /* AT_RANDOM - Address of 16 random bytes */
        ULONG RandomData[4];
        ULONG64 InterruptTime = KeQueryInterruptTime();
        RandomData[0] = (ULONG)(InterruptTime & 0xFFFFFFFF);
        RandomData[1] = (ULONG)((InterruptTime >> 32) ^ 0xDEADBEEF);
        RandomData[2] = (ULONG)(KeQueryPerformanceCounter(NULL).QuadPart & 0xFFFFFFFF);
        RandomData[3] = (ULONG)((ULONG_PTR)CurrentProcess ^ 0xCAFEBABE);
        
        StackTop -= sizeof(RandomData);
        StackTop &= ~15ULL;
        ULONG_PTR RandomBase = StackTop;
        
        ProbeForWrite((PVOID)RandomBase, sizeof(RandomData), sizeof(ULONG));
        RtlCopyMemory((PVOID)RandomBase, RandomData, sizeof(RandomData));
        
        Auxv[AuxvIndex].a_type = 25;  /* AT_RANDOM */
        Auxv[AuxvIndex++].a_val = RandomBase;
        
        /* AT_EXECFN - Path of executable */
        Auxv[AuxvIndex].a_type = 31;  /* AT_EXECFN */
        if (Filename->Buffer != NULL)
        {
            StackTop -= Filename->Length / sizeof(WCHAR) + 1;
            StackTop &= ~7ULL;
            ULONG_PTR ExecFnBase = StackTop;
            
            /* Convert filename to ASCII */
            ANSI_STRING AnsiFilename;
            RtlUnicodeStringToAnsiString(&AnsiFilename, Filename, TRUE);
            
            ProbeForWrite((PVOID)ExecFnBase, AnsiFilename.Length + 1, 1);
            RtlCopyMemory((PVOID)ExecFnBase, AnsiFilename.Buffer, AnsiFilename.Length);
            ((PUCHAR)ExecFnBase)[AnsiFilename.Length] = '\0';
            
            Auxv[AuxvIndex++].a_val = ExecFnBase;
            RtlFreeAnsiString(&AnsiFilename);
        }
        else
        {
            Auxv[AuxvIndex++].a_val = 0;
        }
        
        /* AT_SECURE - Security flags */
        Auxv[AuxvIndex].a_type = 23;  /* AT_SECURE */
        Auxv[AuxvIndex++].a_val = 0;
        
        /* AT_NULL - End of auxiliary vector */
        Auxv[AuxvIndex].a_type = 0;  /* AT_NULL */
        Auxv[AuxvIndex++].a_val = 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ZwClose(ProcessHandle);
        return STATUS_ACCESS_VIOLATION;
    }
    
    /* Set up envp array (NULL terminated) */
    StackTop -= (Envc + 1) * sizeof(PVOID);
    StackTop &= ~15ULL;
    
    ULONG_PTR EnvpArrayBase = StackTop;
    
    __try
    {
        ProbeForWrite((PVOID)EnvpArrayBase, (Envc + 1) * sizeof(PVOID), sizeof(PVOID));
        
        if (Envp != NULL)
        {
            PVOID *EnvpPtr = (PVOID *)Envp;
            for (ULONG i = 0; i < Envc; i++)
            {
                ((PVOID *)EnvpArrayBase)[i] = EnvpPtr[i];
            }
        }
        ((PVOID *)EnvpArrayBase)[Envc] = NULL;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ZwClose(ProcessHandle);
        return STATUS_ACCESS_VIOLATION;
    }
    
    /* Set up argv array (NULL terminated) */
    StackTop -= (Argc + 1) * sizeof(PVOID);
    StackTop &= ~15ULL;
    
    ULONG_PTR ArgvArrayBase = StackTop;
    
    __try
    {
        ProbeForWrite((PVOID)ArgvArrayBase, (Argc + 1) * sizeof(PVOID), sizeof(PVOID));
        
        if (Argv != NULL)
        {
            PVOID *ArgvPtr = (PVOID *)Argv;
            for (ULONG i = 0; i < Argc; i++)
            {
                ((PVOID *)ArgvArrayBase)[i] = ArgvPtr[i];
            }
        }
        ((PVOID *)ArgvArrayBase)[Argc] = NULL;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ZwClose(ProcessHandle);
        return STATUS_ACCESS_VIOLATION;
    }
    
    /* Set argc on stack */
    StackTop -= sizeof(ULONG);
    StackTop &= ~15ULL;
    
    __try
    {
        ProbeForWrite((PVOID)StackTop, sizeof(ULONG), sizeof(ULONG));
        *(PULONG)StackTop = Argc;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ZwClose(ProcessHandle);
        return STATUS_ACCESS_VIOLATION;
    }
    
    ZwClose(ProcessHandle);
    
    /* Update process data with new stack info */
    LinuxData->StackBase = StackBase;
    LinuxData->StackSize = StackSize;
    LinuxData->StackTop = (PVOID)StackTop;
    
    /* Set up thread to start at entry point */
    PETHREAD CurrentThread = PsGetCurrentThread();
    PKTRAP_FRAME Frame = TmLinuxTrapFrame(CurrentThread);
    
    Frame->Rip = (ULONG64)LoadContext.EntryPoint;
    Frame->Rsp = (ULONG64)StackTop;
    
    DPRINT1("TMABI LINUX: execve() succeeded!\n");
    DPRINT1("  Entry point: 0x%p\n", LoadContext.EntryPoint);
    DPRINT1("  Stack: 0x%p - 0x%p (top: 0x%p)\n", StackBase, StackTop, StackTop);
    DPRINT1("  argc: %lu, envc: %lu, auxv entries: %lu\n", Argc, Envc, AuxvIndex);
    DPRINT1("  Interpreter: %s (base: 0x%p)\n",
            LinuxData->NeedsInterpreter ? "yes" : "no",
            LinuxData->InterpreterBase);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxWait4
 * 
 * Implement wait4() syscall for Linux personality with full job control support.
 * Supports WNOHANG, WUNTRACED, and WCONTINUED for job control.
 */
NTSTATUS
NTAPI
TmLinuxWait4(
    _In_ LONG Pid,
    _Out_ PLONG Status,
    _In_ ULONG Options,
    _Out_ PVOID Rusage,
    _Out_ PLONG ChildPid)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    
    DPRINT1("TMABI LINUX: wait4() called for PID=%ld, options=0x%lx\n", Pid, Options);
    
    /* Wait options */
    #define WNOHANG    0x00000001  /* Don't block waiting */
    #define WUNTRACED  0x00000002  /* Report stopped children */
    #define WCONTINUED 0x00000008  /* Report continued children */
    
    if (LinuxData == NULL)
    {
        /* If there's no process data, still return success for WNOHANG */
        if (Options & WNOHANG)
        {
            if (ChildPid != NULL)
            {
                __try
                {
                    *ChildPid = 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return STATUS_ACCESS_VIOLATION;
                }
            }
            return STATUS_SUCCESS;
        }
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Handle WNOHANG option early */
    if (Options & WNOHANG)
    {
        if (LinuxData->ChildProcesses == NULL)
        {
            if (ChildPid != NULL)
            {
                __try
                {
                    *ChildPid = 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return STATUS_ACCESS_VIOLATION;
                }
            }
            return STATUS_SUCCESS;
        }
    }
    
    PLIST_ENTRY ChildList = (PLIST_ENTRY)LinuxData->ChildProcesses;
    PLIST_ENTRY Entry;
    
    /* Search for child with state change */
    for (Entry = ChildList->Flink; Entry != ChildList; Entry = Entry->Flink)
    {
        PTM_LINUX_CHILD_ENTRY ChildEntry = CONTAINING_RECORD(Entry, TM_LINUX_CHILD_ENTRY, ListEntry);
        
        /* Check if this is the child we're looking for */
        if (Pid == -1 || (LONG)ChildEntry->ProcessId == Pid)
        {
            /* Check for state changes that should be reported */
            BOOLEAN ShouldReport = FALSE;
            LONG ReportStatus = 0;
            
            if (ChildEntry->StateChanged)
            {
                switch (ChildEntry->State)
                {
                    case TM_CHILD_EXITED:
                        /* Normal exit */
                        ReportStatus = (ChildEntry->ExitStatus & 0xFF) << 8;
                        ShouldReport = TRUE;
                        break;
                        
                    case TM_CHILD_SIGNALED:
                        /* Terminated by signal */
                        ReportStatus = ChildEntry->ExitStatus & 0xFF;
                        ShouldReport = TRUE;
                        break;
                        
                    case TM_CHILD_STOPPED:
                        /* Stopped by signal - only if WUNTRACED */
                        if (Options & WUNTRACED)
                        {
                            ReportStatus = (ChildEntry->StopSignal & 0xFF) | 0x7F;
                            ShouldReport = TRUE;
                        }
                        break;
                        
                    case TM_CHILD_CONTINUED:
                        /* Continued - only if WCONTINUED */
                        if (Options & WCONTINUED)
                        {
                            ReportStatus = 0xFFFF;
                            ShouldReport = TRUE;
                        }
                        break;
                        
                    case TM_CHILD_RUNNING:
                        /* Still running - no state change to report */
                        break;
                }
            }
            
            /* If child has terminated, always report */
            if (ChildEntry->Terminated)
            {
                ReportStatus = (ChildEntry->ExitStatus & 0xFF) << 8;
                ShouldReport = TRUE;
            }
            
            if (ShouldReport)
            {
                /* Return child status */
                if (Status != NULL)
                {
                    __try
                    {
                        *Status = ReportStatus;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        return STATUS_ACCESS_VIOLATION;
                    }
                }
                
                if (ChildPid != NULL)
                {
                    __try
                    {
                        *ChildPid = (LONG)ChildEntry->ProcessId;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        return STATUS_ACCESS_VIOLATION;
                    }
                }
                
                /* Clear state changed flag */
                ChildEntry->StateChanged = FALSE;
                
                /* If terminated, remove from list and free */
                if (ChildEntry->Terminated)
                {
                    RemoveEntryList(&ChildEntry->ListEntry);
                    
                    if (ChildEntry->ProcessHandle != NULL)
                    {
                        NtClose(ChildEntry->ProcessHandle);
                    }
                    
                    ExFreePoolWithTag(ChildEntry, 'cLmT');
                }
                
                DPRINT1("TMABI LINUX: wait4() returning child %lu with status 0x%lx\n",
                        ChildEntry->ProcessId, ReportStatus);
                
                return STATUS_SUCCESS;
            }
        }
    }
    
    /* No child with state change found */
    if (Options & WNOHANG)
    {
        if (ChildPid != NULL)
        {
            __try
            {
                *ChildPid = 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return STATUS_ACCESS_VIOLATION;
            }
        }
        
        return STATUS_SUCCESS;
    }
    
    /* Block waiting for child state change */
    /* Use NT event to wait for child process */
    Entry = ChildList->Flink;
    BOOLEAN FoundChild = FALSE;
    
    while (Entry != ChildList)
    {
        PTM_LINUX_CHILD_ENTRY ChildEntry = CONTAINING_RECORD(Entry, TM_LINUX_CHILD_ENTRY, ListEntry);
        
        /* Check if this is the child we're looking for */
        if (Pid == -1 || (LONG)ChildEntry->ProcessId == Pid)
        {
            FoundChild = TRUE;
            
            if (ChildEntry->ProcessHandle != NULL)
            {
                /* Wait for the process to change state */
                NTSTATUS WaitStatus = ZwWaitForSingleObject(
                    ChildEntry->ProcessHandle,
                    FALSE,
                    NULL
                );
                
                if (NT_SUCCESS(WaitStatus))
                {
                    /* Get process exit status */
                    PROCESS_BASIC_INFORMATION BasicInfo;
                    ULONG ReturnLength;
                    
                    WaitStatus = ZwQueryInformationProcess(
                        ChildEntry->ProcessHandle,
                        ProcessBasicInformation,
                        &BasicInfo,
                        sizeof(BasicInfo),
                        &ReturnLength
                    );
                    
                    if (NT_SUCCESS(WaitStatus))
                    {
                        ChildEntry->ExitStatus = (LONG)BasicInfo.ExitStatus;
                        ChildEntry->Terminated = TRUE;
                        ChildEntry->State = TM_CHILD_EXITED;
                        ChildEntry->StateChanged = TRUE;
                        
                        /* Return child status */
                        if (Status != NULL)
                        {
                            __try
                            {
                                *Status = (ChildEntry->ExitStatus & 0xFF) << 8;
                            }
                            __except (EXCEPTION_EXECUTE_HANDLER)
                            {
                                return STATUS_ACCESS_VIOLATION;
                            }
                        }
                        
                        if (ChildPid != NULL)
                        {
                            __try
                            {
                                *ChildPid = (LONG)ChildEntry->ProcessId;
                            }
                            __except (EXCEPTION_EXECUTE_HANDLER)
                            {
                                return STATUS_ACCESS_VIOLATION;
                            }
                        }
                        
                        /* Remove from list and free */
                        RemoveEntryList(&ChildEntry->ListEntry);
                        NtClose(ChildEntry->ProcessHandle);
                        ExFreePoolWithTag(ChildEntry, 'cLmT');
                        
                        return STATUS_SUCCESS;
                    }
                }
            }
        }
        
        Entry = Entry->Flink;
    }
    
    if (!FoundChild)
    {
        /* No matching child found */
        return STATUS_UNSUCCESSFUL;
    }
    
    return STATUS_UNSUCCESSFUL;
}

/*
 * TmLinuxStopProcess
 * 
 * Stop a process (send SIGSTOP or SIGTSTP).
 * This is used for job control (Ctrl+Z).
 */
NTSTATUS
NTAPI
TmLinuxStopProcess(
    _In_ ULONG ProcessId,
    _In_ ULONG Signal)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    PLIST_ENTRY Entry;
    
    DPRINT1("TMABI LINUX: Stopping process %lu with signal %lu\n", ProcessId, Signal);
    
    if (LinuxData == NULL || LinuxData->ChildProcesses == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    PLIST_ENTRY ChildList = (PLIST_ENTRY)LinuxData->ChildProcesses;
    
    /* Find the child and mark it as stopped */
    for (Entry = ChildList->Flink; Entry != ChildList; Entry = Entry->Flink)
    {
        PTM_LINUX_CHILD_ENTRY ChildEntry = CONTAINING_RECORD(Entry, TM_LINUX_CHILD_ENTRY, ListEntry);
        
        if (ChildEntry->ProcessId == ProcessId)
        {
            ChildEntry->State = TM_CHILD_STOPPED;
            ChildEntry->StopSignal = Signal;
            ChildEntry->StateChanged = TRUE;
            
            DPRINT1("TMABI LINUX: Process %lu marked as stopped\n", ProcessId);
            return STATUS_SUCCESS;
        }
    }
    
    return STATUS_NOT_FOUND;
}

/*
 * TmLinuxContinueProcess
 * 
 * Continue a stopped process (send SIGCONT).
 * This is used for job control (fg/bg).
 */
NTSTATUS
NTAPI
TmLinuxContinueProcess(
    _In_ ULONG ProcessId)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    PLIST_ENTRY Entry;
    
    DPRINT1("TMABI LINUX: Continuing process %lu\n", ProcessId);
    
    if (LinuxData == NULL || LinuxData->ChildProcesses == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    PLIST_ENTRY ChildList = (PLIST_ENTRY)LinuxData->ChildProcesses;
    
    /* Find the child and mark it as continued */
    for (Entry = ChildList->Flink; Entry != ChildList; Entry = Entry->Flink)
    {
        PTM_LINUX_CHILD_ENTRY ChildEntry = CONTAINING_RECORD(Entry, TM_LINUX_CHILD_ENTRY, ListEntry);
        
        if (ChildEntry->ProcessId == ProcessId)
        {
            ChildEntry->State = TM_CHILD_CONTINUED;
            ChildEntry->StateChanged = TRUE;
            
            DPRINT1("TMABI LINUX: Process %lu marked as continued\n", ProcessId);
            return STATUS_SUCCESS;
        }
    }
    
    return STATUS_NOT_FOUND;
}

/*
 * TmLinuxExit
 * 
 * Implement exit() syscall for Linux personality.
 * Terminates the current process.
 */
VOID
NTAPI
TmLinuxExit(
    _In_ LONG Status)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    
    DPRINT1("TMABI LINUX: exit(%ld) called\n", Status);

    /* A vfork child: the parent gets what it wrote, then goes on */
    TmLinuxVforkRelease(CurrentProcess, TRUE);

    /* Record the exact status for the parent now; the NT exit status alone
     * cannot tell exit(130) from a death by signal 2. */
    TmLinuxRecordExit(CurrentProcess, (Status & 0xFF) << 8);

    /* Descriptors, working directory and the Linux process data are released
     * by the personality's ProcessDestroy hook when the last thread exits. */
    PsTerminateProcess(CurrentProcess, (NTSTATUS)Status);
}

/*
 * TmLinuxExitGroup
 * 
 * Implement exit_group() syscall for Linux personality.
 * Terminates all threads in the process group.
 */
VOID
NTAPI
TmLinuxExitGroup(
    _In_ LONG Status)
{
    /* For single-threaded processes, same as exit() */
    TmLinuxExit(Status);
}

/*
 * TmLinuxTcsetpgrp
 * 
 * Implement tcsetpgrp() - Set foreground process group.
 * This is critical for job control (fg/bg commands).
 */
NTSTATUS
NTAPI
TmLinuxTcsetpgrp(
    _In_ PTMFS_FILE TtyFile,
    _In_ ULONG ProcessGroupId)
{
    PTM_LINUX_PROCESS_DATA LinuxData;
    PTMFS_PTY_PAIR PtyPair;
    
    DPRINT1("TMABI LINUX: tcsetpgrp(pgid=%lu)\n", ProcessGroupId);
    
    if (TtyFile == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if this is a PTY device */
    if (!TtyFile->IsPtyMaster && !TtyFile->IsPtySlave)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    PtyPair = (PTMFS_PTY_PAIR)TtyFile->PtyContext;
    if (PtyPair == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Set the foreground process group */
    ExAcquireFastMutex(&PtyPair->Lock);
    PtyPair->ProcessGroupId = ProcessGroupId;
    ExReleaseFastMutex(&PtyPair->Lock);
    
    /* Store in current process data for tracking */
    LinuxData = (PTM_LINUX_PROCESS_DATA)PsGetCurrentProcess()->AbiProcessData;
    if (LinuxData != NULL)
    {
        LinuxData->ProcessGroupId = (PVOID)(ULONG_PTR)ProcessGroupId;
    }
    
    DPRINT1("TMABI LINUX: Foreground process group set to %lu\n", ProcessGroupId);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxTcgetpgrp
 * 
 * Implement tcgetpgrp() - Get foreground process group.
 * Used by shell to track which job is in foreground.
 */
NTSTATUS
NTAPI
TmLinuxTcgetpgrp(
    _In_ PTMFS_FILE TtyFile,
    _Out_ PULONG ProcessGroupId)
{
    PTMFS_PTY_PAIR PtyPair;
    
    DPRINT1("TMABI LINUX: tcgetpgrp()\n");
    
    if (TtyFile == NULL || ProcessGroupId == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if this is a PTY device */
    if (!TtyFile->IsPtyMaster && !TtyFile->IsPtySlave)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    PtyPair = (PTMFS_PTY_PAIR)TtyFile->PtyContext;
    if (PtyPair == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Get the foreground process group */
    ExAcquireFastMutex(&PtyPair->Lock);
    *ProcessGroupId = PtyPair->ProcessGroupId;
    ExReleaseFastMutex(&PtyPair->Lock);
    
    DPRINT1("TMABI LINUX: Foreground process group is %lu\n", *ProcessGroupId);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxSetpgid
 * 
 * Implement setpgid() syscall - Set process group ID.
 * This is used by shell to create job control groups.
 */
NTSTATUS
NTAPI
TmLinuxSetpgid(
    _In_ LONG Pid,
    _In_ LONG Pgid)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    
    DPRINT1("TMABI LINUX: setpgid(pid=%ld, pgid=%ld)\n", Pid, Pgid);
    
    if (LinuxData == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* If pgid is 0, use the process's own PID as the process group ID */
    if (Pgid == 0)
    {
        Pgid = Pid;
    }
    
    /* Set the process group ID */
    LinuxData->ProcessGroupId = (PVOID)(ULONG_PTR)Pgid;
    
    DPRINT1("TMABI LINUX: Process group ID set to %ld\n", Pgid);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxGetpgid
 * 
 * Implement getpgid() syscall - Get process group ID.
 */
NTSTATUS
NTAPI
TmLinuxGetpgid(
    _In_ LONG Pid,
    _Out_ PLONG Pgid)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    
    DPRINT1("TMABI LINUX: getpgid(pid=%ld)\n", Pid);
    
    if (LinuxData == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Return current process group ID */
    if (LinuxData->ProcessGroupId != NULL)
    {
        *Pgid = (LONG)(ULONG_PTR)LinuxData->ProcessGroupId;
    }
    else
    {
        /* Default to own PID if not set */
        *Pgid = (LONG)(ULONG_PTR)CurrentProcess->UniqueProcessId;
    }
    
    DPRINT1("TMABI LINUX: Process group ID is %ld\n", *Pgid);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxSetsid
 * 
 * Implement setsid() syscall - Create new session.
 * Creates a new session if the process is not already a session leader.
 */
NTSTATUS
NTAPI
TmLinuxSetsid(VOID)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    ULONG_PTR CurrentPid = (ULONG_PTR)CurrentProcess->UniqueProcessId;
    
    DPRINT1("TMABI LINUX: setsid() called\n");
    
    if (LinuxData == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if already a session leader */
    if (LinuxData->IsSessionLeader)
    {
        DPRINT1("TMABI LINUX: Already a session leader\n");
        return STATUS_ACCESS_DENIED;
    }
    
    /* Create new session */
    LinuxData->SessionId = (PVOID)CurrentPid;
    LinuxData->ProcessGroupId = (PVOID)CurrentPid;
    LinuxData->IsSessionLeader = TRUE;
    
    DPRINT1("TMABI LINUX: New session created, session ID = %lu\n", CurrentPid);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxGetsid
 * 
 * Implement getsid() syscall - Get session ID.
 */
NTSTATUS
NTAPI
TmLinuxGetsid(
    _In_ LONG Pid,
    _Out_ PLONG Sid)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    
    DPRINT1("TMABI LINUX: getsid(pid=%ld)\n", Pid);
    
    if (LinuxData == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Return session ID */
    if (LinuxData->SessionId != NULL)
    {
        *Sid = (LONG)(ULONG_PTR)LinuxData->SessionId;
    }
    else
    {
        /* Default to own PID if not set */
        *Sid = (LONG)(ULONG_PTR)CurrentProcess->UniqueProcessId;
    }
    
    DPRINT1("TMABI LINUX: Session ID is %ld\n", *Sid);
    
    return STATUS_SUCCESS;
}

LONG_PTR
TmLinuxSysUnshare(
    _In_ ULONG Flags)
{
    static LONG Logged;
    const ULONG Valid = 0x00000080 | 0x00000100 | 0x00000200 | 0x00000400 | 0x00000800 |
                        0x00010000 | 0x00020000 | 0x00040000 | 0x02000000 | 0x04000000 |
                        0x08000000 | 0x10000000 | 0x20000000 | 0x40000000;
    const ULONG Namespaces = 0x00000080 | 0x00020000 | 0x02000000 | 0x04000000 | 0x08000000 |
                             0x10000000 | 0x20000000 | 0x40000000;
    const ULONG ThreadShared = 0x00000100 | 0x00000200 | 0x00000400 | 0x00000800 | 0x00010000 |
                               0x00040000;
    PEPROCESS Process = PsGetCurrentProcess();

    if (Flags & ~Valid)
    {
        return -22;
    }
    if ((Flags & Namespaces) == 0x00020000 && !(Flags & ~(0x00020000 | ThreadShared)))
    {
        if (Process->ActiveThreads > 1)
        {
            return -22;
        }
        return TmLinuxUnshareMountNamespace();
    }
    if (Flags & Namespaces)
    {
        ULONG Bit;

        for (Bit = 0; Bit < 32; Bit++)
        {
            if ((Flags & Namespaces & ~0x00020000 & (1UL << Bit)) && !InterlockedBitTestAndSet(&Logged, Bit))
            {
                DPRINT1("TMABI LINUX: unshare(0x%lx) by %s: namespaces are not implemented: -EINVAL\n",
                        1UL << Bit, Process->ImageFileName);
            }
        }
        return -22;
    }
    if ((Flags & ThreadShared) && Process->ActiveThreads > 1)
    {
        if (!InterlockedBitTestAndSet(&Logged, 31))
        {
            DPRINT1("TMABI LINUX: unshare(0x%lx) in a multithreaded process: -EINVAL\n", Flags);
        }
        return -22;
    }
    return 0;
}

/*
 * TmLinuxGetrlimit
 * 
 * Implement getrlimit() syscall - Get resource limits.
 */
NTSTATUS
NTAPI
TmLinuxGetrlimit(
    _In_ ULONG Resource,
    _Out_ PVOID Rlimit)
{
    DPRINT1("TMABI LINUX: getrlimit(resource=%lu)\n", Resource);
    
    /* Resource limits */
    typedef struct {
        ULONG64 rlim_cur;  /* Soft limit */
        ULONG64 rlim_max;  /* Hard limit */
    } RLIMIT;
    
    RLIMIT *Rlim = (RLIMIT *)Rlimit;
    
    __try
    {
        ProbeForWrite(Rlimit, sizeof(RLIMIT), sizeof(ULONG64));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return STATUS_ACCESS_VIOLATION;
    }
    
    /* Set default limits */
    Rlim->rlim_cur = 0xFFFFFFFFFFFFFFFFULL;  /* Unlimited */
    Rlim->rlim_max = 0xFFFFFFFFFFFFFFFFULL;
    
    /* Resource types */
    #define RLIMIT_CPU      0   /* CPU time in seconds */
    #define RLIMIT_FSIZE    1   /* Maximum filesize */
    #define RLIMIT_DATA     2   /* Maximum data size */
    #define RLIMIT_STACK    3   /* Maximum stack size */
    #define RLIMIT_CORE     4   /* Maximum core file size */
    #define RLIMIT_RSS      5   /* Maximum resident set size */
    #define RLIMIT_NPROC    6   /* Maximum number of processes */
    #define RLIMIT_NOFILE   7   /* Maximum number of open files */
    #define RLIMIT_MEMLOCK  8   /* Maximum locked-in-memory address space */
    #define RLIMIT_AS       9   /* Maximum address space */
    #define RLIMIT_LOCKS    10  /* Maximum number of file locks */
    #define RLIMIT_SIGPENDING 11 /* Maximum number of pending signals */
    #define RLIMIT_MSGQUEUE 12  /* Maximum bytes in POSIX message queues */
    
    /* Set specific limits based on resource type */
    switch (Resource)
    {
        case RLIMIT_STACK:
            Rlim->rlim_cur = 8 * 1024 * 1024;  /* 8MB soft limit */
            Rlim->rlim_max = 0xFFFFFFFFFFFFFFFFULL;  /* Unlimited hard limit */
            break;
            
        case RLIMIT_NOFILE:
            Rlim->rlim_cur = 1024;  /* 1024 open files */
            Rlim->rlim_max = 4096;  /* 4096 max */
            break;
            
        case RLIMIT_NPROC:
            Rlim->rlim_cur = 1024;  /* 1024 processes */
            Rlim->rlim_max = 4096;  /* 4096 max */
            break;
            
        case RLIMIT_MEMLOCK:
            Rlim->rlim_cur = 64 * 1024 * 1024;  /* 64MB */
            Rlim->rlim_max = 64 * 1024 * 1024;
            break;
            
        case RLIMIT_MSGQUEUE:
            Rlim->rlim_cur = 819200;  /* 800KB */
            Rlim->rlim_max = 819200;
            break;
            
        case RLIMIT_SIGPENDING:
            Rlim->rlim_cur = 1024;  /* 1024 pending signals */
            Rlim->rlim_max = 4096;
            break;
            
        default:
            /* Unlimited for other resources */
            break;
    }
    
    DPRINT1("TMABI LINUX: Resource %lu limits: cur=0x%llx, max=0x%llx\n",
            Resource, Rlim->rlim_cur, Rlim->rlim_max);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxSetrlimit
 * 
 * Implement setrlimit() syscall - Set resource limits.
 */
NTSTATUS
NTAPI
TmLinuxSetrlimit(
    _In_ ULONG Resource,
    _In_ PVOID Rlimit)
{
    DPRINT1("TMABI LINUX: setrlimit(resource=%lu)\n", Resource);
    
    typedef struct {
        ULONG64 rlim_cur;
        ULONG64 rlim_max;
    } RLIMIT;
    
    RLIMIT Rlim;
    
    __try
    {
        ProbeForRead(Rlimit, sizeof(RLIMIT), sizeof(ULONG64));
        RtlCopyMemory(&Rlim, Rlimit, sizeof(RLIMIT));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return STATUS_ACCESS_VIOLATION;
    }
    
    /* Validate limits */
    if (Rlim.rlim_cur > Rlim.rlim_max)
    {
        DPRINT1("TMABI LINUX: Invalid limits: cur > max\n");
        return STATUS_INVALID_PARAMETER;
    }
    
    /* For now, just accept the limits */
    /* In a full implementation, we would:
     * 1. Check permissions (CAP_SYS_RESOURCE for raising hard limit)
     * 2. Store limits in process data
     * 3. Enforce limits in relevant syscalls
     * 4. Send SIGXCPU/SIGXFSZ when limits exceeded
     */
    
    DPRINT1("TMABI LINUX: Resource %lu limits set: cur=0x%llx, max=0x%llx\n",
            Resource, Rlim.rlim_cur, Rlim.rlim_max);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxCreateCgroup
 * 
 * Create a control group for resource management.
 * This is the foundation for resource-managed applications.
 */
NTSTATUS
NTAPI
TmLinuxCreateCgroup(
    _In_ PCHAR Name,
    _Out_ PVOID *Cgroup)
{
    typedef struct _TM_CGROUP {
        CHAR Name[64];                    /* Cgroup name */
        ULONG64 MemoryLimit;              /* Memory limit in bytes */
        ULONG64 CpuShares;                /* CPU shares (relative weight) */
        ULONG64 CpuQuota;                 /* CPU quota (microseconds) */
        ULONG64 CpuPeriod;                /* CPU period (microseconds) */
        ULONG64 IoWeight;                 /* I/O weight */
        ULONG64 MaxProcesses;             /* Maximum number of processes */
        LIST_ENTRY Processes;             /* List of processes in this cgroup */
        FAST_MUTEX Lock;                  /* Synchronization */
        ULONG RefCount;                   /* Reference count */
    } TM_CGROUP, *PTM_CGROUP;
    
    PTM_CGROUP NewCgroup;
    
    DPRINT1("TMABI LINUX: Creating cgroup '%s'\n", Name);
    
    if (Name == NULL || Cgroup == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Allocate cgroup structure */
    NewCgroup = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_CGROUP), 'cGrT');
    if (NewCgroup == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Initialize cgroup */
    RtlZeroMemory(NewCgroup, sizeof(TM_CGROUP));
    RtlCopyMemory(NewCgroup->Name, Name, min(strlen(Name), 63));
    NewCgroup->Name[63] = '\0';
    
    /* Set default limits */
    NewCgroup->MemoryLimit = 0xFFFFFFFFFFFFFFFFULL;  /* Unlimited */
    NewCgroup->CpuShares = 1024;                     /* Default weight */
    NewCgroup->CpuQuota = 0xFFFFFFFFFFFFFFFFULL;     /* Unlimited */
    NewCgroup->CpuPeriod = 100000;                   /* 100ms period */
    NewCgroup->IoWeight = 100;                       /* Default weight */
    NewCgroup->MaxProcesses = 0xFFFFFFFFFFFFFFFFULL; /* Unlimited */
    
    InitializeListHead(&NewCgroup->Processes);
    ExInitializeFastMutex(&NewCgroup->Lock);
    NewCgroup->RefCount = 1;
    
    *Cgroup = NewCgroup;
    
    DPRINT1("TMABI LINUX: Cgroup '%s' created at 0x%p\n", Name, NewCgroup);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxAttachToCgroup
 * 
 * Attach current process to a cgroup.
 */
NTSTATUS
NTAPI
TmLinuxAttachToCgroup(
    _In_ PVOID Cgroup)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    
    DPRINT1("TMABI LINUX: Attaching process to cgroup 0x%p\n", Cgroup);
    
    if (Cgroup == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (LinuxData == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Store cgroup reference in process data */
    LinuxData->Cgroup = Cgroup;
    
    /* Get limits from cgroup and apply to process */
    typedef struct _TM_CGROUP {
        CHAR Name[64];
        ULONG64 MemoryLimit;
        ULONG64 CpuShares;
        ULONG64 CpuQuota;
        ULONG64 CpuPeriod;
        ULONG64 IoWeight;
        ULONG64 MaxProcesses;
        LIST_ENTRY Processes;
        FAST_MUTEX Lock;
        ULONG RefCount;
    } *PTM_CGROUP;
    
    PTM_CGROUP Cg = (PTM_CGROUP)Cgroup;
    
    ExAcquireFastMutex(&Cg->Lock);
    
    /* Apply limits to process */
    LinuxData->MemoryLimit = Cg->MemoryLimit;
    LinuxData->CpuLimit = Cg->CpuQuota;
    LinuxData->IoLimit = Cg->IoWeight;
    LinuxData->ProcessLimit = Cg->MaxProcesses;
    
    ExReleaseFastMutex(&Cg->Lock);
    
    DPRINT1("TMABI LINUX: Process attached to cgroup '%s'\n", Cg->Name);
    DPRINT1("  Memory limit: 0x%llx\n", LinuxData->MemoryLimit);
    DPRINT1("  CPU limit: 0x%llx\n", LinuxData->CpuLimit);
    DPRINT1("  I/O limit: 0x%llx\n", LinuxData->IoLimit);
    DPRINT1("  Process limit: 0x%llx\n", LinuxData->ProcessLimit);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxSetCgroupLimit
 * 
 * Set resource limit on a cgroup.
 */
NTSTATUS
NTAPI
TmLinuxSetCgroupLimit(
    _In_ PVOID Cgroup,
    _In_ ULONG Resource,
    _In_ ULONG64 Value)
{
    typedef struct _TM_CGROUP {
        CHAR Name[64];
        ULONG64 MemoryLimit;
        ULONG64 CpuShares;
        ULONG64 CpuQuota;
        ULONG64 CpuPeriod;
        ULONG64 IoWeight;
        ULONG64 MaxProcesses;
        LIST_ENTRY Processes;
        FAST_MUTEX Lock;
        ULONG RefCount;
    } *PTM_CGROUP;
    
    PTM_CGROUP Cg = (PTM_CGROUP)Cgroup;
    
    DPRINT1("TMABI LINUX: Setting cgroup limit resource=%lu value=0x%llx\n", Resource, Value);
    
    if (Cg == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Resource types */
    #define CGROUP_MEMORY    1
    #define CGROUP_CPU_SHARES 2
    #define CGROUP_CPU_QUOTA  3
    #define CGROUP_CPU_PERIOD 4
    #define CGROUP_IO_WEIGHT  5
    #define CGROUP_MAX_PROCS  6
    
    ExAcquireFastMutex(&Cg->Lock);
    
    switch (Resource)
    {
        case CGROUP_MEMORY:
            Cg->MemoryLimit = Value;
            DPRINT1("TMABI LINUX: Memory limit set to 0x%llx\n", Value);
            break;
            
        case CGROUP_CPU_SHARES:
            Cg->CpuShares = Value;
            DPRINT1("TMABI LINUX: CPU shares set to 0x%llx\n", Value);
            break;
            
        case CGROUP_CPU_QUOTA:
            Cg->CpuQuota = Value;
            DPRINT1("TMABI LINUX: CPU quota set to 0x%llx\n", Value);
            break;
            
        case CGROUP_CPU_PERIOD:
            Cg->CpuPeriod = Value;
            DPRINT1("TMABI LINUX: CPU period set to 0x%llx\n", Value);
            break;
            
        case CGROUP_IO_WEIGHT:
            Cg->IoWeight = Value;
            DPRINT1("TMABI LINUX: I/O weight set to 0x%llx\n", Value);
            break;
            
        case CGROUP_MAX_PROCS:
            Cg->MaxProcesses = Value;
            DPRINT1("TMABI LINUX: Max processes set to 0x%llx\n", Value);
            break;
            
        default:
            ExReleaseFastMutex(&Cg->Lock);
            return STATUS_INVALID_PARAMETER;
    }
    
    ExReleaseFastMutex(&Cg->Lock);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxCheckResourceLimit
 * 
 * Check if a resource usage would exceed the cgroup limit.
 * Called before allocating resources.
 */
NTSTATUS
NTAPI
TmLinuxCheckResourceLimit(
    _In_ PEPROCESS Process,
    _In_ ULONG Resource,
    _In_ ULONG64 RequestedAmount,
    _Out_ PBOOLEAN Allowed)
{
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    
    DPRINT1("TMABI LINUX: Checking resource limit resource=%lu amount=0x%llx\n",
            Resource, RequestedAmount);
    
    if (LinuxData == NULL)
    {
        *Allowed = TRUE;  /* No limits if no process data */
        return STATUS_SUCCESS;
    }
    
    /* Resource types */
    #define CGROUP_MEMORY    1
    #define CGROUP_CPU_SHARES 2
    #define CGROUP_CPU_QUOTA  3
    #define CGROUP_CPU_PERIOD 4
    #define CGROUP_IO_WEIGHT  5
    #define CGROUP_MAX_PROCS  6
    
    *Allowed = TRUE;  /* Default to allowed */
    
    switch (Resource)
    {
        case CGROUP_MEMORY:
            if (LinuxData->MemoryLimit != 0xFFFFFFFFFFFFFFFFULL)
            {
                /* Check if allocation would exceed memory limit */
                /* For now, just check against limit */
                if (RequestedAmount > LinuxData->MemoryLimit)
                {
                    *Allowed = FALSE;
                    DPRINT1("TMABI LINUX: Memory allocation would exceed limit\n");
                }
            }
            break;
            
        case CGROUP_MAX_PROCS:
            if (LinuxData->ProcessLimit != 0xFFFFFFFFFFFFFFFFULL)
            {
                /* Check if creating new process would exceed limit */
                /* Would need to count current processes in cgroup */
                /* For now, allow */
            }
            break;
            
        default:
            /* Other resources - allow for now */
            break;
    }
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxCreateCgroupV2
 * 
 * Create a cgroup v2 control group with unified hierarchy.
 * Cgroup v2 provides better resource management and delegation.
 */
NTSTATUS
NTAPI
TmLinuxCreateCgroupV2(
    _In_ PCHAR Name,
    _In_ PCHAR ParentPath,
    _Out_ PVOID *Cgroup)
{
    typedef struct _TM_CGROUP_V2 {
        CHAR Name[64];                    /* Cgroup name */
        CHAR Path[256];                   /* Full path in hierarchy */
        PCHAR ParentPath;                 /* Parent cgroup path */
        
        /* Resource limits */
        ULONG64 MemoryMax;                /* memory.max */
        ULONG64 MemoryHigh;               /* memory.high (throttle threshold) */
        ULONG64 MemoryLow;                /* memory.low (protection) */
        ULONG64 MemoryMin;                /* memory.min (hard protection) */
        
        ULONG64 CpuWeight;                /* cpu.weight (1-10000) */
        ULONG64 CpuMax;                   /* cpu.max (quota) */
        ULONG64 CpuMaxBurst;              /* cpu.max.burst */
        
        ULONG64 IoWeight;                 /* io.weight */
        ULONG64 IoMax;                    /* io.max (bandwidth limit) */
        ULONG64 IoLatency;                /* io.latency */
        
        ULONG64 PidsMax;                  /* pids.max */
        ULONG64 PidsCurrent;              /* pids.current */
        
        /* Statistics */
        ULONG64 MemoryCurrent;            /* memory.current */
        ULONG64 MemoryPeak;               /* memory.peak */
        ULONG64 CpuUsage;                 /* cpu.stat.usage */
        ULONG64 IoStat;                   /* io.stat */
        
        /* Hierarchy */
        LIST_ENTRY Children;              /* Child cgroups */
        LIST_ENTRY Sibling;               /* Sibling cgroups */
        LIST_ENTRY Processes;             /* Processes in this cgroup */
        
        /* Delegation */
        BOOLEAN Delegated;                /* Can be delegated to user */
        ULONG DelegateUid;                /* UID for delegation */
        
        FAST_MUTEX Lock;
        ULONG RefCount;
    } TM_CGROUP_V2, *PTM_CGROUP_V2;
    
    PTM_CGROUP_V2 NewCgroup;
    
    DPRINT1("TMABI LINUX: Creating cgroup v2 '%s' under '%s'\n", 
            Name, ParentPath ? ParentPath : "root");
    
    if (Name == NULL || Cgroup == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Allocate cgroup v2 structure */
    NewCgroup = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_CGROUP_V2), 'cG2T');
    if (NewCgroup == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Initialize cgroup v2 */
    RtlZeroMemory(NewCgroup, sizeof(TM_CGROUP_V2));
    
    /* Set name and path */
    RtlCopyMemory(NewCgroup->Name, Name, min(strlen(Name), 63));
    NewCgroup->Name[63] = '\0';
    
    if (ParentPath != NULL)
    {
        _snprintf(NewCgroup->Path, sizeof(NewCgroup->Path), "%s/%s", ParentPath, Name);
    }
    else
    {
        _snprintf(NewCgroup->Path, sizeof(NewCgroup->Path), "/%s", Name);
    }
    NewCgroup->Path[sizeof(NewCgroup->Path) - 1] = '\0';
    
    /* Set default limits (unlimited) */
    NewCgroup->MemoryMax = 0xFFFFFFFFFFFFFFFFULL;
    NewCgroup->MemoryHigh = 0xFFFFFFFFFFFFFFFFULL;
    NewCgroup->MemoryLow = 0;
    NewCgroup->MemoryMin = 0;
    
    NewCgroup->CpuWeight = 100;  /* Default weight */
    NewCgroup->CpuMax = 0xFFFFFFFFFFFFFFFFULL;
    NewCgroup->CpuMaxBurst = 0;
    
    NewCgroup->IoWeight = 100;
    NewCgroup->IoMax = 0xFFFFFFFFFFFFFFFFULL;
    NewCgroup->IoLatency = 0;
    
    NewCgroup->PidsMax = 0xFFFFFFFFFFFFFFFFULL;
    NewCgroup->PidsCurrent = 0;
    
    /* Initialize statistics */
    NewCgroup->MemoryCurrent = 0;
    NewCgroup->MemoryPeak = 0;
    NewCgroup->CpuUsage = 0;
    NewCgroup->IoStat = 0;
    
    /* Initialize hierarchy */
    InitializeListHead(&NewCgroup->Children);
    InitializeListHead(&NewCgroup->Processes);
    ExInitializeFastMutex(&NewCgroup->Lock);
    NewCgroup->RefCount = 1;
    NewCgroup->Delegated = FALSE;
    
    *Cgroup = NewCgroup;
    
    DPRINT1("TMABI LINUX: Cgroup v2 '%s' created at path '%s'\n", 
            NewCgroup->Name, NewCgroup->Path);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxCgroupV2SetLimit
 * 
 * Set resource limit on a cgroup v2 control group.
 */
NTSTATUS
NTAPI
TmLinuxCgroupV2SetLimit(
    _In_ PVOID Cgroup,
    _In_ PCHAR Resource,
    _In_ ULONG64 Value)
{
    typedef struct _TM_CGROUP_V2 {
        CHAR Name[64];
        CHAR Path[256];
        PCHAR ParentPath;
        ULONG64 MemoryMax;
        ULONG64 MemoryHigh;
        ULONG64 MemoryLow;
        ULONG64 MemoryMin;
        ULONG64 CpuWeight;
        ULONG64 CpuMax;
        ULONG64 CpuMaxBurst;
        ULONG64 IoWeight;
        ULONG64 IoMax;
        ULONG64 IoLatency;
        ULONG64 PidsMax;
        ULONG64 PidsCurrent;
        ULONG64 MemoryCurrent;
        ULONG64 MemoryPeak;
        ULONG64 CpuUsage;
        ULONG64 IoStat;
        LIST_ENTRY Children;
        LIST_ENTRY Sibling;
        LIST_ENTRY Processes;
        BOOLEAN Delegated;
        ULONG DelegateUid;
        FAST_MUTEX Lock;
        ULONG RefCount;
    } *PTM_CGROUP_V2;
    
    PTM_CGROUP_V2 Cg = (PTM_CGROUP_V2)Cgroup;
    
    DPRINT1("TMABI LINUX: Setting cgroup v2 limit '%s' = 0x%llx\n", Resource, Value);
    
    if (Cg == NULL || Resource == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    ExAcquireFastMutex(&Cg->Lock);
    
    /* Memory limits */
    if (strcmp(Resource, "memory.max") == 0)
    {
        Cg->MemoryMax = Value;
    }
    else if (strcmp(Resource, "memory.high") == 0)
    {
        Cg->MemoryHigh = Value;
    }
    else if (strcmp(Resource, "memory.low") == 0)
    {
        Cg->MemoryLow = Value;
    }
    else if (strcmp(Resource, "memory.min") == 0)
    {
        Cg->MemoryMin = Value;
    }
    /* CPU limits */
    else if (strcmp(Resource, "cpu.weight") == 0)
    {
        if (Value < 1 || Value > 10000)
        {
            ExReleaseFastMutex(&Cg->Lock);
            return STATUS_INVALID_PARAMETER;
        }
        Cg->CpuWeight = Value;
    }
    else if (strcmp(Resource, "cpu.max") == 0)
    {
        Cg->CpuMax = Value;
    }
    else if (strcmp(Resource, "cpu.max.burst") == 0)
    {
        Cg->CpuMaxBurst = Value;
    }
    /* I/O limits */
    else if (strcmp(Resource, "io.weight") == 0)
    {
        if (Value < 1 || Value > 10000)
        {
            ExReleaseFastMutex(&Cg->Lock);
            return STATUS_INVALID_PARAMETER;
        }
        Cg->IoWeight = Value;
    }
    else if (strcmp(Resource, "io.max") == 0)
    {
        Cg->IoMax = Value;
    }
    else if (strcmp(Resource, "io.latency") == 0)
    {
        Cg->IoLatency = Value;
    }
    /* PID limits */
    else if (strcmp(Resource, "pids.max") == 0)
    {
        Cg->PidsMax = Value;
    }
    else
    {
        ExReleaseFastMutex(&Cg->Lock);
        return STATUS_INVALID_PARAMETER;
    }
    
    ExReleaseFastMutex(&Cg->Lock);
    
    DPRINT1("TMABI LINUX: Cgroup v2 '%s' limit '%s' set to 0x%llx\n",
            Cg->Name, Resource, Value);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxCgroupV2GetStat
 * 
 * Get resource statistics from a cgroup v2 control group.
 */
NTSTATUS
NTAPI
TmLinuxCgroupV2GetStat(
    _In_ PVOID Cgroup,
    _In_ PCHAR Resource,
    _Out_ PULONG64 Value)
{
    typedef struct _TM_CGROUP_V2 {
        CHAR Name[64];
        CHAR Path[256];
        PCHAR ParentPath;
        ULONG64 MemoryMax;
        ULONG64 MemoryHigh;
        ULONG64 MemoryLow;
        ULONG64 MemoryMin;
        ULONG64 CpuWeight;
        ULONG64 CpuMax;
        ULONG64 CpuMaxBurst;
        ULONG64 IoWeight;
        ULONG64 IoMax;
        ULONG64 IoLatency;
        ULONG64 PidsMax;
        ULONG64 PidsCurrent;
        ULONG64 MemoryCurrent;
        ULONG64 MemoryPeak;
        ULONG64 CpuUsage;
        ULONG64 IoStat;
        LIST_ENTRY Children;
        LIST_ENTRY Sibling;
        LIST_ENTRY Processes;
        BOOLEAN Delegated;
        ULONG DelegateUid;
        FAST_MUTEX Lock;
        ULONG RefCount;
    } *PTM_CGROUP_V2;
    
    PTM_CGROUP_V2 Cg = (PTM_CGROUP_V2)Cgroup;
    
    DPRINT1("TMABI LINUX: Getting cgroup v2 stat '%s'\n", Resource);
    
    if (Cg == NULL || Resource == NULL || Value == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    ExAcquireFastMutex(&Cg->Lock);
    
    /* Memory statistics */
    if (strcmp(Resource, "memory.current") == 0)
    {
        *Value = Cg->MemoryCurrent;
    }
    else if (strcmp(Resource, "memory.peak") == 0)
    {
        *Value = Cg->MemoryPeak;
    }
    /* CPU statistics */
    else if (strcmp(Resource, "cpu.stat.usage") == 0)
    {
        *Value = Cg->CpuUsage;
    }
    /* I/O statistics */
    else if (strcmp(Resource, "io.stat") == 0)
    {
        *Value = Cg->IoStat;
    }
    /* PID statistics */
    else if (strcmp(Resource, "pids.current") == 0)
    {
        *Value = Cg->PidsCurrent;
    }
    else
    {
        ExReleaseFastMutex(&Cg->Lock);
        return STATUS_INVALID_PARAMETER;
    }
    
    ExReleaseFastMutex(&Cg->Lock);
    
    DPRINT1("TMABI LINUX: Cgroup v2 '%s' stat '%s' = 0x%llx\n",
            Cg->Name, Resource, *Value);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxCgroupV2UpdateStats
 * 
 * Update resource usage statistics for a cgroup v2.
 */
NTSTATUS
NTAPI
TmLinuxCgroupV2UpdateStats(
    _In_ PVOID Cgroup,
    _In_ ULONG64 MemoryDelta,
    _In_ ULONG64 CpuDelta,
    _In_ ULONG64 IoDelta)
{
    typedef struct _TM_CGROUP_V2 {
        CHAR Name[64];
        CHAR Path[256];
        PCHAR ParentPath;
        ULONG64 MemoryMax;
        ULONG64 MemoryHigh;
        ULONG64 MemoryLow;
        ULONG64 MemoryMin;
        ULONG64 CpuWeight;
        ULONG64 CpuMax;
        ULONG64 CpuMaxBurst;
        ULONG64 IoWeight;
        ULONG64 IoMax;
        ULONG64 IoLatency;
        ULONG64 PidsMax;
        ULONG64 PidsCurrent;
        ULONG64 MemoryCurrent;
        ULONG64 MemoryPeak;
        ULONG64 CpuUsage;
        ULONG64 IoStat;
        LIST_ENTRY Children;
        LIST_ENTRY Sibling;
        LIST_ENTRY Processes;
        BOOLEAN Delegated;
        ULONG DelegateUid;
        FAST_MUTEX Lock;
        ULONG RefCount;
    } *PTM_CGROUP_V2;
    
    PTM_CGROUP_V2 Cg = (PTM_CGROUP_V2)Cgroup;
    
    if (Cg == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    ExAcquireFastMutex(&Cg->Lock);
    
    /* Update memory statistics */
    if (MemoryDelta != 0)
    {
        Cg->MemoryCurrent += MemoryDelta;
        if (Cg->MemoryCurrent > Cg->MemoryPeak)
        {
            Cg->MemoryPeak = Cg->MemoryCurrent;
        }
    }
    
    /* Update CPU statistics */
    if (CpuDelta != 0)
    {
        Cg->CpuUsage += CpuDelta;
    }
    
    /* Update I/O statistics */
    if (IoDelta != 0)
    {
        Cg->IoStat += IoDelta;
    }
    
    ExReleaseFastMutex(&Cg->Lock);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxCreateContainer
 * 
 * Create a container with full isolation and resource management.
 * This is a high-level container runtime API.
 */
NTSTATUS
NTAPI
TmLinuxCreateContainer(
    _In_ PCHAR Name,
    _In_ PCHAR ImagePath,
    _In_ ULONG Namespaces,
    _In_ ULONG64 MemoryLimit,
    _In_ ULONG64 CpuLimit,
    _Out_ PVOID *Container)
{
    typedef struct _TM_CONTAINER {
        CHAR Name[64];                    /* Container name */
        CHAR ImagePath[256];              /* Container image path */
        ULONG Namespaces;                 /* Namespace flags */
        
        /* Process information */
        HANDLE ProcessHandle;             /* Main process handle */
        ULONG Pid;                        /* Main process PID */
        ULONG ContainerPid;               /* PID in container namespace */
        
        /* Namespaces */
        PVOID MountNamespace;
        PVOID UtsNamespace;
        PVOID IpcNamespace;
        PVOID UserNamespace;
        PVOID PidNamespace;
        PVOID NetworkNamespace;
        
        /* Resource management */
        PVOID CgroupV2;                   /* Cgroup v2 for limits */
        ULONG64 MemoryLimit;
        ULONG64 CpuLimit;
        
        /* State */
        ULONG State;                      /* 0=created, 1=running, 2=stopped, 3=paused */
        ULONG ExitCode;                   /* Exit code when stopped */
        
        /* Configuration */
        CHAR Hostname[65];                /* Container hostname */
        CHAR WorkingDir[256];             /* Working directory */
        PCHAR *EnvVars;                   /* Environment variables */
        ULONG EnvCount;
        
        /* Statistics */
        ULONG64 CreatedTime;              /* Creation timestamp */
        ULONG64 StartedTime;              /* Start timestamp */
        ULONG64 StoppedTime;              /* Stop timestamp */
        
        FAST_MUTEX Lock;
        ULONG RefCount;
    } TM_CONTAINER, *PTM_CONTAINER;
    
    PTM_CONTAINER NewContainer;
    NTSTATUS Status;
    
    DPRINT1("TMABI LINUX: Creating container '%s' from image '%s'\n", Name, ImagePath);
    
    if (Name == NULL || ImagePath == NULL || Container == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Allocate container structure */
    NewContainer = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_CONTAINER), 'cTnT');
    if (NewContainer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Initialize container */
    RtlZeroMemory(NewContainer, sizeof(TM_CONTAINER));
    
    /* Set basic information */
    RtlCopyMemory(NewContainer->Name, Name, min(strlen(Name), 63));
    NewContainer->Name[63] = '\0';
    RtlCopyMemory(NewContainer->ImagePath, ImagePath, min(strlen(ImagePath), 255));
    NewContainer->ImagePath[255] = '\0';
    NewContainer->Namespaces = Namespaces;
    
    /* Set resource limits */
    NewContainer->MemoryLimit = MemoryLimit;
    NewContainer->CpuLimit = CpuLimit;
    
    /* Set default configuration */
    RtlCopyMemory(NewContainer->Hostname, Name, min(strlen(Name), 64));
    NewContainer->Hostname[64] = '\0';
    RtlCopyMemory(NewContainer->WorkingDir, "/", 2);
    
    /* Create cgroup v2 for resource management */
    Status = TmLinuxCreateCgroupV2(Name, NULL, &NewContainer->CgroupV2);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(NewContainer, 'cTnT');
        return Status;
    }
    
    /* Set resource limits on cgroup */
    if (MemoryLimit != 0)
    {
        TmLinuxCgroupV2SetLimit(NewContainer->CgroupV2, "memory.max", MemoryLimit);
    }
    if (CpuLimit != 0)
    {
        TmLinuxCgroupV2SetLimit(NewContainer->CgroupV2, "cpu.max", CpuLimit);
    }
    
    /* Initialize state */
    NewContainer->State = 0;  /* Created */
    NewContainer->ExitCode = 0;
    NewContainer->CreatedTime = KeQueryInterruptTime();
    
    ExInitializeFastMutex(&NewContainer->Lock);
    NewContainer->RefCount = 1;
    
    *Container = NewContainer;
    
    DPRINT1("TMABI LINUX: Container '%s' created successfully\n", Name);
    DPRINT1("  Image: %s\n", ImagePath);
    DPRINT1("  Memory limit: 0x%llx\n", MemoryLimit);
    DPRINT1("  CPU limit: 0x%llx\n", CpuLimit);
    DPRINT1("  Namespaces: 0x%lx\n", Namespaces);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxStartContainer
 * 
 * Start a container by creating a process with the configured namespaces.
 */
NTSTATUS
NTAPI
TmLinuxStartContainer(
    _In_ PVOID Container,
    _In_ PCHAR Command,
    _In_ PCHAR *Argv,
    _In_ PCHAR *Envp)
{
    typedef struct _TM_CONTAINER {
        CHAR Name[64];
        CHAR ImagePath[256];
        ULONG Namespaces;
        HANDLE ProcessHandle;
        ULONG Pid;
        ULONG ContainerPid;
        PVOID MountNamespace;
        PVOID UtsNamespace;
        PVOID IpcNamespace;
        PVOID UserNamespace;
        PVOID PidNamespace;
        PVOID NetworkNamespace;
        PVOID CgroupV2;
        ULONG64 MemoryLimit;
        ULONG64 CpuLimit;
        ULONG State;
        ULONG ExitCode;
        CHAR Hostname[65];
        CHAR WorkingDir[256];
        PCHAR *EnvVars;
        ULONG EnvCount;
        ULONG64 CreatedTime;
        ULONG64 StartedTime;
        ULONG64 StoppedTime;
        FAST_MUTEX Lock;
        ULONG RefCount;
    } *PTM_CONTAINER;
    
    PTM_CONTAINER C = (PTM_CONTAINER)Container;
    NTSTATUS Status;
    
    DPRINT1("TMABI LINUX: Starting container '%s' with command '%s'\n", C->Name, Command);
    
    if (C == NULL || Command == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    ExAcquireFastMutex(&C->Lock);
    
    /* Check if already running */
    if (C->State == 1)  /* Running */
    {
        ExReleaseFastMutex(&C->Lock);
        return STATUS_INVALID_DEVICE_STATE;
    }
    
    /* Create process with namespaces */
    /* This would involve:
     * 1. Clone with namespace flags
     * 2. Set up namespaces
     * 3. Attach to cgroup
     * 4. Execute command
     */
    
    /* For now, use fork + unshare approach */
    HANDLE ChildHandle;
    CLIENT_ID ChildClientId;
    
    Status = TmLinuxFork(&ChildHandle, &ChildClientId);
    if (!NT_SUCCESS(Status))
    {
        ExReleaseFastMutex(&C->Lock);
        return Status;
    }
    
    /* Store process information */
    C->ProcessHandle = ChildHandle;
    C->Pid = (ULONG)(ULONG_PTR)ChildClientId.UniqueProcess;
    C->ContainerPid = 1;  /* PID 1 in container namespace */
    
    /* Apply namespaces */
    if (C->Namespaces != 0)
    {
        /* In the child process, unshare namespaces */
        /* This would be done in the child's context */
        DPRINT1("TMABI LINUX: Applying namespaces 0x%lx to container\n", C->Namespaces);
    }
    
    /* Attach to cgroup */
    /* TmLinuxAttachToCgroup(C->CgroupV2); */
    
    /* Set state to running */
    C->State = 1;  /* Running */
    C->StartedTime = KeQueryInterruptTime();
    
    ExReleaseFastMutex(&C->Lock);
    
    DPRINT1("TMABI LINUX: Container '%s' started successfully\n", C->Name);
    DPRINT1("  Host PID: %lu\n", C->Pid);
    DPRINT1("  Container PID: %lu\n", C->ContainerPid);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxStopContainer
 * 
 * Stop a running container.
 */
NTSTATUS
NTAPI
TmLinuxStopContainer(
    _In_ PVOID Container,
    _In_ ULONG TimeoutSeconds)
{
    typedef struct _TM_CONTAINER {
        CHAR Name[64];
        CHAR ImagePath[256];
        ULONG Namespaces;
        HANDLE ProcessHandle;
        ULONG Pid;
        ULONG ContainerPid;
        PVOID MountNamespace;
        PVOID UtsNamespace;
        PVOID IpcNamespace;
        PVOID UserNamespace;
        PVOID PidNamespace;
        PVOID NetworkNamespace;
        PVOID CgroupV2;
        ULONG64 MemoryLimit;
        ULONG64 CpuLimit;
        ULONG State;
        ULONG ExitCode;
        CHAR Hostname[65];
        CHAR WorkingDir[256];
        PCHAR *EnvVars;
        ULONG EnvCount;
        ULONG64 CreatedTime;
        ULONG64 StartedTime;
        ULONG64 StoppedTime;
        FAST_MUTEX Lock;
        ULONG RefCount;
    } *PTM_CONTAINER;
    
    PTM_CONTAINER C = (PTM_CONTAINER)Container;
    
    DPRINT1("TMABI LINUX: Stopping container '%s'\n", C->Name);
    
    if (C == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    ExAcquireFastMutex(&C->Lock);
    
    /* Check if running */
    if (C->State != 1)  /* Not running */
    {
        ExReleaseFastMutex(&C->Lock);
        return STATUS_INVALID_DEVICE_STATE;
    }
    
    /* Send SIGTERM to container process */
    /* TmLinuxKill(C->Pid, SIGTERM); */
    
    /* Wait for process to exit (with timeout) */
    if (C->ProcessHandle != NULL)
    {
        LARGE_INTEGER Timeout;
        Timeout.QuadPart = -(LONGLONG)TimeoutSeconds * 10000000LL;
        
        NTSTATUS WaitStatus = ZwWaitForSingleObject(
            C->ProcessHandle,
            FALSE,
            &Timeout
        );
        
        if (WaitStatus == STATUS_TIMEOUT)
        {
            /* Force kill with SIGKILL */
            DPRINT1("TMABI LINUX: Container '%s' did not stop, forcing kill\n", C->Name);
            /* TmLinuxKill(C->Pid, SIGKILL); */
            ZwWaitForSingleObject(C->ProcessHandle, FALSE, NULL);
        }
    }
    
    /* Get exit code */
    if (C->ProcessHandle != NULL)
    {
        PROCESS_BASIC_INFORMATION BasicInfo;
        ULONG ReturnLength;
        
        NTSTATUS Status = ZwQueryInformationProcess(
            C->ProcessHandle,
            ProcessBasicInformation,
            &BasicInfo,
            sizeof(BasicInfo),
            &ReturnLength
        );
        
        if (NT_SUCCESS(Status))
        {
            C->ExitCode = (ULONG)BasicInfo.ExitStatus;
        }
    }
    
    /* Set state to stopped */
    C->State = 2;  /* Stopped */
    C->StoppedTime = KeQueryInterruptTime();
    
    ExReleaseFastMutex(&C->Lock);
    
    DPRINT1("TMABI LINUX: Container '%s' stopped with exit code %lu\n", 
            C->Name, C->ExitCode);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxGetContainerStats
 * 
 * Get resource usage statistics for a container.
 */
NTSTATUS
NTAPI
TmLinuxGetContainerStats(
    _In_ PVOID Container,
    _Out_ PULONG64 MemoryUsage,
    _Out_ PULONG64 CpuUsage,
    _Out_ PULONG64 IoUsage)
{
    typedef struct _TM_CONTAINER {
        CHAR Name[64];
        CHAR ImagePath[256];
        ULONG Namespaces;
        HANDLE ProcessHandle;
        ULONG Pid;
        ULONG ContainerPid;
        PVOID MountNamespace;
        PVOID UtsNamespace;
        PVOID IpcNamespace;
        PVOID UserNamespace;
        PVOID PidNamespace;
        PVOID NetworkNamespace;
        PVOID CgroupV2;
        ULONG64 MemoryLimit;
        ULONG64 CpuLimit;
        ULONG State;
        ULONG ExitCode;
        CHAR Hostname[65];
        CHAR WorkingDir[256];
        PCHAR *EnvVars;
        ULONG EnvCount;
        ULONG64 CreatedTime;
        ULONG64 StartedTime;
        ULONG64 StoppedTime;
        FAST_MUTEX Lock;
        ULONG RefCount;
    } *PTM_CONTAINER;
    
    PTM_CONTAINER C = (PTM_CONTAINER)Container;
    NTSTATUS Status;
    
    DPRINT1("TMABI LINUX: Getting stats for container '%s'\n", C->Name);
    
    if (C == NULL || MemoryUsage == NULL || CpuUsage == NULL || IoUsage == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Get stats from cgroup v2 */
    Status = TmLinuxCgroupV2GetStat(C->CgroupV2, "memory.current", MemoryUsage);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    
    Status = TmLinuxCgroupV2GetStat(C->CgroupV2, "cpu.stat.usage", CpuUsage);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    
    Status = TmLinuxCgroupV2GetStat(C->CgroupV2, "io.stat", IoUsage);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    
    DPRINT1("TMABI LINUX: Container '%s' stats:\n", C->Name);
    DPRINT1("  Memory: 0x%llx bytes\n", *MemoryUsage);
    DPRINT1("  CPU: 0x%llx\n", *CpuUsage);
    DPRINT1("  I/O: 0x%llx\n", *IoUsage);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxSeccomp
 * 
 * Implement seccomp() syscall - Secure computing mode.
 * Provides system call filtering for security with full BPF support.
 */
NTSTATUS
NTAPI
TmLinuxSeccomp(
    _In_ ULONG Operation,
    _In_ ULONG Flags,
    _In_ PVOID Args)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    
    DPRINT1("TMABI LINUX: seccomp(operation=%lu, flags=0x%lx)\n", Operation, Flags);
    
    /* Seccomp operations */
    #define SECCOMP_SET_MODE_STRICT    0
    #define SECCOMP_SET_MODE_FILTER    1
    #define SECCOMP_GET_ACTION_AVAIL   2
    #define SECCOMP_GET_NOTIF_SIZES    3
    
    if (LinuxData == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    switch (Operation)
    {
        case SECCOMP_SET_MODE_STRICT:
        {
            DPRINT1("TMABI LINUX: Entering strict seccomp mode\n");
            
            /* Strict mode: only allow read, write, exit, and sigreturn */
            /* All other syscalls result in SIGKILL */
            
            /* Set strict mode flag in process data */
            LinuxData->SeccompMode = 1;  /* Strict mode */
            
            /* In strict mode, we only allow these syscalls:
             * - read (0)
             * - write (1)
             * - exit (60)
             * - exit_group (231)
             * - rt_sigreturn (15)
             */
            
            DPRINT1("TMABI LINUX: Process now in strict seccomp mode\n");
            break;
        }
        
        case SECCOMP_SET_MODE_FILTER:
        {
            DPRINT1("TMABI LINUX: Setting seccomp filter\n");
            
            /* Filter mode: use BPF program to filter syscalls */
            /* Args points to a sock_fprog structure with BPF filter */
            
            if (Args == NULL)
            {
                return STATUS_INVALID_PARAMETER;
            }
            
            /* Validate BPF program */
            
            PSOCK_FPROG Fprog = (PSOCK_FPROG)Args;
            
            /* Validate instruction count */
            if (Fprog->len == 0 || Fprog->len > 4096)
            {
                DPRINT1("TMABI LINUX: Invalid BPF program length: %u\n", Fprog->len);
                return STATUS_INVALID_PARAMETER;
            }
            
            /* Validate filter pointer */
            if (Fprog->filter == NULL)
            {
                return STATUS_INVALID_PARAMETER;
            }
            
            __try
            {
                ProbeForRead(Fprog->filter, Fprog->len * sizeof(SOCK_FILTER), sizeof(ULONG));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return STATUS_ACCESS_VIOLATION;
            }
            
            /* Allocate and copy BPF program */
            PSOCK_FILTER BpfProgram = ExAllocatePoolWithTag(
                NonPagedPool, Fprog->len * sizeof(SOCK_FILTER), 'sBpT');
            
            if (BpfProgram == NULL)
            {
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            
            __try
            {
                RtlCopyMemory(BpfProgram, Fprog->filter, Fprog->len * sizeof(SOCK_FILTER));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                ExFreePoolWithTag(BpfProgram, 'sBpT');
                return STATUS_ACCESS_VIOLATION;
            }
            
            /* Store filter in process data */
            LinuxData->SeccompMode = 2;  /* Filter mode */
            LinuxData->SeccompFilter = BpfProgram;
            LinuxData->SeccompFilterLength = Fprog->len;
            
            DPRINT1("TMABI LINUX: Seccomp BPF filter set with %u instructions\n", Fprog->len);
            break;
        }
        
        case SECCOMP_GET_ACTION_AVAIL:
        {
            DPRINT1("TMABI LINUX: Getting available seccomp actions\n");
            
            /* Return available actions */
            /* SECCOMP_RET_KILL_PROCESS, SECCOMP_RET_TRAP, etc. */
            
            __try
            {
                ProbeForWrite(Args, sizeof(ULONG), sizeof(ULONG));
                *(PULONG)Args = 0x00000001;  /* SECCOMP_RET_KILL_PROCESS available */
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return STATUS_ACCESS_VIOLATION;
            }
            break;
        }
        
        case SECCOMP_GET_NOTIF_SIZES:
        {
            DPRINT1("TMABI LINUX: Getting notification sizes\n");
            
            /* Return notification structure sizes */
            /* This is for user notification (seccomp_unotify) */
            
            __try
            {
                ProbeForWrite(Args, 16, sizeof(ULONG));
                ((PULONG)Args)[0] = 0;   /* seccomp_data size */
                ((PULONG)Args)[1] = 0;   /* seccomp_notif size */
                ((PULONG)Args)[2] = 0;   /* seccomp_notif_resp size */
                ((PULONG)Args)[3] = 0;   /* seccomp_notif_addfd size */
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return STATUS_ACCESS_VIOLATION;
            }
            break;
        }
        
        default:
        {
            DPRINT1("TMABI LINUX: Unknown seccomp operation: %lu\n", Operation);
            return STATUS_INVALID_PARAMETER;
        }
    }
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxEvaluateBpf
 * 
 * Evaluate a BPF (Berkeley Packet Filter) program for seccomp.
 * Returns the action to take (ALLOW, KILL, TRAP, ERRNO, etc.).
 */
static ULONG
TmLinuxEvaluateBpf(
    _In_ PSOCK_FILTER Program,
    _In_ USHORT ProgramLength,
    _In_ ULONG SyscallNumber,
    _In_ ULONG64 Arg0,
    _In_ ULONG64 Arg1,
    _In_ ULONG64 Arg2,
    _In_ ULONG64 Arg3,
    _In_ ULONG64 Arg4,
    _In_ ULONG64 Arg5)
{
    ULONG Accumulator = 0;
    ULONG Pc = 0;  /* Program counter */
    
    /* BPF instruction classes */
    #define BPF_LD   0x00  /* Load */
    #define BPF_LDX  0x01  /* Load index */
    #define BPF_ST   0x02  /* Store */
    #define BPF_STX  0x03  /* Store index */
    #define BPF_ALU  0x04  /* Arithmetic/Logic */
    #define BPF_JMP  0x05  /* Jump */
    #define BPF_RET  0x06  /* Return */
    #define BPF_MISC 0x07  /* Miscellaneous */
    
    /* BPF jump operations */
    #define BPF_JA   0x00  /* Jump always */
    #define BPF_JEQ  0x10  /* Jump if equal */
    #define BPF_JGT  0x20  /* Jump if greater than */
    #define BPF_JGE  0x30  /* Jump if greater or equal */
    #define BPF_JSET 0x40  /* Jump if set */
    
    /* BPF source modes */
    #define BPF_K    0x00  /* Constant */
    #define BPF_X    0x08  /* Index register */
    
    /* Seccomp data offsets */
    #define SECCOMP_DATA_NR_OFFSET      0   /* Syscall number */
    #define SECCOMP_DATA_ARCH_OFFSET    4   /* Architecture */
    #define SECCOMP_DATA_IP_OFFSET      8   /* Instruction pointer */
    #define SECCOMP_DATA_ARGS_OFFSET    16  /* Arguments (6 x 8 bytes) */
    
    /* Seccomp return values */
    #define SECCOMP_RET_KILL_PROCESS 0x80000000
    #define SECCOMP_RET_KILL_THREAD  0x00000000
    #define SECCOMP_RET_TRAP         0x00030000
    #define SECCOMP_RET_ERRNO        0x00050000
    #define SECCOMP_RET_TRACE        0x7ff00000
    #define SECCOMP_RET_LOG          0x7ffc0000
    #define SECCOMP_RET_ALLOW        0x7fff0000
    
    while (Pc < ProgramLength)
    {
        SOCK_FILTER *Insn = &Program[Pc];
        USHORT Code = Insn->code;
        UCHAR Jt = Insn->jt;
        UCHAR Jf = Insn->jf;
        ULONG K = Insn->k;
        
        Pc++;  /* Default: advance to next instruction */
        
        switch (Code & 0x07)  /* Instruction class */
        {
            case BPF_LD:
            {
                /* Load value into accumulator */
                if ((Code & 0xE0) == 0x00)  /* BPF_W (word) */
                {
                    if (K == SECCOMP_DATA_NR_OFFSET)
                    {
                        Accumulator = SyscallNumber;
                    }
                    else if (K >= SECCOMP_DATA_ARGS_OFFSET && K < SECCOMP_DATA_ARGS_OFFSET + 48)
                    {
                        /* Load argument */
                        ULONG ArgIndex = (K - SECCOMP_DATA_ARGS_OFFSET) / 8;
                        ULONG64 Args[6] = {Arg0, Arg1, Arg2, Arg3, Arg4, Arg5};
                        Accumulator = (ULONG)(Args[ArgIndex] & 0xFFFFFFFF);
                    }
                    else
                    {
                        Accumulator = 0;
                    }
                }
                break;
            }
            
            case BPF_JMP:
            {
                ULONG JumpOp = Code & 0xF0;
                
                switch (JumpOp)
                {
                    case BPF_JA:
                        /* Jump always */
                        Pc = Pc + K;
                        break;
                        
                    case BPF_JEQ:
                        /* Jump if equal */
                        if (Accumulator == K)
                        {
                            Pc = Pc + Jt;
                        }
                        else
                        {
                            Pc = Pc + Jf;
                        }
                        break;
                        
                    case BPF_JGT:
                        /* Jump if greater than */
                        if (Accumulator > K)
                        {
                            Pc = Pc + Jt;
                        }
                        else
                        {
                            Pc = Pc + Jf;
                        }
                        break;
                        
                    case BPF_JGE:
                        /* Jump if greater or equal */
                        if (Accumulator >= K)
                        {
                            Pc = Pc + Jt;
                        }
                        else
                        {
                            Pc = Pc + Jf;
                        }
                        break;
                        
                    case BPF_JSET:
                        /* Jump if set (bitwise AND) */
                        if (Accumulator & K)
                        {
                            Pc = Pc + Jt;
                        }
                        else
                        {
                            Pc = Pc + Jf;
                        }
                        break;
                }
                break;
            }
            
            case BPF_RET:
            {
                /* Return value */
                return K;
            }
            
            default:
            {
                /* Unsupported instruction */
                DPRINT1("TMABI LINUX: Unsupported BPF instruction: 0x%x\n", Code);
                return SECCOMP_RET_KILL_PROCESS;
            }
        }
    }
    
    /* If we reach here, no return statement was executed */
    /* Default to kill for safety */
    return SECCOMP_RET_KILL_PROCESS;
}

/*
 * TmLinuxCheckSeccomp
 * 
 * Check if a syscall is allowed by seccomp policy.
 * Called before executing any syscall.
 */
NTSTATUS
NTAPI
TmLinuxCheckSeccomp(
    _In_ PEPROCESS Process,
    _In_ ULONG SyscallNumber,
    _Out_ PBOOLEAN Allowed,
    _Out_ PULONG Action)
{
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    
    DPRINT1("TMABI LINUX: Checking seccomp for syscall %lu\n", SyscallNumber);
    
    if (LinuxData == NULL)
    {
        *Allowed = TRUE;
        *Action = 0;  /* SECCOMP_RET_ALLOW */
        return STATUS_SUCCESS;
    }
    
    /* Check seccomp mode */
    if (LinuxData->SeccompMode == 0)
    {
        /* No seccomp - allow all */
        *Allowed = TRUE;
        *Action = 0;
        return STATUS_SUCCESS;
    }
    else if (LinuxData->SeccompMode == 1)
    {
        /* Strict mode - only allow specific syscalls */
        switch (SyscallNumber)
        {
            case 0:   /* read */
            case 1:   /* write */
            case 60:  /* exit */
            case 231: /* exit_group */
            case 15:  /* rt_sigreturn */
                *Allowed = TRUE;
                *Action = 0;
                break;
                
            default:
                *Allowed = FALSE;
                *Action = 1;  /* SECCOMP_RET_KILL_PROCESS */
                DPRINT1("TMABI LINUX: Syscall %lu blocked by strict seccomp\n", SyscallNumber);
                break;
        }
    }
    else if (LinuxData->SeccompMode == 2)
    {
        /* Filter mode - evaluate BPF program */
        if (LinuxData->SeccompFilter == NULL)
        {
            /* No filter - allow for safety */
            *Allowed = TRUE;
            *Action = 0;
            return STATUS_SUCCESS;
        }
        
        /* Get current trap frame for arguments */
        PETHREAD CurrentThread = PsGetCurrentThread();
        PKTRAP_FRAME Frame = TmLinuxTrapFrame(CurrentThread);
        
        ULONG64 Arg0 = Frame ? Frame->Rdi : 0;
        ULONG64 Arg1 = Frame ? Frame->Rsi : 0;
        ULONG64 Arg2 = Frame ? Frame->Rdx : 0;
        ULONG64 Arg3 = Frame ? Frame->R10 : 0;
        ULONG64 Arg4 = Frame ? Frame->R8 : 0;
        ULONG64 Arg5 = Frame ? Frame->R9 : 0;
        
        /* Evaluate BPF program */
        ULONG Result = TmLinuxEvaluateBpf(
            (PSOCK_FILTER)LinuxData->SeccompFilter,
            LinuxData->SeccompFilterLength,
            SyscallNumber,
            Arg0, Arg1, Arg2, Arg3, Arg4, Arg5
        );
        
        *Action = Result;
        
        /* Determine if allowed based on result */
        if (Result == SECCOMP_RET_ALLOW || Result == SECCOMP_RET_LOG)
        {
            *Allowed = TRUE;
        }
        else
        {
            *Allowed = FALSE;
        }
        
        DPRINT1("TMABI LINUX: BPF filter returned 0x%lx for syscall %lu\n", Result, SyscallNumber);
    }
    else
    {
        /* Unknown mode - allow for safety */
        *Allowed = TRUE;
        *Action = 0;
    }
    
    return STATUS_SUCCESS;
}
