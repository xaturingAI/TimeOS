/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_lock.c
 * PURPOSE:         Linux file locks: flock, fcntl POSIX record locks and open
 *                  file description (OFD) locks. Written from flock(2),
 *                  fcntl(2) and UAPI linux/fcntl.h, asm-generic/fcntl.h
 *                  (values and struct flock layout). Design:
 *                  docs/design/linux-fs-breadth.md section 2.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EAGAIN       11
#define TM_EBADF        9
#define TM_EFAULT       14
#define TM_EINVAL       22
#define TM_EDEADLK      35
#define TM_ENOLCK       37

#define TM_F_RDLCK      0
#define TM_F_WRLCK      1
#define TM_F_UNLCK      2

#define TM_F_GETLK      5
#define TM_F_SETLK      6
#define TM_F_SETLKW     7
#define TM_F_OFD_GETLK  36
#define TM_F_OFD_SETLK  37
#define TM_F_OFD_SETLKW 38

#define TM_LOCK_SH      1
#define TM_LOCK_EX      2
#define TM_LOCK_NB      4
#define TM_LOCK_UN      8

#define TM_OFFSET_MAX   0x7FFFFFFFFFFFFFFFULL
#define TM_LOCK_TAG     'kLmT'
#define TM_DEADLOCK_STEPS 10

typedef enum _TM_LOCK_KIND
{
    TmLockFlock = 1,
    TmLockPosix = 2,
    TmLockOfd = 3
} TM_LOCK_KIND;

typedef struct _TM_LOCK
{
    LIST_ENTRY Link;
    PTMFS_INODE Inode;
    TM_LOCK_KIND Kind;
    ULONG Type;
    PVOID Owner;
    LONG Pid;
    ULONG64 Start;
    ULONG64 End;
} TM_LOCK, *PTM_LOCK;

typedef struct _TM_LOCK_WAITER
{
    LIST_ENTRY Link;
    KEVENT Event;
    PTMFS_INODE Inode;
    PVOID Owner;
    PVOID BlockedBy;
} TM_LOCK_WAITER, *PTM_LOCK_WAITER;

static FAST_MUTEX TmLockMutex;
static LONG TmLockReady;
static LIST_ENTRY TmLocks;
static LIST_ENTRY TmLockWaiters;
static LONG TmLockCount;

static VOID NTAPI TmLockFdRelease(_In_ PVOID Table, _In_ PTMFS_FILE File);
static VOID NTAPI TmLockFileFinal(_In_ PTMFS_FILE File);

static
VOID
TmLockAcquire(VOID)
{
    if (TmLockReady != 2)
    {
        if (InterlockedCompareExchange(&TmLockReady, 1, 0) == 0)
        {
            ExInitializeFastMutex(&TmLockMutex);
            InitializeListHead(&TmLocks);
            InitializeListHead(&TmLockWaiters);
            TmfsFdReleaseHook = TmLockFdRelease;
            TmfsFileFinalHook = TmLockFileFinal;
            InterlockedExchange(&TmLockReady, 2);
        }
        while (TmLockReady != 2)
        {
            YieldProcessor();
        }
    }
    ExAcquireFastMutex(&TmLockMutex);
}

static
VOID
TmLockWakeInode(
    _In_ PTMFS_INODE Inode)
{
    PLIST_ENTRY Entry;

    for (Entry = TmLockWaiters.Flink; Entry != &TmLockWaiters; Entry = Entry->Flink)
    {
        PTM_LOCK_WAITER Waiter = CONTAINING_RECORD(Entry, TM_LOCK_WAITER, Link);

        if (Waiter->Inode == Inode)
        {
            KeSetEvent(&Waiter->Event, IO_NO_INCREMENT, FALSE);
        }
    }
}

static
VOID
TmLockFree(
    _In_ PTM_LOCK Lock)
{
    RemoveEntryList(&Lock->Link);
    InterlockedDecrement(&TmLockCount);
    ExFreePoolWithTag(Lock, TM_LOCK_TAG);
}

