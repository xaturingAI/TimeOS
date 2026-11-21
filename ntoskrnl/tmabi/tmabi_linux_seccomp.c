/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_seccomp.c
 * PURPOSE:         Linux personality: seccomp (strict mode and classic BPF
 *                  filters), seccomp(2) and prctl(PR_GET/SET_SECCOMP)
 * PROGRAMMER:      TimeOS contributors
 *
 * Written from the seccomp(2), prctl(2) and bpf documentation (classic BPF
 * instruction encoding, struct seccomp_data, SECCOMP_RET_* values and their
 * precedence); checked by tests/linux-abi/l22_seccomp.c, which passes
 * unchanged on Linux 7.3. Constants are logged in docs/THIRD_PARTY.md.
 *
 * Filters form a chain: each process points at its newest filter, which
 * points at the one installed before it. A filter is reference counted and
 * never changes once installed; fork shares the chain, exec keeps it, and a
 * new filter can only be added in front, so a process can make its sandbox
 * stricter but never looser. Every filter of the chain runs for every system
 * call and the most restrictive result wins (SECCOMP_RET_ACTION_FULL compared
 * as a signed number, as on Linux).
 *
 * Differences from Linux (docs/LINUX_COMPAT.md):
 *   - the chain belongs to the process, so a filter applies to all its
 *     threads at once (as with SECCOMP_FILTER_FLAG_TSYNC);
 *   - SECCOMP_RET_KILL_THREAD ends the whole process (with SIGSYS);
 *   - no user notification (SECCOMP_FILTER_FLAG_NEW_LISTENER is -EINVAL,
 *     SECCOMP_RET_USER_NOTIF gives -ENOSYS as with no listener) and no
 *     ptrace (SECCOMP_RET_TRACE gives -ENOSYS as with no tracer);
 *   - the SIGSYS of SECCOMP_RET_TRAP carries si_code SYS_SECCOMP and the
 *     action's data in si_errno-like Status, not si_call_addr/si_syscall;
 *   - filters reading memory slots before storing them are not rejected
 *     (the slots read 0).
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EPERM                1
#define TM_ENOMEM               12
#define TM_EFAULT               14
#define TM_EINVAL               22
#define TM_ENOSYS               38
#define TM_EOPNOTSUPP           95
#define TM_SIGKILL              9
#define TM_SIGSYS               31
#define TM_SYS_SECCOMP          1       /* si_code of SIGSYS */

#define TM_SECCOMP_TAG          'cSmT'

/* seccomp(2) operations and flags */
#define TM_SECCOMP_SET_MODE_STRICT      0
#define TM_SECCOMP_SET_MODE_FILTER      1
#define TM_SECCOMP_GET_ACTION_AVAIL     2
#define TM_SECCOMP_GET_NOTIF_SIZES      3
#define TM_SECCOMP_FLAG_TSYNC           0x01
#define TM_SECCOMP_FLAG_LOG             0x02
#define TM_SECCOMP_FLAG_SPEC_ALLOW      0x04
#define TM_SECCOMP_FLAG_NEW_LISTENER    0x08
#define TM_SECCOMP_FLAG_TSYNC_ESRCH     0x10
#define TM_SECCOMP_FLAG_WAIT_KILLABLE   0x20

#define TM_SECCOMP_MODE_DISABLED        0
#define TM_SECCOMP_MODE_STRICT          1
#define TM_SECCOMP_MODE_FILTER          2

/* Return values */
#define TM_RET_KILL_PROCESS     0x80000000UL
#define TM_RET_KILL_THREAD      0x00000000UL
#define TM_RET_TRAP             0x00030000UL
#define TM_RET_ERRNO            0x00050000UL
#define TM_RET_USER_NOTIF       0x7fc00000UL
#define TM_RET_TRACE            0x7ff00000UL
#define TM_RET_LOG              0x7ffc0000UL
#define TM_RET_ALLOW            0x7fff0000UL
#define TM_RET_ACTION_FULL      0xffff0000UL
#define TM_RET_DATA             0x0000ffffUL

#define TM_AUDIT_ARCH_X86_64    0xC000003EUL
#define TM_SECCOMP_DATA_SIZE    64
#define TM_BPF_MAXINSNS         4096
#define TM_MAX_INSNS_PER_PATH   32768
#define TM_BPF_MEMWORDS         16

