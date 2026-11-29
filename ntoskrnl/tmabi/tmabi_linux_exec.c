/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_exec.c
 * PURPOSE:         Linux personality execve
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/linux-fork.md section 6. Written from execve(2).
 *
 * Order of work:
 *   1. copy the path, argv and envp into kernel memory;
 *   2. find the file in TMFS, check it, read it;
 *      -- every failure up to here returns an errno to the caller --
 *   3. unmap the caller's whole user address space;
 *   4. map the new image and build its stack;
 *   5. point the trap frame at the new entry.
 * A failure in 3 or 4 leaves nothing to return to, so the process is killed
 * with SIGSEGV, as Linux does.
 *
 * Not supported yet: "#!" scripts (-ENOEXEC, shells run those themselves),
 * images outside TMFS, set-user-ID.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_ENOENT       2
#define TM_E2BIG        7
#define TM_ENOEXEC      8
#define TM_ENOMEM       12
#define TM_EACCES       13
#define TM_EFAULT       14
#define TM_EINVAL       22
#define TM_ELOOP        40

#define TM_EXEC_TAG     'xEmT'

/* The initial stack is 1 MiB (TmLinuxSetupStack); keep strings well inside it */
#define TM_EXEC_MAX_STRINGS     (256 * 1024)
#define TM_EXEC_MAX_ENV         4096
#define TM_EXEC_MAX_IMAGE       (64 * 1024 * 1024)

/* "#!" scripts: Linux looks at the first 256 bytes of the file and follows
 * at most 4 interpreters that are scripts themselves (man 2 execve). */
#define TM_EXEC_SCRIPT_LINE     256
#define TM_EXEC_SCRIPT_DEPTH    4

/*
 * Copy a NULL-terminated array of user string pointers into one kernel block
 * of NUL-terminated strings. Offsets, when given, receives the start of each.
 */
