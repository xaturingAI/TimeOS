/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_caps.c
 * PURPOSE:         Linux personality: capget/capset and mlock, mlock2,
 *                  munlock, mlockall, munlockall
 * PROGRAMMER:      TimeOS contributors
 *
 * Written from the capget(2), capabilities(7), mlock(2) manual pages and
 * the UAPI header linux/capability.h (values only, docs/THIRD_PARTY.md);
 * checked by tests/linux-abi/l28_caps_mlock.c on Linux 7.3 and TimeOS.
 *
 * Capabilities: a process that is not from a Linux parent starts as root
 * with all capabilities (0 to CAP_LAST_CAP = 40). capset may drop some;
 * uid changes and execve change them as capabilities(7) says
 * (tmabi_linux_creds.c). The set-id calls check CAP_SETUID and CAP_SETGID
 * (TmLinuxCapable); file permission checks come with step 2 of
 * docs/design/linux-users.md.
 *
 * mlock: the pages are locked in memory with NtLockVirtualMemory (the NT
 * memory manager keeps them resident). mlockall(MCL_FUTURE) locks every
 * later mapping too (TmLinuxMlockNewMapping, called by mmap).
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EPERM        1
#define TM_ESRCH        3
#define TM_ENOMEM       12
#define TM_EFAULT       14
#define TM_EINVAL       22

#define TM_CAP_V1       0x19980330
#define TM_CAP_V2       0x20071026
#define TM_CAP_V3       0x20080522
#define TM_CAP_LAST     40
#define TM_CAP_ALL      ((1ULL << (TM_CAP_LAST + 1)) - 1)

#define TM_MCL_CURRENT  1
#define TM_MCL_FUTURE   2
#define TM_MCL_ONFAULT  4
#define TM_MLOCK_ONFAULT 1

/* The sets of a process: [0] effective, [1] permitted, [2] inheritable */
VOID
TmLinuxCapsGet(
    _In_opt_ PTM_LINUX_PROCESS_DATA Data,
    _Out_writes_(3) PULONG64 Sets)
{
    if (Data != NULL && Data->CapsSet)
    {
        Sets[0] = Data->Caps[0];
        Sets[1] = Data->Caps[1];
        Sets[2] = Data->Caps[2];
        return;
    }
    Sets[0] = Sets[1] = TM_CAP_ALL;
    Sets[2] = 0;
}

VOID
TmLinuxCapsPut(
    _Inout_ PTM_LINUX_PROCESS_DATA Data,
    _In_reads_(3) const ULONG64 *Sets)
{
    Data->Caps[0] = Sets[0];
    Data->Caps[1] = Sets[1];
    Data->Caps[2] = Sets[2];
    Data->CapsSet = TRUE;
}

/* Has the current process Capability in its effective set? */
BOOLEAN
TmLinuxCapable(
    _In_ ULONG Capability)
{
    ULONG64 Sets[3];

    TmLinuxCapsGet(PsGetCurrentProcess()->AbiProcessData, Sets);
    return (Capability <= TM_LINUX_CAP_LAST) && ((Sets[0] >> Capability) & 1) != 0;
}

/* The header's version: data words for it, or -EINVAL with the preferred
 * version written back, as Linux does */
static
LONG_PTR
TmCapsHeader(
    _In_ PVOID UserHeader,
    _Out_ PULONG Words,
    _Out_ PLONG Pid)
{
    ULONG Header[2];

    if (TmLinuxCopyFromUser(Header, UserHeader, sizeof(Header), 4) != 0)
    {
        return -TM_EFAULT;
    }
    *Pid = (LONG)Header[1];
    switch (Header[0])
    {
        case TM_CAP_V1:
            *Words = 1;
            return 0;
        case TM_CAP_V2:
        case TM_CAP_V3:
            *Words = 2;
            return 0;
        default:
            Header[0] = TM_CAP_V3;
            if (TmLinuxCopyToUser(UserHeader, &Header[0], sizeof(ULONG), 4) != 0)
            {
                return -TM_EFAULT;
            }
            return -TM_EINVAL;
    }
}