/* Classic BPF encoding */
#define BPF_CLASS(c)    ((c) & 0x07)
#define BPF_LD          0x00
#define BPF_LDX         0x01
#define BPF_ST          0x02
#define BPF_STX         0x03
#define BPF_ALU         0x04
#define BPF_JMP         0x05
#define BPF_RET         0x06
#define BPF_MISC        0x07
#define BPF_W           0x00
#define BPF_IMM         0x00
#define BPF_ABS         0x20
#define BPF_MEM         0x60
#define BPF_LEN         0x80
#define BPF_ADD         0x00
#define BPF_SUB         0x10
#define BPF_MUL         0x20
#define BPF_DIV         0x30
#define BPF_OR          0x40
#define BPF_AND         0x50
#define BPF_LSH         0x60
#define BPF_RSH         0x70
#define BPF_NEG         0x80
#define BPF_XOR         0xa0
#define BPF_JA          0x00
#define BPF_JEQ         0x10
#define BPF_JGT         0x20
#define BPF_JGE         0x30
#define BPF_JSET        0x40
#define BPF_K           0x00
#define BPF_X           0x08
#define BPF_A           0x10
#define BPF_TAX         0x00
#define BPF_TXA         0x80

typedef struct _TM_SECCOMP_FILTER
{
    struct _TM_SECCOMP_FILTER *Previous;    /* referenced */
    LONG RefCount;
    ULONG Length;
    ULONG PathLength;                       /* instructions of this one and all before it */
    BOOLEAN Log;
    SOCK_FILTER Code[ANYSIZE_ARRAY];
} TM_SECCOMP_FILTER, *PTM_SECCOMP_FILTER;

VOID
TmLinuxSeccompReference(
    _In_opt_ PVOID Filter)
{
    if (Filter != NULL)
    {
        InterlockedIncrement(&((PTM_SECCOMP_FILTER)Filter)->RefCount);
    }
}

VOID
TmLinuxSeccompRelease(
    _In_opt_ PVOID Filter)
{
    PTM_SECCOMP_FILTER Current = Filter;

    /* Iteratively: a long chain must not recurse on the kernel stack */
    while (Current != NULL && InterlockedDecrement(&Current->RefCount) == 0)
    {
        PTM_SECCOMP_FILTER Previous = Current->Previous;

        ExFreePoolWithTag(Current, TM_SECCOMP_TAG);
        Current = Previous;
    }
}

/*
 * Check a program as Linux's classic BPF checker does for seccomp: only the
 * instructions seccomp allows, loads within struct seccomp_data and 4-byte
 * aligned, jumps inside the program, memory slots in range, no division or
 * shift by an impossible constant, and a return as the last instruction.
 */
static
BOOLEAN
TmSeccompCheck(
    _In_reads_(Length) const SOCK_FILTER *Code,
    _In_ ULONG Length)
{
    ULONG Pc;

    if (Length == 0 || Length > TM_BPF_MAXINSNS || BPF_CLASS(Code[Length - 1].code) != BPF_RET)
    {
        return FALSE;
    }
    for (Pc = 0; Pc < Length; Pc++)
    {
        const SOCK_FILTER *Insn = &Code[Pc];
        ULONG Next = Pc + 1;

        switch (Insn->code)
        {
            case BPF_LD | BPF_W | BPF_ABS:
                if ((Insn->k & 3) != 0 || Insn->k >= TM_SECCOMP_DATA_SIZE)
                {
                    return FALSE;
                }
                break;
            case BPF_LD | BPF_W | BPF_LEN:
            case BPF_LDX | BPF_W | BPF_LEN:
            case BPF_LD | BPF_IMM:
            case BPF_LDX | BPF_IMM:
            case BPF_MISC | BPF_TAX:
            case BPF_MISC | BPF_TXA:
            case BPF_RET | BPF_K:
            case BPF_RET | BPF_A:
            case BPF_ALU | BPF_ADD | BPF_K:
            case BPF_ALU | BPF_ADD | BPF_X:
            case BPF_ALU | BPF_SUB | BPF_K:
            case BPF_ALU | BPF_SUB | BPF_X:
            case BPF_ALU | BPF_MUL | BPF_K:
            case BPF_ALU | BPF_MUL | BPF_X:
            case BPF_ALU | BPF_DIV | BPF_X:
            case BPF_ALU | BPF_AND | BPF_K:
            case BPF_ALU | BPF_AND | BPF_X:
            case BPF_ALU | BPF_OR | BPF_K:
            case BPF_ALU | BPF_OR | BPF_X:
            case BPF_ALU | BPF_XOR | BPF_K:
            case BPF_ALU | BPF_XOR | BPF_X:
            case BPF_ALU | BPF_LSH | BPF_X:
            case BPF_ALU | BPF_RSH | BPF_X:
            case BPF_ALU | BPF_NEG:
                break;
            case BPF_ALU | BPF_DIV | BPF_K:
                if (Insn->k == 0)
                {
                    return FALSE;
                }
                break;
            case BPF_ALU | BPF_LSH | BPF_K:
            case BPF_ALU | BPF_RSH | BPF_K:
                if (Insn->k >= 32)
                {
                    return FALSE;
                }
                break;
            case BPF_LD | BPF_MEM:
            case BPF_LDX | BPF_MEM:
            case BPF_ST:
            case BPF_STX:
                if (Insn->k >= TM_BPF_MEMWORDS)
                {
                    return FALSE;
                }
                break;
            case BPF_JMP | BPF_JA:
                if (Insn->k >= Length - Next)
                {
                    return FALSE;
                }
                break;
            case BPF_JMP | BPF_JEQ | BPF_K:
            case BPF_JMP | BPF_JEQ | BPF_X:
            case BPF_JMP | BPF_JGT | BPF_K:
            case BPF_JMP | BPF_JGT | BPF_X:
            case BPF_JMP | BPF_JGE | BPF_K:
            case BPF_JMP | BPF_JGE | BPF_X:
            case BPF_JMP | BPF_JSET | BPF_K:
            case BPF_JMP | BPF_JSET | BPF_X:
                if (Next + Insn->jt >= Length || Next + Insn->jf >= Length)
                {
                    return FALSE;
                }
                break;
            default:
                return FALSE;
        }
    }
    return TRUE;
}

