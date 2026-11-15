/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmfs/tmfs_pty.c
 * PURPOSE:         TimeOS In-Memory Filesystem - PTY (Pseudo-Terminal) Operations
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
#define NDEBUG
#include <debug.h>

/* Simple atoi implementation for PTY index parsing */
static int atoi(const char *str)
{
    int result = 0;
    int sign = 1;
    
    while (*str == ' ' || *str == '\t')
    {
        str++;
    }
    
    if (*str == '-')
    {
        sign = -1;
        str++;
    }
    else if (*str == '+')
    {
        str++;
    }
    
    while (*str >= '0' && *str <= '9')
    {
        result = result * 10 + (*str - '0');
        str++;
    }
    
    return sign * result;
}

/* Global PTY list and counter */
static LIST_ENTRY TmPtyListHead;
static FAST_MUTEX TmPtyListLock;
static ULONG TmNextPtyIndex = 0;
static BOOLEAN TmPtyInitialized = FALSE;

/*
 * TmfsInitializePtySystem
 * 
 * Initialize the PTY subsystem.
 */
static NTSTATUS
TmfsInitializePtySystem(VOID)
{
    if (TmPtyInitialized)
    {
        return STATUS_SUCCESS;
    }
    
    InitializeListHead(&TmPtyListHead);
    ExInitializeFastMutex(&TmPtyListLock);
    TmNextPtyIndex = 0;
    TmPtyInitialized = TRUE;
    
    DPRINT1("TMFS PTY: PTY subsystem initialized\n");
    
    return STATUS_SUCCESS;
}

/*
 * TmPtyInitializeTermios
 * 
 * Initialize termios structure with default Linux settings.
 */
static VOID
TmPtyInitializeTermios(
    _In_ PTERMIO Termios)
{
    RtlZeroMemory(Termios, sizeof(TERMIO));
    
    /* Set default flags */
    Termios->c_iflag = TERMIOS_DEFAULT_IFLAG;
    Termios->c_oflag = TERMIOS_DEFAULT_OFLAG;
    Termios->c_cflag = TERMIOS_DEFAULT_CFLAG;
    Termios->c_lflag = TERMIOS_DEFAULT_LFLAG;
    
    /* Set default control characters */
    Termios->c_cc[VINTR] = 0x03;    /* ^C */
    Termios->c_cc[VQUIT] = 0x1C;    /* ^\ */
    Termios->c_cc[VERASE] = 0x7F;   /* DEL */
    Termios->c_cc[VKILL] = 0x15;    /* ^U */
    Termios->c_cc[VEOF] = 0x04;     /* ^D */
    Termios->c_cc[VTIME] = 0;       /* No timeout */
    Termios->c_cc[VMIN] = 1;        /* Minimum 1 character */
    Termios->c_cc[VSWTC] = 0;       /* No switch */
    Termios->c_cc[VSTART] = 0x11;   /* ^Q */
    Termios->c_cc[VSTOP] = 0x13;    /* ^S */
    Termios->c_cc[VSUSP] = 0x1A;    /* ^Z */
    Termios->c_cc[VEOL] = 0;        /* No EOL */
    Termios->c_cc[VREPRINT] = 0x12; /* ^R */
    Termios->c_cc[VDISCARD] = 0x0F; /* ^O */
    Termios->c_cc[VWERASE] = 0x17;  /* ^W */
    Termios->c_cc[VLNEXT] = 0x16;   /* ^V */
    Termios->c_cc[VEOL2] = 0;       /* No EOL2 */
}

/*
 * TmPtyCheckFlowControl
 * 
 * Check and handle XON/XOFF flow control.
 * Returns TRUE if character should be processed, FALSE if it's a flow control char.
 */
static BOOLEAN
TmPtyCheckFlowControl(
    _In_ PTMFS_PTY_PAIR Pair,
    _In_ UCHAR Char,
    _In_ BOOLEAN IsInput)
{
    PTERMIO Termios = &Pair->Termios;
    
    if (IsInput && (Termios->c_iflag & IXON))
    {
        /* Check for XOFF (stop) */
        if (Char == Termios->c_cc[VSTOP])
        {
            Pair->OutputStopped = TRUE;
            DPRINT1("TMFS PTY: XOFF received, output stopped\n");
            return FALSE;
        }
        
        /* Check for XON (start) */
        if (Char == Termios->c_cc[VSTART])
        {
            Pair->OutputStopped = FALSE;
            KeSetEvent(&Pair->OutputEvent, 0, FALSE);
            DPRINT1("TMFS PTY: XON received, output resumed\n");
            return FALSE;
        }
        
        /* IXANY: any character restarts output */
        if ((Termios->c_iflag & IXANY) && Pair->OutputStopped)
        {
            Pair->OutputStopped = FALSE;
            KeSetEvent(&Pair->OutputEvent, 0, FALSE);
        }
    }
    
    return TRUE;
}

