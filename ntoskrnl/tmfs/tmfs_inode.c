/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmfs/tmfs_inode.c
 * PURPOSE:         TimeOS In-Memory Filesystem - Inode Operations
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
#define NDEBUG
#include <debug.h>

/*
 * TmfsCreateInode
 * 
 * Create a new inode with the specified file type and mode.
 */
PTMFS_INODE
TmfsCreateInode(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ TMFS_FILE_TYPE FileType,
    _In_ ULONG Mode)
{
    PTMFS_INODE Inode;
    
    if (Superblock == NULL)
    {
        return NULL;
    }
    
    /* Allocate inode */
    Inode = ExAllocatePoolWithTag(
        NonPagedPool,
        sizeof(TMFS_INODE),
        'IfmT'
    );
    
    if (Inode == NULL)
    {
        DPRINT1("TMFS: Failed to allocate inode\n");
        return NULL;
    }
    
    /* Initialize inode */
    RtlZeroMemory(Inode, sizeof(TMFS_INODE));
    
    /* Assign inode number */
    ExAcquireFastMutex(&Superblock->Lock);
    Inode->InodeNumber = Superblock->NextInodeNumber++;
    InsertTailList(&Superblock->InodeList, &Inode->ListEntry);
    Superblock->InodeCount++;
    ExReleaseFastMutex(&Superblock->Lock);
    
    /* Set file attributes */
    Inode->FileType = FileType;
    Inode->Mode = Mode;
    Inode->Uid = 0;  /* root */
    Inode->Gid = 0;  /* root */
    Inode->Nlink = 1;
    Inode->Size = 0;
    
    /* Set timestamps to current time */
    Inode->Atime = Inode->Mtime = Inode->Ctime = 
        (ULONG)(KeQueryInterruptTime() / 10000000ULL);
    
    /* Initialize based on file type */
    switch (FileType)
    {
        case TMFS_FILE_REGULAR:
            Inode->Data = NULL;
            Inode->DataSize = 0;
            Inode->DataCapacity = 0;
            break;
            
        case TMFS_FILE_DIRECTORY:
            Inode->Data = NULL;
            Inode->DataSize = 0;
            Inode->DataCapacity = 0;
            break;
            
        case TMFS_FILE_SYMLINK:
            Inode->SymlinkTarget = NULL;
            break;
            
        case TMFS_FILE_CHARDEV:
        case TMFS_FILE_BLOCKDEV:
            Inode->DevType = TMFS_DEV_NULL;
            break;
            
        default:
            break;
    }
    
    /* Initialize reference count and lock */
    Inode->RefCount = 1;
    ExInitializeFastMutex(&Inode->Lock);
    
    /* Store superblock reference */
    Inode->Superblock = Superblock;
    
    DPRINT("TMFS: Created inode %lu (type=%d, mode=0%o)\n",
           Inode->InodeNumber, FileType, Mode);
    
    return Inode;
}

/*
 * TmfsDestroyInode
 * 
 * Destroy an inode and free all associated resources.
 */
VOID
TmfsDestroyInode(
    _In_ PTMFS_INODE Inode)
{
    if (Inode == NULL)
    {
        return;
    }
    
    DPRINT("TMFS: Destroying inode %lu\n", Inode->InodeNumber);
    
    /* Free file data */
    if (Inode->Section != NULL)
    {
        MmUnmapViewInSystemSpace(Inode->Data);
        ObDereferenceObject(Inode->Section);
        Inode->Section = NULL;
    }
    else if (Inode->Data != NULL)
    {
        ExFreePoolWithTag(Inode->Data, 'DfmT');
    }
    
    TmfsXattrFreeAll(Inode);

    /* Free symlink target */
    if (Inode->SymlinkTarget != NULL)
    {
        ExFreePoolWithTag(Inode->SymlinkTarget, 'SfmT');
    }
    
    /* Remove from superblock list */
    if (TmfsGlobalSuperblock != NULL)
    {
        ExAcquireFastMutex(&TmfsGlobalSuperblock->Lock);
        RemoveEntryList(&Inode->ListEntry);
        TmfsGlobalSuperblock->InodeCount--;
        ExReleaseFastMutex(&TmfsGlobalSuperblock->Lock);
    }
    
    /* Free inode */
    ExFreePoolWithTag(Inode, 'I');
}

PTMFS_INODE
TmfsFindInode(
    _In_ ULONG64 InodeNumber)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGlobalSuperblock;
    PTMFS_INODE Found = NULL;
    PLIST_ENTRY Entry;

    if (Superblock == NULL)
    {
        return NULL;
    }
    ExAcquireFastMutex(&Superblock->Lock);
    for (Entry = Superblock->InodeList.Flink; Entry != &Superblock->InodeList; Entry = Entry->Flink)
    {
        PTMFS_INODE Inode = CONTAINING_RECORD(Entry, TMFS_INODE, ListEntry);
        LONG Count;

        if (Inode->InodeNumber != InodeNumber)
        {
            continue;
        }
        for (Count = Inode->RefCount; Count > 0; Count = Inode->RefCount)
        {
            if (InterlockedCompareExchange(&Inode->RefCount, Count + 1, Count) == Count)
            {
                Found = Inode;
                break;
            }
        }
        break;
    }
    ExReleaseFastMutex(&Superblock->Lock);
    return Found;
}
