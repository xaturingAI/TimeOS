/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmfs/tmfs_pipe.c
 * PURPOSE:         TimeOS In-Memory Filesystem - Pipe Support
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
/* O_NONBLOCK as stored in TMFS_FILE.Flags (Linux value) */
#define TMFS_O_NONBLOCK 04000

#define NDEBUG
#include <debug.h>

/*
 * Pipe buffer structure
 */
typedef struct _TMFS_PIPE_BUFFER {
    PUCHAR Data;
    ULONG Size;
    ULONG ReadPos;
    ULONG WritePos;
    ULONG Count;
    FAST_MUTEX Lock;
    KEVENT ReadEvent;
    KEVENT WriteEvent;
    LONG RefCount;          /* open files using the buffer (an O_RDWR FIFO file counts once) */
    ULONG Readers;          /* files open for reading (O_RDONLY or O_RDWR) */
    ULONG Writers;          /* files open for writing (O_WRONLY or O_RDWR) */
    /* FIFOs (tmfs_pipe.c TmfsOpenFifo): how many read and write opens there
     * ever were. A blocking open waits for the other side's count to
     * change, as Linux does, so a partner that opens and closes at once
     * still releases it. */
    ULONG ReaderOpens;
    ULONG WriterOpens;
    KEVENT OpenEvent;       /* notification event, pulsed on every FIFO open */
} TMFS_PIPE_BUFFER, *PTMFS_PIPE_BUFFER;

#define TMFS_PIPE_DEFAULT_SIZE 65536

/*
 * TmfsCreatePipe
 * 
 * Create a pipe and return two file structures (read end and write end).
 */