static
LONG_PTR
TmLinuxCopyStringArray(
    _In_opt_ PVOID UserArray,
    _In_ ULONG MaxCount,
    _Out_writes_bytes_(BlockSize) PCHAR Block,
    _In_ ULONG BlockSize,
    _Out_ PULONG Used,
    _Out_ PULONG Count,
    _Out_writes_opt_(MaxCount) PULONG Offsets)
{
    ULONG Pos = 0, n = 0;

    *Used = 0;
    *Count = 0;
    if (UserArray == NULL)
    {
        return 0;   /* Linux treats a NULL argv or envp as an empty list */
    }

    __try
    {
        for (;;)
        {
            PCHAR String;
            ULONG Start = Pos;

            ProbeForRead((PUCHAR)UserArray + n * sizeof(PVOID), sizeof(PVOID), 1);
            String = *(PCHAR UNALIGNED *)((PUCHAR)UserArray + n * sizeof(PVOID));
            if (String == NULL)
            {
                break;
            }
            if (n >= MaxCount)
            {
                return -TM_E2BIG;
            }
            for (;;)
            {
                CHAR c;

                if (Pos >= BlockSize)
                {
                    return -TM_E2BIG;
                }
                ProbeForRead(String, 1, 1);
                c = *String++;
                Block[Pos++] = c;
                if (c == '\0')
                {
                    break;
                }
            }
            if (Offsets != NULL)
            {
                Offsets[n] = Start;
            }
            n++;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }

    *Used = Pos;
    *Count = n;
    return 0;
}

/*
 * The file starts with "#!": work out what really has to be executed.
 *
 * First line: "#!" [blanks] interpreter [blanks optional-argument]. The rest
 * of the line after the interpreter is ONE argument, with blanks at its end
 * removed. The new argument list is
 *     interpreter [optional-argument] script-path argv[1] argv[2] ...
 * (the caller's argv[0] is dropped), as on Linux.
 *
 * On success Path holds the interpreter and *ArgBlock the new list (the old
 * block is freed).
 */
static
LONG_PTR
TmLinuxScriptArguments(
    _In_reads_bytes_(ImageSize) PCCH Image,
    _In_ ULONG ImageSize,
    _Inout_ PCHAR Path,
    _Inout_ PCHAR *ArgBlock,
    _Inout_updates_(TM_LINUX_MAX_ARGS) PULONG ArgOffsets,
    _Inout_ PULONG ArgUsed,
    _Inout_ PULONG Argc)
{
    CHAR Line[TM_EXEC_SCRIPT_LINE];
    PCHAR Interpreter, Argument, End, NewBlock;
    PCHAR OldBlock = *ArgBlock;
    ULONG Length, Pos = 0, Count = 0, Index;
    ULONG NewOffsets[3];
    SIZE_T Size;

    Length = (ImageSize < sizeof(Line) - 1) ? ImageSize : sizeof(Line) - 1;
    RtlCopyMemory(Line, Image, Length);
    Line[Length] = '\0';
    End = Line + 2;
    while (*End != '\0' && *End != '\n')
    {
        End++;
    }
    *End = '\0';
    while (End > Line + 2 && (End[-1] == ' ' || End[-1] == '\t' || End[-1] == '\r'))
    {
        *--End = '\0';
    }

    Interpreter = Line + 2;
    while (*Interpreter == ' ' || *Interpreter == '\t')
    {
        Interpreter++;
    }
    if (*Interpreter == '\0')
    {
        return -TM_ENOEXEC;
    }
    Argument = Interpreter;
    while (*Argument != '\0' && *Argument != ' ' && *Argument != '\t')
    {
        Argument++;
    }
    if (*Argument != '\0')
    {
        *Argument++ = '\0';
        while (*Argument == ' ' || *Argument == '\t')
        {
            Argument++;
        }
    }

    NewBlock = ExAllocatePoolWithTag(PagedPool, TM_EXEC_MAX_STRINGS + 8, TM_EXEC_TAG);
    if (NewBlock == NULL)
    {
        return -TM_ENOMEM;
    }

    /* interpreter, optional argument, script path */
    {
        PCSTR Lead[3];
        ULONG Leads = 0;

        Lead[Leads++] = Interpreter;
        if (*Argument != '\0')
        {
            Lead[Leads++] = Argument;
        }
        Lead[Leads++] = Path;
        for (Index = 0; Index < Leads; Index++)
        {
            Size = strlen(Lead[Index]) + 1;
            if (Pos + Size > TM_EXEC_MAX_STRINGS)
            {
                ExFreePoolWithTag(NewBlock, TM_EXEC_TAG);
                return -TM_E2BIG;
            }
            RtlCopyMemory(NewBlock + Pos, Lead[Index], Size);
            NewOffsets[Count++] = Pos;
            Pos += (ULONG)Size;
        }
    }

    /* the caller's arguments after argv[0] */
    if (*Argc > 1)
    {
        ULONG Rest = *Argc - 1;
        ULONG Start = ArgOffsets[1];
        ULONG Bytes = *ArgUsed - Start;

        if (Count + Rest > TM_LINUX_MAX_ARGS || Pos + Bytes > TM_EXEC_MAX_STRINGS)
        {
            ExFreePoolWithTag(NewBlock, TM_EXEC_TAG);
            return -TM_E2BIG;
        }
        RtlCopyMemory(NewBlock + Pos, OldBlock + Start, Bytes);
        /* Move the offsets up, highest first: the ranges overlap */
        for (Index = Rest; Index > 0; Index--)
        {
            ArgOffsets[Count + Index - 1] = ArgOffsets[Index] - Start + Pos;
        }
        Pos += Bytes;
        *Argc = Count + Rest;
    }
    else
    {
        *Argc = Count;
    }
    for (Index = 0; Index < Count; Index++)
    {
        ArgOffsets[Index] = NewOffsets[Index];
    }
    *ArgUsed = Pos;

    /* TmLinuxCopyUserPath gave Path a buffer far larger than this line */
    RtlCopyMemory(Path, Interpreter, strlen(Interpreter) + 1);

    ExFreePoolWithTag(OldBlock, TM_EXEC_TAG);
    *ArgBlock = NewBlock;
    return 0;
}

VOID
TmLinuxFreeImage(
    _In_ PVOID Image)
{
    ExFreePoolWithTag(Image, TM_EXEC_TAG);
}

/* Read a whole TMFS file into pool memory. */
LONG_PTR
TmLinuxReadImage(
    _In_ PTMFS_DENTRY Dentry,
    _Outptr_ PVOID *Image,
    _Out_ PULONG ImageSize)
{
    PTMFS_INODE Inode = Dentry->Inode;
    PTMFS_FILE File;
    PVOID Buffer;
    ULONG Size, Done = 0;
    NTSTATUS Status;

    if (Inode == NULL)
    {
        return -TM_ENOENT;
    }
    if (Inode->FileType != TMFS_FILE_REGULAR)
    {
        return -TM_EACCES;
    }
    /* Any execute bit will do until credentials are real (everything is uid 0) */
    if ((Inode->Mode & 0111) == 0)
    {
        return -TM_EACCES;
    }
    Size = Inode->Size;
    if (Size == 0)
    {
        return -TM_ENOEXEC;
    }
    if (Size > TM_EXEC_MAX_IMAGE)
    {
        return -TM_ENOMEM;
    }

    Status = TmfsOpenFile(Dentry, 0 /* O_RDONLY */, &File);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }
    Buffer = ExAllocatePoolWithTag(PagedPool, Size, TM_EXEC_TAG);
    if (Buffer == NULL)
    {
        TmfsCloseFile(File);
        return -TM_ENOMEM;
    }
    File->Offset = 0;
    Status = TmfsReadFile(File, Buffer, Size, &Done);
    TmfsCloseFile(File);
    if (!NT_SUCCESS(Status) || Done != Size)
    {
        ExFreePoolWithTag(Buffer, TM_EXEC_TAG);
        return -5;  /* -EIO */
    }

    *Image = Buffer;
    *ImageSize = Size;
    return 0;
}