/* Run one checked program on the data; its 32-bit return value */
static
ULONG
TmSeccompRun(
    _In_ const TM_SECCOMP_FILTER *Filter,
    _In_reads_bytes_(TM_SECCOMP_DATA_SIZE) const UCHAR *Data)
{
    ULONG A = 0, X = 0, Pc = 0;
    ULONG Mem[TM_BPF_MEMWORDS];

    RtlZeroMemory(Mem, sizeof(Mem));
    while (Pc < Filter->Length)
    {
        const SOCK_FILTER *Insn = &Filter->Code[Pc++];
        ULONG Operand = (Insn->code & BPF_X) ? X : Insn->k;

        switch (Insn->code)
        {
            case BPF_LD | BPF_W | BPF_ABS:
                RtlCopyMemory(&A, Data + Insn->k, sizeof(A));
                break;
            case BPF_LD | BPF_W | BPF_LEN:  A = TM_SECCOMP_DATA_SIZE; break;
            case BPF_LDX | BPF_W | BPF_LEN: X = TM_SECCOMP_DATA_SIZE; break;
            case BPF_LD | BPF_IMM:          A = Insn->k; break;
            case BPF_LDX | BPF_IMM:         X = Insn->k; break;
            case BPF_LD | BPF_MEM:          A = Mem[Insn->k]; break;
            case BPF_LDX | BPF_MEM:         X = Mem[Insn->k]; break;
            case BPF_ST:                    Mem[Insn->k] = A; break;
            case BPF_STX:                   Mem[Insn->k] = X; break;
            case BPF_MISC | BPF_TAX:        X = A; break;
            case BPF_MISC | BPF_TXA:        A = X; break;
            case BPF_RET | BPF_K:           return Insn->k;
            case BPF_RET | BPF_A:           return A;
            case BPF_ALU | BPF_NEG:         A = (ULONG)-(LONG)A; break;
            case BPF_ALU | BPF_ADD | BPF_K:
            case BPF_ALU | BPF_ADD | BPF_X: A += Operand; break;
            case BPF_ALU | BPF_SUB | BPF_K:
            case BPF_ALU | BPF_SUB | BPF_X: A -= Operand; break;
            case BPF_ALU | BPF_MUL | BPF_K:
            case BPF_ALU | BPF_MUL | BPF_X: A *= Operand; break;
            case BPF_ALU | BPF_DIV | BPF_K:
            case BPF_ALU | BPF_DIV | BPF_X:
                if (Operand == 0)
                {
                    return 0;       /* classic BPF: division by zero ends the program with 0 */
                }
                A /= Operand;
                break;
            case BPF_ALU | BPF_AND | BPF_K:
            case BPF_ALU | BPF_AND | BPF_X: A &= Operand; break;
            case BPF_ALU | BPF_OR | BPF_K:
            case BPF_ALU | BPF_OR | BPF_X:  A |= Operand; break;
            case BPF_ALU | BPF_XOR | BPF_K:
            case BPF_ALU | BPF_XOR | BPF_X: A ^= Operand; break;
            case BPF_ALU | BPF_LSH | BPF_K:
            case BPF_ALU | BPF_LSH | BPF_X: A = (Operand < 32) ? (A << Operand) : 0; break;
            case BPF_ALU | BPF_RSH | BPF_K:
            case BPF_ALU | BPF_RSH | BPF_X: A = (Operand < 32) ? (A >> Operand) : 0; break;
            case BPF_JMP | BPF_JA:          Pc += Insn->k; break;
            case BPF_JMP | BPF_JEQ | BPF_K:
            case BPF_JMP | BPF_JEQ | BPF_X: Pc += (A == Operand) ? Insn->jt : Insn->jf; break;
            case BPF_JMP | BPF_JGT | BPF_K:
            case BPF_JMP | BPF_JGT | BPF_X: Pc += (A > Operand) ? Insn->jt : Insn->jf; break;
            case BPF_JMP | BPF_JGE | BPF_K:
            case BPF_JMP | BPF_JGE | BPF_X: Pc += (A >= Operand) ? Insn->jt : Insn->jf; break;
            case BPF_JMP | BPF_JSET | BPF_K:
            case BPF_JMP | BPF_JSET | BPF_X: Pc += (A & Operand) ? Insn->jt : Insn->jf; break;
            default:
                return TM_RET_KILL_PROCESS;     /* not reached: checked at install */
        }
    }
    return TM_RET_KILL_PROCESS;                 /* not reached: the last instruction returns */
}

