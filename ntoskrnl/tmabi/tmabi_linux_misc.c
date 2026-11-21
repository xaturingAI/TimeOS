/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_misc.c
 * PURPOSE:         Linux personality: select/pselect6, getrusage, times,
 *                  close_range, preadv/pwritev(2), fallocate, utime/utimes/
 *                  futimesat, pause, personality, the uid/gid and group
 *                  calls, getpriority/setpriority and the sched_* parameter
 *                  calls
 * PROGRAMMER:      TimeOS contributors
 *
 * Written from the Linux man pages of each call and the UAPI constants listed
 * in docs/THIRD_PARTY.md; checked against Linux by tests/linux-abi/l17_calls.c.
 * No Linux source was used.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EPERM        1
#define TM_ESRCH        3
#define TM_EINTR        4
#define TM_EBADF        9
#define TM_ENOMEM       12
#define TM_EFAULT       14
#define TM_ENODEV       19
#define TM_EISDIR       21
#define TM_EINVAL       22
#define TM_EFBIG        27
#define TM_ESPIPE       29
#define TM_EOPNOTSUPP   95

#define TM_POLLIN       0x0001
#define TM_POLLPRI      0x0002
#define TM_POLLOUT      0x0004
#define TM_POLLERR      0x0008
#define TM_POLLHUP      0x0010

#define TM_SELECT_FDS   1024    /* FD_SETSIZE: what an fd_set of glibc or musl holds */
#define TM_USER_HZ      100

#define TM_RUSAGE_SELF      0
#define TM_RUSAGE_CHILDREN  (-1)
#define TM_RUSAGE_THREAD    1

#define TM_CLOSE_RANGE_UNSHARE  2
#define TM_CLOSE_RANGE_CLOEXEC  4

#define TM_RWF_HIPRI    0x01
#define TM_RWF_DSYNC    0x02
#define TM_RWF_SYNC     0x04

#define TM_FALLOC_FL_KEEP_SIZE  0x01

#define TM_PRIO_PROCESS 0

#define TM_SCHED_OTHER  0
#define TM_SCHED_FIFO   1
#define TM_SCHED_RR     2
#define TM_SCHED_BATCH  3
#define TM_SCHED_IDLE   5
#define TM_SCHED_DEADLINE 6

#define TM_UTIME_NOW    ((1LL << 30) - 1)

static LONG TmMiscLogged[4];

static
VOID
TmMiscLogOnce(
    _In_ ULONG Key,
    _In_ PCSTR What,
    _In_ LONG64 Value)
{
    if (Key < sizeof(TmMiscLogged) * 8 &&
        !InterlockedBitTestAndSet(&TmMiscLogged[Key / 32], Key % 32))
    {
        DPRINT1("TMABI LINUX: %s (%s, %I64d): refused\n", What, PsGetCurrentProcess()->ImageFileName, Value);
    }
}

static
PTM_LINUX_PROCESS_DATA
TmMiscData(VOID)
{
    return PsGetCurrentProcess()->AbiProcessData;
}

VOID
TmLinuxProcessUsage(
    _In_ PEPROCESS Process,
    _Out_ PTM_LINUX_USAGE Usage)
{
    ULONG User, Kernel;
    HANDLE Handle;
    VM_COUNTERS Counters;

    RtlZeroMemory(Usage, sizeof(*Usage));
    Kernel = KeQueryRuntimeProcess(&Process->Pcb, &User);
    Usage->UserTime = (ULONG64)User * KeMaximumIncrement;
    Usage->SystemTime = (ULONG64)Kernel * KeMaximumIncrement;
    if (NT_SUCCESS(ObOpenObjectByPointer(Process, OBJ_KERNEL_HANDLE, NULL, PROCESS_QUERY_INFORMATION,
                                         PsProcessType, KernelMode, &Handle)))
    {
        if (NT_SUCCESS(ZwQueryInformationProcess(Handle, ProcessVmCounters, &Counters, sizeof(Counters), NULL)))
        {
            Usage->MaxRssKb = Counters.PeakWorkingSetSize / 1024;
            Usage->MinorFaults = Counters.PageFaultCount;
        }
        ZwClose(Handle);
    }
}