NTSTATUS
TmfsCreatePipe(
    _Out_ PTMFS_FILE *ReadFile,
    _Out_ PTMFS_FILE *WriteFile,
    _In_ ULONG Flags)
{
    PTMFS_PIPE_BUFFER PipeBuffer;
    PTMFS_FILE ReadEnd = NULL;
    PTMFS_FILE WriteEnd = NULL;
    PTMFS_INODE PipeInode;
    
    DPRINT("TMFS: Creating pipe\n");
    
    /* Allocate pipe buffer */
    PipeBuffer = ExAllocatePoolWithTag(NonPagedPool, sizeof(TMFS_PIPE_BUFFER), 'PpmT');
    if (PipeBuffer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Allocate pipe data buffer */
    PipeBuffer->Data = ExAllocatePoolWithTag(NonPagedPool, TMFS_PIPE_DEFAULT_SIZE, 'DpmT');
    if (PipeBuffer->Data == NULL)
    {
        ExFreePoolWithTag(PipeBuffer, 'PpmT');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    PipeBuffer->Size = TMFS_PIPE_DEFAULT_SIZE;
    PipeBuffer->ReadPos = 0;
    PipeBuffer->WritePos = 0;
    PipeBuffer->Count = 0;
    PipeBuffer->RefCount = 2;  /* One for each end */
    PipeBuffer->Readers = 1;
    PipeBuffer->Writers = 1;
    
    PipeBuffer->ReaderOpens = 1;
    PipeBuffer->WriterOpens = 1;
    ExInitializeFastMutex(&PipeBuffer->Lock);
    KeInitializeEvent(&PipeBuffer->ReadEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&PipeBuffer->WriteEvent, SynchronizationEvent, TRUE);
    KeInitializeEvent(&PipeBuffer->OpenEvent, NotificationEvent, FALSE);
    
    /* Create a pseudo-inode for the pipe */
    PipeInode = TmfsCreateInode(TmfsGlobalSuperblock, TMFS_FILE_REGULAR, 0600);
    if (PipeInode == NULL)
    {
        ExFreePoolWithTag(PipeBuffer->Data, 'DpmT');
        ExFreePoolWithTag(PipeBuffer, 'PpmT');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Store pipe buffer in inode data */
    PipeInode->Data = PipeBuffer;
    
    /* Create read end file */
    ReadEnd = ExAllocatePoolWithTag(NonPagedPool, sizeof(TMFS_FILE), 'FpmT');
    if (ReadEnd == NULL)
    {
        TmfsDereferenceInode(PipeInode);
        ExFreePoolWithTag(PipeBuffer->Data, 'DpmT');
        ExFreePoolWithTag(PipeBuffer, 'PpmT');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    RtlZeroMemory(ReadEnd, sizeof(TMFS_FILE));
    ReadEnd->Inode = TmfsReferenceInode(PipeInode);
    ReadEnd->Dentry = NULL;
    ReadEnd->Flags = Flags & TMFS_O_NONBLOCK;  /* O_RDONLY, and pipe2's O_NONBLOCK */
    ReadEnd->Offset = 0;
    ReadEnd->RefCount = 1;
    ReadEnd->IsPipeReadEnd = TRUE;
    
    /* Create write end file */
    WriteEnd = ExAllocatePoolWithTag(NonPagedPool, sizeof(TMFS_FILE), 'FpmT');
    if (WriteEnd == NULL)
    {
        TmfsCloseFile(ReadEnd);
        TmfsDereferenceInode(PipeInode);
        ExFreePoolWithTag(PipeBuffer->Data, 'DpmT');
        ExFreePoolWithTag(PipeBuffer, 'PpmT');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    RtlZeroMemory(WriteEnd, sizeof(TMFS_FILE));
    WriteEnd->Inode = TmfsReferenceInode(PipeInode);
    WriteEnd->Dentry = NULL;
    WriteEnd->Flags = 1 | (Flags & TMFS_O_NONBLOCK);  /* O_WRONLY, and pipe2's O_NONBLOCK */
    WriteEnd->Offset = 0;
    WriteEnd->RefCount = 1;
    WriteEnd->IsPipeWriteEnd = TRUE;
    
    *ReadFile = ReadEnd;
    *WriteFile = WriteEnd;
    
    DPRINT("TMFS: Pipe created successfully\n");
    
    return STATUS_SUCCESS;
}

/*
 * TmfsReadPipe
 * 
 * Read data from a pipe.
 */
NTSTATUS
TmfsReadPipe(
    _In_ PTMFS_FILE File,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead)
{
    return TmfsReadPipeEx(File, Buffer, Length, 0, BytesRead);
}

/*
 * TmfsReadPipeEx
 *
 * Read with options: TMFS_PIPE_PEEK leaves the data in the pipe,
 * TMFS_PIPE_NONBLOCK does not wait whatever the file's flags say.
 */
NTSTATUS
TmfsReadPipeEx(
    _In_ PTMFS_FILE File,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _In_ ULONG Options,
    _Out_ PULONG BytesRead)
{
    PTMFS_PIPE_BUFFER PipeBuffer;
    ULONG BytesToRead;
    ULONG i;
    NTSTATUS Status;
    
    if (File == NULL || Buffer == NULL || BytesRead == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    *BytesRead = 0;
    
    if (!File->IsPipeReadEnd)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    PipeBuffer = (PTMFS_PIPE_BUFFER)File->Inode->Data;
    if (PipeBuffer == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /*
     * Wait for data. A blocking read waits for as long as a writer exists;
     * the wait is re-armed every 100 ms so a missed wake-up cannot hang it.
     * It ends early with TMFS_STATUS_INTERRUPTED when a signal arrives or the process
     * is being terminated (-EINTR for the caller).
     */
    ExAcquireFastMutex(&PipeBuffer->Lock);
    
    while (PipeBuffer->Count == 0 && (PipeBuffer->Writers != 0))
    {
        LARGE_INTEGER Timeout;

        ExReleaseFastMutex(&PipeBuffer->Lock);
        
        if ((File->Flags & TMFS_O_NONBLOCK) || (Options & TMFS_PIPE_NONBLOCK))
        {
            return STATUS_PIPE_EMPTY;
        }
        Timeout.QuadPart = -1000000LL;  /* 100 ms */
        Status = KeWaitForSingleObject(&PipeBuffer->ReadEvent, UserRequest, UserMode, TRUE, &Timeout);
        if (Status == STATUS_ALERTED || Status == STATUS_USER_APC)
        {
            return TMFS_STATUS_INTERRUPTED;
        }
        
        ExAcquireFastMutex(&PipeBuffer->Lock);
    }
    
    if (PipeBuffer->Count == 0)
    {
        ExReleaseFastMutex(&PipeBuffer->Lock);
        return STATUS_PIPE_BROKEN;  /* EOF */
    }
    
    /* Calculate how much to read */
    BytesToRead = (Length < PipeBuffer->Count) ? Length : PipeBuffer->Count;
    
    /* Copy data from pipe buffer */
    PUCHAR ReadPtr = (PUCHAR)Buffer;
    for (i = 0; i < BytesToRead; i++)
    {
        ReadPtr[i] = PipeBuffer->Data[(PipeBuffer->ReadPos + i) % PipeBuffer->Size];
    }
    if (!(Options & TMFS_PIPE_PEEK))
    {
        PipeBuffer->ReadPos = (PipeBuffer->ReadPos + BytesToRead) % PipeBuffer->Size;
        PipeBuffer->Count -= BytesToRead;

        /* Signal writers that space is available */
        KeSetEvent(&PipeBuffer->WriteEvent, 0, FALSE);
    }
    
    *BytesRead = BytesToRead;
    
    ExReleaseFastMutex(&PipeBuffer->Lock);
    
    DPRINT("TMFS: Read %lu bytes from pipe\n", BytesToRead);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsWritePipe
 * 
 * Write data to a pipe.
 */
NTSTATUS
TmfsWritePipe(
    _In_ PTMFS_FILE File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesWritten)
{
    return TmfsWritePipeEx(File, Buffer, Length, 0, BytesWritten);
}

NTSTATUS
TmfsWritePipeEx(
    _In_ PTMFS_FILE File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _In_ ULONG Options,
    _Out_ PULONG BytesWritten)
{
    PTMFS_PIPE_BUFFER PipeBuffer;
    ULONG BytesToWrite;
    ULONG i;
    NTSTATUS Status;
    
    if (File == NULL || Buffer == NULL || BytesWritten == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    *BytesWritten = 0;
    
    if (!File->IsPipeWriteEnd)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    PipeBuffer = (PTMFS_PIPE_BUFFER)File->Inode->Data;
    if (PipeBuffer == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /*
     * A blocking write returns when everything has been written, like Linux.
     * It returns early with what was written so far if the last reader goes
     * away or a signal arrives (STATUS_PIPE_BROKEN or TMFS_STATUS_INTERRUPTED when
     * nothing was written at all).
     */
    ExAcquireFastMutex(&PipeBuffer->Lock);
    
    for (;;)
    {
        ULONG SpaceAvailable;
        LARGE_INTEGER Timeout;

        if (!(PipeBuffer->Readers != 0))
        {
            ExReleaseFastMutex(&PipeBuffer->Lock);
            return (*BytesWritten != 0) ? STATUS_SUCCESS : STATUS_PIPE_BROKEN;
        }

        SpaceAvailable = PipeBuffer->Size - PipeBuffer->Count;
        if (SpaceAvailable != 0)
        {
            PUCHAR WritePtr = (PUCHAR)Buffer + *BytesWritten;

            BytesToWrite = Length - *BytesWritten;
            if (BytesToWrite > SpaceAvailable)
            {
                BytesToWrite = SpaceAvailable;
            }
            for (i = 0; i < BytesToWrite; i++)
            {
                PipeBuffer->Data[PipeBuffer->WritePos] = WritePtr[i];
                PipeBuffer->WritePos = (PipeBuffer->WritePos + 1) % PipeBuffer->Size;
                PipeBuffer->Count++;
            }
            *BytesWritten += BytesToWrite;

            /* Signal readers that data is available */
            KeSetEvent(&PipeBuffer->ReadEvent, 0, FALSE);

            if (*BytesWritten == Length)
            {
                break;
            }
            continue;
        }

        ExReleaseFastMutex(&PipeBuffer->Lock);

        if ((File->Flags & TMFS_O_NONBLOCK) || (Options & TMFS_PIPE_NONBLOCK))
        {
            return (*BytesWritten != 0) ? STATUS_SUCCESS : STATUS_PIPE_BUSY;
        }
        Timeout.QuadPart = -1000000LL;  /* 100 ms */
        Status = KeWaitForSingleObject(&PipeBuffer->WriteEvent, UserRequest, UserMode, TRUE, &Timeout);
        if (Status == STATUS_ALERTED || Status == STATUS_USER_APC)
        {
            return (*BytesWritten != 0) ? STATUS_SUCCESS : TMFS_STATUS_INTERRUPTED;
        }

        ExAcquireFastMutex(&PipeBuffer->Lock);
    }
    
    ExReleaseFastMutex(&PipeBuffer->Lock);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsClosePipeEnd
 * 
 * Close one end of a pipe.
 */
VOID
TmfsClosePipeEnd(
    _In_ PTMFS_FILE File)
{
    PTMFS_PIPE_BUFFER PipeBuffer;
    PTMFS_INODE Inode;
    BOOLEAN Fifo, Free;

    if (File == NULL || File->Inode == NULL)
    {
        return;
    }
    Inode = File->Inode;
    /* A FIFO's buffer hangs off its inode while anyone has it open; the
     * inode lock keeps a concurrent open from finding it as it goes away */
    Fifo = (Inode->FileType == TMFS_FILE_FIFO);
    if (Fifo)
    {
        ExAcquireFastMutex(&Inode->Lock);
    }
    PipeBuffer = (PTMFS_PIPE_BUFFER)Inode->Data;
    if (PipeBuffer == NULL)
    {
        if (Fifo)
        {
            ExReleaseFastMutex(&Inode->Lock);
        }
        return;
    }

    ExAcquireFastMutex(&PipeBuffer->Lock);
    /* An O_RDWR FIFO file is both ends */
    if (File->IsPipeReadEnd && PipeBuffer->Readers != 0)
    {
        PipeBuffer->Readers--;
    }
    if (File->IsPipeWriteEnd && PipeBuffer->Writers != 0)
    {
        PipeBuffer->Writers--;
    }
    /* Wake writers (no reader left: EPIPE) and readers (no writer: EOF) */
    KeSetEvent(&PipeBuffer->WriteEvent, 0, FALSE);
    KeSetEvent(&PipeBuffer->ReadEvent, 0, FALSE);
    PipeBuffer->RefCount--;
    Free = (PipeBuffer->RefCount == 0);
    ExReleaseFastMutex(&PipeBuffer->Lock);

    if (Free)
    {
        /* Both ends closed (anonymous pipe), or the last opener of a FIFO
         * gone: the data is dropped, as on Linux */
        if (PipeBuffer->Data != NULL)
        {
            ExFreePoolWithTag(PipeBuffer->Data, 'DpmT');
        }
        ExFreePoolWithTag(PipeBuffer, 'PpmT');
        Inode->Data = NULL;
    }
    if (Fifo)
    {
        ExReleaseFastMutex(&Inode->Lock);
    }
}

ULONG
TmfsPipePollEvents(
    _In_ PTMFS_FILE File)
{
    PTMFS_PIPE_BUFFER PipeBuffer;
    ULONG Events = 0;

    if (File == NULL || File->Inode == NULL || File->Inode->Data == NULL)
    {
        return 0x10;
    }

    PipeBuffer = (PTMFS_PIPE_BUFFER)File->Inode->Data;
    ExAcquireFastMutex(&PipeBuffer->Lock);
    if (File->IsPipeReadEnd)
    {
        if (PipeBuffer->Count > 0)
        {
            Events |= 0x1;      /* POLLIN */
        }
        /* POLLHUP with no writer; for a FIFO only once a writer has opened
         * since this file was (File->Offset keeps the count then), as
         * Linux does, so a reader opened before any writer just waits */
        if (PipeBuffer->Writers == 0 &&
            (File->Inode->FileType != TMFS_FILE_FIFO || PipeBuffer->WriterOpens != (ULONG)File->Offset))
        {
            Events |= 0x10;
        }
    }
    if (File->IsPipeWriteEnd)
    {
        if (PipeBuffer->Readers == 0)
        {
            Events |= 0x8;      /* POLLERR */
        }
        else if (PipeBuffer->Count < PipeBuffer->Size)
        {
            Events |= 0x4;      /* POLLOUT */
        }
    }
    ExReleaseFastMutex(&PipeBuffer->Lock);
    return Events;
}

/*
 * TmfsOpenFifo
 *
 * Make File (an open of a FIFO inode) a pipe end, as fifo(7) describes:
 *   O_RDONLY            waits until there is a writer (O_NONBLOCK: does not)
 *   O_WRONLY            waits until there is a reader; O_NONBLOCK with no
 *                       reader fails with STATUS_NO_SUCH_DEVICE (-ENXIO)
 *   O_RDWR              both ends, never waits (Linux; POSIX leaves it open)
 * The buffer is made by the first opener and dropped with the last one.
 * A wait ends early with TMFS_STATUS_INTERRUPTED on a signal.
 */
NTSTATUS
TmfsOpenFifo(
    _Inout_ PTMFS_FILE File,
    _In_ ULONG Flags)
{
    PTMFS_INODE Inode = File->Inode;
    PTMFS_PIPE_BUFFER PipeBuffer;
    ULONG Access = Flags & 3, Partner = 0;
    PULONG PartnerOpens = NULL;
    BOOLEAN NonBlock = (Flags & TMFS_O_NONBLOCK) != 0;

    if (Access == 3)
    {
        return STATUS_INVALID_PARAMETER;
    }
    ExAcquireFastMutex(&Inode->Lock);
    PipeBuffer = (PTMFS_PIPE_BUFFER)Inode->Data;
    if (PipeBuffer == NULL)
    {
        PipeBuffer = ExAllocatePoolWithTag(NonPagedPool, sizeof(TMFS_PIPE_BUFFER), 'PpmT');
        if (PipeBuffer == NULL)
        {
            ExReleaseFastMutex(&Inode->Lock);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(PipeBuffer, sizeof(*PipeBuffer));
        PipeBuffer->Data = ExAllocatePoolWithTag(NonPagedPool, TMFS_PIPE_DEFAULT_SIZE, 'DpmT');
        if (PipeBuffer->Data == NULL)
        {
            ExFreePoolWithTag(PipeBuffer, 'PpmT');
            ExReleaseFastMutex(&Inode->Lock);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        PipeBuffer->Size = TMFS_PIPE_DEFAULT_SIZE;
        ExInitializeFastMutex(&PipeBuffer->Lock);
        KeInitializeEvent(&PipeBuffer->ReadEvent, SynchronizationEvent, FALSE);
        KeInitializeEvent(&PipeBuffer->WriteEvent, SynchronizationEvent, TRUE);
        KeInitializeEvent(&PipeBuffer->OpenEvent, NotificationEvent, FALSE);
        Inode->Data = PipeBuffer;
    }

    ExAcquireFastMutex(&PipeBuffer->Lock);
    if (Access == 1 && NonBlock && PipeBuffer->Readers == 0)
    {
        BOOLEAN Unused = (PipeBuffer->RefCount == 0);

        ExReleaseFastMutex(&PipeBuffer->Lock);
        if (Unused)
        {
            ExFreePoolWithTag(PipeBuffer->Data, 'DpmT');
            ExFreePoolWithTag(PipeBuffer, 'PpmT');
            Inode->Data = NULL;
        }
        ExReleaseFastMutex(&Inode->Lock);
        return STATUS_NO_SUCH_DEVICE;
    }
    if (Access == 0 || Access == 2)
    {
        File->IsPipeReadEnd = TRUE;
        PipeBuffer->Readers++;
        PipeBuffer->ReaderOpens++;
    }
    if (Access == 1 || Access == 2)
    {
        File->IsPipeWriteEnd = TRUE;
        PipeBuffer->Writers++;
        PipeBuffer->WriterOpens++;
    }
    PipeBuffer->RefCount++;
    /* For poll's POLLHUP rule (pipe files have no file position) */
    File->Offset = PipeBuffer->WriterOpens;
    if (Access == 0 && !NonBlock && PipeBuffer->Writers == 0)
    {
        PartnerOpens = &PipeBuffer->WriterOpens;
    }
    else if (Access == 1 && PipeBuffer->Readers == 0)
    {
        PartnerOpens = &PipeBuffer->ReaderOpens;
    }
    if (PartnerOpens != NULL)
    {
        Partner = *PartnerOpens;
    }
    KePulseEvent(&PipeBuffer->OpenEvent, IO_NO_INCREMENT, FALSE);
    /* A reader waiting for data gets its EOF check redone, a writer its EPIPE one */
    KeSetEvent(&PipeBuffer->ReadEvent, 0, FALSE);
    KeSetEvent(&PipeBuffer->WriteEvent, 0, FALSE);
    ExReleaseFastMutex(&PipeBuffer->Lock);
    ExReleaseFastMutex(&Inode->Lock);

    /* Wait for the other side. Re-armed every 100 ms, like the pipe waits,
     * so a missed pulse cannot hang it. The buffer stays: this file holds it. */
    while (PartnerOpens != NULL)
    {
        LARGE_INTEGER Timeout;
        NTSTATUS Status;
        BOOLEAN Arrived;

        ExAcquireFastMutex(&PipeBuffer->Lock);
        Arrived = (*PartnerOpens != Partner);
        ExReleaseFastMutex(&PipeBuffer->Lock);
        if (Arrived)
        {
            break;
        }
        Timeout.QuadPart = -1000000LL;  /* 100 ms */
        Status = KeWaitForSingleObject(&PipeBuffer->OpenEvent, UserRequest, UserMode, TRUE, &Timeout);
        if (Status == STATUS_ALERTED || Status == STATUS_USER_APC)
        {
            TmfsClosePipeEnd(File);
            File->IsPipeReadEnd = FALSE;
            File->IsPipeWriteEnd = FALSE;
            return TMFS_STATUS_INTERRUPTED;
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS
TmfsPipeSize(
    _In_ PTMFS_FILE File,
    _In_ ULONG NewSize,
    _Out_ PULONG Size)
{
    PTMFS_PIPE_BUFFER PipeBuffer;
    PUCHAR Data;
    ULONG i;

    if (File == NULL || (!File->IsPipeReadEnd && !File->IsPipeWriteEnd) || File->Inode == NULL ||
        File->Inode->Data == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }
    PipeBuffer = (PTMFS_PIPE_BUFFER)File->Inode->Data;
    if (NewSize == 0)
    {
        *Size = PipeBuffer->Size;
        return STATUS_SUCCESS;
    }
    Data = ExAllocatePoolWithTag(NonPagedPool, NewSize, 'DpmT');
    if (Data == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    ExAcquireFastMutex(&PipeBuffer->Lock);
    if (PipeBuffer->Count > NewSize)
    {
        ExReleaseFastMutex(&PipeBuffer->Lock);
        ExFreePoolWithTag(Data, 'DpmT');
        return STATUS_DEVICE_BUSY;
    }
    for (i = 0; i < PipeBuffer->Count; i++)
    {
        Data[i] = PipeBuffer->Data[(PipeBuffer->ReadPos + i) % PipeBuffer->Size];
    }
    ExFreePoolWithTag(PipeBuffer->Data, 'DpmT');
    PipeBuffer->Data = Data;
    PipeBuffer->Size = NewSize;
    PipeBuffer->ReadPos = 0;
    PipeBuffer->WritePos = PipeBuffer->Count % NewSize;
    KeSetEvent(&PipeBuffer->WriteEvent, IO_NO_INCREMENT, FALSE);
    ExReleaseFastMutex(&PipeBuffer->Lock);
    *Size = NewSize;
    return STATUS_SUCCESS;
}

/*
 * TmfsPipeDiscard
 *
 * Drop up to Count bytes from the front of the pipe (after a peek).
 */
VOID
TmfsPipeDiscard(
    _In_ PTMFS_FILE File,
    _In_ ULONG Count)
{
    PTMFS_PIPE_BUFFER PipeBuffer;

    if (File == NULL || !File->IsPipeReadEnd || File->Inode == NULL || File->Inode->Data == NULL)
    {
        return;
    }
    PipeBuffer = (PTMFS_PIPE_BUFFER)File->Inode->Data;
    ExAcquireFastMutex(&PipeBuffer->Lock);
    Count = min(Count, PipeBuffer->Count);
    PipeBuffer->ReadPos = (PipeBuffer->ReadPos + Count) % PipeBuffer->Size;
    PipeBuffer->Count -= Count;
    if (Count != 0)
    {
        KeSetEvent(&PipeBuffer->WriteEvent, 0, FALSE);
    }
    ExReleaseFastMutex(&PipeBuffer->Lock);
}

/*
 * TmfsPipeToPipe
 *
 * Move (splice) or copy (tee) bytes from one pipe to another without a
 * user buffer. Waits for data in In and for space in Out unless
 * TMFS_PIPE_NONBLOCK. Returns STATUS_SUCCESS with 0 bytes when In is empty
 * and has no writer; STATUS_PIPE_BROKEN when Out has no reader.
 */
NTSTATUS
TmfsPipeToPipe(
    _In_ PTMFS_FILE In,
    _In_ PTMFS_FILE Out,
    _In_ ULONG Length,
    _In_ ULONG Options,
    _Out_ PULONG Moved)
{
    PTMFS_PIPE_BUFFER Src, Dst, First, Second;
    BOOLEAN NonBlock;

    *Moved = 0;
    if (In == NULL || Out == NULL || !In->IsPipeReadEnd || !Out->IsPipeWriteEnd ||
        In->Inode == NULL || Out->Inode == NULL || In->Inode->Data == NULL || Out->Inode->Data == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    Src = (PTMFS_PIPE_BUFFER)In->Inode->Data;
    Dst = (PTMFS_PIPE_BUFFER)Out->Inode->Data;
    if (Src == Dst)
    {
        return STATUS_INVALID_PARAMETER;
    }
    First = (Src < Dst) ? Src : Dst;
    Second = (Src < Dst) ? Dst : Src;
    NonBlock = (BOOLEAN)((Options & TMFS_PIPE_NONBLOCK) || ((In->Flags | Out->Flags) & TMFS_O_NONBLOCK));

    for (;;)
    {
        PKEVENT WaitOn = NULL;
        NTSTATUS Status = STATUS_SUCCESS;
        LARGE_INTEGER Timeout;
        ULONG Count, i;

        ExAcquireFastMutex(&First->Lock);
        ExAcquireFastMutex(&Second->Lock);
        if (Src->Count == 0)
        {
            if (!(Src->Writers != 0))
            {
                Status = STATUS_END_OF_FILE;
            }
            else
            {
                WaitOn = &Src->ReadEvent;
                Status = STATUS_PIPE_EMPTY;
            }
        }
        else if (!(Dst->Readers != 0))
        {
            Status = STATUS_PIPE_BROKEN;
        }
        else if (Dst->Count == Dst->Size)
        {
            WaitOn = &Dst->WriteEvent;
            Status = STATUS_PIPE_BUSY;
        }
        else
        {
            Count = min(Length, min(Src->Count, Dst->Size - Dst->Count));
            for (i = 0; i < Count; i++)
            {
                Dst->Data[Dst->WritePos] = Src->Data[(Src->ReadPos + i) % Src->Size];
                Dst->WritePos = (Dst->WritePos + 1) % Dst->Size;
            }
            Dst->Count += Count;
            KeSetEvent(&Dst->ReadEvent, 0, FALSE);
            if (!(Options & TMFS_PIPE_PEEK))
            {
                Src->ReadPos = (Src->ReadPos + Count) % Src->Size;
                Src->Count -= Count;
                KeSetEvent(&Src->WriteEvent, 0, FALSE);
            }
            *Moved = Count;
        }
        ExReleaseFastMutex(&Second->Lock);
        ExReleaseFastMutex(&First->Lock);

        if (Status == STATUS_END_OF_FILE)
        {
            return STATUS_SUCCESS;
        }
        if (WaitOn == NULL)
        {
            return Status;
        }
        if (NonBlock)
        {
            return Status;
        }
        Timeout.QuadPart = -1000000LL;  /* 100 ms */
        Status = KeWaitForSingleObject(WaitOn, UserRequest, UserMode, TRUE, &Timeout);
        if (Status == STATUS_ALERTED || Status == STATUS_USER_APC)
        {
            return TMFS_STATUS_INTERRUPTED;
        }
    }
}