LONG_PTR
TmLinuxSysCapget(
    _In_ PVOID UserHeader,
    _In_opt_ PVOID UserData)
{
    ULONG Words, Data[6], i;
    LONG Pid;
    ULONG64 Sets[3];
    PEPROCESS Process = NULL;
    LONG_PTR Result = TmCapsHeader(UserHeader, &Words, &Pid);

    if (Result != 0)
    {
        return Result;
    }
    if (UserData == NULL)
    {
        return 0;   /* a version probe */
    }
    if (Pid < 0)
    {
        return -TM_EINVAL;
    }
    if (Pid != 0 && (HANDLE)(LONG_PTR)Pid != PsGetCurrentProcessId())
    {
        if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(LONG_PTR)Pid, &Process)) ||
            Process->AbiPersonality != PsGetCurrentProcess()->AbiPersonality)
        {
            if (Process != NULL) ObDereferenceObject(Process);
            return -TM_ESRCH;
        }
        TmLinuxSignalLockProcessData();
        TmLinuxCapsGet(Process->AbiProcessData, Sets);
        TmLinuxSignalUnlockProcessData();
        ObDereferenceObject(Process);
    }
    else
    {
        TmLinuxCapsGet(PsGetCurrentProcess()->AbiProcessData, Sets);
    }
    /* struct __user_cap_data_struct { effective, permitted, inheritable } x Words */
    for (i = 0; i < Words; i++)
    {
        Data[i * 3 + 0] = (ULONG)(Sets[0] >> (32 * i));
        Data[i * 3 + 1] = (ULONG)(Sets[1] >> (32 * i));
        Data[i * 3 + 2] = (ULONG)(Sets[2] >> (32 * i));
    }
    return TmLinuxCopyToUser(UserData, Data, Words * 3 * sizeof(ULONG), 4);
}

LONG_PTR
TmLinuxSysCapset(
    _In_ PVOID UserHeader,
    _In_ PVOID UserData)
{
    PTM_LINUX_PROCESS_DATA Self = PsGetCurrentProcess()->AbiProcessData;
    ULONG Words, Data[6], i;
    ULONG64 Old[3], New[3] = { 0, 0, 0 };
    LONG Pid;
    LONG_PTR Result = TmCapsHeader(UserHeader, &Words, &Pid);

    if (Result != 0)
    {
        return Result;
    }
    if (Pid != 0 && (HANDLE)(LONG_PTR)Pid != PsGetCurrentProcessId())
    {
        return -TM_EPERM;   /* only one's own sets */
    }
    if (TmLinuxCopyFromUser(Data, UserData, Words * 3 * sizeof(ULONG), 4) != 0)
    {
        return -TM_EFAULT;
    }
    for (i = 0; i < Words; i++)
    {
        New[0] |= (ULONG64)Data[i * 3 + 0] << (32 * i);
        New[1] |= (ULONG64)Data[i * 3 + 1] << (32 * i);
        New[2] |= (ULONG64)Data[i * 3 + 2] << (32 * i);
    }
    TmLinuxCapsGet(Self, Old);
    /* Permitted can only shrink; effective within the new permitted;
     * inheritable within old inheritable | permitted (capset(2), with
     * CAP_SETPCAP held: within the bounding set, which is everything) */
    if ((New[1] & ~Old[1]) || (New[0] & ~New[1]) || (New[2] & ~(Old[2] | Old[1] | TM_CAP_ALL)) ||
        ((New[0] | New[1] | New[2]) & ~TM_CAP_ALL))
    {
        return -TM_EPERM;
    }
    if (Self == NULL)
    {
        return -TM_EINVAL;
    }
    Self->Caps[0] = New[0];
    Self->Caps[1] = New[1];
    Self->Caps[2] = New[2];
    Self->CapsSet = TRUE;
    return 0;
}

/* ------------------------------------------------------------- mlock */

