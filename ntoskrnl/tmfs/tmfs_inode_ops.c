/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmfs/tmfs_inode_ops.c
 * PURPOSE:         TimeOS In-Memory Filesystem - Inode Operations
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
#define NDEBUG
#include <debug.h>

/*
 * TmfsUnlinkFile
 * 
 * Remove a file from a directory.
 */
NTSTATUS
TmfsUnlinkFile(
    _In_ PTMFS_DENTRY Parent,
    _In_ PTMFS_DENTRY Child)
{
    NTSTATUS Status;
    
    if (Parent == NULL || Child == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if parent is a directory */
    if (Parent->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        return STATUS_NOT_A_DIRECTORY;
    }
    
    /* Check if child is a directory (can't unlink directories) */
    if (Child->Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        return STATUS_FILE_IS_A_DIRECTORY;
    }
    
    /* Check if directory is empty */
    if (Child->Inode->FileType == TMFS_FILE_DIRECTORY && !IsListEmpty(&Child->Children))
    {
        return STATUS_DIRECTORY_NOT_EMPTY;
    }

    /* A file of an NT drive is deleted on the drive first */
    if (Child->Inode->Host)
    {
        Status = TmfsHostRemove(Child);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
    }
    
    /* Remove from parent */
    Status = TmfsRemoveDentry(Parent, Child);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    
    /* Decrement link count */
    Child->Inode->Nlink--;
    
    /*
     * The name is gone from the directory, which dropped the directory's
     * reference. The dentry itself is freed by the last TmfsDereferenceDentry:
     * the caller's, or the close of a file that still has it open. (It used
     * to be freed right here, under the caller and under open files.) The
     * inode lives for as long as a dentry or an open file refers to it.
     */
    
    DPRINT("TMFS: Unlinked file\n");
    
    return STATUS_SUCCESS;
}

/*
 * TmfsRenameFile
 * 
 * Rename a file or directory.
 */
NTSTATUS
TmfsRenameFile(
    _In_ PTMFS_DENTRY OldParent,
    _In_ PTMFS_DENTRY OldChild,
    _In_ PTMFS_DENTRY NewParent,
    _In_ PCHAR NewName,
    _In_ ULONG NewNameLength)
{
    PTMFS_DENTRY ExistingEntry;
    NTSTATUS Status;
    
    if (OldParent == NULL || OldChild == NULL || NewParent == NULL || NewName == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if parents are directories */
    if (OldParent->Inode->FileType != TMFS_FILE_DIRECTORY ||
        NewParent->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        return STATUS_NOT_A_DIRECTORY;
    }
    
    /* Between an NT drive and the rest, or two drives: -EXDEV; on one drive
     * the drive renames first (replacing what is there) */
    if (OldChild->Inode->Host || NewParent->Inode->Host)
    {
        if (!OldChild->Inode->Host || !NewParent->Inode->Host || OldChild->Inode->HostRootPath != NULL)
        {
            return STATUS_NOT_SAME_DEVICE;
        }
        Status = TmfsHostRename(OldChild, NewParent, NewName, NewNameLength);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
    }

    /* Check if new name already exists */
    ExistingEntry = TmfsLookupDentry(NewParent, NewName, NewNameLength);
    if (ExistingEntry != NULL)
    {
        /* If it's a directory, check if it's empty */
        if (ExistingEntry->Inode->FileType == TMFS_FILE_DIRECTORY)
        {
            if (!IsListEmpty(&ExistingEntry->Children))
            {
                TmfsDereferenceDentry(ExistingEntry);
                return STATUS_DIRECTORY_NOT_EMPTY;
            }
            /* Remove the existing directory */
            Status = TmfsRemoveDentry(NewParent, ExistingEntry);
            if (!NT_SUCCESS(Status))
            {
                return Status;
            }
            ExistingEntry->Inode->Nlink--;
            /* Drop the reference from the lookup above; frees the dentry
             * unless a file still has it open */
            TmfsDereferenceDentry(ExistingEntry);
        }
        else
        {
            /* Remove the existing file */
            Status = TmfsRemoveDentry(NewParent, ExistingEntry);
            if (!NT_SUCCESS(Status))
            {
                return Status;
            }
            ExistingEntry->Inode->Nlink--;
            /* Drop the reference from the lookup above; frees the dentry
             * unless a file still has it open */
            TmfsDereferenceDentry(ExistingEntry);
        }
    }
    
    /* Remove from old parent; our own reference keeps the dentry alive
     * between the two lists (removing drops the old directory's) */
    TmfsReferenceDentry(OldChild);
    Status = TmfsRemoveDentry(OldParent, OldChild);
    if (!NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(OldChild);
        return Status;
    }
    
    /* Update name */
    if (OldChild->Name != NULL)
    {
        ExFreePoolWithTag(OldChild->Name, 'NfmT');
    }
    
    OldChild->Name = ExAllocatePoolWithTag(NonPagedPool, NewNameLength + 1, 'NfmT');
    if (OldChild->Name == NULL)
    {
        TmfsDereferenceDentry(OldChild);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    RtlCopyMemory(OldChild->Name, NewName, NewNameLength);
    OldChild->Name[NewNameLength] = '\0';
    OldChild->NameLength = NewNameLength;
    
    /* Add to new parent */
    Status = TmfsAddDentry(NewParent, OldChild);
    TmfsDereferenceDentry(OldChild);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    
    DPRINT("TMFS: Renamed file to '%.*s'\n", NewNameLength, NewName);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsSetMode
 * 
 * Set the mode (permissions) of a file.
 */
NTSTATUS
TmfsSetMode(
    _In_ PTMFS_INODE Inode,
    _In_ ULONG Mode)
{
    if (Inode == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (Inode->Host)
    {
        /* An NT drive keeps no Unix modes (vfat without quiet: EPERM) */
        return STATUS_PRIVILEGE_NOT_HELD;
    }
    
    Inode->Mode = Mode & 07777;  /* Keep only permission bits */
    Inode->Ctime = (ULONG)(KeQueryInterruptTime() / 10000000ULL);
    
    DPRINT1("TMFS: Set mode to 0%o\n", Inode->Mode);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsSetOwner
 * 
 * Set the owner and group of a file.
 */
NTSTATUS
TmfsSetOwner(
    _In_ PTMFS_INODE Inode,
    _In_ ULONG Uid,
    _In_ ULONG Gid)
{
    if (Inode != NULL && Inode->Host)
    {
        return STATUS_PRIVILEGE_NOT_HELD;     /* no owners on an NT drive */
    }
    if (Inode == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    Inode->Uid = Uid;
    Inode->Gid = Gid;
    Inode->Ctime = (ULONG)(KeQueryInterruptTime() / 10000000ULL);
    
    DPRINT1("TMFS: Set owner to uid=%lu, gid=%lu\n", Uid, Gid);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsTruncateFile
 * 
 * Truncate a file to a specified size.
 */
NTSTATUS
TmfsTruncateFile(
    _In_ PTMFS_FILE File,
    _In_ ULONG64 NewSize)
{
    
    if (File == NULL || File->Inode == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if it's a regular file */
    if (File->Inode->FileType != TMFS_FILE_REGULAR)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (NewSize > 0xFFFFF000ULL)
    {
        return STATUS_DISK_FULL;
    }
    ExAcquireFastMutex(&File->Inode->Lock);
    if ((NewSize < File->Inode->Size && (File->Inode->Seals & TMFS_SEAL_SHRINK)) ||
        (NewSize > File->Inode->Size && (File->Inode->Seals & TMFS_SEAL_GROW)))
    {
        ExReleaseFastMutex(&File->Inode->Lock);
        return TMFS_STATUS_SEALED;
    }
    if (File->Inode->Section == NULL && NewSize == 0)
    {
        if (File->Inode->Data != NULL)
        {
            ExFreePoolWithTag(File->Inode->Data, 'DfmT');
            File->Inode->Data = NULL;
        }
        File->Inode->DataCapacity = 0;
    }
    else
    {
        ULONG OldCapacity = File->Inode->DataCapacity;
        NTSTATUS Status = TmfsReserveLocked(File->Inode, NewSize);

        if (!NT_SUCCESS(Status))
        {
            ExReleaseFastMutex(&File->Inode->Lock);
            return Status;
        }
        if (NewSize < File->Inode->Size)
        {
            RtlZeroMemory((PUCHAR)File->Inode->Data + NewSize, (SIZE_T)(File->Inode->Size - NewSize));
        }
        else if (NewSize > File->Inode->Size && File->Inode->Size < OldCapacity)
        {
            RtlZeroMemory((PUCHAR)File->Inode->Data + File->Inode->Size,
                          (SIZE_T)(min(NewSize, (ULONG64)OldCapacity) - File->Inode->Size));
        }
    }
    File->Inode->Size = (ULONG)NewSize;
    File->Inode->DataSize = (ULONG)NewSize;
    File->Inode->Mtime = (ULONG)(KeQueryInterruptTime() / 10000000ULL);
    File->Inode->StoreDirty = TRUE;
    ExReleaseFastMutex(&File->Inode->Lock);

    return STATUS_SUCCESS;
}

NTSTATUS
TmfsExchangeEntries(
    _In_ PTMFS_DENTRY ParentA,
    _In_ PTMFS_DENTRY A,
    _In_ PTMFS_DENTRY ParentB,
    _In_ PTMFS_DENTRY B)
{
    PTMFS_DENTRY First = (ParentA < ParentB) ? ParentA : ParentB;
    PTMFS_DENTRY Second = (ParentA < ParentB) ? ParentB : ParentA;
    PCHAR Name;
    ULONG NameLength;
    BOOLEAN ADir, BDir;

    if (ParentA == NULL || ParentB == NULL || A == NULL || B == NULL ||
        A->Parent != ParentA || B->Parent != ParentB)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (A->Inode->Host || B->Inode->Host)
    {
        return STATUS_INVALID_PARAMETER;    /* RENAME_EXCHANGE: not on an NT drive */
    }
    if (A == B)
    {
        return STATUS_SUCCESS;
    }
    ExAcquireFastMutex(&First->Lock);
    if (Second != First)
    {
        ExAcquireFastMutex(&Second->Lock);
    }
    RemoveEntryList(&A->Sibling);
    RemoveEntryList(&B->Sibling);
    Name = A->Name;
    NameLength = A->NameLength;
    A->Name = B->Name;
    A->NameLength = B->NameLength;
    B->Name = Name;
    B->NameLength = NameLength;
    A->Parent = ParentB;
    B->Parent = ParentA;
    InsertTailList(&ParentB->Children, &A->Sibling);
    InsertTailList(&ParentA->Children, &B->Sibling);
    ADir = (BOOLEAN)(A->Inode->FileType == TMFS_FILE_DIRECTORY);
    BDir = (BOOLEAN)(B->Inode->FileType == TMFS_FILE_DIRECTORY);
    if (ParentA != ParentB && ADir != BDir)
    {
        if (ADir)
        {
            ParentA->Inode->Nlink--;
            ParentB->Inode->Nlink++;
        }
        else
        {
            ParentB->Inode->Nlink--;
            ParentA->Inode->Nlink++;
        }
    }
    ParentA->Inode->Mtime = ParentB->Inode->Mtime = (ULONG)(KeQueryInterruptTime() / 10000000ULL);
    if (Second != First)
    {
        ExReleaseFastMutex(&Second->Lock);
    }
    ExReleaseFastMutex(&First->Lock);
    return STATUS_SUCCESS;
}