VOID
TmLinuxFillRusage(
    _In_ PTM_LINUX_USAGE Usage,
    _Out_writes_(18) PLONG64 Rusage)
{
    RtlZeroMemory(Rusage, 18 * sizeof(LONG64));
    Rusage[0] = (LONG64)(Usage->UserTime / 10000000ULL);
    Rusage[1] = (LONG64)((Usage->UserTime % 10000000ULL) / 10);
    Rusage[2] = (LONG64)(Usage->SystemTime / 10000000ULL);
    Rusage[3] = (LONG64)((Usage->SystemTime % 10000000ULL) / 10);
    Rusage[4] = (LONG64)Usage->MaxRssKb;
    Rusage[8] = (LONG64)Usage->MinorFaults;
}

LONG_PTR
TmLinuxSysGetrusage(
    _In_ LONG Who,
    _Out_ PVOID UserUsage)
{
    PTM_LINUX_PROCESS_DATA Data = TmMiscData();
    TM_LINUX_USAGE Usage;
    LONG64 Rusage[18];

    switch (Who)
    {
        case TM_RUSAGE_SELF:
            TmLinuxProcessUsage(PsGetCurrentProcess(), &Usage);
            break;

        case TM_RUSAGE_THREAD:
        {
            PETHREAD Thread = PsGetCurrentThread();

            TmLinuxProcessUsage(PsGetCurrentProcess(), &Usage);
            Usage.UserTime = (ULONG64)Thread->Tcb.UserTime * KeMaximumIncrement;
            Usage.SystemTime = (ULONG64)Thread->Tcb.KernelTime * KeMaximumIncrement;
            break;
        }

        case TM_RUSAGE_CHILDREN:
            RtlZeroMemory(&Usage, sizeof(Usage));
            if (Data != NULL)
            {
                Usage.UserTime = Data->ChildUserTime;
                Usage.SystemTime = Data->ChildSystemTime;
                Usage.MaxRssKb = Data->ChildMaxRssKb;
                Usage.MinorFaults = Data->ChildMinorFaults;
            }
            break;

        default:
            return -TM_EINVAL;
    }
    TmLinuxFillRusage(&Usage, Rusage);
    return TmLinuxCopyToUser(UserUsage, Rusage, sizeof(Rusage), 1);
}

LONG_PTR
TmLinuxSysTimes(
    _Out_opt_ PVOID UserTimes)
{
    PTM_LINUX_PROCESS_DATA Data = TmMiscData();
    TM_LINUX_USAGE Usage;
    LONG64 Tms[4];

    if (UserTimes != NULL)
    {
        TmLinuxProcessUsage(PsGetCurrentProcess(), &Usage);
        Tms[0] = (LONG64)(Usage.UserTime / (10000000ULL / TM_USER_HZ));
        Tms[1] = (LONG64)(Usage.SystemTime / (10000000ULL / TM_USER_HZ));
        Tms[2] = (Data != NULL) ? (LONG64)(Data->ChildUserTime / (10000000ULL / TM_USER_HZ)) : 0;
        Tms[3] = (Data != NULL) ? (LONG64)(Data->ChildSystemTime / (10000000ULL / TM_USER_HZ)) : 0;
        if (TmLinuxCopyToUser(UserTimes, Tms, sizeof(Tms), 1) != 0)
        {
            return -TM_EFAULT;
        }
    }
    return (LONG_PTR)(KeQueryInterruptTime() / (10000000ULL / TM_USER_HZ));
}

