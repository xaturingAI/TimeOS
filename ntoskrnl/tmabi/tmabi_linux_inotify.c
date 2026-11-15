/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_inotify.c
 * PURPOSE:         Linux inotify: inotify_init1, inotify_add_watch,
 *                  inotify_rm_watch, and the events TMFS changes report.
 *                  Written from inotify(7) and the inotify_* man pages;
 *                  checked against Linux by tests/linux-abi/l15_gaps.c.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EBADF        9
#define TM_EAGAIN       11
#define TM_ENOMEM       12
#define TM_EFAULT       14
#define TM_EEXIST       17
#define TM_ENOTDIR      20
#define TM_EINVAL       22
#define TM_EINTR        4
#define TM_ENOSPC       28

#define TM_O_NONBLOCK           04000
#define TM_O_CLOEXEC            02000000
#define TM_AT_FDCWD             (-100)
#define TM_AT_SYMLINK_NOFOLLOW  0x100

#define TM_IN_ALL_EVENTS    0x00000FFF
#define TM_IN_CHILD_EVENTS  (TM_IN_ACCESS | TM_IN_MODIFY | TM_IN_ATTRIB | TM_IN_CLOSE_WRITE | \
                             TM_IN_CLOSE_NOWRITE | TM_IN_OPEN)
#define TM_IN_UNMOUNT       0x00002000
#define TM_IN_Q_OVERFLOW    0x00004000
#define TM_IN_IGNORED       0x00008000
#define TM_IN_ONLYDIR       0x01000000
#define TM_IN_DONT_FOLLOW   0x02000000
#define TM_IN_EXCL_UNLINK   0x04000000
#define TM_IN_MASK_CREATE   0x10000000
#define TM_IN_MASK_ADD      0x20000000
#define TM_IN_ONESHOT       0x80000000
#define TM_IN_ALL_BITS      (TM_IN_ALL_EVENTS | TM_IN_UNMOUNT | TM_IN_Q_OVERFLOW | TM_IN_IGNORED | \
                             TM_IN_ONLYDIR | TM_IN_DONT_FOLLOW | TM_IN_EXCL_UNLINK | TM_IN_MASK_CREATE | \
                             TM_IN_MASK_ADD | TM_IN_ISDIR | TM_IN_ONESHOT)

#define TM_INOTIFY_TAG          'nImT'
#define TM_INOTIFY_MAX_QUEUED   16384
#define TM_INOTIFY_MAX_WATCHES  65536
#define TM_INOTIFY_EVENT_SIZE   16

typedef struct _TM_INOTIFY
{
    LIST_ENTRY Watches;
    LIST_ENTRY Events;
    ULONG EventCount;
    ULONG QueuedBytes;
    LONG LastWd;
} TM_INOTIFY, *PTM_INOTIFY;

typedef struct _TM_INOTIFY_WATCH
{
    LIST_ENTRY InstanceLink;
    LIST_ENTRY GlobalLink;
    PTM_INOTIFY Owner;
    PTMFS_INODE Inode;
    LONG Wd;
    ULONG Mask;
} TM_INOTIFY_WATCH, *PTM_INOTIFY_WATCH;

typedef struct _TM_INOTIFY_EVENT
{
    LIST_ENTRY Link;
    LONG Wd;
    ULONG Mask;
    ULONG Cookie;
    ULONG NameLength;
    CHAR Name[1];
} TM_INOTIFY_EVENT, *PTM_INOTIFY_EVENT;

static FAST_MUTEX TmInotifyLock;
static LIST_ENTRY TmInotifyWatches;
static volatile LONG TmInotifyWatchCount;
static volatile LONG TmInotifyCookie;
static LONG TmInotifyReady;

VOID
TmLinuxInotifyInitialize(VOID)
{
    if (InterlockedCompareExchange(&TmInotifyReady, 1, 0) == 0)
    {
        ExInitializeFastMutex(&TmInotifyLock);
        InitializeListHead(&TmInotifyWatches);
        TmfsNotifyCloseHook = TmLinuxNotifyClose;
        InterlockedExchange(&TmInotifyReady, 2);
    }
    while (TmInotifyReady != 2)
    {
        YieldProcessor();
    }
}

static
ULONG
TmInotifyRecordSize(
    _In_ ULONG NameLength)
{
    return TM_INOTIFY_EVENT_SIZE + ((NameLength != 0) ? ((NameLength + 1 + 15) & ~15UL) : 0);
}