static
LONG_PTR
TmMlockErrno(
    _In_ NTSTATUS Status)
{
    switch (Status)
    {
        case STATUS_SUCCESS:
        case STATUS_NOT_LOCKED:             /* munlock of pages not locked: fine */
        case STATUS_WAS_LOCKED:
            return 0;
        case STATUS_WORKING_SET_QUOTA:
        case STATUS_NO_MEMORY:
        case STATUS_INSUFFICIENT_RESOURCES:
            return -11;                     /* EAGAIN: could not be locked */
        default:
            return -TM_ENOMEM;              /* not mapped */
    }
}

static
LONG_PTR
TmMlockRange(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length,
    _In_ BOOLEAN Lock)
{
    ULONG_PTR Start = Address & ~(ULONG_PTR)(PAGE_SIZE - 1);
    PVOID Base;
    SIZE_T Size;
    NTSTATUS Status;

    if (Length == 0)
    {
        return 0;
    }
    if (Address + Length < Address)
    {
        return -TM_EINVAL;
    }
    Base = (PVOID)Start;
    Size = ((Address + Length + PAGE_SIZE - 1) & ~(ULONG_PTR)(PAGE_SIZE - 1)) - Start;
    if (Lock)
    {
        /* Locked pages count against the working set minimum: make room */
        QUOTA_LIMITS Quota;
        ULONG Returned;

        if (NT_SUCCESS(ZwQueryInformationProcess(NtCurrentProcess(), ProcessQuotaLimits, &Quota, sizeof(Quota),
                                                 &Returned)))
        {
            Quota.MinimumWorkingSetSize += Size;
            Quota.MaximumWorkingSetSize = max(Quota.MaximumWorkingSetSize, Quota.MinimumWorkingSetSize + Size);
            ZwSetInformationProcess(NtCurrentProcess(), ProcessQuotaLimits, &Quota, sizeof(Quota));
        }
        Status = ZwLockVirtualMemory(NtCurrentProcess(), &Base, &Size, MAP_PROCESS);
    }
    else
    {
        Status = ZwUnlockVirtualMemory(NtCurrentProcess(), &Base, &Size, MAP_PROCESS);
    }
    return TmMlockErrno(Status);
}

/* mlock(addr, len) and mlock2(addr, len, flags) */
LONG_PTR
TmLinuxSysMlock(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length,
    _In_ ULONG Flags)
{
    /* MLOCK_ONFAULT locks pages as they are touched; here they are locked
     * at once, which keeps the same promise (they stay resident) */
    if (Flags & ~(ULONG)TM_MLOCK_ONFAULT)
    {
        return -TM_EINVAL;
    }
    return TmMlockRange(Address, Length, TRUE);
}

LONG_PTR
TmLinuxSysMunlock(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length)
{
    return TmMlockRange(Address, Length, FALSE);
}

/* Every committed region of the address space */
static
LONG_PTR
TmMlockAll(
    _In_ BOOLEAN Lock)
{
    MEMORY_BASIC_INFORMATION Info;
    ULONG_PTR Address = 0;
    SIZE_T Returned;
    LONG_PTR Result = 0;

    while (NT_SUCCESS(ZwQueryVirtualMemory(NtCurrentProcess(), (PVOID)Address, MemoryBasicInformation, &Info,
                                           sizeof(Info), &Returned)))
    {
        if (Info.State == MEM_COMMIT && !(Info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && Info.Protect != 0)
        {
            LONG_PTR One = TmMlockRange((ULONG_PTR)Info.BaseAddress, Info.RegionSize, Lock);

            if (One != 0 && Result == 0)
            {
                Result = One;
            }
        }
        if ((ULONG_PTR)Info.BaseAddress + Info.RegionSize <= Address)
        {
            break;
        }
        Address = (ULONG_PTR)Info.BaseAddress + Info.RegionSize;
    }
    return Lock ? Result : 0;
}

LONG_PTR
TmLinuxSysMlockall(
    _In_ ULONG Flags)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;

    if (Flags == 0 || (Flags & ~(ULONG)(TM_MCL_CURRENT | TM_MCL_FUTURE | TM_MCL_ONFAULT)) ||
        Flags == TM_MCL_ONFAULT)
    {
        return -TM_EINVAL;
    }
    if (Data != NULL)
    {
        Data->MlockFuture = (Flags & TM_MCL_FUTURE) != 0;
    }
    return (Flags & TM_MCL_CURRENT) ? TmMlockAll(TRUE) : 0;
}