LONG_PTR
TmLinuxSysCloseRange(
    _In_ ULONG First,
    _In_ ULONG Last,
    _In_ ULONG Flags)
{
    ULONG Fd, Capacity;

    if (Flags & ~(TM_CLOSE_RANGE_UNSHARE | TM_CLOSE_RANGE_CLOEXEC))
    {
        return -TM_EINVAL;
    }
    if (First > Last)
    {
        return -TM_EINVAL;
    }
    if ((Flags & TM_CLOSE_RANGE_UNSHARE) && PsGetCurrentProcess()->ActiveThreads > 1)
    {
        TmMiscLogOnce(0, "close_range(CLOSE_RANGE_UNSHARE) with threads", Flags);
        return -TM_EINVAL;
    }
    Capacity = TmfsFdTableCapacity(((PTM_LINUX_PROCESS_DATA)PsGetCurrentProcess()->AbiProcessData)->FdTable);
    for (Fd = First; Fd < Capacity && Fd <= Last; Fd++)
    {
        if (TmfsGetFileFromFd(Fd) == NULL)
        {
            continue;
        }
        if (Flags & TM_CLOSE_RANGE_CLOEXEC)
        {
            TmfsSetFdFlags(Fd, 1);
        }
        else
        {
            TmfsFreeFd(Fd);
        }
    }
    return 0;
}

LONG_PTR
TmLinuxSysPreadvPwritev(
    _In_ LONG Fd,
    _In_ PVOID UserIov,
    _In_ LONG IovCount,
    _In_ LONG64 Offset,
    _In_ ULONG Flags,
    _In_ BOOLEAN Write,
    _In_ BOOLEAN Version2)
{
    ULONG64 (*Iov)[2];
    LONG_PTR Total = 0, Result;
    LONG i;

    if (Flags & ~(TM_RWF_HIPRI | TM_RWF_DSYNC | TM_RWF_SYNC))
    {
        TmMiscLogOnce(1, "preadv2/pwritev2 flags", Flags);
        return -TM_EOPNOTSUPP;
    }
    if (Version2 && Offset == -1)
    {
        return TmLinuxSysReadvWritev(Fd, UserIov, IovCount, Write);
    }
    if (Offset < 0)
    {
        return -TM_EINVAL;
    }
    if (Fd < 0 || TmfsGetFileFromFd((ULONG)Fd) == NULL)
    {
        return -TM_EBADF;
    }
    if (IovCount < 0 || IovCount > 1024)
    {
        return -TM_EINVAL;
    }
    if (IovCount == 0)
    {
        return 0;
    }
    Iov = ExAllocatePoolWithTag(PagedPool, (SIZE_T)IovCount * 16, 'vMmT');
    if (Iov == NULL)
    {
        return -TM_ENOMEM;
    }
    if (TmLinuxCopyFromUser(Iov, UserIov, (SIZE_T)IovCount * 16, 1) != 0)
    {
        ExFreePoolWithTag(Iov, 'vMmT');
        return -TM_EFAULT;
    }
    for (i = 0; i < IovCount; i++)
    {
        if ((LONG64)Iov[i][1] < 0)
        {
            ExFreePoolWithTag(Iov, 'vMmT');
            return -TM_EINVAL;
        }
    }
    for (i = 0; i < IovCount; i++)
    {
        if (Iov[i][1] == 0)
        {
            continue;
        }
        Result = TmLinuxSysPread(Fd, (PVOID)(ULONG_PTR)Iov[i][0], (SIZE_T)Iov[i][1], Offset + Total, Write);
        if (Result < 0)
        {
            if (Total == 0)
            {
                Total = Result;
            }
            break;
        }
        Total += Result;
        if ((ULONG64)Result < Iov[i][1])
        {
            break;
        }
    }
    ExFreePoolWithTag(Iov, 'vMmT');
    return Total;
}