static
BOOLEAN
TmLockSameFamily(
    _In_ TM_LOCK_KIND A,
    _In_ TM_LOCK_KIND B)
{
    return (BOOLEAN)((A == TmLockFlock) == (B == TmLockFlock));
}

static
PTM_LOCK
TmLockConflict(
    _In_ PTMFS_INODE Inode,
    _In_ TM_LOCK_KIND Kind,
    _In_ PVOID Owner,
    _In_ ULONG Type,
    _In_ ULONG64 Start,
    _In_ ULONG64 End)
{
    PLIST_ENTRY Entry;

    for (Entry = TmLocks.Flink; Entry != &TmLocks; Entry = Entry->Flink)
    {
        PTM_LOCK Lock = CONTAINING_RECORD(Entry, TM_LOCK, Link);

        if (Lock->Inode != Inode || !TmLockSameFamily(Lock->Kind, Kind) || Lock->Owner == Owner)
        {
            continue;
        }
        if (Lock->End < Start || Lock->Start > End)
        {
            continue;
        }
        if (Lock->Type == TM_F_WRLCK || Type == TM_F_WRLCK)
        {
            return Lock;
        }
    }
    return NULL;
}

static
BOOLEAN
TmLockWouldDeadlock(
    _In_ PVOID Owner,
    _In_ PVOID BlockedBy)
{
    ULONG Step;

    for (Step = 0; Step < TM_DEADLOCK_STEPS && BlockedBy != NULL; Step++)
    {
        PLIST_ENTRY Entry;
        PVOID Next = NULL;

        if (BlockedBy == Owner)
        {
            return TRUE;
        }
        for (Entry = TmLockWaiters.Flink; Entry != &TmLockWaiters; Entry = Entry->Flink)
        {
            PTM_LOCK_WAITER Waiter = CONTAINING_RECORD(Entry, TM_LOCK_WAITER, Link);

            if (Waiter->Owner == BlockedBy && Waiter->BlockedBy != NULL)
            {
                Next = Waiter->BlockedBy;
                break;
            }
        }
        BlockedBy = Next;
    }
    return FALSE;
}

static
PTM_LOCK
TmLockNew(
    _In_ PTMFS_INODE Inode,
    _In_ TM_LOCK_KIND Kind,
    _In_ PVOID Owner,
    _In_ LONG Pid)
{
    PTM_LOCK Lock = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_LOCK), TM_LOCK_TAG);

    if (Lock != NULL)
    {
        RtlZeroMemory(Lock, sizeof(*Lock));
        Lock->Inode = Inode;
        Lock->Kind = Kind;
        Lock->Owner = Owner;
        Lock->Pid = Pid;
    }
    return Lock;
}

static
VOID
TmLockInsert(
    _In_ PTM_LOCK Lock,
    _In_ ULONG Type,
    _In_ ULONG64 Start,
    _In_ ULONG64 End)
{
    Lock->Type = Type;
    Lock->Start = Start;
    Lock->End = End;
    InsertTailList(&TmLocks, &Lock->Link);
    InterlockedIncrement(&TmLockCount);
}