static LONG_PTR TmLinuxExecveAt(_In_ PKTRAP_FRAME Frame, _In_ LONG Dfd, _In_ PCSTR UserPath, _In_ PVOID UserArgv,
                                _In_ PVOID UserEnvp, _In_ ULONG Flags);

/*
 * Remove every mapping from the user part of the current address space,
 * except the block that holds this thread's TEB (the NT side of the thread
 * still needs it).
 */
static
VOID
TmLinuxUnmapUserSpace(VOID)
{
    ULONG_PTR Teb = (ULONG_PTR)KeGetCurrentThread()->Teb;
    ULONG_PTR Address = 0x10000;
    ULONG_PTR Limit = (ULONG_PTR)MmHighestUserAddress;
    MEMORY_BASIC_INFORMATION Info;
    NTSTATUS Status;

    while (Address < Limit)
    {
        PVOID Base;
        SIZE_T Size;

        Status = ZwQueryVirtualMemory(NtCurrentProcess(), (PVOID)Address,
                                      MemoryBasicInformation, &Info, sizeof(Info), NULL);
        if (!NT_SUCCESS(Status) || Info.RegionSize == 0)
        {
            break;
        }
        Address = (ULONG_PTR)Info.BaseAddress + Info.RegionSize;
        if (Info.State == MEM_FREE)
        {
            continue;
        }

        Base = Info.AllocationBase;
        if (Teb >= (ULONG_PTR)Base && Teb < Address)
        {
            continue;
        }
        /* The kernel's shared data page is not ours to unmap */
        if ((ULONG_PTR)Base == MM_SHARED_USER_DATA_VA)
        {
            continue;
        }

        if (Info.Type == MEM_PRIVATE)
        {
            Size = 0;
            Status = ZwFreeVirtualMemory(NtCurrentProcess(), &Base, &Size, MEM_RELEASE);
        }
        else
        {
            Status = ZwUnmapViewOfSection(NtCurrentProcess(), Base);
        }
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMABI LINUX: execve: could not release %p (type 0x%lx): 0x%lx\n",
                    Base, Info.Type, Status);
        }
    }
}

/*
 * execveat(2): as execve, the program found relative to Dfd; AT_EMPTY_PATH
 * with an empty path runs the open file Dfd itself (fexecve);
 * AT_SYMLINK_NOFOLLOW refuses a symbolic link (-ELOOP).
 */