LONG_PTR
TmLinuxSysFallocate(
    _In_ LONG Fd,
    _In_ ULONG Mode,
    _In_ LONG64 Offset,
    _In_ LONG64 Length)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    ULONG64 End;

    if (Offset < 0 || Length <= 0)
    {
        return -TM_EINVAL;
    }
    if (File == NULL)
    {
        return -TM_EBADF;
    }
    if ((File->Flags & 3) == 0)
    {
        return -TM_EBADF;
    }
    if (File->IsPipeReadEnd || File->IsPipeWriteEnd || File->SpecialType == TM_SPECIAL_UNIX)
    {
        return -TM_ESPIPE;
    }
    if (File->Inode == NULL || File->SpecialType != 0)
    {
        return -TM_ENODEV;
    }
    if (File->Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        return -TM_EISDIR;
    }
    if (File->Inode->FileType != TMFS_FILE_REGULAR)
    {
        return -TM_ENODEV;
    }
    if (Mode & ~TM_FALLOC_FL_KEEP_SIZE)
    {
        TmMiscLogOnce(2, "fallocate mode", Mode);
        return -TM_EOPNOTSUPP;
    }
    End = (ULONG64)Offset + (ULONG64)Length;
    if (End < (ULONG64)Offset || End > MAXULONG)
    {
        return -TM_EFBIG;
    }
    if ((Mode & TM_FALLOC_FL_KEEP_SIZE) || End <= File->Inode->Size)
    {
        return 0;
    }
    return TmLinuxSysFtruncate(Fd, (LONG64)End);
}