/* SIGSYS ends the process: wait status "killed by SIGSYS" */
static
VOID
TmSeccompKill(
    _In_ ULONG Signal)
{
    PEPROCESS Process = PsGetCurrentProcess();

    TmLinuxRecordExit(Process, (LONG)Signal);
    PsTerminateProcess(Process, (NTSTATUS)(128 + Signal));
}

/*
 * Called by the dispatcher before every system call of a process with
 * seccomp on. TRUE: run the call. FALSE: do not; *Result is what the call
 * returns.
 */
BOOLEAN
TmLinuxSeccompEnter(
    _In_ PKTRAP_FRAME Frame,
    _In_ ULONG SyscallNumber,
    _Out_ PLONG_PTR Result)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PTM_SECCOMP_FILTER Filter;
    UCHAR SeccompData[TM_SECCOMP_DATA_SIZE];
    ULONG64 Args[6];
    ULONG Ret = TM_RET_ALLOW, Arch = TM_AUDIT_ARCH_X86_64, Action;
    LONG Number = (LONG)SyscallNumber;
    ULONG64 Ip = Frame->Rip;
    BOOLEAN Log = FALSE;

    *Result = 0;
    if (Data == NULL || Data->SeccompMode == TM_SECCOMP_MODE_DISABLED)
    {
        return TRUE;
    }
    if (Data->SeccompMode == TM_SECCOMP_MODE_STRICT)
    {
        /* read, write, exit, rt_sigreturn (not exit_group) */
        if (SyscallNumber == 0 || SyscallNumber == 1 || SyscallNumber == 60 || SyscallNumber == 15)
        {
            return TRUE;
        }
        TmSeccompKill(TM_SIGKILL);
        *Result = -TM_EPERM;
        return FALSE;
    }

    /* struct seccomp_data: nr, arch, instruction_pointer, args[6] */
    Args[0] = Frame->Rdi;
    Args[1] = Frame->Rsi;
    Args[2] = Frame->Rdx;
    Args[3] = Frame->R10;
    Args[4] = Frame->R8;
    Args[5] = Frame->R9;
    RtlCopyMemory(SeccompData, &Number, 4);
    RtlCopyMemory(SeccompData + 4, &Arch, 4);
    RtlCopyMemory(SeccompData + 8, &Ip, 8);
    RtlCopyMemory(SeccompData + 16, Args, sizeof(Args));

    /* The chain cannot change under us: only this process adds to it, and
     * the filters themselves never change */
    for (Filter = Data->SeccompFilter; Filter != NULL; Filter = Filter->Previous)
    {
        ULONG This = TmSeccompRun(Filter, SeccompData);

        if ((LONG)(This & TM_RET_ACTION_FULL) < (LONG)(Ret & TM_RET_ACTION_FULL))
        {
            Ret = This;
            Log = Filter->Log;
        }
    }

    Action = Ret & TM_RET_ACTION_FULL;
    switch (Action)
    {
        case TM_RET_ALLOW:
            return TRUE;
        case TM_RET_LOG:
            DPRINT1("TMABI LINUX: seccomp: system call %lu allowed and logged (pid %lu)\n", SyscallNumber,
                    (ULONG)(ULONG_PTR)PsGetCurrentProcessId());
            return TRUE;
        case TM_RET_ERRNO:
            *Result = -(LONG_PTR)min(Ret & TM_RET_DATA, 4095UL);
            return FALSE;
        case TM_RET_TRACE:
        case TM_RET_USER_NOTIF:
            /* No tracer and no listener: as on Linux */
            *Result = -TM_ENOSYS;
            return FALSE;
        case TM_RET_TRAP:
        {
            PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;
            PVOID Handler = Data->SignalHandlers[TM_SIGSYS];

            /* Forced: a blocked, ignored or default SIGSYS ends the process */
            if (Handler == NULL || Handler == (PVOID)1 ||
                (ThreadData != NULL && (ThreadData->SignalMask & (1ULL << (TM_SIGSYS - 1)))))
            {
                TmSeccompKill(TM_SIGSYS);
            }
            else
            {
                TM_LINUX_SIGINFO Info = { TM_SYS_SECCOMP, 0, 0, (LONG)(Ret & TM_RET_DATA), 0 };

                TmLinuxSendSignalInfo(PsGetCurrentProcess(), PsGetCurrentThread(), TM_SIGSYS, &Info);
            }
            /* The registers are as at the call: rax holds its number */
            *Result = (LONG_PTR)SyscallNumber;
            return FALSE;
        }
        default:
            /* KILL_PROCESS, KILL_THREAD and unknown actions */
            if (Log || Action != TM_RET_KILL_PROCESS)
            {
                DPRINT1("TMABI LINUX: seccomp kills pid %lu at system call %lu (0x%lx)\n",
                        (ULONG)(ULONG_PTR)PsGetCurrentProcessId(), SyscallNumber, Ret);
            }
            TmLinuxKlog(5, "audit: type=1326 pid=%lu syscall=%lu sig=31 (seccomp killed the process)",
                        (ULONG)(ULONG_PTR)PsGetCurrentProcessId(), SyscallNumber);
            TmSeccompKill(TM_SIGSYS);
            *Result = -TM_ENOSYS;
            return FALSE;
    }
}

