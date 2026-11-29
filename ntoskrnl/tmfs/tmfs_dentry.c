/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmfs/tmfs_dentry.c
 * PURPOSE:         TimeOS In-Memory Filesystem - Dentry Operations
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
#define NDEBUG

/* See TMFS_DENTRY.Sequence */
static LONG64 TmfsDentrySequence;

#include <debug.h>

/*
 * TmfsCreateDentry
 * 
 * Create a new directory entry with the specified name and inode.
 */
PTMFS_DENTRY
TmfsCreateDentry(
    _In_ PCHAR Name,
    _In_ ULONG NameLength,
    _In_ PTMFS_INODE Inode,
    _In_opt_ PTMFS_DENTRY Parent)
{
    PTMFS_DENTRY Dentry;
    
    if (Inode == NULL)
    {
        return NULL;
    }
    
    /* Allocate dentry */
    Dentry = ExAllocatePoolWithTag(
        NonPagedPool,
        sizeof(TMFS_DENTRY),
        'DfmT'
    );
    
    if (Dentry == NULL)
    {
        DPRINT1("TMFS: Failed to allocate dentry\n");
        return NULL;
    }
    
    /* Initialize dentry */
    RtlZeroMemory(Dentry, sizeof(TMFS_DENTRY));
    
    /* Copy name */
    if (NameLength > 0 && Name != NULL)
    {
        Dentry->Name = ExAllocatePoolWithTag(
            NonPagedPool,
            NameLength + 1,
            'NfmT'
        );
        
        if (Dentry->Name == NULL)
        {
            ExFreePoolWithTag(Dentry, 'DfmT');
            return NULL;
        }
        
        RtlCopyMemory(Dentry->Name, Name, NameLength);
        Dentry->Name[NameLength] = '\0';
        Dentry->NameLength = NameLength;
    }
    else
    {
        Dentry->Name = NULL;
        Dentry->NameLength = 0;
    }
    
    /* Link to inode */
    Dentry->Inode = TmfsReferenceInode(Inode);
    Dentry->Parent = Parent;
    
    /* Initialize children list (for directories) */
    InitializeListHead(&Dentry->Children);
    
    /* Initialize reference count and lock */
    Dentry->RefCount = 1;
    ExInitializeFastMutex(&Dentry->Lock);
    
    DPRINT("TMFS: Created dentry '%s' (inode=%lu)\n",
           Dentry->Name ? Dentry->Name : "(root)",
           Inode->InodeNumber);
    
    return Dentry;
}

/*
 * TmfsDestroyDentry
 * 
 * Destroy a dentry and free all associated resources.
 */
VOID
TmfsDestroyDentry(
    _In_ PTMFS_DENTRY Dentry)
{
    if (Dentry == NULL)
    {
        return;
    }
    
    DPRINT("TMFS: Destroying dentry '%s'\n",
           Dentry->Name ? Dentry->Name : "(root)");
    
    /* Free name */
    if (Dentry->Name != NULL)
    {
        ExFreePoolWithTag(Dentry->Name, 'NfmT');
    }
    
    /* Release inode reference */
    if (Dentry->Inode != NULL)
    {
        TmfsDereferenceInode(Dentry->Inode);
    }
    
    /* Free dentry */
    ExFreePoolWithTag(Dentry, 'DfmT');
}

/*
 * TmfsLookupDentry
 * 
 * Look up a child dentry by name in a directory.
 */
PTMFS_DENTRY
TmfsLookupCachedDentry(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCHAR Name,
    _In_ ULONG NameLength)
{
    PLIST_ENTRY Entry;
    PTMFS_DENTRY Child;
    
    if (Parent == NULL || Parent->Inode == NULL)
    {
        return NULL;
    }
    
    /* Check if parent is a directory */
    if (Parent->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        DPRINT1("TMFS: Parent is not a directory\n");
        return NULL;
    }
    
    /* Search children list */
    ExAcquireFastMutex(&Parent->Lock);
    
    for (Entry = Parent->Children.Flink;
         Entry != &Parent->Children;
         Entry = Entry->Flink)
    {
        Child = CONTAINING_RECORD(Entry, TMFS_DENTRY, Sibling);
        
        if (Child->NameLength == NameLength &&
            RtlCompareMemory(Child->Name, Name, NameLength) == NameLength)
        {
            /* Found match */
            InterlockedIncrement(&Child->RefCount);
            ExReleaseFastMutex(&Parent->Lock);
            
            DPRINT("TMFS: Found dentry '%s' (inode=%lu)\n",
                   Child->Name, Child->Inode->InodeNumber);
            
            return Child;
        }
    }
    
    ExReleaseFastMutex(&Parent->Lock);
    
    DPRINT("TMFS: Dentry '%.*s' not found\n", NameLength, Name);
    return NULL;
}