/*
 * TmPtyHandleSpecialChar
 * 
 * Handle special characters in canonical mode.
 * Returns TRUE if character was handled, FALSE if it should be added to buffer.
 */
static BOOLEAN
TmPtyHandleSpecialChar(
    _In_ PTMFS_PTY_PAIR Pair,
    _In_ UCHAR Char,
    _In_ BOOLEAN IsMaster)
{
    PTERMIO Termios = &Pair->Termios;
    BOOLEAN Handled = FALSE;
    
    /* Only process special chars in canonical mode */
    if (!(Termios->c_lflag & ICANON))
    {
        return FALSE;
    }
    
    /* Check for EOF */
    if (Char == Termios->c_cc[VEOF])
    {
        /* EOF: flush canonical buffer to input buffer */
        if (Pair->CanonicalBufferPos > 0)
        {
            /* Copy canonical buffer to input buffer */
            RtlCopyMemory(
                (PUCHAR)Pair->InputBuffer + Pair->InputBufferWritePos,
                Pair->CanonicalBuffer,
                Pair->CanonicalBufferPos
            );
            Pair->InputBufferWritePos = (Pair->InputBufferWritePos + Pair->CanonicalBufferPos) % Pair->InputBufferSize;
            Pair->CanonicalBufferPos = 0;
            
            /* Signal that input is available */
            KeSetEvent(&Pair->InputEvent, 0, FALSE);
        }
        Handled = TRUE;
    }
    /* Check for ERASE */
    else if (Char == Termios->c_cc[VERASE])
    {
        if (Pair->CanonicalBufferPos > 0)
        {
            Pair->CanonicalBufferPos--;
            
            /* Echo erase sequence if ECHOE is set */
            if ((Termios->c_lflag & ECHO) && (Termios->c_lflag & ECHOE))
            {
                /* BS-SP-BS sequence */
                UCHAR EraseSeq[3] = {0x08, 0x20, 0x08};
                RtlCopyMemory(
                    (PUCHAR)Pair->OutputBuffer + Pair->OutputBufferWritePos,
                    EraseSeq,
                    3
                );
                Pair->OutputBufferWritePos = (Pair->OutputBufferWritePos + 3) % Pair->OutputBufferSize;
                KeSetEvent(&Pair->OutputEvent, 0, FALSE);
            }
        }
        Handled = TRUE;
    }
    /* Check for KILL */
    else if (Char == Termios->c_cc[VKILL])
    {
        /* Clear canonical buffer */
        Pair->CanonicalBufferPos = 0;
        
        /* Echo kill sequence if ECHOK is set */
        if ((Termios->c_lflag & ECHO) && (Termios->c_lflag & ECHOK))
        {
            /* Echo NL */
            ((PUCHAR)Pair->OutputBuffer)[Pair->OutputBufferWritePos] = '\n';
            Pair->OutputBufferWritePos = (Pair->OutputBufferWritePos + 1) % Pair->OutputBufferSize;
            KeSetEvent(&Pair->OutputEvent, 0, FALSE);
        }
        Handled = TRUE;
    }
    /* Check for WERASE (word erase) */
    else if ((Termios->c_lflag & IEXTEN) && Char == Termios->c_cc[VWERASE])
    {
        /* Erase last word */
        BOOLEAN InWord = FALSE;
        while (Pair->CanonicalBufferPos > 0)
        {
            UCHAR c = Pair->CanonicalBuffer[Pair->CanonicalBufferPos - 1];
            if (c == ' ' || c == '\t')
            {
                if (InWord) break;
            }
            else
            {
                InWord = TRUE;
            }
            Pair->CanonicalBufferPos--;
        }
        
        /* Echo erase */
        if (Termios->c_lflag & ECHO)
        {
            UCHAR EraseSeq[3] = {0x08, 0x20, 0x08};
            RtlCopyMemory(
                (PUCHAR)Pair->OutputBuffer + Pair->OutputBufferWritePos,
                EraseSeq,
                3
            );
            Pair->OutputBufferWritePos = (Pair->OutputBufferWritePos + 3) % Pair->OutputBufferSize;
            KeSetEvent(&Pair->OutputEvent, 0, FALSE);
        }
        Handled = TRUE;
    }
    /* Check for REPRINT */
    else if ((Termios->c_lflag & IEXTEN) && Char == Termios->c_cc[VREPRINT])
    {
        /* Reprint canonical buffer */
        if (Termios->c_lflag & ECHO)
        {
            /* Echo ^R and newline */
            ((PUCHAR)Pair->OutputBuffer)[Pair->OutputBufferWritePos] = '^';
            Pair->OutputBufferWritePos = (Pair->OutputBufferWritePos + 1) % Pair->OutputBufferSize;
            ((PUCHAR)Pair->OutputBuffer)[Pair->OutputBufferWritePos] = 'R';
            Pair->OutputBufferWritePos = (Pair->OutputBufferWritePos + 1) % Pair->OutputBufferSize;
            ((PUCHAR)Pair->OutputBuffer)[Pair->OutputBufferWritePos] = '\n';
            Pair->OutputBufferWritePos = (Pair->OutputBufferWritePos + 1) % Pair->OutputBufferSize;
            
            /* Echo canonical buffer */
            if (Pair->CanonicalBufferPos > 0)
            {
                RtlCopyMemory(
                    (PUCHAR)Pair->OutputBuffer + Pair->OutputBufferWritePos,
                    Pair->CanonicalBuffer,
                    Pair->CanonicalBufferPos
                );
                Pair->OutputBufferWritePos = (Pair->OutputBufferWritePos + Pair->CanonicalBufferPos) % Pair->OutputBufferSize;
            }
            KeSetEvent(&Pair->OutputEvent, 0, FALSE);
        }
        Handled = TRUE;
    }
    
    return Handled;
}