LONG_PTR
TmLinuxSysExecveat(
    _In_ PKTRAP_FRAME Frame)
{
    ULONG Flags = (ULONG)Frame->R8;

    if (Flags & ~(ULONG)(0x1000 /* AT_EMPTY_PATH */ | 0x100 /* AT_SYMLINK_NOFOLLOW */))
    {
        return -TM_EINVAL;
    }
    return TmLinuxExecveAt(Frame, (LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (PVOID)Frame->Rdx, (PVOID)Frame->R10, Flags);
}

LONG_PTR
TmLinuxSysExecve(
    _In_ PKTRAP_FRAME Frame)
{
    return TmLinuxExecveAt(Frame, -100 /* AT_FDCWD */, (PCSTR)Frame->Rdi, (PVOID)Frame->Rsi, (PVOID)Frame->Rdx, 0);
}

static
LONG_PTR
TmLinuxExecveAt(
    _In_ PKTRAP_FRAME Frame,
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _In_ PVOID UserArgv,
    _In_ PVOID UserEnvp,
    _In_ ULONG Flags)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PCHAR Path = NULL, ArgBlock = NULL, EnvBlock = NULL;
    PULONG ArgOffsets = NULL;
    PVOID Image = NULL;
    ULONG ImageSize = 0, ArgUsed, EnvUsed, Argc, Envc, Depth;
    PTMFS_DENTRY Dentry, ImageDentry = NULL;
    PTM_LINUX_PROCESS_DATA LinuxData;
    TM_ABI_LOAD_CONTEXT LoadContext;
    TM_ABI_EXEC_CONTEXT ExecContext;
    TM_LINUX_EXEC_ARGS Args;
    ANSI_STRING AnsiPath;
    UNICODE_STRING UnicodePath = { 0, 0, NULL };
    static CHAR EmptyArg[] = "";
    NTSTATUS Status;
    LONG_PTR Result;

    if (Process->AbiProcessData == NULL)
    {
        return -TM_EINVAL;
    }

    /* 1. Everything the caller passed, before its memory goes away */
    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }
    ArgBlock = ExAllocatePoolWithTag(PagedPool, TM_EXEC_MAX_STRINGS + 8, TM_EXEC_TAG);
    EnvBlock = ExAllocatePoolWithTag(PagedPool, TM_EXEC_MAX_STRINGS, TM_EXEC_TAG);
    ArgOffsets = ExAllocatePoolWithTag(PagedPool, TM_LINUX_MAX_ARGS * sizeof(ULONG), TM_EXEC_TAG);
    if (ArgBlock == NULL || EnvBlock == NULL || ArgOffsets == NULL)
    {
        Result = -TM_ENOMEM;
        goto Fail;
    }
    Result = TmLinuxCopyStringArray(UserArgv, TM_LINUX_MAX_ARGS, ArgBlock, TM_EXEC_MAX_STRINGS,
                                    &ArgUsed, &Argc, ArgOffsets);
    if (Result == 0)
    {
        Result = TmLinuxCopyStringArray(UserEnvp, TM_EXEC_MAX_ENV, EnvBlock,
                                        TM_EXEC_MAX_STRINGS - ArgUsed, &EnvUsed, &Envc, NULL);
    }
    if (Result != 0)
    {
        goto Fail;
    }

    /* 2. The image. A "#!" script is replaced by its interpreter, which may
     * be a script again. */
    for (Depth = 0; ; Depth++)
    {
        /* The program relative to Dfd (execveat); an interpreter of a "#!"
         * script from the current directory, as execve does */
        Status = (Depth == 0) ? TmLinuxLookupAt(Dfd, Path, Flags, &Dentry)
                              : TmLinuxLookupAt(-100 /* AT_FDCWD */, Path, 0, &Dentry);
        if (!NT_SUCCESS(Status))
        {
            Result = TmLinuxErrno(Status);
            goto Fail;
        }
        if (Depth == 0 && (Flags & 0x100) && Dentry->Inode != NULL &&
            Dentry->Inode->FileType == TMFS_FILE_SYMLINK)
        {
            TmfsDereferenceDentry(Dentry);
            Result = -TM_ELOOP;     /* execveat AT_SYMLINK_NOFOLLOW on a link */
            goto Fail;
        }
        Result = TmLinuxReadImage(Dentry, &Image, &ImageSize);
        if (Result != 0)
        {
            TmfsDereferenceDentry(Dentry);
            goto Fail;
        }
        if (ImageSize < 2 || ((PCCH)Image)[0] != '#' || ((PCCH)Image)[1] != '!')
        {
            ImageDentry = Dentry;
            break;
        }
        TmfsDereferenceDentry(Dentry);
        if (Depth >= TM_EXEC_SCRIPT_DEPTH)
        {
            Result = -TM_ELOOP;
            goto Fail;
        }
        Result = TmLinuxScriptArguments(Image, ImageSize, Path, &ArgBlock, ArgOffsets,
                                        &ArgUsed, &Argc);
        if (Result == 0 && ArgUsed + EnvUsed > TM_EXEC_MAX_STRINGS)
        {
            Result = -TM_E2BIG;
        }
        if (Result != 0)
        {
            goto Fail;
        }
        ExFreePoolWithTag(Image, TM_EXEC_TAG);
        Image = NULL;
    }
#ifdef ENABLE_TM_LINUX_PE_EXEC
    if (ImageSize >= 64 && ((PCCH)Image)[0] == 'M' && ((PCCH)Image)[1] == 'Z')
    {
        Result = TmLinuxExecPe(ImageDentry, ArgBlock, ArgOffsets, Argc);
        goto Fail;
    }