/* Lock held. Same as the last unread event: merged, as Linux does. */
static
VOID
TmInotifyQueueLocked(
    _Inout_ PTM_INOTIFY Inotify,
    _In_ LONG Wd,
    _In_ ULONG Mask,
    _In_ ULONG Cookie,
    _In_opt_ PCSTR Name,
    _In_ ULONG NameLength)
{
    PTM_INOTIFY_EVENT Event;

    if (!IsListEmpty(&Inotify->Events))
    {
        PTM_INOTIFY_EVENT Last = CONTAINING_RECORD(Inotify->Events.Blink, TM_INOTIFY_EVENT, Link);

        if (Last->Wd == Wd && Last->Mask == Mask && Last->Cookie == Cookie &&
            Last->NameLength == NameLength && (NameLength == 0 || RtlEqualMemory(Last->Name, Name, NameLength)))
        {
            return;
        }
        if (Last->Mask == TM_IN_Q_OVERFLOW)
        {
            return;
        }
    }
    if (Inotify->EventCount >= TM_INOTIFY_MAX_QUEUED)
    {
        Wd = -1;
        Mask = TM_IN_Q_OVERFLOW;
        Cookie = 0;
        NameLength = 0;
    }
    Event = ExAllocatePoolWithTag(NonPagedPool, FIELD_OFFSET(TM_INOTIFY_EVENT, Name) + NameLength + 1,
                                  TM_INOTIFY_TAG);
    if (Event == NULL)
    {
        return;
    }
    Event->Wd = Wd;
    Event->Mask = Mask;
    Event->Cookie = Cookie;
    Event->NameLength = NameLength;
    if (NameLength != 0)
    {
        RtlCopyMemory(Event->Name, Name, NameLength);
    }
    Event->Name[NameLength] = '\0';
    InsertTailList(&Inotify->Events, &Event->Link);
    Inotify->EventCount++;
    Inotify->QueuedBytes += TmInotifyRecordSize(NameLength);
}

/* Lock held. Takes the watch off both lists and queues IN_IGNORED; the
 * caller dereferences the returned inode after dropping the lock. */
static
PTMFS_INODE
TmInotifyRemoveLocked(
    _In_ PTM_INOTIFY_WATCH Watch,
    _In_ BOOLEAN Ignored)
{
    PTMFS_INODE Inode = Watch->Inode;

    if (Ignored)
    {
        TmInotifyQueueLocked(Watch->Owner, Watch->Wd, TM_IN_IGNORED, 0, NULL, 0);
    }
    RemoveEntryList(&Watch->InstanceLink);
    RemoveEntryList(&Watch->GlobalLink);
    InterlockedDecrement(&TmInotifyWatchCount);
    ExFreePoolWithTag(Watch, TM_INOTIFY_TAG);
    return Inode;
}

ULONG
TmLinuxNotifyCookie(VOID)
{
    return (ULONG)InterlockedIncrement(&TmInotifyCookie);
}

/* Report Mask on Inode to the watches on it (Name: the child's name when
 * Inode is the directory the change happened in) */
static
VOID
TmInotifyReport(
    _In_ PTMFS_INODE Inode,
    _In_ ULONG Mask,
    _In_ ULONG Cookie,
    _In_opt_ PCSTR Name,
    _In_ ULONG NameLength)
{
    PTMFS_INODE Release[8];
    ULONG ReleaseCount = 0, i;
    PLIST_ENTRY Entry, Next;

    if (TmInotifyWatchCount == 0 || Inode == NULL)
    {
        return;
    }
    ExAcquireFastMutex(&TmInotifyLock);
    for (Entry = TmInotifyWatches.Flink; Entry != &TmInotifyWatches; Entry = Next)
    {
        PTM_INOTIFY_WATCH Watch = CONTAINING_RECORD(Entry, TM_INOTIFY_WATCH, GlobalLink);
        BOOLEAN Remove = FALSE;

        Next = Entry->Flink;
        if (Watch->Inode != Inode)
        {
            continue;
        }
        if (Watch->Mask & Mask & TM_IN_ALL_EVENTS)
        {
            TmInotifyQueueLocked(Watch->Owner, Watch->Wd, Mask, Cookie, Name, NameLength);
            Remove = (BOOLEAN)((Watch->Mask & TM_IN_ONESHOT) != 0);
        }
        if (Mask & TM_IN_DELETE_SELF)
        {
            Remove = TRUE;
        }
        if (Remove && ReleaseCount < RTL_NUMBER_OF(Release))
        {
            Release[ReleaseCount++] = TmInotifyRemoveLocked(Watch, TRUE);
        }
    }
    ExReleaseFastMutex(&TmInotifyLock);
    for (i = 0; i < ReleaseCount; i++)
    {
        TmfsDereferenceInode(Release[i]);
    }
}

