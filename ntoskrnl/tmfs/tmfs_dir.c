/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmfs/tmfs_dir.c
 * PURPOSE:         TimeOS In-Memory Filesystem - Directory Operations
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
#define NDEBUG
#include <debug.h>

/*
 * TmfsOpenDirectory
 * 
 * Open a directory for reading.
 */
NTSTATUS
TmfsOpenDirectory(
    _In_ PTMFS_DENTRY Dentry,
    _Out_ PTMFS_FILE *DirFile)
{
    PTMFS_FILE NewFile;
    
    if (Dentry == NULL || Dentry->Inode == NULL || DirFile == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if it's a directory */
    if (Dentry->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        DPRINT1("TMFS: Not a directory\n");
        return STATUS_NOT_A_DIRECTORY;
    }

    /* A folder of an NT drive: listed again from the drive */
    if (Dentry->Inode->Host)
    {
        TmfsHostSyncDirectory(Dentry);
    }
    
    /* Allocate file structure */
    NewFile = ExAllocatePoolWithTag(
        NonPagedPool,
        sizeof(TMFS_FILE),
        'FfmT'
    );
    
    if (NewFile == NULL)
    {
        DPRINT1("TMFS: Failed to allocate file structure\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Initialize file structure */
    RtlZeroMemory(NewFile, sizeof(TMFS_FILE));
    NewFile->Inode = TmfsReferenceInode(Dentry->Inode);
    NewFile->Dentry = Dentry;
    TmfsReferenceDentry(Dentry);
    NewFile->Flags = 0;  /* O_RDONLY */
    NewFile->Offset = 0;
    NewFile->DirCurrent = NULL;
    NewFile->RefCount = 1;
    
    *DirFile = NewFile;
    
    DPRINT("TMFS: Opened directory '%s' (inode=%lu)\n",
           Dentry->Name ? Dentry->Name : "(root)",
           Dentry->Inode->InodeNumber);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsReadDirectory
 * 
 * Read directory entries in Linux dirent64 format.
 * Each entry has:
 * - uint64_t d_ino (inode number)
 * - int64_t d_off (offset to next dirent)
 * - uint16_t d_reclen (size of this dirent)
 * - uint8_t d_type (file type)
 * - char d_name[] (null-terminated filename)
 */
NTSTATUS
TmfsReadDirectory(
    _In_ PTMFS_FILE DirFile,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead)
{
    PTMFS_DENTRY Parent;
    PTMFS_DENTRY Child;
    PUCHAR WritePtr;
    ULONG Remaining;
    ULONG EntrySize;
    ULONG NameLen;
    UINT64 CurrentOffset;
    PLIST_ENTRY Entry;
    
    if (DirFile == NULL || Buffer == NULL || BytesRead == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    *BytesRead = 0;
    
    /* Check if it's a directory */
    if (DirFile->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        return STATUS_NOT_A_DIRECTORY;
    }
    
    Parent = DirFile->Dentry;
    WritePtr = (PUCHAR)Buffer;
    Remaining = Length;
    CurrentOffset = DirFile->Offset;
    
    ExAcquireFastMutex(&Parent->Lock);
    
    /* A listing that starts over (new file, or lseek to 0) forgets where it was */
    if (CurrentOffset == 0)
    {
        DirFile->DirSequence = 0;
    }
    
    /* Return "." entry first */
    if (CurrentOffset == 0 && Remaining >= 24 + 2)
    {
        PUINT64 d_ino = (PUINT64)WritePtr;
        PINT64 d_off = (PINT64)(WritePtr + 8);
        PUINT16 d_reclen = (PUINT16)(WritePtr + 16);
        PUINT8 d_type = (PUINT8)(WritePtr + 18);
        PCHAR d_name = (PCHAR)(WritePtr + 19);
        
        *d_ino = Parent->Inode->InodeNumber;
        *d_off = 1;
        *d_reclen = 24;  /* 19 bytes header + 1 byte for "." + 1 byte null + 3 padding */
        *d_type = 4;  /* DT_DIR */
        d_name[0] = '.';
        d_name[1] = '\0';
        
        WritePtr += 24;
        Remaining -= 24;
        *BytesRead += 24;
        CurrentOffset = 1;
    }
    
    /* Return ".." entry second */
    if (CurrentOffset == 1 && Remaining >= 24 + 3)
    {
        PUINT64 d_ino = (PUINT64)WritePtr;
        PINT64 d_off = (PINT64)(WritePtr + 8);
        PUINT16 d_reclen = (PUINT16)(WritePtr + 16);
        PUINT8 d_type = (PUINT8)(WritePtr + 18);
        PCHAR d_name = (PCHAR)(WritePtr + 19);
        
        *d_ino = Parent->Parent ? Parent->Parent->Inode->InodeNumber : Parent->Inode->InodeNumber;
        *d_off = 2;
        *d_reclen = 24;  /* 19 bytes header + 2 bytes for ".." + 1 byte null + 2 padding */
        *d_type = 4;  /* DT_DIR */
        d_name[0] = '.';
        d_name[1] = '.';
        d_name[2] = '\0';
        
        WritePtr += 24;
        Remaining -= 24;
        *BytesRead += 24;
        CurrentOffset = 2;
    }
    
    /* Read directory entries */
    for (Entry = Parent->Children.Flink;
         CurrentOffset >= 2 && Entry != &Parent->Children && Remaining > 0;
         Entry = Entry->Flink)
    {
        Child = CONTAINING_RECORD(Entry, TMFS_DENTRY, Sibling);
        if (Child->Sequence <= DirFile->DirSequence)
        {
            continue;   /* returned by an earlier call */
        }
        
        NameLen = Child->NameLength;
        /* Entry size: 19 bytes header + name length + null terminator, rounded up to 8 bytes */
        EntrySize = ((19 + NameLen + 1 + 7) / 8) * 8;
        
        /* Check if entry fits in buffer */
        if (EntrySize > Remaining)
        {
            break;
        }
        
        /* Write dirent64 structure */
        PUINT64 d_ino = (PUINT64)WritePtr;
        PINT64 d_off = (PINT64)(WritePtr + 8);
        PUINT16 d_reclen = (PUINT16)(WritePtr + 16);
        PUINT8 d_type = (PUINT8)(WritePtr + 18);
        PCHAR d_name = (PCHAR)(WritePtr + 19);
        
        *d_ino = Child->Inode->InodeNumber;
        *d_off = CurrentOffset + 1;
        *d_reclen = (UINT16)EntrySize;
        
        /* Set file type */
        switch (Child->Inode->FileType)
        {
            case TMFS_FILE_REGULAR:
                *d_type = 8;  /* DT_REG */
                break;
            case TMFS_FILE_DIRECTORY:
                *d_type = 4;  /* DT_DIR */
                break;
            case TMFS_FILE_SYMLINK:
                *d_type = 10;  /* DT_LNK */
                break;
            case TMFS_FILE_CHARDEV:
                *d_type = 2;  /* DT_CHR */
                break;
            case TMFS_FILE_BLOCKDEV:
                *d_type = 6;  /* DT_BLK */
                break;
            case TMFS_FILE_FIFO:
                *d_type = 1;  /* DT_FIFO */
                break;
            case TMFS_FILE_SOCKET:
                *d_type = 12;  /* DT_SOCK */
                break;
            default:
                *d_type = 0;  /* DT_UNKNOWN */
                break;
        }
        
        /* Copy filename */
        if (Child->NameLength > 0 && Child->Name != NULL)
        {
            RtlCopyMemory(d_name, Child->Name, Child->NameLength);
        }
        d_name[NameLen] = '\0';  /* Null terminate */
        
        /* Zero padding */
        if (EntrySize > 19 + NameLen + 1)
        {
            RtlZeroMemory(WritePtr + 19 + NameLen + 1, EntrySize - 19 - NameLen - 1);
        }
        
        WritePtr += EntrySize;
        Remaining -= EntrySize;
        *BytesRead += EntrySize;
        CurrentOffset++;
        DirFile->DirSequence = Child->Sequence;
    }
    
    DirFile->Offset = CurrentOffset;
    
    ExReleaseFastMutex(&Parent->Lock);
    
    DPRINT("TMFS: Read %lu bytes from directory (offset=%llu)\n", *BytesRead, CurrentOffset);
    
    if (*BytesRead == 0)
    {
        return STATUS_NO_MORE_ENTRIES;
    }
    
    return STATUS_SUCCESS;
}

/*
 * TmfsCreateDirectory
 * 
 * Create a new directory.
 */
NTSTATUS
TmfsCreateDirectory(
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
        return STATUS_NOT_A_DIRECTORY;
    }
    
    /* Check if entry already exists */
    Existing = TmfsLookupDentry(Parent, Name, NameLength);
    if (Existing != NULL)
    {
        TmfsDereferenceDentry(Existing);
        return STATUS_OBJECT_NAME_COLLISION;
    }

    /* In a folder of an NT drive the folder is made on the drive first */
    if (Parent->Inode->Host)
    {
        Status = TmfsHostCreate(Parent, Name, NameLength, TRUE);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
    }
    
    /* Create new inode */
    NewInode = TmfsCreateInode(TmfsGlobalSuperblock, TMFS_FILE_DIRECTORY, Parent->Inode->Host ? 0755 : Mode);
    if (NewInode == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    NewInode->Host = Parent->Inode->Host;
    
    /* Create new dentry */
    ChildDentry = TmfsCreateDentry(Name, NameLength, NewInode, Parent);
    if (ChildDentry == NULL)
    {
        TmfsDereferenceInode(NewInode);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Initialize children list for new directory */
    InitializeListHead(&ChildDentry->Children);
    
    /* Add to parent directory */
    Status = TmfsAddDentry(Parent, ChildDentry);
    if (!NT_SUCCESS(Status))
    {
        TmfsDestroyDentry(ChildDentry);
        TmfsDereferenceInode(NewInode);
        return Status;
    }
    
    TmfsDereferenceInode(NewInode);
    *NewDentry = ChildDentry;
    
    DPRINT("TMFS: Created directory '%.*s' (inode=%lu)\n",
           NameLength, Name, NewInode->InodeNumber);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsRemoveDirectory
 * 
 * Remove an empty directory.
 */
NTSTATUS
TmfsRemoveDirectory(
    _In_ PTMFS_DENTRY Parent,
    _In_ PTMFS_DENTRY Child)
{
    NTSTATUS Status;
    
    if (Parent == NULL || Child == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if child is a directory */
    if (Child->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        return STATUS_NOT_A_DIRECTORY;
    }
    
    /* A folder of an NT drive: the drive says whether it is empty (the
     * cache may lag behind) and removes it first */
    if (Child->Inode->Host)
    {
        if (Child->Inode->HostRootPath != NULL)
        {
            return STATUS_ACCESS_DENIED;    /* a drive's root */
        }
        Status = TmfsHostRemove(Child);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
    }
    else
    {
        /* Check if directory is empty */
        ExAcquireFastMutex(&Child->Lock);
        if (!IsListEmpty(&Child->Children))
        {
            ExReleaseFastMutex(&Child->Lock);
            return STATUS_DIRECTORY_NOT_EMPTY;
        }
        ExReleaseFastMutex(&Child->Lock);
    }
    
    /* Remove from parent */
    Status = TmfsRemoveDentry(Parent, Child);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    
    /* The dentry is freed by the caller's TmfsDereferenceDentry (or by the
     * close of a file that has the directory open), not here */
    
    DPRINT("TMFS: Removed directory\n");
    
    return STATUS_SUCCESS;
}