static
VOID
TmLockSetRange(
    _In_ PTMFS_INODE Inode,
    _In_ TM_LOCK_KIND Kind,
    _In_ PVOID Owner,
    _In_ ULONG Type,
    _In_ ULONG64 Start,
    _In_ ULONG64 End,
    _Inout_ PTM_LOCK *Spare)
{
    PLIST_ENTRY Entry, Next;
    PTM_LOCK New = NULL;

    for (Entry = TmLocks.Flink; Entry != &TmLocks; Entry = Next)
    {
        PTM_LOCK Lock = CONTAINING_RECORD(Entry, TM_LOCK, Link);

        Next = Entry->Flink;
        if (Lock->Inode != Inode || Lock->Owner != Owner || Lock->Kind != Kind ||
            Lock->End < Start || Lock->Start > End)
        {
            continue;
        }
        if (Lock->Start < Start && Lock->End > End)
        {
            PTM_LOCK Tail = *Spare;

            *Spare = NULL;
            TmLockInsert(Tail, Lock->Type, End + 1, Lock->End);
            Lock->End = Start - 1;
        }
        else if (Lock->Start < Start)
        {
            Lock->End = Start - 1;
        }
        else if (Lock->End > End)
        {
            Lock->Start = End + 1;
        }
        else
        {
            TmLockFree(Lock);
        }
    }
    if (Type == TM_F_UNLCK)
    {
        return;
    }

    for (Entry = TmLocks.Flink; Entry != &TmLocks; Entry = Next)
    {
        PTM_LOCK Lock = CONTAINING_RECORD(Entry, TM_LOCK, Link);

        Next = Entry->Flink;
        if (Lock->Inode != Inode || Lock->Owner != Owner || Lock->Kind != Kind || Lock->Type != Type)
        {
            continue;
        }
        if ((Start != 0 && Lock->End == Start - 1) || (End != TM_OFFSET_MAX && Lock->Start == End + 1))
        {
            if (Lock->Start < Start)
            {
                Start = Lock->Start;
            }
            if (Lock->End > End)
            {
                End = Lock->End;
            }
            if (New == NULL)
            {
                New = Lock;
                RemoveEntryList(&Lock->Link);
                InterlockedDecrement(&TmLockCount);
            }
            else
            {
                TmLockFree(Lock);
            }
        }
    }
    if (New == NULL)
    {
        New = Spare[1];
        Spare[1] = NULL;
    }
    TmLockInsert(New, Type, Start, End);
}

static
LONG_PTR
TmLockWait(
    _In_ PTMFS_INODE Inode,
    _In_ PVOID Owner,
    _In_opt_ PVOID BlockedBy)
{
    PTM_LOCK_WAITER Waiter = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_LOCK_WAITER), TM_LOCK_TAG);
    NTSTATUS Status;

    if (Waiter == NULL)
    {
        return -TM_ENOLCK;
    }
    KeInitializeEvent(&Waiter->Event, NotificationEvent, FALSE);
    Waiter->Inode = Inode;
    Waiter->Owner = Owner;
    Waiter->BlockedBy = BlockedBy;
    InsertTailList(&TmLockWaiters, &Waiter->Link);
    ExReleaseFastMutex(&TmLockMutex);

    Status = KeWaitForSingleObject(&Waiter->Event, UserRequest, UserMode, TRUE, NULL);

    ExAcquireFastMutex(&TmLockMutex);
    RemoveEntryList(&Waiter->Link);
    ExFreePoolWithTag(Waiter, TM_LOCK_TAG);
    return (Status == STATUS_SUCCESS) ? 0 : -TM_ERESTARTSYS;
}