LONG_PTR
TmLinuxSysMunlockall(VOID)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;

    if (Data != NULL)
    {
        Data->MlockFuture = FALSE;
    }
    return TmMlockAll(FALSE);
}

/* mmap made a mapping: mlockall(MCL_FUTURE) wants it locked */
VOID
TmLinuxMlockNewMapping(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;

    if (Data != NULL && Data->MlockFuture)
    {
        TmMlockRange(Address, Length, TRUE);
    }
}

/* ---------------------------------------------- sendmmsg / recvmmsg */

/* struct mmsghdr: struct msghdr (56 bytes), unsigned int msg_len, padding */
#define TM_MMSGHDR_SIZE     64
#define TM_MMSG_LEN_OFFSET  56
#define TM_UIO_MAXIOV       1024
#define TM_MSG_DONTWAIT     0x40
#define TM_MSG_WAITFORONE   0x10000

/*
 * sendmmsg(2) and recvmmsg(2): sendmsg / recvmsg for each entry, msg_len
 * filled in. They stop at the first error, which is returned only if no
 * message went through (as Linux does). recvmmsg: MSG_WAITFORONE makes the
 * entries after the first non-blocking; the timeout is checked after each
 * message, as on Linux.
 */
LONG_PTR
TmLinuxSysMmsg(
    _In_ LONG Fd,
    _In_ PVOID UserVector,
    _In_ ULONG Count,
    _In_ ULONG Flags,
    _In_opt_ PVOID UserTimeout,
    _In_ BOOLEAN Receive)
{
    ULONG64 Deadline = 0;
    ULONG i;

    if (Count > TM_UIO_MAXIOV)
    {
        Count = TM_UIO_MAXIOV;
    }
    if (Receive && UserTimeout != NULL)
    {
        LONG64 Ts[2];

        if (TmLinuxCopyFromUser(Ts, UserTimeout, sizeof(Ts), 8) != 0)
        {
            return -TM_EFAULT;
        }
        if (Ts[0] < 0 || Ts[1] < 0 || Ts[1] >= 1000000000)
        {
            return -TM_EINVAL;
        }
        Deadline = KeQueryInterruptTime() + (ULONG64)Ts[0] * 10000000ULL + (ULONG64)Ts[1] / 100;
    }
    for (i = 0; i < Count; i++)
    {
        PUCHAR Entry = (PUCHAR)UserVector + (SIZE_T)i * TM_MMSGHDR_SIZE;
        ULONG Length;
        LONG_PTR Result = Receive ? TmLinuxSysRecvmsg(Fd, Entry, Flags & ~(ULONG)TM_MSG_WAITFORONE)
                                  : TmLinuxSysSendmsg(Fd, Entry, Flags);

        if (Result < 0)
        {
            return (i == 0) ? Result : (LONG_PTR)i;
        }
        Length = (ULONG)Result;
        if (TmLinuxCopyToUser(Entry + TM_MMSG_LEN_OFFSET, &Length, sizeof(Length), 4) != 0)
        {
            return (i == 0) ? -TM_EFAULT : (LONG_PTR)i;
        }
        if (Receive)
        {
            if (Flags & TM_MSG_WAITFORONE)
            {
                Flags |= TM_MSG_DONTWAIT;
            }
            if (Deadline != 0 && KeQueryInterruptTime() >= Deadline)
            {
                return (LONG_PTR)(i + 1);
            }
        }
    }
    return (LONG_PTR)Count;
}