/* A change to the file itself: its own watches, and its directory's
 * watches (with its name) for the events Linux reports on children */
VOID
TmLinuxNotifyDentry(
    _In_opt_ PTMFS_DENTRY Dentry,
    _In_ ULONG Mask)
{
    if (TmInotifyWatchCount == 0 || Dentry == NULL || Dentry->Inode == NULL)
    {
        return;
    }
    if (Dentry->Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        Mask |= TM_IN_ISDIR;
    }
    if ((Mask & TM_IN_CHILD_EVENTS) && Dentry->Parent != NULL && Dentry->Parent != Dentry)
    {
        TmInotifyReport(Dentry->Parent->Inode, Mask, 0, Dentry->Name, Dentry->NameLength);
    }
    TmInotifyReport(Dentry->Inode, Mask, 0, NULL, 0);
}

/* A change to a file's own watches only (IN_DELETE_SELF, IN_MOVE_SELF,
 * IN_ATTRIB for a link count change) */
VOID
TmLinuxNotifyInode(
    _In_opt_ PTMFS_INODE Inode,
    _In_ ULONG Mask)
{
    if (TmInotifyWatchCount == 0 || Inode == NULL)
    {
        return;
    }
    if (Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        Mask |= TM_IN_ISDIR;
    }
    TmInotifyReport(Inode, Mask, 0, NULL, 0);
}

/* A name added to or taken from a directory */
VOID
TmLinuxNotifyEntry(
    _In_opt_ PTMFS_DENTRY Parent,
    _In_ PCSTR Name,
    _In_ ULONG NameLength,
    _In_ ULONG Mask,
    _In_ ULONG Cookie,
    _In_ BOOLEAN IsDirectory)
{
    if (TmInotifyWatchCount == 0 || Parent == NULL)
    {
        return;
    }
    TmInotifyReport(Parent->Inode, Mask | (IsDirectory ? TM_IN_ISDIR : 0), Cookie, Name, NameLength);
}

/* An open file's last reference is gone */
VOID
NTAPI
TmLinuxNotifyClose(
    _In_ PTMFS_FILE File)
{
    if (TmInotifyWatchCount == 0 || File->Dentry == NULL || File->SpecialType != 0 ||
        File->IsPipeReadEnd || File->IsPipeWriteEnd)
    {
        return;
    }
    TmLinuxNotifyDentry(File->Dentry, ((File->Flags & 3) != 0) ? TM_IN_CLOSE_WRITE : TM_IN_CLOSE_NOWRITE);
}

LONG_PTR
TmLinuxSysInotifyInit1(
    _In_ ULONG Flags)
{
    PTM_INOTIFY Inotify;
    PTMFS_FILE File;

    if (Flags & ~(TM_O_NONBLOCK | TM_O_CLOEXEC))
    {
        return -TM_EINVAL;
    }
    TmLinuxInotifyInitialize();
    Inotify = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Inotify), TM_INOTIFY_TAG);
    if (Inotify == NULL)
    {
        return -TM_ENOMEM;
    }
    RtlZeroMemory(Inotify, sizeof(*Inotify));
    InitializeListHead(&Inotify->Watches);
    InitializeListHead(&Inotify->Events);
    File = TmLinuxCreateSpecialFile(TM_SPECIAL_INOTIFY, Inotify, Flags, TMFS_FILE_REGULAR);
    if (File == NULL)
    {
        ExFreePoolWithTag(Inotify, TM_INOTIFY_TAG);
        return -TM_ENOMEM;
    }
    File->Flags = (File->Flags & ~3UL) | (Flags & TM_O_NONBLOCK);
    return TmLinuxInstallSpecialFile(File, Flags);
}

static
PTM_INOTIFY
TmInotifyFromFd(
    _In_ LONG Fd,
    _Out_ PLONG_PTR Error)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    if (File == NULL)
    {
        *Error = -TM_EBADF;
        return NULL;
    }
    if (File->SpecialType != TM_SPECIAL_INOTIFY || File->SpecialContext == NULL)
    {
        *Error = -TM_EINVAL;
        return NULL;
    }
    *Error = 0;
    return File->SpecialContext;
}