static
LONG_PTR
TmLockSet(
    _In_ PTMFS_INODE Inode,
    _In_ TM_LOCK_KIND Kind,
    _In_ PVOID Owner,
    _In_ LONG Pid,
    _In_ ULONG Type,
    _In_ ULONG64 Start,
    _In_ ULONG64 End,
    _In_ BOOLEAN Wait)
{
    PTM_LOCK Spare[2] = { NULL, NULL };
    LONG_PTR Result = 0;

    Spare[0] = TmLockNew(Inode, Kind, Owner, Pid);
    Spare[1] = TmLockNew(Inode, Kind, Owner, Pid);
    if (Spare[0] == NULL || Spare[1] == NULL)
    {
        if (Spare[0] != NULL) ExFreePoolWithTag(Spare[0], TM_LOCK_TAG);
        if (Spare[1] != NULL) ExFreePoolWithTag(Spare[1], TM_LOCK_TAG);
        return -TM_ENOLCK;
    }

    TmLockAcquire();
    if (Type == TM_F_UNLCK)
    {
        TmLockSetRange(Inode, Kind, Owner, Type, Start, End, Spare);
        TmLockWakeInode(Inode);
    }
    else
    {
        if (Kind == TmLockFlock)
        {
            TmLockSetRange(Inode, Kind, Owner, TM_F_UNLCK, 0, TM_OFFSET_MAX, Spare);
            TmLockWakeInode(Inode);
        }
        for (;;)
        {
            PTM_LOCK Blocker = TmLockConflict(Inode, Kind, Owner, Type, Start, End);

            if (Blocker == NULL)
            {
                TmLockSetRange(Inode, Kind, Owner, Type, Start, End, Spare);
                TmLockWakeInode(Inode);
                break;
            }
            if (!Wait)
            {
                Result = -TM_EAGAIN;
                break;
            }
            if (Kind == TmLockPosix && Blocker->Kind == TmLockPosix &&
                TmLockWouldDeadlock(Owner, Blocker->Owner))
            {
                Result = -TM_EDEADLK;
                break;
            }
            Result = TmLockWait(Inode, Owner, (Kind == TmLockPosix && Blocker->Kind == TmLockPosix) ? Blocker->Owner : NULL);
            if (Result != 0)
            {
                break;
            }
        }
    }
    ExReleaseFastMutex(&TmLockMutex);
    if (Spare[0] != NULL) ExFreePoolWithTag(Spare[0], TM_LOCK_TAG);
    if (Spare[1] != NULL) ExFreePoolWithTag(Spare[1], TM_LOCK_TAG);
    return Result;
}

static
VOID
TmLockDropOwned(
    _In_opt_ PTMFS_INODE Inode,
    _In_ PVOID Owner,
    _In_ BOOLEAN PosixOnly)
{
    PLIST_ENTRY Entry, Next;

    TmLockAcquire();
    for (Entry = TmLocks.Flink; Entry != &TmLocks; Entry = Next)
    {
        PTM_LOCK Lock = CONTAINING_RECORD(Entry, TM_LOCK, Link);

        Next = Entry->Flink;
        if (Lock->Owner != Owner || (Inode != NULL && Lock->Inode != Inode) ||
            (PosixOnly != (Lock->Kind == TmLockPosix)))
        {
            continue;
        }
        TmLockWakeInode(Lock->Inode);
        TmLockFree(Lock);
    }
    ExReleaseFastMutex(&TmLockMutex);
}

static
VOID
NTAPI
TmLockFdRelease(
    _In_ PVOID Table,
    _In_ PTMFS_FILE File)
{
    if (TmLockCount != 0 && File->Inode != NULL)
    {
        TmLockDropOwned(File->Inode, Table, TRUE);
    }
}

static
VOID
NTAPI
TmLockFileFinal(
    _In_ PTMFS_FILE File)
{
    if (TmLockCount != 0)
    {
        TmLockDropOwned(NULL, File, FALSE);
    }
}

LONG_PTR
TmLinuxSysFlock(
    _In_ LONG Fd,
    _In_ ULONG Operation)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    ULONG Op = Operation & ~(ULONG)TM_LOCK_NB;

    if (File == NULL)
    {
        return -TM_EBADF;
    }
    if (Op != TM_LOCK_SH && Op != TM_LOCK_EX && Op != TM_LOCK_UN)
    {
        return -TM_EINVAL;
    }
    if (File->Inode == NULL)
    {
        return -TM_EINVAL;
    }
    return TmLockSet(File->Inode, TmLockFlock, File, -1,
                     (Op == TM_LOCK_UN) ? TM_F_UNLCK : (Op == TM_LOCK_EX) ? TM_F_WRLCK : TM_F_RDLCK,
                     0, TM_OFFSET_MAX, (BOOLEAN)!(Operation & TM_LOCK_NB));
}