LONG_PTR
TmLinuxSysUtimes(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _In_opt_ PVOID UserTimes,
    _In_ BOOLEAN Utimbuf)
{
    LONG64 Values[4], Times[4];

    if (UserTimes == NULL)
    {
        return TmLinuxUtimensatTimes(Dfd, UserPath, NULL, 0);
    }
    if (TmLinuxCopyFromUser(Values, UserTimes, Utimbuf ? 16 : 32, 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Utimbuf)
    {
        Times[0] = Values[0];
        Times[1] = 0;
        Times[2] = Values[1];
        Times[3] = 0;
    }
    else
    {
        if (Values[1] < 0 || Values[1] >= 1000000 || Values[3] < 0 || Values[3] >= 1000000)
        {
            return -TM_EINVAL;
        }
        Times[0] = Values[0];
        Times[1] = Values[1] * 1000;
        Times[2] = Values[2];
        Times[3] = Values[3] * 1000;
    }
    return TmLinuxUtimensatTimes(Dfd, UserPath, Times, 0);
}

LONG_PTR
TmLinuxSysPause(VOID)
{
    for (;;)
    {
        if (TmLinuxSignalPendingForCurrent())
        {
            return -TM_EINTR;
        }
        TmLinuxEventSleep();
    }
}

LONG_PTR
TmLinuxSysPersonality(
    _In_ ULONG Persona)
{
    PTM_LINUX_PROCESS_DATA Data = TmMiscData();
    ULONG Old = (Data != NULL) ? Data->Personality : 0;

    if (Persona == 0xFFFFFFFF)
    {
        return (LONG_PTR)Old;
    }
    if (Persona != 0)
    {
        TmMiscLogOnce(3, "personality", Persona);
        return -TM_EINVAL;
    }
    if (Data != NULL)
    {
        Data->Personality = Persona;
    }
    return (LONG_PTR)Old;
}

static
BOOLEAN
TmMiscIdIsRoot(
    _In_ ULONG Id)
{
    return Id == 0 || Id == 0xFFFFFFFF;
}

LONG_PTR
TmLinuxSysSetIds(
    _In_ ULONG Number,
    _In_ ULONG A,
    _In_ ULONG B,
    _In_ ULONG C)
{
    BOOLEAN Ok;

    switch (Number)
    {
        case 105:
        case 106:
            Ok = (A == 0);
            break;
        case 113:
        case 114:
            Ok = TmMiscIdIsRoot(A) && TmMiscIdIsRoot(B);
            break;
        case 117:
        case 119:
            Ok = TmMiscIdIsRoot(A) && TmMiscIdIsRoot(B) && TmMiscIdIsRoot(C);
            break;
        case 122:
        case 123:
            return 0;
        default:
            return -TM_EINVAL;
    }
    if (!Ok)
    {
        TmMiscLogOnce(4 + (Number % 16), "set*id to an id other than 0 (users are not implemented)", A);
        return -TM_EPERM;
    }
    return 0;
}

LONG_PTR
TmLinuxSysGetgroups(
    _In_ LONG Size,
    _Out_opt_ PULONG UserList)
{
    PTM_LINUX_PROCESS_DATA Data = TmMiscData();
    ULONG Count = (Data != NULL) ? Data->GroupCount : 0;
    ULONG i, Zero = 0;

    if (Size < 0)
    {
        return -TM_EINVAL;
    }
    if (Size == 0)
    {
        return (LONG_PTR)Count;
    }
    if ((ULONG)Size < Count)
    {
        return -TM_EINVAL;
    }
    for (i = 0; i < Count; i++)
    {
        if (TmLinuxCopyToUser(UserList + i, &Zero, sizeof(Zero), 1) != 0)
        {
            return -TM_EFAULT;
        }
    }
    return (LONG_PTR)Count;
}

LONG_PTR
TmLinuxSysSetgroups(
    _In_ LONG Size,
    _In_opt_ PULONG UserList)
{
    PTM_LINUX_PROCESS_DATA Data = TmMiscData();
    ULONG i, Group;

    if (Size < 0 || Size > 65536)
    {
        return -TM_EINVAL;
    }
    for (i = 0; i < (ULONG)Size; i++)
    {
        if (TmLinuxCopyFromUser(&Group, UserList + i, sizeof(Group), 1) != 0)
        {
            return -TM_EFAULT;
        }
        if (Group != 0)
        {
            TmMiscLogOnce(20, "setgroups with a group other than 0", Group);
            return -TM_EPERM;
        }
    }
    if (Data != NULL)
    {
        Data->GroupCount = (ULONG)Size;
    }
    return 0;
}

static
LONG_PTR
TmMiscLookupProcess(
    _In_ LONG Pid,
    _Out_ PEPROCESS *Process)
{
    PEPROCESS Found;

    if (Pid < 0)
    {
        return -TM_EINVAL;
    }
    if (Pid == 0 || (HANDLE)(ULONG_PTR)Pid == PsGetCurrentProcessId())
    {
        Found = PsGetCurrentProcess();
        ObReferenceObject(Found);
    }
    else if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)Pid, &Found)))
    {
        return -TM_ESRCH;
    }
    if (Found->AbiPersonality != PsGetCurrentProcess()->AbiPersonality || Found->AbiProcessData == NULL)
    {
        ObDereferenceObject(Found);
        return -TM_ESRCH;
    }
    *Process = Found;
    return 0;
}

LONG_PTR
TmLinuxSysPriority(
    _In_ LONG Which,
    _In_ LONG Who,
    _In_ LONG Nice,
    _In_ BOOLEAN Set)
{
    PTM_LINUX_PROCESS_DATA Data;
    PEPROCESS Process;
    LONG_PTR Result;

    if (Which < 0 || Which > 2)
    {
        return -TM_EINVAL;
    }
    if (Which != TM_PRIO_PROCESS)
    {
        TmMiscLogOnce(21, "getpriority/setpriority for a process group or user", Which);
        return -TM_EINVAL;
    }
    Result = TmMiscLookupProcess(Who, &Process);
    if (Result != 0)
    {
        return Result;
    }
    Data = Process->AbiProcessData;
    if (Set)
    {
        Nice = max(-20, min(19, Nice));
        Data->Nice = Nice;
        KeSetPriorityAndQuantumProcess(&Process->Pcb, (KPRIORITY)(8 - (Nice * 7) / 20), 0);
        Result = 0;
    }
    else
    {
        Result = 20 - Data->Nice;
    }
    ObDereferenceObject(Process);
    return Result;
}