static
LONG_PTR
TmSeccompSetStrict(
    _Inout_ PTM_LINUX_PROCESS_DATA Data)
{
    if (Data->SeccompMode == TM_SECCOMP_MODE_FILTER)
    {
        return -TM_EINVAL;
    }
    Data->SeccompMode = TM_SECCOMP_MODE_STRICT;
    return 0;
}

static
LONG_PTR
TmSeccompSetFilter(
    _Inout_ PTM_LINUX_PROCESS_DATA Data,
    _In_ ULONG Flags,
    _In_opt_ PVOID UserProgram)
{
    PTM_SECCOMP_FILTER Filter, Previous;
    PVOID UserCode;
    USHORT Length;
    ULONG PathLength;

    if (Flags & ~(TM_SECCOMP_FLAG_TSYNC | TM_SECCOMP_FLAG_LOG | TM_SECCOMP_FLAG_SPEC_ALLOW |
                  TM_SECCOMP_FLAG_TSYNC_ESRCH | TM_SECCOMP_FLAG_WAIT_KILLABLE))
    {
        /* Includes NEW_LISTENER: user notification is not implemented */
        return -TM_EINVAL;
    }
    if (Data->SeccompMode == TM_SECCOMP_MODE_STRICT)
    {
        return -TM_EINVAL;
    }
    /* Linux needs no_new_privs or CAP_SYS_ADMIN; every process is root
     * until users exist (docs/design/linux-users.md), so both hold. */

    /* struct sock_fprog: unsigned short len; (padding); struct sock_filter *filter */
    __try
    {
        ProbeForRead(UserProgram, 16, sizeof(PVOID));
        Length = *(volatile USHORT *)UserProgram;
        UserCode = *(PVOID volatile *)((PUCHAR)UserProgram + 8);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }
    if (Length == 0 || Length > TM_BPF_MAXINSNS)
    {
        return -TM_EINVAL;
    }
    Previous = Data->SeccompFilter;
    /* Each filter counts 4 more instructions on the path (Linux's rule) */
    PathLength = Length + ((Previous != NULL) ? Previous->PathLength + 4 : 0);
    if (PathLength > TM_MAX_INSNS_PER_PATH)
    {
        return -TM_ENOMEM;
    }
    Filter = ExAllocatePoolWithTag(NonPagedPool,
                                   FIELD_OFFSET(TM_SECCOMP_FILTER, Code) + Length * sizeof(SOCK_FILTER),
                                   TM_SECCOMP_TAG);
    if (Filter == NULL)
    {
        return -TM_ENOMEM;
    }
    __try
    {
        ProbeForRead(UserCode, Length * sizeof(SOCK_FILTER), sizeof(ULONG));
        RtlCopyMemory(Filter->Code, UserCode, Length * sizeof(SOCK_FILTER));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ExFreePoolWithTag(Filter, TM_SECCOMP_TAG);
        return -TM_EFAULT;
    }
    if (!TmSeccompCheck(Filter->Code, Length))
    {
        ExFreePoolWithTag(Filter, TM_SECCOMP_TAG);
        return -TM_EINVAL;
    }
    Filter->Length = Length;
    Filter->PathLength = PathLength;
    Filter->Log = (Flags & TM_SECCOMP_FLAG_LOG) != 0;
    Filter->RefCount = 1;
    Filter->Previous = Previous;    /* takes over the process's reference */
    Data->SeccompFilter = Filter;
    Data->SeccompMode = TM_SECCOMP_MODE_FILTER;
    return 0;
}