#endif
    if (ImageSize < 64 || !TmAbiLinuxPersonality()->Probe(Image, ImageSize))
    {
        Result = -TM_ENOEXEC;
        goto Fail;
    }
    Result = TmLinuxCheckInterpreter(Image, ImageSize);
    if (Result != 0)
    {
        goto Fail;
    }

    DPRINT("TMABI LINUX: execve('%s'), %lu arguments, %lu environment strings\n",
            Path, Argc, Envc);

    /* 3. Point of no return. Every other thread ends first (execve(2)). A
     * vfork parent gets the memory the child changed and goes on. */
    TmLinuxEndOtherThreads();
    TmLinuxVforkRelease(Process, TRUE);
    TmLinuxThreadExecReset();
    /* The old address space goes, with its System V shm attachments */
    TmLinuxShmDetachAll((ULONG)(ULONG_PTR)Process->UniqueProcessId);
    TmLinuxUnmapUserSpace();

    /* 4. New image. The loader keeps descriptors (minus close-on-exec),
     * working directory, ids, the signal mask and ignored signals, and
     * resets everything else, including the FS base. */
    RtlZeroMemory(&LoadContext, sizeof(LoadContext));
    LoadContext.Process = Process;
    LoadContext.ImageBase = Image;
    LoadContext.ImageSize = ImageSize;
    Status = TmAbiLinuxLoadImage(&LoadContext);
    if (NT_SUCCESS(Status))
    {
        RtlInitAnsiString(&AnsiPath, Path);
        if (!NT_SUCCESS(RtlAnsiStringToUnicodeString(&UnicodePath, &AnsiPath, TRUE)))
        {
            UnicodePath.Buffer = NULL;
            UnicodePath.Length = UnicodePath.MaximumLength = 0;
        }

        RtlZeroMemory(&ExecContext, sizeof(ExecContext));
        ExecContext.Process = Process;
        ExecContext.ImagePath = &UnicodePath;

        Args.ArgBlock = (Argc != 0) ? ArgBlock : EmptyArg;
        Args.ArgBlockLen = (ArgUsed + 7) & ~7UL;
        Args.Argc = Argc;
        Args.ArgOffsets = ArgOffsets;
        Args.EnvBlock = EnvBlock;
        Args.EnvBlockLen = EnvUsed;
        if (Argc != 0)
        {
            RtlZeroMemory(ArgBlock + ArgUsed, Args.ArgBlockLen - ArgUsed);
        }
        else
        {
            Args.ArgBlockLen = 0;
        }
        Status = TmLinuxSetupStack(&ExecContext, &Args);
    }
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: execve('%s') failed after the old image was gone: 0x%lx; "
                "killing the process\n", Path, Status);
        TmLinuxRecordExit(Process, 11 /* SIGSEGV */);
        PsTerminateProcess(Process, (NTSTATUS)(128 + 11));
        Result = -TM_ENOEXEC;
        goto Fail;
    }

    /* 5. Start the new program: only rsp and rip mean anything to it */
    LinuxData = Process->AbiProcessData;
    Frame->Rip = (ULONG64)LoadContext.EntryPoint;
    Frame->Rsp = (ULONG64)LinuxData->StackTop;
    Frame->EFlags = EFLAGS_INTERRUPT_MASK | 0x2;
    Frame->Rdi = Frame->Rsi = Frame->Rdx = 0;
    Frame->R8 = Frame->R9 = Frame->R10 = 0;
    Frame->Rbp = 0;
    RtlZeroMemory(&Frame->Xmm0, 6 * sizeof(M128A));
    Result = 0;

Fail:
    if (ImageDentry != NULL) TmfsDereferenceDentry(ImageDentry);
    if (UnicodePath.Buffer != NULL) RtlFreeUnicodeString(&UnicodePath);
    if (Image != NULL) ExFreePoolWithTag(Image, TM_EXEC_TAG);
    if (ArgOffsets != NULL) ExFreePoolWithTag(ArgOffsets, TM_EXEC_TAG);
    if (EnvBlock != NULL) ExFreePoolWithTag(EnvBlock, TM_EXEC_TAG);
    if (ArgBlock != NULL) ExFreePoolWithTag(ArgBlock, TM_EXEC_TAG);
    TmLinuxFreeUserPath(Path);
    return Result;
}