/*
 * TmfsLookupDentry
 *
 * A child by name, referenced; NULL if there is none. In a folder of an NT
 * drive the drive is asked (tmfs_host.c), so what was changed from Windows
 * shows; in /mnt and /Devices/Storage a miss looks for new drives.
 */
PTMFS_DENTRY
TmfsLookupDentry(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCHAR Name,
    _In_ ULONG NameLength)
{
    PTMFS_DENTRY Child;

    if (Parent != NULL && Parent->Inode != NULL && Parent->Inode->Host && KeGetCurrentIrql() == PASSIVE_LEVEL)
    {
        Child = TmfsHostLookup(Parent, Name, NameLength);
        if (Child != NULL)
        {
            return Child;
        }
        /* Not on the drive, but maybe a mount point over a missing name */
        Child = TmfsLookupCachedDentry(Parent, Name, NameLength);
        if (Child != NULL && Child->MountCount == 0)
        {
            TmfsDereferenceDentry(Child);
            Child = NULL;
        }
        return Child;
    }
    Child = TmfsLookupCachedDentry(Parent, Name, NameLength);
    if (Child == NULL && Parent != NULL && Parent->Inode != NULL && Parent->Inode->HostDrives &&
        KeGetCurrentIrql() == PASSIVE_LEVEL)
    {
        TmfsHostMissedDrive();
        Child = TmfsLookupCachedDentry(Parent, Name, NameLength);
    }
    return Child;
}

/*
 * TmfsAddDentry
 * 
 * Add a child dentry to a directory.
 */
