/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmfs/tmfs_file.c
 * PURPOSE:         TimeOS In-Memory Filesystem - File Operations
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
#define NDEBUG

PTMFS_OPEN_REFRESH_HOOK TmfsOpenRefreshHook;
PTMFS_FILE_FINAL_HOOK TmfsFileFinalHook;
PTMFS_FILE_FINAL_HOOK TmfsNotifyCloseHook;
PTMFS_FILE_FINAL_HOOK TmfsGeneratedWriteHook;

#include <debug.h>

/*
 * TmfsOpenFile
 * 
 * Open a file and create a file structure.
 */
NTSTATUS
TmfsOpenFile(
    _In_ PTMFS_DENTRY Dentry,
    _In_ ULONG Flags,
    _Out_ PTMFS_FILE *File)
{
    PTMFS_FILE NewFile;
    
    if (Dentry == NULL || Dentry->Inode == NULL || File == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* A FIFO is opened as one or both ends of a pipe (fifo(7)); O_PATH
     * (010000000) only names it and must not wait for a partner */
    if (Dentry->Inode->FileType == TMFS_FILE_FIFO)
    {
        NTSTATUS Status;

        /* TmfsCloseFile frees pipe-end files with 'FpmT', others with
         * 'FfmT'; an O_PATH file is not a pipe end */
        NewFile = ExAllocatePoolWithTag(NonPagedPool, sizeof(TMFS_FILE),
                                        (Flags & 010000000) ? 'FfmT' : 'FpmT');
        if (NewFile == NULL)
        {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(NewFile, sizeof(TMFS_FILE));
        NewFile->Inode = TmfsReferenceInode(Dentry->Inode);
        NewFile->Dentry = TmfsReferenceDentry(Dentry);
        NewFile->Flags = Flags;
        NewFile->RefCount = 1;
        if (!(Flags & 010000000))
        {
            Status = TmfsOpenFifo(NewFile, Flags);
            if (!NT_SUCCESS(Status))
            {
                TmfsDereferenceInode(NewFile->Inode);
                TmfsDereferenceDentry(NewFile->Dentry);
                ExFreePoolWithTag(NewFile, 'FpmT');
                return Status;
            }
        }
        *File = NewFile;
        return STATUS_SUCCESS;
    }

    /* A device node with no driver behind its number (mknod): -ENXIO */
    if ((Dentry->Inode->FileType == TMFS_FILE_CHARDEV || Dentry->Inode->FileType == TMFS_FILE_BLOCKDEV) &&
        Dentry->Inode->DevType == TMFS_DEV_NODRIVER)
    {
        return STATUS_NO_SUCH_DEVICE;
    }
    /* A disk (/dev/sdX): read-only for now (tmfs_disk.c) */
    if (Dentry->Inode->FileType == TMFS_FILE_BLOCKDEV && Dentry->Inode->DevType == TMFS_DEV_DISK)
    {
        NTSTATUS Status = TmfsDiskOpenCheck(Dentry->Inode, Flags);

        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
    }
    
    /* Check if it's a regular file or device */
    if (Dentry->Inode->FileType != TMFS_FILE_REGULAR &&
        Dentry->Inode->FileType != TMFS_FILE_CHARDEV &&
        Dentry->Inode->FileType != TMFS_FILE_BLOCKDEV)
    {
        DPRINT1("TMFS: Cannot open non-regular file\n");
        return STATUS_INVALID_PARAMETER;
    }
    
    /* A file of an NT drive: its data is read in (tmfs_host.c) */
    if (Dentry->Inode->FileType == TMFS_FILE_REGULAR && Dentry->Inode->Host)
    {
        NTSTATUS Status = TmfsHostOpen(Dentry);

        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
    }

    if (Dentry->Inode->FileType == TMFS_FILE_REGULAR && Dentry->Inode->DevType != 0 &&
        TmfsOpenRefreshHook != NULL)
    {
        if ((Dentry->Inode->DevType & TMFS_DEV_GENERATED) && (Flags & 3) != 0)
        {
            ExAcquireFastMutex(&Dentry->Inode->Lock);
            Dentry->Inode->DevType = 0;
            ExReleaseFastMutex(&Dentry->Inode->Lock);
        }
        else
        {
            TmfsOpenRefreshHook(Dentry);
        }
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
        if (Dentry->Inode->FileType == TMFS_FILE_REGULAR && Dentry->Inode->Host)
        {
            Dentry->Inode->HostOpens--;
        }
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Initialize file structure */
    RtlZeroMemory(NewFile, sizeof(TMFS_FILE));
    NewFile->Inode = TmfsReferenceInode(Dentry->Inode);
    NewFile->Dentry = Dentry;
    TmfsReferenceDentry(Dentry);
    NewFile->Flags = Flags;
    NewFile->Offset = 0;
    NewFile->DirCurrent = NULL;
    NewFile->RefCount = 1;
    
    /* Handle PTY devices specially */
    if (Dentry->Inode->FileType == TMFS_FILE_CHARDEV)
    {
        if (Dentry->Inode->DevType == TMFS_DEV_PTMX)
        {
            /* Opening /dev/ptmx creates a new PTY pair */
            /* Get superblock from dentry */
            /* We need to walk up to find the root to get superblock */
            /* For now, assume we can get it from the inode */
            /* This is a simplification - in reality we'd need to pass superblock */
            
            /* For now, just mark as PTY master without creating pair yet */
            /* The pair will be created when first accessed */
            NewFile->IsPtyMaster = TRUE;
            NewFile->PtyContext = NULL;
            
            DPRINT1("TMFS: Opened /dev/ptmx as PTY master\n");
        }
        else if (Dentry->Inode->DevType == TMFS_DEV_PTS)
        {
            /* Opening /dev/pts/N - find existing PTY pair */
            NewFile->IsPtySlave = TRUE;
            NewFile->PtyContext = NULL;
            
            DPRINT1("TMFS: Opened /dev/pts as PTY slave\n");
        }
    }
    
    *File = NewFile;
    
    DPRINT("TMFS: Opened file '%s' (inode=%lu, flags=0x%x)\n",
           Dentry->Name ? Dentry->Name : "(null)",
           Dentry->Inode->InodeNumber, Flags);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsCloseFile
 * 
 * Close a file and release resources.
 */
VOID
TmfsCloseFile(
    _In_ PTMFS_FILE File)
{
    if (File == NULL)
    {
        return;
    }
    
    if (InterlockedDecrement(&File->RefCount) > 0)
    {
        return;
    }

    DPRINT("TMFS: Closing file (inode=%lu)\n",
           File->Inode ? File->Inode->InodeNumber : 0);

    if (TmfsNotifyCloseHook != NULL)
    {
        TmfsNotifyCloseHook(File);
    }
    if (TmfsFileFinalHook != NULL)
    {
        TmfsFileFinalHook(File);
    }
    if (TmfsGeneratedWriteHook != NULL && (File->Flags & 3) != 0 && File->Inode != NULL &&
        File->Inode->FileType == TMFS_FILE_REGULAR && File->Inode->DevType != 0)
    {
        TmfsGeneratedWriteHook(File);
    }
    
    if (File->IsPipeReadEnd || File->IsPipeWriteEnd)
    {
        TmfsClosePipeEnd(File);
    }

    /* Handle PTY cleanup */
    if (File->IsPtyMaster || File->IsPtySlave)
    {
        TmfsClosePty(File);
    }

    /* A file of an NT drive: written back, its data dropped with the last opener */
    if (File->Inode != NULL && File->Inode->Host && File->Inode->FileType == TMFS_FILE_REGULAR &&
        File->SpecialType == 0)
    {
        TmfsHostClose(File);
    }

    /* Personality-owned object (epoll, timerfd, signalfd, socket) */
    if (File->SpecialClose != NULL)
    {
        File->SpecialClose(File);
    }
    
    /* Release inode reference */
    if (File->Inode != NULL)
    {
        TmfsDereferenceInode(File->Inode);
    }
    
    /* Release dentry reference */
    if (File->Dentry != NULL)
    {
        /* Frees the dentry if the file was unlinked while it was open */
        TmfsDereferenceDentry(File->Dentry);
    }
    
    if (File->IsPipeReadEnd || File->IsPipeWriteEnd)
    {
        ExFreePoolWithTag(File, 'FpmT');
    }
    else
    {
        ExFreePoolWithTag(File, 'FfmT');
    }
}

/*
 * TmfsReadFile
 * 
 * Read data from a file.
 */
NTSTATUS
TmfsReadFile(
    _In_ PTMFS_FILE File,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead)
{
    ULONG BytesToRead;
    
    if (File == NULL || Buffer == NULL || BytesRead == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    *BytesRead = 0;
    
    /* Check if it's a device file */
    if (File->Inode->FileType == TMFS_FILE_BLOCKDEV && File->Inode->DevType == TMFS_DEV_DISK)
    {
        NTSTATUS Status = TmfsDiskRead(File, Buffer, Length, BytesRead);

        return (Status == STATUS_END_OF_FILE) ? STATUS_SUCCESS : Status;
    }
    if (File->Inode->FileType == TMFS_FILE_CHARDEV ||
        File->Inode->FileType == TMFS_FILE_BLOCKDEV)
    {
        return TmfsReadDevice(File, Buffer, Length, BytesRead);
    }
    
    /* Check if it's a regular file */
    if (File->Inode->FileType != TMFS_FILE_REGULAR)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if read is allowed */
    if ((File->Flags & 3) == 1)  /* O_WRONLY */
    {
        return STATUS_ACCESS_DENIED;
    }
    
    ExAcquireFastMutex(&File->Inode->Lock);
    if (File->Offset >= File->Inode->Size)
    {
        ExReleaseFastMutex(&File->Inode->Lock);
        return STATUS_END_OF_FILE;
    }

    BytesToRead = Length;
    if (File->Offset + BytesToRead > File->Inode->Size)
    {
        BytesToRead = (ULONG)(File->Inode->Size - File->Offset);
    }

    if (File->Inode->Data != NULL && BytesToRead > 0)
    {
        __try
        {
            RtlCopyMemory(Buffer, (PUCHAR)File->Inode->Data + File->Offset, BytesToRead);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            ExReleaseFastMutex(&File->Inode->Lock);
            return STATUS_ACCESS_VIOLATION;
        }
        File->Offset += BytesToRead;
        *BytesRead = BytesToRead;
    }
    ExReleaseFastMutex(&File->Inode->Lock);

    return STATUS_SUCCESS;
}

/*
 * TmfsWriteFile
 * 
 * Write data to a file.
 */
NTSTATUS
TmfsWriteFile(
    _In_ PTMFS_FILE File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesWritten)
{
    ULONG BytesToWrite;
    
    if (File == NULL || Buffer == NULL || BytesWritten == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    *BytesWritten = 0;
    
    /* Check if it's a device file */
    if (File->Inode->FileType == TMFS_FILE_CHARDEV ||
        File->Inode->FileType == TMFS_FILE_BLOCKDEV)
    {
        return TmfsWriteDevice(File, Buffer, Length, BytesWritten);
    }
    
    /* Check if it's a regular file */
    if (File->Inode->FileType != TMFS_FILE_REGULAR)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if write is allowed */
    if ((File->Flags & 3) == 0)  /* O_RDONLY */
    {
        return STATUS_ACCESS_DENIED;
    }

    /* A /sys uevent file: the write is a device event (tmfs_sysfs.c) */
    if (File->Inode->DevType == TMFS_DEV_SYS_UEVENT)
    {
        return (TmfsUeventWriteHook != NULL) ? TmfsUeventWriteHook(File, Buffer, Length, BytesWritten)
                                             : STATUS_NOT_SUPPORTED;
    }
    
    ExAcquireFastMutex(&File->Inode->Lock);
    if (File->Flags & 0x400)
    {
        File->Offset = File->Inode->Size;
    }

    BytesToWrite = Length;
    if (File->Inode->Seals & (TMFS_SEAL_WRITE | TMFS_SEAL_FUTURE_WRITE))
    {
        ExReleaseFastMutex(&File->Inode->Lock);
        return TMFS_STATUS_SEALED;
    }
    if ((File->Inode->Seals & TMFS_SEAL_GROW) && File->Offset + BytesToWrite > File->Inode->Size)
    {
        ExReleaseFastMutex(&File->Inode->Lock);
        return TMFS_STATUS_SEALED;
    }
    if (File->Offset > 0xFFFFF000ULL || BytesToWrite > 0xFFFFF000ULL - File->Offset)
    {
        ExReleaseFastMutex(&File->Inode->Lock);
        return STATUS_DISK_FULL;
    }
    if (File->Offset + BytesToWrite > File->Inode->DataCapacity)
    {
        ULONG64 Wanted = (ULONG64)File->Inode->DataCapacity * 2;
        NTSTATUS Status;

        if (Wanted < File->Offset + BytesToWrite)
        {
            Wanted = File->Offset + BytesToWrite;
        }
        Status = TmfsReserveLocked(File->Inode, min(Wanted, 0xFFFFF000ULL));
        if (!NT_SUCCESS(Status))
        {
            ExReleaseFastMutex(&File->Inode->Lock);
            return Status;
        }
    }
    if (File->Offset > File->Inode->Size)
    {
        RtlZeroMemory((PUCHAR)File->Inode->Data + File->Inode->Size, (SIZE_T)(File->Offset - File->Inode->Size));
    }

    __try
    {
        RtlCopyMemory((PUCHAR)File->Inode->Data + File->Offset, Buffer, BytesToWrite);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ExReleaseFastMutex(&File->Inode->Lock);
        return STATUS_ACCESS_VIOLATION;
    }

    File->Offset += BytesToWrite;
    *BytesWritten = BytesToWrite;
    if (File->Offset > File->Inode->Size)
    {
        File->Inode->Size = (ULONG)File->Offset;
        File->Inode->DataSize = (ULONG)File->Offset;
    }
    File->Inode->Mtime = (ULONG)(KeQueryInterruptTime() / 10000000ULL);
    File->Inode->StoreDirty = TRUE;
    ExReleaseFastMutex(&File->Inode->Lock);

    return STATUS_SUCCESS;
}

NTSTATUS
TmfsReserveLocked(
    _Inout_ PTMFS_INODE Inode,
    _In_ ULONG64 Capacity)
{
    ULONG NewCapacity;
    PVOID NewData;

    if (Capacity <= Inode->DataCapacity)
    {
        return STATUS_SUCCESS;
    }
    if (Capacity > 0xFFFFF000ULL)
    {
        return STATUS_DISK_FULL;
    }
    NewCapacity = (ULONG)((Capacity + PAGE_SIZE - 1) & ~(ULONG64)(PAGE_SIZE - 1));

    if (Inode->Section != NULL)
    {
        SIZE_T ViewSize = NewCapacity;
        NTSTATUS Status = MmTmExtendSection(Inode->Section, NewCapacity);

        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
        NewData = NULL;
        Status = MmMapViewInSystemSpace(Inode->Section, &NewData, &ViewSize);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
        MmUnmapViewInSystemSpace(Inode->Data);
        Inode->Data = NewData;
        Inode->DataCapacity = NewCapacity;
        return STATUS_SUCCESS;
    }

    NewData = ExAllocatePoolWithTag(NonPagedPool, NewCapacity, 'DfmT');
    if (NewData == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (Inode->Data != NULL)
    {
        RtlCopyMemory(NewData, Inode->Data, Inode->DataSize);
        ExFreePoolWithTag(Inode->Data, 'DfmT');
    }
    RtlZeroMemory((PUCHAR)NewData + Inode->DataSize, NewCapacity - Inode->DataSize);
    Inode->Data = NewData;
    Inode->DataCapacity = NewCapacity;
    return STATUS_SUCCESS;
}

NTSTATUS
TmfsGetFileSection(
    _Inout_ PTMFS_INODE Inode,
    _In_ ULONG64 MinimumCapacity,
    _Out_ PVOID *Section)
{
    NTSTATUS Status = STATUS_SUCCESS;

    *Section = NULL;
    if (Inode->FileType != TMFS_FILE_REGULAR || Inode->DevType != 0)
    {
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    ExAcquireFastMutex(&Inode->Lock);
    if (Inode->Section == NULL)
    {
        OBJECT_ATTRIBUTES Attributes;
        LARGE_INTEGER MaximumSize;
        HANDLE Handle;
        PVOID Object = NULL, View = NULL;
        ULONG64 Capacity = max(max((ULONG64)Inode->DataCapacity, (ULONG64)Inode->Size), MinimumCapacity);
        SIZE_T ViewSize;

        if (Capacity > 0xFFFFF000ULL)
        {
            ExReleaseFastMutex(&Inode->Lock);
            return STATUS_DISK_FULL;
        }
        Capacity = (Capacity + PAGE_SIZE - 1) & ~(ULONG64)(PAGE_SIZE - 1);
        if (Capacity == 0)
        {
            Capacity = PAGE_SIZE;
        }
        InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        MaximumSize.QuadPart = (LONGLONG)Capacity;
        Status = ZwCreateSection(&Handle, SECTION_ALL_ACCESS, &Attributes, &MaximumSize, PAGE_EXECUTE_READWRITE,
                                 SEC_COMMIT, NULL);
        if (NT_SUCCESS(Status))
        {
            Status = ObReferenceObjectByHandle(Handle, SECTION_ALL_ACCESS, MmSectionObjectType, KernelMode,
                                               &Object, NULL);
            ZwClose(Handle);
        }
        if (NT_SUCCESS(Status))
        {
            ViewSize = (SIZE_T)Capacity;
            Status = MmMapViewInSystemSpace(Object, &View, &ViewSize);
            if (!NT_SUCCESS(Status))
            {
                ObDereferenceObject(Object);
            }
        }
        if (!NT_SUCCESS(Status))
        {
            ExReleaseFastMutex(&Inode->Lock);
            return Status;
        }
        if (Inode->Data != NULL)
        {
            RtlCopyMemory(View, Inode->Data, min(Inode->DataSize, Inode->Size));
            ExFreePoolWithTag(Inode->Data, 'DfmT');
        }
        Inode->Data = View;
        Inode->DataSize = Inode->Size;
        Inode->DataCapacity = (ULONG)Capacity;
        Inode->Section = Object;
    }
    else
    {
        Status = TmfsReserveLocked(Inode, MinimumCapacity);
    }
    if (NT_SUCCESS(Status))
    {
        ObReferenceObject(Inode->Section);
        *Section = Inode->Section;
    }
    ExReleaseFastMutex(&Inode->Lock);
    return Status;
}

/*
 * TmfsSeekFile
 * 
 * Seek to a position in a file.
 */
NTSTATUS
TmfsSeekFile(
    _In_ PTMFS_FILE File,
    _In_ LONG64 Offset,
    _In_ ULONG Origin,
    _Out_ PULONG64 NewOffset)
{
    LONG64 NewPos;
    
    if (File == NULL || NewOffset == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Calculate new position based on origin */
    switch (Origin)
    {
        case 0:  /* SEEK_SET */
            NewPos = Offset;
            break;
            
        case 1:  /* SEEK_CUR */
            NewPos = (LONG64)File->Offset + Offset;
            break;
            
        case 2:  /* SEEK_END */
            NewPos = (LONG64)((File->Inode->FileType == TMFS_FILE_BLOCKDEV && File->Inode->DevType == TMFS_DEV_DISK) ?
                              TmfsDiskSize(File->Inode) : File->Inode->Size) + Offset;
            break;
            
        default:
            return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if new position is valid */
    if (NewPos < 0)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    File->Offset = (ULONG64)NewPos;
    *NewOffset = File->Offset;
    
    DPRINT("TMFS: Seek to offset %llu\n", File->Offset);
    
    return STATUS_SUCCESS;
}