LONG_PTR
TmLinuxSysInotifyAddWatch(
    _In_ LONG Fd,
    _In_ PCSTR UserPath,
    _In_ ULONG Mask)
{
    PTM_INOTIFY Inotify;
    PTM_INOTIFY_WATCH Watch = NULL, New;
    PTMFS_DENTRY Dentry;
    PLIST_ENTRY Entry;
    PCHAR Path;
    NTSTATUS Status;
    LONG_PTR Result;

    Inotify = TmInotifyFromFd(Fd, &Result);
    if (Inotify == NULL)
    {
        return Result;
    }
    if ((Mask & TM_IN_MASK_ADD) && (Mask & TM_IN_MASK_CREATE))
    {
        return -TM_EINVAL;
    }
    if (!(Mask & TM_IN_ALL_EVENTS) || (Mask & ~(ULONG)TM_IN_ALL_BITS))
    {
        return -TM_EINVAL;
    }
    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_ACCESS_VIOLATION) ? -TM_EFAULT : TmLinuxErrno(Status);
    }
    Status = (Path[0] == '\0') ? STATUS_OBJECT_NAME_NOT_FOUND
             : TmLinuxLookupAt(TM_AT_FDCWD, Path, (Mask & TM_IN_DONT_FOLLOW) ? TM_AT_SYMLINK_NOFOLLOW : 0,
                               &Dentry);
    TmLinuxFreeUserPath(Path);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }
    if ((Mask & TM_IN_ONLYDIR) && Dentry->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        TmfsDereferenceDentry(Dentry);
        return -TM_ENOTDIR;
    }

    New = ExAllocatePoolWithTag(NonPagedPool, sizeof(*New), TM_INOTIFY_TAG);
    if (New == NULL)
    {
        TmfsDereferenceDentry(Dentry);
        return -TM_ENOMEM;
    }
    ExAcquireFastMutex(&TmInotifyLock);
    for (Entry = Inotify->Watches.Flink; Entry != &Inotify->Watches; Entry = Entry->Flink)
    {
        PTM_INOTIFY_WATCH Existing = CONTAINING_RECORD(Entry, TM_INOTIFY_WATCH, InstanceLink);

        if (Existing->Inode == Dentry->Inode)
        {
            Watch = Existing;
            break;
        }
    }
    if (Watch != NULL)
    {
        if (Mask & TM_IN_MASK_CREATE)
        {
            Result = -TM_EEXIST;
        }
        else
        {
            ULONG Keep = (Mask & TM_IN_MASK_ADD) ? Watch->Mask : 0;

            Watch->Mask = Keep | (Mask & ~(ULONG)(TM_IN_MASK_ADD | TM_IN_MASK_CREATE | TM_IN_DONT_FOLLOW |
                                                  TM_IN_ONLYDIR));
            Result = Watch->Wd;
        }
    }
    else if (TmInotifyWatchCount >= TM_INOTIFY_MAX_WATCHES)
    {
        Result = -TM_ENOSPC;
    }
    else
    {
        New->Owner = Inotify;
        New->Inode = TmfsReferenceInode(Dentry->Inode);
        New->Wd = ++Inotify->LastWd;
        New->Mask = Mask & ~(ULONG)(TM_IN_MASK_ADD | TM_IN_MASK_CREATE | TM_IN_DONT_FOLLOW | TM_IN_ONLYDIR);
        InsertTailList(&Inotify->Watches, &New->InstanceLink);
        InsertTailList(&TmInotifyWatches, &New->GlobalLink);
        InterlockedIncrement(&TmInotifyWatchCount);
        Result = New->Wd;
        New = NULL;
    }
    ExReleaseFastMutex(&TmInotifyLock);
    if (New != NULL)
    {
        ExFreePoolWithTag(New, TM_INOTIFY_TAG);
    }
    TmfsDereferenceDentry(Dentry);
    return Result;
}

LONG_PTR
TmLinuxSysInotifyRmWatch(
    _In_ LONG Fd,
    _In_ LONG Wd)
{
    PTM_INOTIFY Inotify;
    PTMFS_INODE Inode = NULL;
    PLIST_ENTRY Entry;
    LONG_PTR Result;

    Inotify = TmInotifyFromFd(Fd, &Result);
    if (Inotify == NULL)
    {
        return Result;
    }
    ExAcquireFastMutex(&TmInotifyLock);
    for (Entry = Inotify->Watches.Flink; Entry != &Inotify->Watches; Entry = Entry->Flink)
    {
        PTM_INOTIFY_WATCH Watch = CONTAINING_RECORD(Entry, TM_INOTIFY_WATCH, InstanceLink);

        if (Watch->Wd == Wd)
        {
            Inode = TmInotifyRemoveLocked(Watch, TRUE);
            break;
        }
    }
    ExReleaseFastMutex(&TmInotifyLock);
    if (Inode == NULL)
    {
        return -TM_EINVAL;
    }
    TmfsDereferenceInode(Inode);
    return 0;
}

/* read(): whole struct inotify_event records; -EINVAL if the first does
 * not fit */