LONG_PTR
TmLinuxSysSched(
    _In_ ULONG Number,
    _In_ LONG Pid,
    _In_ LONG Policy,
    _In_opt_ PVOID UserArgument)
{
    PEPROCESS Process;
    LONG Priority = 0;
    LONG_PTR Result;

    switch (Number)
    {
        case 146:
        case 147:
            if (Pid == TM_SCHED_FIFO || Pid == TM_SCHED_RR)
            {
                return (Number == 146) ? 99 : 1;
            }
            if (Pid == TM_SCHED_OTHER || Pid == TM_SCHED_BATCH || Pid == TM_SCHED_IDLE ||
                Pid == TM_SCHED_DEADLINE)
            {
                return 0;
            }
            return -TM_EINVAL;
        default:
            break;
    }

    Result = TmMiscLookupProcess(Pid, &Process);
    if (Result != 0)
    {
        return Result;
    }
    ObDereferenceObject(Process);

    switch (Number)
    {
        case 145:
            return TM_SCHED_OTHER;

        case 143:
            if (UserArgument == NULL)
            {
                return -TM_EINVAL;
            }
            return TmLinuxCopyToUser(UserArgument, &Priority, sizeof(Priority), 1);

        case 142:
        case 144:
            if (UserArgument == NULL)
            {
                return -TM_EINVAL;
            }
            if (TmLinuxCopyFromUser(&Priority, UserArgument, sizeof(Priority), 1) != 0)
            {
                return -TM_EFAULT;
            }
            if (Number == 144 && (Policy & ~0x40000000) != TM_SCHED_OTHER)
            {
                TmMiscLogOnce(22, "sched_setscheduler policy other than SCHED_OTHER", Policy);
                return (Policy == TM_SCHED_FIFO || Policy == TM_SCHED_RR) ? -TM_EPERM : -TM_EINVAL;
            }
            return (Priority == 0) ? 0 : -TM_EINVAL;

        case 148:
        {
            LONG64 Interval[2] = { 0, (LONG64)KeMaximumIncrement * 2 * 100 };

            return TmLinuxCopyToUser(UserArgument, Interval, sizeof(Interval), 1);
        }

        default:
            return -TM_EINVAL;
    }
}

