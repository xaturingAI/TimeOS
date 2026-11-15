/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmfs/tmfs_xattr.c
 * PURPOSE:         TimeOS In-Memory Filesystem - extended attributes
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"

#define NDEBUG
#include <debug.h>

#define TMFS_XATTR_TAG      'XfmT'
#define TMFS_XATTR_LIMIT    (1024 * 1024)

typedef struct _TMFS_XATTR
{
    struct _TMFS_XATTR *Next;
    ULONG NameLength;
    ULONG ValueSize;
    CHAR Data[1];
} TMFS_XATTR, *PTMFS_XATTR;

static
PTMFS_XATTR *
TmfsXattrFind(
    _In_ PTMFS_INODE Inode,
    _In_ PCSTR Name,
    _In_ ULONG NameLength)
{
    PTMFS_XATTR *Link;

    for (Link = (PTMFS_XATTR *)&Inode->Xattrs; *Link != NULL; Link = &(*Link)->Next)
    {
        if ((*Link)->NameLength == NameLength && RtlEqualMemory((*Link)->Data, Name, NameLength))
        {
            return Link;
        }
    }
    return NULL;
}

/* Flags: TMFS_XATTR_CREATE fails if it exists, TMFS_XATTR_REPLACE if not */
NTSTATUS
TmfsXattrSet(
    _In_ PTMFS_INODE Inode,
    _In_ PCSTR Name,
    _In_reads_bytes_(ValueSize) PVOID Value,
    _In_ ULONG ValueSize,
    _In_ ULONG Flags)
{
    ULONG NameLength = (ULONG)strlen(Name);
    PTMFS_XATTR New, *Link;
    ULONG Bytes;

    New = ExAllocatePoolWithTag(PagedPool, FIELD_OFFSET(TMFS_XATTR, Data) + NameLength + ValueSize + 1,
                                TMFS_XATTR_TAG);
    if (New == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    New->Next = NULL;
    New->NameLength = NameLength;
    New->ValueSize = ValueSize;
    RtlCopyMemory(New->Data, Name, NameLength);
    if (ValueSize != 0)
    {
        RtlCopyMemory(New->Data + NameLength, Value, ValueSize);
    }

    ExAcquireFastMutex(&Inode->Lock);
    Link = TmfsXattrFind(Inode, Name, NameLength);
    if ((Link != NULL && (Flags & TMFS_XATTR_CREATE)) || (Link == NULL && (Flags & TMFS_XATTR_REPLACE)))
    {
        ExReleaseFastMutex(&Inode->Lock);
        ExFreePoolWithTag(New, TMFS_XATTR_TAG);
        return (Link != NULL) ? STATUS_OBJECT_NAME_COLLISION : STATUS_NOT_FOUND;
    }
    Bytes = Inode->XattrBytes + NameLength + ValueSize -
            ((Link != NULL) ? (*Link)->NameLength + (*Link)->ValueSize : 0);
    if (Bytes > TMFS_XATTR_LIMIT)
    {
        ExReleaseFastMutex(&Inode->Lock);
        ExFreePoolWithTag(New, TMFS_XATTR_TAG);
        return STATUS_DISK_FULL;
    }
    if (Link != NULL)
    {
        PTMFS_XATTR Old = *Link;

        New->Next = Old->Next;
        *Link = New;
        ExFreePoolWithTag(Old, TMFS_XATTR_TAG);
    }
    else
    {
        New->Next = Inode->Xattrs;
        Inode->Xattrs = New;
    }
    Inode->XattrBytes = Bytes;
    ExReleaseFastMutex(&Inode->Lock);
    return STATUS_SUCCESS;
}

/* Size 0 asks for the size only. STATUS_BUFFER_TOO_SMALL if it does not fit. */
NTSTATUS
TmfsXattrGet(
    _In_ PTMFS_INODE Inode,
    _In_ PCSTR Name,
    _Out_writes_bytes_opt_(Size) PVOID Buffer,
    _In_ ULONG Size,
    _Out_ PULONG ValueSize)
{
    PTMFS_XATTR *Link;
    NTSTATUS Status = STATUS_SUCCESS;

    *ValueSize = 0;
    ExAcquireFastMutex(&Inode->Lock);
    Link = TmfsXattrFind(Inode, Name, (ULONG)strlen(Name));
    if (Link == NULL)
    {
        Status = STATUS_NOT_FOUND;
    }
    else
    {
        *ValueSize = (*Link)->ValueSize;
        if (Size != 0)
        {
            if (Size < (*Link)->ValueSize)
            {
                Status = STATUS_BUFFER_TOO_SMALL;
            }
            else
            {
                RtlCopyMemory(Buffer, (*Link)->Data + (*Link)->NameLength, (*Link)->ValueSize);
            }
        }
    }
    ExReleaseFastMutex(&Inode->Lock);
    return Status;
}

/* Names, each followed by a NUL. Size 0 asks for the size only. */
NTSTATUS
TmfsXattrList(
    _In_ PTMFS_INODE Inode,
    _Out_writes_bytes_opt_(Size) PCHAR Buffer,
    _In_ ULONG Size,
    _Out_ PULONG Needed)
{
    PTMFS_XATTR Entry;
    ULONG Total = 0;

    ExAcquireFastMutex(&Inode->Lock);
    for (Entry = Inode->Xattrs; Entry != NULL; Entry = Entry->Next)
    {
        Total += Entry->NameLength + 1;
    }
    *Needed = Total;
    if (Size != 0)
    {
        if (Size < Total)
        {
            ExReleaseFastMutex(&Inode->Lock);
            return STATUS_BUFFER_TOO_SMALL;
        }
        Total = 0;
        for (Entry = Inode->Xattrs; Entry != NULL; Entry = Entry->Next)
        {
            RtlCopyMemory(Buffer + Total, Entry->Data, Entry->NameLength);
            Buffer[Total + Entry->NameLength] = '\0';
            Total += Entry->NameLength + 1;
        }
    }
    ExReleaseFastMutex(&Inode->Lock);
    return STATUS_SUCCESS;
}

NTSTATUS
TmfsXattrRemove(
    _In_ PTMFS_INODE Inode,
    _In_ PCSTR Name)
{
    PTMFS_XATTR *Link, Old;

    ExAcquireFastMutex(&Inode->Lock);
    Link = TmfsXattrFind(Inode, Name, (ULONG)strlen(Name));
    if (Link == NULL)
    {
        ExReleaseFastMutex(&Inode->Lock);
        return STATUS_NOT_FOUND;
    }
    Old = *Link;
    *Link = Old->Next;
    Inode->XattrBytes -= Old->NameLength + Old->ValueSize;
    ExReleaseFastMutex(&Inode->Lock);
    ExFreePoolWithTag(Old, TMFS_XATTR_TAG);
    return STATUS_SUCCESS;
}

/* Called when the inode is destroyed */
VOID
TmfsXattrFreeAll(
    _In_ PTMFS_INODE Inode)
{
    PTMFS_XATTR Entry = Inode->Xattrs;

    while (Entry != NULL)
    {
        PTMFS_XATTR Next = Entry->Next;

        ExFreePoolWithTag(Entry, TMFS_XATTR_TAG);
        Entry = Next;
    }
    Inode->Xattrs = NULL;
    Inode->XattrBytes = 0;
}