LONG_PTR
TmLinuxSysFcntlLock(
    _In_ PTMFS_FILE File,
    _In_ ULONG Cmd,
    _In_ PVOID UserFlock)
{
    UCHAR Raw[32];
    SHORT Type, Whence;
    LONG64 Start, Length, Base;
    LONG Pid;
    ULONG64 First, Last;
    BOOLEAN Ofd = (BOOLEAN)(Cmd >= TM_F_OFD_GETLK);
    PVOID Owner;

    if (File->Inode == NULL)
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(Raw, UserFlock, sizeof(Raw), 8) != 0)
    {
        return -TM_EFAULT;
    }
    Type = *(PSHORT)(Raw + 0);
    Whence = *(PSHORT)(Raw + 2);
    Start = *(PLONG64)(Raw + 8);
    Length = *(PLONG64)(Raw + 16);
    Pid = *(PLONG)(Raw + 24);

    if (Type != TM_F_RDLCK && Type != TM_F_WRLCK && Type != TM_F_UNLCK)
    {
        return -TM_EINVAL;
    }
    if (Ofd && Pid != 0)
    {
        return -TM_EINVAL;
    }
    switch (Whence)
    {
        case 0: Base = 0; break;
        case 1: Base = (LONG64)File->Offset; break;
        case 2: Base = (LONG64)File->Inode->Size; break;
        default: return -TM_EINVAL;
    }
    if ((Start > 0 && Base > (LONG64)TM_OFFSET_MAX - Start))
    {
        return -75;
    }
    Start += Base;
    if (Start < 0)
    {
        return -TM_EINVAL;
    }
    if (Length > 0)
    {
        if (Length - 1 > (LONG64)TM_OFFSET_MAX - Start)
        {
            return -75;
        }
        First = (ULONG64)Start;
        Last = (ULONG64)(Start + Length - 1);
    }
    else if (Length < 0)
    {
        if (Start + Length < 0)
        {
            return -TM_EINVAL;
        }
        First = (ULONG64)(Start + Length);
        Last = (ULONG64)(Start - 1);
        Start += Length;
    }
    else
    {
        First = (ULONG64)Start;
        Last = TM_OFFSET_MAX;
    }
    if (Start < 0)
    {
        return -TM_EINVAL;
    }

    Owner = Ofd ? (PVOID)File : (PVOID)((PTM_LINUX_PROCESS_DATA)PsGetCurrentProcess()->AbiProcessData)->FdTable;

    if (Cmd == TM_F_GETLK || Cmd == TM_F_OFD_GETLK)
    {
        PTM_LOCK Blocker;

        if (Type == TM_F_UNLCK)
        {
            return -TM_EINVAL;
        }
        TmLockAcquire();
        Blocker = TmLockConflict(File->Inode, Ofd ? TmLockOfd : TmLockPosix, Owner, (ULONG)Type, First, Last);
        if (Blocker == NULL)
        {
            *(PSHORT)(Raw + 0) = TM_F_UNLCK;
        }
        else
        {
            *(PSHORT)(Raw + 0) = (SHORT)Blocker->Type;
            *(PSHORT)(Raw + 2) = 0;
            *(PLONG64)(Raw + 8) = (LONG64)Blocker->Start;
            *(PLONG64)(Raw + 16) = (Blocker->End == TM_OFFSET_MAX) ? 0 : (LONG64)(Blocker->End - Blocker->Start + 1);
            *(PLONG)(Raw + 24) = Blocker->Pid;
        }
        ExReleaseFastMutex(&TmLockMutex);
        return (TmLinuxCopyToUser(UserFlock, Raw, sizeof(Raw), 8) != 0) ? -TM_EFAULT : 0;
    }

    if ((Type == TM_F_RDLCK && (File->Flags & 3) == 1) || (Type == TM_F_WRLCK && (File->Flags & 3) == 0))
    {
        return -TM_EBADF;
    }
    return TmLockSet(File->Inode, Ofd ? TmLockOfd : TmLockPosix, Owner,
                     Ofd ? -1 : (LONG)(ULONG_PTR)PsGetCurrentProcessId(), (ULONG)Type, First, Last,
                     (BOOLEAN)(Cmd == TM_F_SETLKW || Cmd == TM_F_OFD_SETLKW));
}