/*
 * TmPtyProcessInput
 * 
 * Process input characters with line discipline.
 */
static NTSTATUS
TmPtyProcessInput(
    _In_ PTMFS_PTY_PAIR Pair,
    _In_ PUCHAR Data,
    _In_ ULONG Length)
{
    PTERMIO Termios = &Pair->Termios;
    ULONG i;
    
    ExAcquireFastMutex(&Pair->Lock);
    
    for (i = 0; i < Length; i++)
    {
        UCHAR Char = Data[i];
        
        /* Check flow control */
        if (!TmPtyCheckFlowControl(Pair, Char, TRUE))
        {
            continue;
        }
        
        /* Input mode processing */
        if (Termios->c_iflag & ISTRIP)
        {
            Char &= 0x7F;  /* Strip 8th bit */
        }
        
        if (Termios->c_iflag & INLCR)
        {
            if (Char == '\n') Char = '\r';
        }
        else if (Termios->c_iflag & ICRNL)
        {
            if (Char == '\r') Char = '\n';
        }
        
        if ((Termios->c_iflag & IGNCR) && Char == '\r')
        {
            continue;
        }
        
        /* Handle special characters */
        if (TmPtyHandleSpecialChar(Pair, Char, TRUE))
        {
            continue;
        }
        
        /* Add to canonical buffer or directly to input buffer */
        if (Termios->c_lflag & ICANON)
        {
            /* Canonical mode: buffer until newline */
            if (Pair->CanonicalBufferPos < Pair->CanonicalBufferSize)
            {
                Pair->CanonicalBuffer[Pair->CanonicalBufferPos++] = Char;
                
                /* Check for newline or EOF */
                if (Char == '\n' || Char == Termios->c_cc[VEOL])
                {
                    /* Flush canonical buffer to input buffer */
                    if (Pair->InputBufferWritePos + Pair->CanonicalBufferPos <= Pair->InputBufferSize)
                    {
                        RtlCopyMemory(
                            (PUCHAR)Pair->InputBuffer + Pair->InputBufferWritePos,
                            Pair->CanonicalBuffer,
                            Pair->CanonicalBufferPos
                        );
                        Pair->InputBufferWritePos = (Pair->InputBufferWritePos + Pair->CanonicalBufferPos) % Pair->InputBufferSize;
                        Pair->CanonicalBufferPos = 0;
                        
                        /* Signal that input is available */
                        KeSetEvent(&Pair->InputEvent, 0, FALSE);
                    }
                }
            }
        }
        else
        {
            /* Raw mode: add directly to input buffer */
            if (Pair->InputBufferWritePos < Pair->InputBufferSize)
            {
                ((PUCHAR)Pair->InputBuffer)[Pair->InputBufferWritePos++] = Char;
                KeSetEvent(&Pair->InputEvent, 0, FALSE);
            }
        }
        
        /* Echo if enabled */
        if (Termios->c_lflag & ECHO)
        {
            /* Echo control characters as ^X if ECHOCTL is set */
            if ((Termios->c_lflag & ECHOCTL) && Char < 0x20 && Char != '\n' && Char != '\t')
            {
                if (Pair->OutputBufferWritePos + 1 < Pair->OutputBufferSize)
                {
                    ((PUCHAR)Pair->OutputBuffer)[Pair->OutputBufferWritePos++] = '^';
                    ((PUCHAR)Pair->OutputBuffer)[Pair->OutputBufferWritePos++] = Char + '@';
                }
            }
            else
            {
                if (Pair->OutputBufferWritePos < Pair->OutputBufferSize)
                {
                    ((PUCHAR)Pair->OutputBuffer)[Pair->OutputBufferWritePos++] = Char;
                }
            }
            KeSetEvent(&Pair->OutputEvent, 0, FALSE);
        }
    }
    
    ExReleaseFastMutex(&Pair->Lock);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsCreatePtyPair
 * 
 * Create a new PTY master/slave pair.
 */
NTSTATUS
TmfsCreatePtyPair(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY PtsDir,
    _Out_ PTMFS_PTY_PAIR *PtyPair)
{
    PTMFS_PTY_PAIR Pair;
    NTSTATUS Status;
    CHAR SlaveName[16];
    
    if (Superblock == NULL || PtsDir == NULL || PtyPair == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Initialize PTY system if needed */
    Status = TmfsInitializePtySystem();
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    
    /* Allocate PTY pair structure */
    Pair = ExAllocatePoolWithTag(NonPagedPool, sizeof(TMFS_PTY_PAIR), 'PtpT');
    if (Pair == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    RtlZeroMemory(Pair, sizeof(TMFS_PTY_PAIR));
    
    /* Assign PTY index */
    ExAcquireFastMutex(&TmPtyListLock);
    Pair->PtyIndex = TmNextPtyIndex++;
    ExReleaseFastMutex(&TmPtyListLock);
    
    /* Initialize terminal line discipline */
    TmPtyInitializeTermios(&Pair->Termios);
    Pair->WindowRows = 24;
    Pair->WindowCols = 80;
    Pair->ProcessGroupId = 0;
    Pair->SessionId = 0;
    Pair->InputStopped = FALSE;
    Pair->OutputStopped = FALSE;
    
    /* Allocate input buffer (4KB) */
    Pair->InputBuffer = ExAllocatePoolWithTag(NonPagedPool, 4096, 'PibT');
    if (Pair->InputBuffer == NULL)
    {
        ExFreePoolWithTag(Pair, 'PtpT');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Pair->InputBufferSize = 4096;
    Pair->InputBufferPos = 0;
    Pair->InputBufferWritePos = 0;
    
    /* Allocate output buffer (4KB) */
    Pair->OutputBuffer = ExAllocatePoolWithTag(NonPagedPool, 4096, 'PobT');
    if (Pair->OutputBuffer == NULL)
    {
        ExFreePoolWithTag(Pair->InputBuffer, 'PibT');
        ExFreePoolWithTag(Pair, 'PtpT');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Pair->OutputBufferSize = 4096;
    Pair->OutputBufferPos = 0;
    Pair->OutputBufferWritePos = 0;
    
    /* Allocate canonical buffer (256 bytes for line editing) */
    Pair->CanonicalBuffer = ExAllocatePoolWithTag(NonPagedPool, 256, 'PcbT');
    if (Pair->CanonicalBuffer == NULL)
    {
        ExFreePoolWithTag(Pair->OutputBuffer, 'PobT');
        ExFreePoolWithTag(Pair->InputBuffer, 'PibT');
        ExFreePoolWithTag(Pair, 'PtpT');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Pair->CanonicalBufferSize = 256;
    Pair->CanonicalBufferPos = 0;
    
    /* Initialize synchronization */
    ExInitializeFastMutex(&Pair->Lock);
    KeInitializeEvent(&Pair->InputEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Pair->OutputEvent, SynchronizationEvent, FALSE);
    
    /* Create master file (/dev/ptmx) */
    /* The master file is associated with /dev/ptmx device node */
    /* We'll create it on-demand when /dev/ptmx is opened */
    
    /* Create slave device node (/dev/pts/N) */
    _snprintf(SlaveName, sizeof(SlaveName), "%lu", Pair->PtyIndex);
    
    Status = TmfsCreateDeviceNode(
        Superblock,
        PtsDir,
        SlaveName,
        TMFS_DEV_PTS,
        0620  /* crw--w---- */
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS PTY: Failed to create slave device node: 0x%lx\n", Status);
        ExFreePoolWithTag(Pair->CanonicalBuffer, 'PcbT');
        ExFreePoolWithTag(Pair->OutputBuffer, 'PobT');
        ExFreePoolWithTag(Pair->InputBuffer, 'PibT');
        ExFreePoolWithTag(Pair, 'PtpT');
        return Status;
    }
    
    /* Add to global PTY list */
    ExAcquireFastMutex(&TmPtyListLock);
    InsertTailList(&TmPtyListHead, &Pair->ListEntry);
    ExReleaseFastMutex(&TmPtyListLock);
    
    *PtyPair = Pair;
    
    DPRINT1("TMFS PTY: Created PTY pair %lu\n", Pair->PtyIndex);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsOpenPtyMaster
 * 
 * Open a PTY master device.
 * This creates a new PTY pair and returns the master side.
 */
NTSTATUS
TmfsOpenPtyMaster(
    _In_ PTMFS_FILE MasterFile,
    _Out_ PTMFS_PTY_PAIR *PtyPair)
{
    PTMFS_PTY_PAIR Pair;
    NTSTATUS Status;
    PTMFS_SUPERBLOCK Superblock;
    PTMFS_DENTRY DevDir, PtsDir;
    
    if (MasterFile == NULL || PtyPair == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Get superblock from master file */
    if (MasterFile->Dentry == NULL || MasterFile->Dentry->Parent == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    DevDir = MasterFile->Dentry->Parent;
    
    /* Look up /dev/pts directory */
    PtsDir = TmfsLookupDentry(DevDir, (PCHAR)"pts", 3);
    if (PtsDir == NULL)
    {
        DPRINT1("TMFS PTY: /dev/pts directory not found\n");
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    
    /* Get superblock */
    Superblock = MasterFile->Dentry->Inode->Superblock;
    
    /* Create new PTY pair */
    Status = TmfsCreatePtyPair(Superblock, PtsDir, &Pair);
    
    TmfsDereferenceDentry(PtsDir);
    
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    
    /* Set up master file */
    MasterFile->IsPtyMaster = TRUE;
    MasterFile->PtyContext = Pair;
    Pair->MasterFile = MasterFile;
    
    *PtyPair = Pair;
    
    DPRINT1("TMFS PTY: Opened PTY master, pair %lu\n", Pair->PtyIndex);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsOpenPtySlave
 * 
 * Open a PTY slave device (/dev/pts/N).
 */
NTSTATUS
TmfsOpenPtySlave(
    _In_ PTMFS_FILE SlaveFile,
    _Out_ PTMFS_PTY_PAIR *PtyPair)
{
    PTMFS_PTY_PAIR Pair;
    PLIST_ENTRY Entry;
    ULONG PtyIndex;
    PCHAR Name;
    
    if (SlaveFile == NULL || PtyPair == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Get PTY index from device name */
    if (SlaveFile->Dentry == NULL || SlaveFile->Dentry->Name == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    Name = SlaveFile->Dentry->Name;
    PtyIndex = (ULONG)atoi(Name);
    
    /* Find the PTY pair */
    ExAcquireFastMutex(&TmPtyListLock);
    
    for (Entry = TmPtyListHead.Flink; Entry != &TmPtyListHead; Entry = Entry->Flink)
    {
        Pair = CONTAINING_RECORD(Entry, TMFS_PTY_PAIR, ListEntry);
        
        if (Pair->PtyIndex == PtyIndex)
        {
            /* Found it */
            SlaveFile->IsPtySlave = TRUE;
            SlaveFile->PtyContext = Pair;
            Pair->SlaveFile = SlaveFile;
            
            ExReleaseFastMutex(&TmPtyListLock);
            
            *PtyPair = Pair;
            
            DPRINT1("TMFS PTY: Opened PTY slave %lu\n", PtyIndex);
            
            return STATUS_SUCCESS;
        }
    }
    
    ExReleaseFastMutex(&TmPtyListLock);
    
    DPRINT1("TMFS PTY: PTY slave %lu not found\n", PtyIndex);
    
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/*
 * TmfsReadPty
 * 
 * Read from a PTY device.
 * Master reads from slave's output (what slave wrote).
 * Slave reads from master's input (what master wrote, with line discipline).
 */
NTSTATUS
TmfsReadPty(
    _In_ PTMFS_FILE File,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead)
{
    PTMFS_PTY_PAIR Pair;
    PVOID ReadBuffer;
    ULONG BufferSize;
    ULONG ReadPos;
    ULONG WritePos;
    ULONG AvailableData;
    ULONG BytesToRead;
    
    if (File == NULL || Buffer == NULL || BytesRead == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    Pair = (PTMFS_PTY_PAIR)File->PtyContext;
    if (Pair == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    *BytesRead = 0;
    
    ExAcquireFastMutex(&Pair->Lock);
    
    if (File->IsPtyMaster)
    {
        /* Master reads from output buffer (what slave wrote) */
        ReadBuffer = Pair->OutputBuffer;
        BufferSize = Pair->OutputBufferSize;
        ReadPos = Pair->OutputBufferPos;
        WritePos = Pair->OutputBufferWritePos;
    }
    else if (File->IsPtySlave)
    {
        /* Slave reads from input buffer (what master wrote) */
        ReadBuffer = Pair->InputBuffer;
        BufferSize = Pair->InputBufferSize;
        ReadPos = Pair->InputBufferPos;
        WritePos = Pair->InputBufferWritePos;
    }
    else
    {
        ExReleaseFastMutex(&Pair->Lock);
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Calculate available data in circular buffer */
    if (WritePos >= ReadPos)
    {
        AvailableData = WritePos - ReadPos;
    }
    else
    {
        AvailableData = BufferSize - ReadPos + WritePos;
    }
    
    if (AvailableData > 0)
    {
        /* Calculate how much to read */
        BytesToRead = min(Length, AvailableData);
        
        /* Handle wraparound */
        ULONG FirstChunk = min(BytesToRead, BufferSize - ReadPos);
        RtlCopyMemory(Buffer, (PUCHAR)ReadBuffer + ReadPos, FirstChunk);
        
        if (BytesToRead > FirstChunk)
        {
            RtlCopyMemory(
                (PUCHAR)Buffer + FirstChunk,
                ReadBuffer,
                BytesToRead - FirstChunk
            );
        }
        
        /* Update read position */
        if (File->IsPtyMaster)
        {
            Pair->OutputBufferPos = (ReadPos + BytesToRead) % BufferSize;
        }
        else
        {
            Pair->InputBufferPos = (ReadPos + BytesToRead) % BufferSize;
        }
        
        *BytesRead = BytesToRead;
    }
    else
    {
        /* No data available */
        ExReleaseFastMutex(&Pair->Lock);
        
        /* Wait for data (with timeout) */
        LARGE_INTEGER Timeout;
        Timeout.QuadPart = -10000000LL;  /* 1 second */
        
        if (File->IsPtyMaster)
        {
            KeWaitForSingleObject(&Pair->OutputEvent, UserRequest, UserMode, TRUE, &Timeout);
        }
        else
        {
            KeWaitForSingleObject(&Pair->InputEvent, UserRequest, UserMode, TRUE, &Timeout);
        }
        
        /* Retry read */
        ExAcquireFastMutex(&Pair->Lock);
        
        if (File->IsPtyMaster)
        {
            ReadPos = Pair->OutputBufferPos;
            WritePos = Pair->OutputBufferWritePos;
        }
        else
        {
            ReadPos = Pair->InputBufferPos;
            WritePos = Pair->InputBufferWritePos;
        }
        
        /* Recalculate available data */
        if (WritePos >= ReadPos)
        {
            AvailableData = WritePos - ReadPos;
        }
        else
        {
            AvailableData = BufferSize - ReadPos + WritePos;
        }
        
        if (AvailableData > 0)
        {
            BytesToRead = min(Length, AvailableData);
            
            ULONG FirstChunk = min(BytesToRead, BufferSize - ReadPos);
            RtlCopyMemory(Buffer, (PUCHAR)ReadBuffer + ReadPos, FirstChunk);
            
            if (BytesToRead > FirstChunk)
            {
                RtlCopyMemory(
                    (PUCHAR)Buffer + FirstChunk,
                    ReadBuffer,
                    BytesToRead - FirstChunk
                );
            }
            
            if (File->IsPtyMaster)
            {
                Pair->OutputBufferPos = (ReadPos + BytesToRead) % BufferSize;
            }
            else
            {
                Pair->InputBufferPos = (ReadPos + BytesToRead) % BufferSize;
            }
            
            *BytesRead = BytesToRead;
        }
    }
    
    ExReleaseFastMutex(&Pair->Lock);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsWritePty
 * 
 * Write to a PTY device.
 * Master writes to slave's input (with line discipline processing).
 * Slave writes to master's output.
 */
NTSTATUS
TmfsWritePty(
    _In_ PTMFS_FILE File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesWritten)
{
    PTMFS_PTY_PAIR Pair;
    NTSTATUS Status;
    
    if (File == NULL || Buffer == NULL || BytesWritten == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    Pair = (PTMFS_PTY_PAIR)File->PtyContext;
    if (Pair == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    *BytesWritten = 0;
    
    if (File->IsPtyMaster)
    {
        /* Master writes to slave's input with full line discipline processing */
        Status = TmPtyProcessInput(Pair, (PUCHAR)Buffer, Length);
        if (NT_SUCCESS(Status))
        {
            *BytesWritten = Length;
        }
    }
    else if (File->IsPtySlave)
    {
        /* Slave writes to master's output (no line discipline processing) */
        ExAcquireFastMutex(&Pair->Lock);
        
        /* Check if output is stopped (flow control) */
        if (Pair->OutputStopped)
        {
            ExReleaseFastMutex(&Pair->Lock);
            *BytesWritten = 0;
            return STATUS_SUCCESS;  /* Pretend we wrote nothing */
        }
        
        /* Copy data to output buffer */
        ULONG BytesToWrite = Length;
        ULONG AvailableSpace = Pair->OutputBufferSize - 
            ((Pair->OutputBufferWritePos + Pair->OutputBufferSize - Pair->OutputBufferPos) % Pair->OutputBufferSize);
        
        if (BytesToWrite > AvailableSpace)
        {
            BytesToWrite = AvailableSpace;
        }
        
        if (BytesToWrite > 0)
        {
            /* Handle wraparound */
            ULONG FirstChunk = min(BytesToWrite, Pair->OutputBufferSize - Pair->OutputBufferWritePos);
            RtlCopyMemory(
                (PUCHAR)Pair->OutputBuffer + Pair->OutputBufferWritePos,
                Buffer,
                FirstChunk
            );
            
            if (BytesToWrite > FirstChunk)
            {
                RtlCopyMemory(
                    Pair->OutputBuffer,
                    (PUCHAR)Buffer + FirstChunk,
                    BytesToWrite - FirstChunk
                );
            }
            
            Pair->OutputBufferWritePos = (Pair->OutputBufferWritePos + BytesToWrite) % Pair->OutputBufferSize;
            *BytesWritten = BytesToWrite;
            
            /* Signal master that output is available */
            KeSetEvent(&Pair->OutputEvent, 0, FALSE);
        }
        
        ExReleaseFastMutex(&Pair->Lock);
        Status = STATUS_SUCCESS;
    }
    else
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    
    return Status;
}

/*
 * TmfsClosePty
 * 
 * Close a PTY device.
 */
VOID
TmfsClosePty(
    _In_ PTMFS_FILE File)
{
    PTMFS_PTY_PAIR Pair;
    
    if (File == NULL)
    {
        return;
    }
    
    Pair = (PTMFS_PTY_PAIR)File->PtyContext;
    if (Pair == NULL)
    {
        return;
    }
    
    ExAcquireFastMutex(&Pair->Lock);
    
    /* Clear file reference */
    if (File->IsPtyMaster)
    {
        Pair->MasterFile = NULL;
        File->IsPtyMaster = FALSE;
    }
    else if (File->IsPtySlave)
    {
        Pair->SlaveFile = NULL;
        File->IsPtySlave = FALSE;
    }
    
    File->PtyContext = NULL;
    
    /* If both sides are closed, destroy the PTY pair */
    if (Pair->MasterFile == NULL && Pair->SlaveFile == NULL)
    {
        /* Remove from global list */
        ExAcquireFastMutex(&TmPtyListLock);
        RemoveEntryList(&Pair->ListEntry);
        ExReleaseFastMutex(&TmPtyListLock);
        
        ExReleaseFastMutex(&Pair->Lock);
        
        /* Free resources */
        if (Pair->CanonicalBuffer != NULL)
        {
            ExFreePoolWithTag(Pair->CanonicalBuffer, 'PcbT');
        }
        if (Pair->InputBuffer != NULL)
        {
            ExFreePoolWithTag(Pair->InputBuffer, 'PibT');
        }
        if (Pair->OutputBuffer != NULL)
        {
            ExFreePoolWithTag(Pair->OutputBuffer, 'PobT');
        }
        ExFreePoolWithTag(Pair, 'PtpT');
        
        DPRINT1("TMFS PTY: Destroyed PTY pair\n");
    }
    else
    {
        ExReleaseFastMutex(&Pair->Lock);
    }
}

/*
 * TmfsPtyIoctl
 * 
 * Handle PTY-specific ioctl commands.
 */
NTSTATUS
TmfsPtyIoctl(
    _In_ PTMFS_FILE File,
    _In_ ULONG Request,
    _In_ PVOID Argp,
    _Out_ PULONG Result)
{
    PTMFS_PTY_PAIR Pair;
    
    if (File == NULL || Result == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    Pair = (PTMFS_PTY_PAIR)File->PtyContext;
    if (Pair == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    *Result = 0;
    
    ExAcquireFastMutex(&Pair->Lock);
    
    switch (Request)
    {
        case 0x5413:  /* TIOCGWINSZ - Get window size */
        {
            if (Argp != NULL)
            {
                PUSHORT WinSize = (PUSHORT)Argp;
                WinSize[0] = Pair->WindowRows;
                WinSize[1] = Pair->WindowCols;
            }
            break;
        }
        
        case 0x5414:  /* TIOCSWINSZ - Set window size */
        {
            if (Argp != NULL)
            {
                PUSHORT WinSize = (PUSHORT)Argp;
                Pair->WindowRows = WinSize[0];
                Pair->WindowCols = WinSize[1];
            }
            break;
        }
        
        case 0x5409:  /* TIOCGPGRP - Get foreground process group */
        {
            if (Argp != NULL)
            {
                *(PULONG)Argp = Pair->ProcessGroupId;
            }
            break;
        }
        
        case 0x540A:  /* TIOCSPGRP - Set foreground process group */
        {
            if (Argp != NULL)
            {
                Pair->ProcessGroupId = *(PULONG)Argp;
            }
            break;
        }
        
        case 0x5401:  /* TCGETS - Get terminal attributes */
        {
            if (Argp != NULL)
            {
                __try
                {
                    ProbeForWrite(Argp, sizeof(TERMIO), sizeof(ULONG));
                    RtlCopyMemory(Argp, &Pair->Termios, sizeof(TERMIO));
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    ExReleaseFastMutex(&Pair->Lock);
                    return STATUS_ACCESS_VIOLATION;
                }
            }
            break;
        }
        
        case 0x5402:  /* TCSETS - Set terminal attributes */
        case 0x5403:  /* TCSETSW - Set terminal attributes (wait for output) */
        case 0x5404:  /* TCSETSF - Set terminal attributes (flush input) */
        {
            if (Argp != NULL)
            {
                __try
                {
                    ProbeForRead(Argp, sizeof(TERMIO), sizeof(ULONG));
                    RtlCopyMemory(&Pair->Termios, Argp, sizeof(TERMIO));
                    
                    /* If TCSETSF, flush input buffer */
                    if (Request == 0x5404)
                    {
                        Pair->InputBufferPos = 0;
                        Pair->InputBufferWritePos = 0;
                        Pair->CanonicalBufferPos = 0;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    ExReleaseFastMutex(&Pair->Lock);
                    return STATUS_ACCESS_VIOLATION;
                }
            }
            break;
        }
        
        case 0x540E:  /* TIOCPKT - Set packet mode (for pty masters) */
        {
            /* Accept packet mode setting */
            /* For now, just return success */
            break;
        }
        
        default:
        {
            ExReleaseFastMutex(&Pair->Lock);
            return STATUS_INVALID_PARAMETER;
        }
    }
    
    ExReleaseFastMutex(&Pair->Lock);
    
    return STATUS_SUCCESS;
}