static
LONG_PTR
TmMiscSelect(
    _In_ LONG Nfds,
    _Inout_opt_ PVOID UserSets[3],
    _In_ LONG64 Timeout100ns,
    _Out_ PLONG64 Remaining100ns)
{
    UCHAR In[3][TM_SELECT_FDS / 8], Out[3][TM_SELECT_FDS / 8];
    ULONG Bytes, Fd, Set;
    ULONG64 Deadline = 0;
    LONG_PTR Count;

    *Remaining100ns = 0;
    if (Nfds < 0)
    {
        return -TM_EINVAL;
    }
    if (Nfds > TM_SELECT_FDS)
    {
        Nfds = TM_SELECT_FDS;
    }
    Bytes = (((ULONG)Nfds + 63) / 64) * 8;
    RtlZeroMemory(In, sizeof(In));
    for (Set = 0; Set < 3; Set++)
    {
        if (UserSets[Set] != NULL && Bytes != 0 &&
            TmLinuxCopyFromUser(In[Set], UserSets[Set], Bytes, 1) != 0)
        {
            return -TM_EFAULT;
        }
    }
    if (Timeout100ns > 0)
    {
        Deadline = KeQueryInterruptTime() + (ULONG64)Timeout100ns;
    }

    for (;;)
    {
        Count = 0;
        RtlZeroMemory(Out, sizeof(Out));
        for (Fd = 0; Fd < (ULONG)Nfds; Fd++)
        {
            UCHAR Bit = (UCHAR)(1 << (Fd % 8));
            PTMFS_FILE File;
            ULONG Events;

            if (!((In[0][Fd / 8] | In[1][Fd / 8] | In[2][Fd / 8]) & Bit))
            {
                continue;
            }
            File = TmfsGetFileFromFd(Fd);
            if (File == NULL)
            {
                return -TM_EBADF;
            }
            Events = TmLinuxFilePollEvents(File);
            if ((In[0][Fd / 8] & Bit) && (Events & (TM_POLLIN | TM_POLLHUP | TM_POLLERR)))
            {
                Out[0][Fd / 8] |= Bit;
                Count++;
            }
            if ((In[1][Fd / 8] & Bit) && (Events & (TM_POLLOUT | TM_POLLERR)))
            {
                Out[1][Fd / 8] |= Bit;
                Count++;
            }
            if ((In[2][Fd / 8] & Bit) && (Events & TM_POLLPRI))
            {
                Out[2][Fd / 8] |= Bit;
                Count++;
            }
        }
        if (Count != 0 || Timeout100ns == 0 || (Deadline != 0 && KeQueryInterruptTime() >= Deadline))
        {
            break;
        }
        if (TmLinuxSignalPendingForCurrent())
        {
            if (Deadline != 0)
            {
                ULONG64 Now = KeQueryInterruptTime();

                *Remaining100ns = (Now < Deadline) ? (LONG64)(Deadline - Now) : 0;
            }
            return -TM_EINTR;
        }
        TmLinuxEventSleep();
    }

    for (Set = 0; Set < 3; Set++)
    {
        if (UserSets[Set] != NULL && Bytes != 0 &&
            TmLinuxCopyToUser(UserSets[Set], Out[Set], Bytes, 1) != 0)
        {
            return -TM_EFAULT;
        }
    }
    if (Deadline != 0)
    {
        ULONG64 Now = KeQueryInterruptTime();

        *Remaining100ns = (Now < Deadline) ? (LONG64)(Deadline - Now) : 0;
    }
    return Count;
}

LONG_PTR
TmLinuxSysSelect(
    _In_ LONG Nfds,
    _Inout_opt_ PVOID UserRead,
    _Inout_opt_ PVOID UserWrite,
    _Inout_opt_ PVOID UserExcept,
    _Inout_opt_ PVOID UserTimeout,
    _In_ BOOLEAN Pselect,
    _In_opt_ PVOID UserSigmaskArg)
{
    PVOID Sets[3] = { UserRead, UserWrite, UserExcept };
    LONG64 Time[2], Timeout = -1, Remaining;
    LONG_PTR Result;

    if (UserTimeout != NULL)
    {
        if (TmLinuxCopyFromUser(Time, UserTimeout, sizeof(Time), 1) != 0)
        {
            return -TM_EFAULT;
        }
        if (Time[0] < 0 || Time[1] < 0 || (Pselect && Time[1] >= 1000000000))
        {
            return -TM_EINVAL;
        }
        Timeout = Time[0] * 10000000LL + (Pselect ? Time[1] / 100 : Time[1] * 10);
    }
    if (Pselect && UserSigmaskArg != NULL)
    {
        ULONG64 Arg[2];

        if (TmLinuxCopyFromUser(Arg, UserSigmaskArg, sizeof(Arg), 1) != 0)
        {
            return -TM_EFAULT;
        }
        if (Arg[0] != 0)
        {
            Result = TmLinuxSetTemporaryMask((PVOID)(ULONG_PTR)Arg[0], (SIZE_T)Arg[1]);
            if (Result != 0)
            {
                return Result;
            }
        }
    }

    Result = TmMiscSelect(Nfds, Sets, Timeout, &Remaining);
    if (UserTimeout != NULL && (Result >= 0 || Result == -TM_EINTR))
    {
        Time[0] = Remaining / 10000000LL;
        Time[1] = Pselect ? (Remaining % 10000000LL) * 100 : (Remaining % 10000000LL) / 10;
        if (TmLinuxCopyToUser(UserTimeout, Time, sizeof(Time), 1) != 0 && Result >= 0)
        {
            Result = -TM_EFAULT;
        }
    }
    return Result;
}
