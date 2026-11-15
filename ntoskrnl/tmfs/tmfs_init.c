/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmfs/tmfs_init.c
 * PURPOSE:         TimeOS In-Memory Filesystem - Initialization
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
#define NDEBUG
#include <debug.h>

/* Global superblock */
PTMFS_SUPERBLOCK TmfsGlobalSuperblock = NULL;

/*
 * TmfsInitialize
 * 
 * Initialize the TMFS filesystem. Creates the global superblock
 * and root directory.
 */
CODE_SEG("INIT")
NTSTATUS
TmfsInitialize(VOID)
{
    PTMFS_SUPERBLOCK Superblock;
    PTMFS_INODE RootInode;
    PTMFS_DENTRY RootDentry;
    
    DPRINT1("TMFS: Initializing in-memory filesystem\n");
    
    /* Allocate superblock */
    Superblock = ExAllocatePoolWithTag(
        NonPagedPool,
        sizeof(TMFS_SUPERBLOCK),
        'SfmT'
    );
    
    if (Superblock == NULL)
    {
        DPRINT1("TMFS: Failed to allocate superblock\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Initialize superblock */
    RtlZeroMemory(Superblock, sizeof(TMFS_SUPERBLOCK));
    Superblock->Magic = TMFS_MAGIC;
    Superblock->BlockSize = 4096;
    Superblock->MaxInodes = 10000;
    Superblock->NextInodeNumber = 1;
    InitializeListHead(&Superblock->InodeList);
    Superblock->InodeCount = 0;
    ExInitializeFastMutex(&Superblock->Lock);
    
    /* Create root inode (directory) */
    RootInode = TmfsCreateInode(Superblock, TMFS_FILE_DIRECTORY, 0755);
    if (RootInode == NULL)
    {
        DPRINT1("TMFS: Failed to create root inode\n");
        ExFreePoolWithTag(Superblock, 'SfmT');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Create root dentry */
    RootDentry = TmfsCreateDentry("", 0, RootInode, NULL);
    if (RootDentry == NULL)
    {
        DPRINT1("TMFS: Failed to create root dentry\n");
        TmfsDestroyInode(RootInode);
        ExFreePoolWithTag(Superblock, 'SfmT');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Initialize directory list for root */
    InitializeListHead(&RootDentry->Children);
    
    /* Link superblock to root */
    Superblock->Root = RootDentry;
    
    /* Set global superblock */
    TmfsGlobalSuperblock = Superblock;
    TmNsInitialize();
    
    DPRINT1("TMFS: Filesystem initialized successfully\n");
    DPRINT1("TMFS: Root inode number: %lu\n", RootInode->InodeNumber);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsCleanup
 * 
 * Clean up the TMFS filesystem. Frees all resources.
 */
CODE_SEG("INIT")
VOID
TmfsCleanup(VOID)
{
    DPRINT1("TMFS: Cleaning up filesystem\n");
    
    if (TmfsGlobalSuperblock != NULL)
    {
        /* TODO: Free all inodes and dentries */
        /* For now, just free the superblock */
        if (TmfsGlobalSuperblock->Root != NULL)
        {
            TmfsDestroyDentry(TmfsGlobalSuperblock->Root);
        }
        ExFreePoolWithTag(TmfsGlobalSuperblock, 'SfmT');
        TmfsGlobalSuperblock = NULL;
    }
    
    DPRINT1("TMFS: Cleanup complete\n");
}

/*
 * TmfsGetSuperblock
 * 
 * Get the global superblock.
 */
PTMFS_SUPERBLOCK
TmfsGetSuperblock(VOID)
{
    return TmfsGlobalSuperblock;
}