NTSTATUS
TmfsAddDentry(
    _In_ PTMFS_DENTRY Parent,
    _In_ PTMFS_DENTRY Child)
{
    PTMFS_DENTRY Existing;
    if (Parent == NULL || Child == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if parent is a directory */
    if (Parent->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        DPRINT1("TMFS: Parent is not a directory\n");
        return STATUS_NOT_A_DIRECTORY;
    }
    
    /* Check for duplicate name (in the cache: the caller asked the drive) */
    Existing = TmfsLookupCachedDentry(Parent, Child->Name, Child->NameLength);
    if (Existing != NULL)
    {
        DPRINT1("TMFS: Dentry '%s' already exists\n", Child->Name);
        TmfsDereferenceDentry(Existing);
        return STATUS_OBJECT_NAME_COLLISION;
    }
    
    /* Add to children list */
    ExAcquireFastMutex(&Parent->Lock);
    
    Child->Parent = Parent;
    Child->Sequence = (ULONG64)InterlockedIncrement64(&TmfsDentrySequence);
    InsertTailList(&Parent->Children, &Child->Sibling);
    Parent->Inode->Nlink++;  /* Increment link count for directory */
    
    /* Reference the child dentry (atomically: other references are taken
     * and dropped without the parent's lock) */
    InterlockedIncrement(&Child->RefCount);
    
    ExReleaseFastMutex(&Parent->Lock);
    
    DPRINT("TMFS: Added dentry '%s' to '%s'\n",
           Child->Name, Parent->Name ? Parent->Name : "(root)");
    
    return STATUS_SUCCESS;
}

/*
 * TmfsRemoveDentry
 * 
 * Remove a child dentry from a directory.
 */
NTSTATUS
TmfsRemoveDentry(
    _In_ PTMFS_DENTRY Parent,
    _In_ PTMFS_DENTRY Child)
{
    if (Parent == NULL || Child == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if parent is a directory */
    if (Parent->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        DPRINT1("TMFS: Parent is not a directory\n");
        return STATUS_NOT_A_DIRECTORY;
    }
    
    /* Check if child is actually a child of parent */
    if (Child->Parent != Parent)
    {
        DPRINT1("TMFS: Child is not a child of parent\n");
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Remove from children list */
    ExAcquireFastMutex(&Parent->Lock);
    
    RemoveEntryList(&Child->Sibling);
    Parent->Inode->Nlink--;  /* Decrement link count for directory */
    Child->Parent = NULL;
    
    ExReleaseFastMutex(&Parent->Lock);
    
    DPRINT("TMFS: Removed dentry '%s' from '%s'\n",
           Child->Name, Parent->Name ? Parent->Name : "(root)");
    
    /* Release the directory's reference (atomically, and free the dentry if
     * it was the last one: a plain decrement here raced with
     * TmfsDereferenceDentry and left freed dentries in directory lists) */
    TmfsDereferenceDentry(Child);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsReferenceInode
 * 
 * Increment the reference count of an inode.
 */
PTMFS_INODE
TmfsReferenceInode(
    _In_ PTMFS_INODE Inode)
{
    if (Inode == NULL)
    {
        return NULL;
    }
    
    InterlockedIncrement(&Inode->RefCount);
    return Inode;
}

/*
 * TmfsDereferenceInode
 * 
 * Decrement the reference count of an inode.
 * If reference count reaches zero, destroy the inode.
 */
VOID
TmfsDereferenceInode(
    _In_ PTMFS_INODE Inode)
{
    if (Inode == NULL)
    {
        return;
    }
    
    if (InterlockedDecrement(&Inode->RefCount) == 0)
    {
        TmfsDestroyInode(Inode);
    }
}

/*
 * TmfsReferenceDentry
 * 
 * Increment the reference count of a dentry.
 */
PTMFS_DENTRY
TmfsReferenceDentry(
    _In_ PTMFS_DENTRY Dentry)
{
    if (Dentry == NULL)
    {
        return NULL;
    }
    
    InterlockedIncrement(&Dentry->RefCount);
    return Dentry;
}

/*
 * TmfsDereferenceDentry
 * 
 * Decrement the reference count of a dentry.
 * If reference count reaches zero, destroy the dentry.
 */
VOID
TmfsDereferenceDentry(
    _In_ PTMFS_DENTRY Dentry)
{
    if (Dentry == NULL)
    {
        return;
    }
    
    if (InterlockedDecrement(&Dentry->RefCount) == 0)
    {
        TmfsDestroyDentry(Dentry);
    }
}

/*
 * TmfsCreateFile
 * 
 * Create a new regular file in a directory.
 */
NTSTATUS
TmfsCreateFile(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCHAR Name,
    _In_ ULONG NameLength,
    _In_ ULONG Mode,
    _Out_ PTMFS_DENTRY *NewDentry)
{
    PTMFS_DENTRY Existing;
    PTMFS_INODE NewInode;
    PTMFS_DENTRY ChildDentry;
    NTSTATUS Status;
    
    if (Parent == NULL || Name == NULL || NewDentry == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if parent is a directory */
    if (Parent->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        DPRINT1("TMFS: Parent is not a directory\n");
        return STATUS_NOT_A_DIRECTORY;
    }
    
    /* Check if entry already exists */
    Existing = TmfsLookupDentry(Parent, Name, NameLength);
    if (Existing != NULL)
    {
        DPRINT1("TMFS: File '%.*s' already exists\n", NameLength, Name);
        TmfsDereferenceDentry(Existing);
        return STATUS_OBJECT_NAME_COLLISION;
    }

    /* In a folder of an NT drive the file is made on the drive first */
    if (Parent->Inode->Host)
    {
        Status = TmfsHostCreate(Parent, Name, NameLength, FALSE);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
    }
    
    /* Create new inode for regular file */
    NewInode = TmfsCreateInode(TmfsGlobalSuperblock, TMFS_FILE_REGULAR, Parent->Inode->Host ? 0755 : Mode);
    if (NewInode == NULL)
    {
        DPRINT1("TMFS: Failed to create inode\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    NewInode->Host = Parent->Inode->Host;
    
    /* Create new dentry */
    ChildDentry = TmfsCreateDentry(Name, NameLength, NewInode, Parent);
    if (ChildDentry == NULL)
    {
        DPRINT1("TMFS: Failed to create dentry\n");
        TmfsDereferenceInode(NewInode);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Add to parent directory */
    Status = TmfsAddDentry(Parent, ChildDentry);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to add dentry to parent: 0x%lx\n", Status);
        TmfsDestroyDentry(ChildDentry);
        TmfsDereferenceInode(NewInode);
        return Status;
    }
    
    TmfsDereferenceInode(NewInode);
    *NewDentry = ChildDentry;
    
    DPRINT("TMFS: Created file '%.*s' (inode=%lu)\n",
            NameLength, Name, NewInode->InodeNumber);
    
    return STATUS_SUCCESS;
}