LONG_PTR
TmLinuxInotifyRead(
    _In_ PTMFS_FILE File,
    _Out_ PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTM_INOTIFY Inotify = File->SpecialContext;
    LIST_ENTRY Taken;
    SIZE_T Done = 0;
    LONG_PTR Result = 0;

    InitializeListHead(&Taken);
    for (;;)
    {
        ExAcquireFastMutex(&TmInotifyLock);
        if (!IsListEmpty(&Inotify->Events))
        {
            break;
        }
        ExReleaseFastMutex(&TmInotifyLock);
        if (File->Flags & TM_O_NONBLOCK)
        {
            return -TM_EAGAIN;
        }
        if (!TmLinuxEventSleep())
        {
            return -TM_EINTR;
        }
    }
    while (!IsListEmpty(&Inotify->Events))
    {
        PTM_INOTIFY_EVENT Event = CONTAINING_RECORD(Inotify->Events.Flink, TM_INOTIFY_EVENT, Link);
        ULONG Size = TmInotifyRecordSize(Event->NameLength);

        if (Done + Size > Length)
        {
            break;
        }
        RemoveEntryList(&Event->Link);
        Inotify->EventCount--;
        Inotify->QueuedBytes -= Size;
        InsertTailList(&Taken, &Event->Link);
        Done += Size;
    }
    ExReleaseFastMutex(&TmInotifyLock);
    if (Done == 0)
    {
        return -TM_EINVAL;
    }

    Done = 0;
    while (!IsListEmpty(&Taken))
    {
        PTM_INOTIFY_EVENT Event = CONTAINING_RECORD(RemoveHeadList(&Taken), TM_INOTIFY_EVENT, Link);
        ULONG Size = TmInotifyRecordSize(Event->NameLength);
        UCHAR Record[TM_INOTIFY_EVENT_SIZE + 272];

        if (Result == 0)
        {
            RtlZeroMemory(Record, Size);
            *(PLONG)Record = Event->Wd;
            *(PULONG)(Record + 4) = Event->Mask;
            *(PULONG)(Record + 8) = Event->Cookie;
            *(PULONG)(Record + 12) = Size - TM_INOTIFY_EVENT_SIZE;
            if (Event->NameLength != 0)
            {
                RtlCopyMemory(Record + TM_INOTIFY_EVENT_SIZE, Event->Name, Event->NameLength);
            }
            if (TmLinuxCopyToUser((PUCHAR)UserBuffer + Done, Record, Size, 1) != 0)
            {
                Result = -TM_EFAULT;
            }
            else
            {
                Done += Size;
            }
        }
        ExFreePoolWithTag(Event, TM_INOTIFY_TAG);
    }
    return (Done != 0) ? (LONG_PTR)Done : Result;
}

ULONG
TmLinuxInotifyPoll(
    _In_ PTMFS_FILE File)
{
    PTM_INOTIFY Inotify = File->SpecialContext;
    ULONG Events;

    ExAcquireFastMutex(&TmInotifyLock);
    Events = IsListEmpty(&Inotify->Events) ? 0 : 0x1;  /* POLLIN */
    ExReleaseFastMutex(&TmInotifyLock);
    return Events;
}

/* FIONREAD: bytes a read would return */
ULONG
TmLinuxInotifyQueuedBytes(
    _In_ PTMFS_FILE File)
{
    PTM_INOTIFY Inotify = File->SpecialContext;
    ULONG Bytes;

    ExAcquireFastMutex(&TmInotifyLock);
    Bytes = Inotify->QueuedBytes;
    ExReleaseFastMutex(&TmInotifyLock);
    return Bytes;
}

VOID
TmLinuxInotifyClose(
    _In_ PVOID Context)
{
    PTM_INOTIFY Inotify = Context;

    for (;;)
    {
        PTMFS_INODE Inode = NULL;

        ExAcquireFastMutex(&TmInotifyLock);
        if (!IsListEmpty(&Inotify->Watches))
        {
            Inode = TmInotifyRemoveLocked(CONTAINING_RECORD(Inotify->Watches.Flink, TM_INOTIFY_WATCH,
                                                            InstanceLink), FALSE);
        }
        ExReleaseFastMutex(&TmInotifyLock);
        if (Inode == NULL)
        {
            break;
        }
        TmfsDereferenceInode(Inode);
    }
    while (!IsListEmpty(&Inotify->Events))
    {
        ExFreePoolWithTag(CONTAINING_RECORD(RemoveHeadList(&Inotify->Events), TM_INOTIFY_EVENT, Link),
                          TM_INOTIFY_TAG);
    }
    ExFreePoolWithTag(Inotify, TM_INOTIFY_TAG);
}