LONG_PTR
TmLinuxSysSeccomp(
    _In_ ULONG Operation,
    _In_ ULONG Flags,
    _In_opt_ PVOID Args)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    switch (Operation)
    {
        case TM_SECCOMP_SET_MODE_STRICT:
            if (Flags != 0 || Args != NULL)
            {
                return -TM_EINVAL;
            }
            return TmSeccompSetStrict(Data);

        case TM_SECCOMP_SET_MODE_FILTER:
            return TmSeccompSetFilter(Data, Flags, Args);

        case TM_SECCOMP_GET_ACTION_AVAIL:
        {
            ULONG Action;

            if (Flags != 0)
            {
                return -TM_EINVAL;
            }
            __try
            {
                ProbeForRead(Args, sizeof(Action), sizeof(UCHAR));
                Action = *(volatile ULONG *)Args;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -TM_EFAULT;
            }
            switch (Action)
            {
                case TM_RET_KILL_PROCESS:
                case TM_RET_KILL_THREAD:
                case TM_RET_TRAP:
                case TM_RET_ERRNO:
                case TM_RET_TRACE:
                case TM_RET_LOG:
                case TM_RET_ALLOW:
                    return 0;
                default:
                    /* SECCOMP_RET_USER_NOTIF: no listener can be made */
                    return -TM_EOPNOTSUPP;
            }
        }

        case TM_SECCOMP_GET_NOTIF_SIZES:
        {
            /* struct seccomp_notif_sizes: sizes of seccomp_notif,
             * seccomp_notif_resp, seccomp_data (fixed by the UAPI) */
            USHORT Sizes[3] = { 80, 24, TM_SECCOMP_DATA_SIZE };

            if (Flags != 0)
            {
                return -TM_EINVAL;
            }
            return TmLinuxCopyToUser(Args, Sizes, sizeof(Sizes), 1);
        }

        default:
            return -TM_EINVAL;
    }
}

/* prctl(PR_GET_SECCOMP) and prctl(PR_SET_SECCOMP, mode, filter) */
LONG_PTR
TmLinuxPrctlSeccomp(
    _In_ BOOLEAN Set,
    _In_ ULONG64 Mode,
    _In_ ULONG64 Program)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    if (!Set)
    {
        return (LONG_PTR)Data->SeccompMode;
    }
    switch (Mode)
    {
        case TM_SECCOMP_MODE_STRICT:
            return TmSeccompSetStrict(Data);
        case TM_SECCOMP_MODE_FILTER:
            return TmSeccompSetFilter(Data, 0, (PVOID)(ULONG_PTR)Program);
        default:
            return -TM_EINVAL;
    }
}
