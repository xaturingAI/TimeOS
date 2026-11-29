/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux.c
 * PURPOSE:         TimeOS Linux ABI personality (minimal implementation)
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#include "../tmfs/tmfs.h"
#define NDEBUG
#include <debug.h>

/*
 * Settings of the console tty (/dev/console, /dev/tty: output to the kernel
 * log, no input), for ioctl TCGETS/TCSETS* and TIOCGWINSZ/TIOCSWINSZ. Linux's
 * x86-64 struct termios is 36 bytes: c_iflag, c_oflag, c_cflag, c_lflag,
 * c_line, c_cc[19]. Starts as "stty sane", like tmabi_linux_tty.c.
 */
static FAST_MUTEX TmConsoleLock;
static UCHAR TmConsoleTermios[36];
static USHORT TmConsoleWinsize[4] = { 25, 80, 0, 0 };
static BOOLEAN TmConsoleReady;

/* Once at boot, from TmAbiInitializeRegistry */
VOID
NTAPI
TmLinuxConsoleInitialize(VOID)
{
    ExInitializeFastMutex(&TmConsoleLock);
}

static
VOID
TmConsoleTermiosInit(VOID)
{
    static const UCHAR Cc[17] = { 0x03, 0x1C, 0x7F, 0x15, 0x04, 0, 1, 0, 0x11, 0x13, 0x1A, 0, 0x12, 0x0F, 0x17,
                                  0x16, 0 };
    ULONG Flags[4] = { 0x0500,     /* ICRNL | IXON */
                       0x0005,     /* OPOST | ONLCR */
                       0x04BF,     /* B38400 | CS8 | CREAD | HUPCL */
                       0x8A3B };   /* ISIG ICANON ECHO ECHOE ECHOK ECHOCTL ECHOKE IEXTEN */

    if (TmConsoleReady)
    {
        return;
    }
    RtlCopyMemory(TmConsoleTermios, Flags, sizeof(Flags));
    TmConsoleTermios[16] = 0;                       /* c_line */
    RtlCopyMemory(TmConsoleTermios + 17, Cc, sizeof(Cc));
    TmConsoleReady = TRUE;
}

/* Forward declarations for process management functions */
NTSTATUS NTAPI TmLinuxFork(_Out_ PHANDLE ChildProcessHandle, _Out_ PCLIENT_ID ChildClientId);
NTSTATUS NTAPI TmLinuxVfork(_Out_ PHANDLE ChildProcessHandle, _Out_ PCLIENT_ID ChildClientId);
NTSTATUS NTAPI TmLinuxClone(_In_ ULONG CloneFlags, _In_ PVOID ChildStack, _In_ PVOID ParentTid, _In_ PVOID ChildTid, _In_ PVOID Tls, _Out_ PHANDLE ChildHandle, _Out_ PCLIENT_ID ChildClientId);
NTSTATUS NTAPI TmLinuxExecve(_In_ PUNICODE_STRING Filename, _In_ PVOID Argv, _In_ PVOID Envp);
NTSTATUS NTAPI TmLinuxWait4(_In_ LONG Pid, _Out_ PLONG Status, _In_ ULONG Options, _Out_ PVOID Rusage, _Out_ PLONG ChildPid);

#define TM_LINUX_FRAMEWORK_VERSION TM_ABI_FRAMEWORK_VERSION
#define TM_LINUX_ID TM_ABI_ID_LINUX
#define TM_LINUX_MAX_MMAP_AREAS 64
#define TM_LINUX_DEFAULT_STACK_SIZE (8 * 1024)  // 8KB
#define TM_LINUX_DEFAULT_HEAP_SIZE (64 * 1024)  // 64KB


/*
 * ELF header structures for parsing ELF files (x86-64)
 */
typedef struct {
    unsigned char e_ident[16];
    unsigned short e_type;
    unsigned short e_machine;
    unsigned int e_version;
    unsigned long long e_entry;
    unsigned long long e_phoff;
    unsigned long long e_shoff;
    unsigned int e_flags;
    unsigned short e_ehsize;
    unsigned short e_phentsize;
    unsigned short e_phnum;
    unsigned short e_shentsize;
    unsigned short e_shnum;
    unsigned short e_shstrndx;
} ELF64_EHDR;


/*
 * Auxiliary vector entry
 */
typedef TM_LINUX_AUXV_ENTRY AUXV_ENTRY;



/*
 * Probe function for Linux ELF images.
 * Returns TRUE if the header appears to be a valid Linux ELF executable.
 */
static
BOOLEAN
NTAPI
TmAbiLinuxProbe(
    _In_reads_bytes_(Length) const UCHAR *Header,
    _In_ SIZE_T Length)
{
    if (Header == NULL || Length < sizeof(ELF64_EHDR)) return FALSE;
    
    const ELF64_EHDR *ehdr = (const ELF64_EHDR *)Header;
    
    /* Check ELF magic number */
    if (ehdr->e_ident[0] != 0x7f ||
        ehdr->e_ident[1] != 'E' ||
        ehdr->e_ident[2] != 'L' ||
        ehdr->e_ident[3] != 'F') return FALSE;
    
    /* Check ELF class (must be 64-bit) */
    if (ehdr->e_ident[4] != 2) return FALSE;
    
    /* Check data encoding (must be little endian) */
    if (ehdr->e_ident[5] != 1) return FALSE;
    
    /* Check version */
    if (ehdr->e_ident[6] != 1) return FALSE;
    
    /* Check machine type (must be x86-64) */
    if (ehdr->e_machine != 62) return FALSE;  /* EM_X86_64 = 62 */
    
    /* Check type (must be executable or shared object) */
    if (ehdr->e_type != 2 && ehdr->e_type != 3) return FALSE;  /* ET_EXEC or ET_DYN */
    
    /* Check version */
    if (ehdr->e_version != 1) return FALSE;
    
    /* Check program header table exists */
    if (ehdr->e_phnum == 0) return FALSE;
    if (ehdr->e_phoff == 0) return FALSE;
    if (ehdr->e_phentsize != sizeof(ELF64_PHDR)) return FALSE;
    
    return TRUE;
}

/*
 * Load a single PT_LOAD segment into memory
 */
static
NTSTATUS
TmLinuxLoadSegment(
    _In_ HANDLE ProcessHandle,
    _In_ PEPROCESS Process,
    _In_ PVOID ImageBase,
    _In_ const ELF64_PHDR *Phdr)
{
    NTSTATUS Status;
    PVOID SegmentBase = NULL;
    SIZE_T SegmentSize;
    PVOID SourceData;
    
    /* Calculate aligned addresses */
    ULONG_PTR AlignedVaddr = Phdr->p_vaddr & ~(PAGE_SIZE - 1);
    ULONG_PTR EndVaddr = (Phdr->p_vaddr + Phdr->p_memsz + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    SegmentSize = EndVaddr - AlignedVaddr;
    
    DPRINT("TMABI LINUX: Loading segment vaddr=0x%llx filesz=0x%llx memsz=0x%llx flags=0x%x\n",
            Phdr->p_vaddr, Phdr->p_filesz, Phdr->p_memsz, Phdr->p_flags);
    
    /* Allocate memory for the segment */
    SegmentBase = (PVOID)AlignedVaddr;
    Status = ZwAllocateVirtualMemory(
        ProcessHandle,
        &SegmentBase,
        0,
        &SegmentSize,
        MEM_COMMIT,
        PAGE_READWRITE
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to allocate segment memory: 0x%lx\n", Status);
        return Status;
    }
    
    /* Copy file data if present */
    if (Phdr->p_filesz > 0)
    {
        SourceData = (PVOID)((PUCHAR)ImageBase + Phdr->p_offset);
        
        /* Write the file data to the allocated memory */
        Status = TmLinuxCopyVm(
            PsGetCurrentProcess(),
            SourceData,
            Process,
            (PVOID)Phdr->p_vaddr,
            Phdr->p_filesz,
            KernelMode
        );
        
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMABI LINUX: Failed to copy segment data: 0x%lx\n", Status);
            return Status;
        }
    }
    
    /* Set proper memory protection based on segment flags */
    ULONG Protect;
    ULONG Flags = Phdr->p_flags;
    
    if (Flags & 0x4)  /* PF_X */
    {
        if (Flags & 0x2)  /* PF_W */
            Protect = PAGE_EXECUTE_READWRITE;
        else
            Protect = PAGE_EXECUTE_READ;
    }
    else
    {
        if (Flags & 0x2)  /* PF_W */
            Protect = PAGE_READWRITE;
        else
            Protect = PAGE_READONLY;
    }
    
    /* Apply protection to the entire segment */
    SIZE_T ProtectSize = Phdr->p_memsz;
    PVOID ProtectBase = (PVOID)Phdr->p_vaddr;
    Status = ZwProtectVirtualMemory(
        ProcessHandle,
        &ProtectBase,
        &ProtectSize,
        Protect,
        &Protect
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to set segment protection: 0x%lx\n", Status);
        /* Non-fatal, continue anyway */
    }
    
    DPRINT("TMABI LINUX: Successfully loaded segment at 0x%llx\n", Phdr->p_vaddr);
    return STATUS_SUCCESS;
}

/*
 * Load image function for Linux ELF images.
 * Maps PT_LOAD segments and prepares the process for execution.
 */
static NTSTATUS NTAPI TmAbiLinuxInitStandardFds(_In_ PVOID FdTable);

static
NTSTATUS
TmLinuxBuildArgBlock(
    _In_opt_ PCUNICODE_STRING CommandLine,
    _Outptr_ PCHAR *Block,
    _Out_ PULONG BlockLength,
    _Out_ PULONG Argc,
    _Out_writes_(TM_LINUX_MAX_ARGS) PULONG Offsets)
{
    ANSI_STRING Ansi = {0};
    PCHAR Out;
    ULONG In = 0, Pos = 0, Count = 0;
    BOOLEAN InQuote;
    NTSTATUS Status;

    if (CommandLine != NULL && CommandLine->Length != 0)
    {
        Status = RtlUnicodeStringToAnsiString(&Ansi, CommandLine, TRUE);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
    }

    Out = ExAllocatePoolWithTag(PagedPool, Ansi.Length + 16, 'aLmT');
    if (Out == NULL)
    {
        RtlFreeAnsiString(&Ansi);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    while (Count < TM_LINUX_MAX_ARGS)
    {
        while (In < Ansi.Length && (Ansi.Buffer[In] == ' ' || Ansi.Buffer[In] == '\t'))
        {
            In++;
        }
        if (In >= Ansi.Length)
        {
            break;
        }
        Offsets[Count] = Pos;
        InQuote = FALSE;
        while (In < Ansi.Length &&
               (InQuote || (Ansi.Buffer[In] != ' ' && Ansi.Buffer[In] != '\t')))
        {
            CHAR c = Ansi.Buffer[In++];

            if (c == '"')
            {
                InQuote = !InQuote;
                continue;
            }
            if (Count == 0 && c == '\\')
            {
                c = '/';
            }
            Out[Pos++] = c;
        }
        Out[Pos++] = '\0';
        Count++;
    }

    if (Count == 0)
    {
        RtlCopyMemory(Out, "linux-app", sizeof("linux-app"));
        Offsets[0] = 0;
        Pos = sizeof("linux-app");
        Count = 1;
    }

    RtlFreeAnsiString(&Ansi);
    *Block = Out;
    *BlockLength = (Pos + 7) & ~7UL;
    *Argc = Count;
    return STATUS_SUCCESS;
}

typedef struct _TM_ELF_MAP
{
    ULONG_PTR Bias, Low, High, Phdr, Entry;
    ULONG Phnum;
    PCSTR Interp;
} TM_ELF_MAP, *PTM_ELF_MAP;

#define TM_ELF_PIE_BASE ((ULONG_PTR)0x555555550000ULL)

static
NTSTATUS
TmLinuxMapElf(
    _In_ HANDLE ProcessHandle,
    _In_ PEPROCESS Process,
    _In_reads_bytes_(FileSize) PVOID File,
    _In_ SIZE_T FileSize,
    _In_ ULONG_PTR Preferred,
    _Out_ PTM_ELF_MAP Map)
{
    ELF64_EHDR *Ehdr = File;
    ELF64_PHDR *Phdr;
    ULONG_PTR SpanStart = (ULONG_PTR)-1, SpanEnd = 0, Bias = 0, Limit = (ULONG_PTR)MmHighestUserAddress;
    ULONG_PTR ReserveBase;
    SIZE_T ReserveSize;
    PVOID Reserve;
    NTSTATUS Status;
    ULONG i;

    RtlZeroMemory(Map, sizeof(*Map));
    if (FileSize < sizeof(ELF64_EHDR) ||
        Ehdr->e_ident[0] != 0x7f || Ehdr->e_ident[1] != 'E' || Ehdr->e_ident[2] != 'L' || Ehdr->e_ident[3] != 'F' ||
        Ehdr->e_ident[4] != 2 || Ehdr->e_ident[5] != 1 || Ehdr->e_machine != 62 ||
        (Ehdr->e_type != 2 && Ehdr->e_type != 3) ||
        Ehdr->e_phentsize != sizeof(ELF64_PHDR) || Ehdr->e_phnum == 0 || Ehdr->e_phnum > 128 ||
        Ehdr->e_phoff > FileSize || (SIZE_T)Ehdr->e_phnum * sizeof(ELF64_PHDR) > FileSize - Ehdr->e_phoff)
    {
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    Phdr = (ELF64_PHDR *)((PUCHAR)File + Ehdr->e_phoff);

    for (i = 0; i < Ehdr->e_phnum; i++)
    {
        if (Phdr[i].p_type == 3)
        {
            if (Phdr[i].p_offset > FileSize || Phdr[i].p_filesz > FileSize - Phdr[i].p_offset ||
                Phdr[i].p_filesz < 2 || Phdr[i].p_filesz > 4096 ||
                ((PUCHAR)File)[Phdr[i].p_offset + Phdr[i].p_filesz - 1] != 0)
            {
                return STATUS_INVALID_IMAGE_FORMAT;
            }
            if (Map->Interp == NULL)
            {
                Map->Interp = (PCSTR)File + Phdr[i].p_offset;
            }
            continue;
        }
        if (Phdr[i].p_type != 1)
        {
            continue;
        }
        if (Phdr[i].p_offset > FileSize || Phdr[i].p_filesz > FileSize - Phdr[i].p_offset ||
            Phdr[i].p_filesz > Phdr[i].p_memsz || Phdr[i].p_memsz > Limit ||
            Phdr[i].p_vaddr > Limit - Phdr[i].p_memsz ||
            ((Phdr[i].p_offset ^ Phdr[i].p_vaddr) & (PAGE_SIZE - 1)) != 0 ||
            (Ehdr->e_type == 2 && Phdr[i].p_vaddr < 0x10000))
        {
            return STATUS_INVALID_IMAGE_FORMAT;
        }
        SpanStart = min(SpanStart, (ULONG_PTR)(Phdr[i].p_vaddr & ~(ULONG64)(PAGE_SIZE - 1)));
        SpanEnd = max(SpanEnd, (ULONG_PTR)((Phdr[i].p_vaddr + Phdr[i].p_memsz + PAGE_SIZE - 1) &
                                           ~(ULONG64)(PAGE_SIZE - 1)));
    }
    if (SpanEnd == 0)
    {
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    ReserveBase = SpanStart & ~(ULONG_PTR)0xFFFF;
    ReserveSize = SpanEnd - ReserveBase;
    if (Ehdr->e_type == 3)
    {
        Status = STATUS_CONFLICTING_ADDRESSES;
        if (Preferred != 0 && ReserveSize < Limit - Preferred)
        {
            Reserve = (PVOID)Preferred;
            Status = ZwAllocateVirtualMemory(ProcessHandle, &Reserve, 0, &ReserveSize, MEM_RESERVE, PAGE_READWRITE);
        }
        if (!NT_SUCCESS(Status))
        {
            Reserve = NULL;
            ReserveSize = SpanEnd - ReserveBase;
            Status = ZwAllocateVirtualMemory(ProcessHandle, &Reserve, 0, &ReserveSize, MEM_RESERVE | MEM_TOP_DOWN,
                                             PAGE_READWRITE);
        }
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
        Bias = (ULONG_PTR)Reserve - ReserveBase;
    }
    else
    {
        Reserve = (PVOID)ReserveBase;
        Status = ZwAllocateVirtualMemory(ProcessHandle, &Reserve, 0, &ReserveSize, MEM_RESERVE, PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMABI LINUX: Failed to reserve image span 0x%p-0x%p: 0x%lx\n",
                    (PVOID)SpanStart, (PVOID)SpanEnd, Status);
            return Status;
        }
    }

    for (i = 0; i < Ehdr->e_phnum; i++)
    {
        ELF64_PHDR Moved;

        if (Phdr[i].p_type == 6 && Map->Phdr == 0)
        {
            Map->Phdr = Bias + (ULONG_PTR)Phdr[i].p_vaddr;
        }
        if (Phdr[i].p_type != 1)
        {
            continue;
        }
        Moved = Phdr[i];
        Moved.p_vaddr += Bias;
        Status = TmLinuxLoadSegment(ProcessHandle, Process, File, &Moved);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
        if (Map->Phdr == 0 && Ehdr->e_phoff >= Phdr[i].p_offset &&
            Ehdr->e_phoff < Phdr[i].p_offset + Phdr[i].p_filesz)
        {
            Map->Phdr = Bias + (ULONG_PTR)(Phdr[i].p_vaddr + (Ehdr->e_phoff - Phdr[i].p_offset));
        }
    }
    Map->Bias = Bias;
    Map->Low = Bias + SpanStart;
    Map->High = Bias + SpanEnd;
    Map->Entry = Bias + (ULONG_PTR)Ehdr->e_entry;
    Map->Phnum = Ehdr->e_phnum;
    return STATUS_SUCCESS;
}

static
NTSTATUS
TmLinuxLoadInterpreter(
    _In_ HANDLE ProcessHandle,
    _In_ PEPROCESS Process,
    _In_ PCSTR Path,
    _Out_ PTM_ELF_MAP Map)
{
    PTMFS_DENTRY Dentry;
    PVOID Image = NULL;
    ULONG Size = 0;
    LONG_PTR Result;
    NTSTATUS Status;

    RtlZeroMemory(Map, sizeof(*Map));
    Status = TmLinuxLookupAt(-100, Path, 0, &Dentry);
    if (!NT_SUCCESS(Status))
    {
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    Result = TmLinuxReadImage(Dentry, &Image, &Size);
    TmfsDereferenceDentry(Dentry);
    if (Result != 0)
    {
        return (Result == -13) ? STATUS_ACCESS_DENIED :
               (Result == -12) ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_IMAGE_FORMAT;
    }
    if (Size < sizeof(ELF64_EHDR) || ((ELF64_EHDR *)Image)->e_type != 3)
    {
        Status = STATUS_INVALID_IMAGE_FORMAT;
    }
    else
    {
        Status = TmLinuxMapElf(ProcessHandle, Process, Image, Size, 0, Map);
        if (NT_SUCCESS(Status) && Map->Interp != NULL)
        {
            Status = STATUS_INVALID_IMAGE_FORMAT;
        }
    }
    Map->Interp = NULL;
    TmLinuxFreeImage(Image);
    return Status;
}

LONG_PTR
TmLinuxCheckInterpreter(
    _In_reads_bytes_(Size) PVOID Image,
    _In_ ULONG Size)
{
    ELF64_EHDR *Ehdr = Image;
    ELF64_PHDR *Phdr;
    PTMFS_DENTRY Dentry;
    ULONG i;

    if (Size < sizeof(ELF64_EHDR) || Ehdr->e_phentsize != sizeof(ELF64_PHDR) || Ehdr->e_phoff > Size ||
        (SIZE_T)Ehdr->e_phnum * sizeof(ELF64_PHDR) > Size - Ehdr->e_phoff)
    {
        return 0;
    }
    Phdr = (ELF64_PHDR *)((PUCHAR)Image + Ehdr->e_phoff);
    for (i = 0; i < Ehdr->e_phnum; i++)
    {
        PCSTR Path;

        if (Phdr[i].p_type != 3)
        {
            continue;
        }
        if (Phdr[i].p_offset > Size || Phdr[i].p_filesz > Size - Phdr[i].p_offset || Phdr[i].p_filesz < 2 ||
            ((PUCHAR)Image)[Phdr[i].p_offset + Phdr[i].p_filesz - 1] != 0)
        {
            return -8;
        }
        Path = (PCSTR)Image + Phdr[i].p_offset;
        if (!NT_SUCCESS(TmLinuxLookupAt(-100, Path, 0, &Dentry)))
        {
            return -2;
        }
        {
            BOOLEAN Regular = (Dentry->Inode != NULL && Dentry->Inode->FileType == TMFS_FILE_REGULAR);

            TmfsDereferenceDentry(Dentry);
            return Regular ? 0 : -13;
        }
    }
    return 0;
}

NTSTATUS
NTAPI
TmAbiLinuxLoadImage(
    _Inout_ PTM_ABI_LOAD_CONTEXT Context)
{
    if (Context == NULL) return STATUS_INVALID_PARAMETER;
    if (Context->ImageBase == NULL || Context->ImageSize == 0) return STATUS_INVALID_PARAMETER;
    
    DPRINT("TMABI LINUX: Loading image at 0x%p size 0x%llx\n", 
            Context->ImageBase, Context->ImageSize);
    
    /* Parse ELF header */
    ELF64_EHDR *ehdr = (ELF64_EHDR *)Context->ImageBase;
    
    /* Validate ELF header */
    if (ehdr->e_ident[0] != 0x7f ||
        ehdr->e_ident[1] != 'E' ||
        ehdr->e_ident[2] != 'L' ||
        ehdr->e_ident[3] != 'F')
    {
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    
    /* Check if it's a 64-bit executable */
    if (ehdr->e_ident[4] != 2)  /* ELFCLASS64 */
    {
        DPRINT1("TMABI LINUX: Not a 64-bit ELF\n");
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    
    /* Check machine type */
    if (ehdr->e_machine != 62)  /* EM_X86_64 */
    {
        DPRINT1("TMABI LINUX: Not an x86-64 ELF\n");
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    
    if (ehdr->e_phnum == 0 || ehdr->e_phoff == 0)
    {
        DPRINT1("TMABI LINUX: No program headers\n");
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    
    if (Context->ImageSize < sizeof(ELF64_EHDR) ||
        ehdr->e_phentsize != sizeof(ELF64_PHDR) ||
        ehdr->e_phnum > 128 ||
        ehdr->e_phoff > Context->ImageSize ||
        (SIZE_T)ehdr->e_phnum * sizeof(ELF64_PHDR) > Context->ImageSize - ehdr->e_phoff)
    {
        DPRINT1("TMABI LINUX: ELF program header table out of bounds\n");
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    HANDLE ProcessHandle;
    TM_ELF_MAP Main, Interp;
    NTSTATUS Status = ObOpenObjectByPointer(Context->Process, OBJ_KERNEL_HANDLE, NULL, PROCESS_ALL_ACCESS,
                                            PsProcessType, KernelMode, &ProcessHandle);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to open process handle: 0x%lx\n", Status);
        return Status;
    }
    RtlZeroMemory(&Interp, sizeof(Interp));
    Status = TmLinuxMapElf(ProcessHandle, Context->Process, Context->ImageBase, Context->ImageSize,
                           TM_ELF_PIE_BASE, &Main);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: cannot map the program: 0x%lx\n", Status);
        ZwClose(ProcessHandle);
        return Status;
    }
    if (Main.Interp != NULL)
    {
        Status = TmLinuxLoadInterpreter(ProcessHandle, Context->Process, Main.Interp, &Interp);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMABI LINUX: cannot load the interpreter '%s': 0x%lx\n", Main.Interp, Status);
            ZwClose(ProcessHandle);
            return Status;
        }
    }

    PVOID LowestAddr = (PVOID)Main.Low;
    PVOID HighestAddr = (PVOID)Main.High;

    PTM_LINUX_PROCESS_DATA LinuxData = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_LINUX_PROCESS_DATA), 'nLmT');

    if (LinuxData == NULL)
    {
        ZwClose(ProcessHandle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(LinuxData, sizeof(TM_LINUX_PROCESS_DATA));
    LinuxData->Umask = 022;
    LinuxData->ImageBase = LowestAddr;
    LinuxData->ImageSize = Main.High - Main.Low;
    LinuxData->EntryPoint = (PVOID)Main.Entry;
    LinuxData->PhdrAddr = (PVOID)Main.Phdr;
    LinuxData->PhdrNum = Main.Phnum;
    LinuxData->ProgramBreak = HighestAddr;
    if (Main.Interp != NULL)
    {
        SIZE_T PathLength = strlen(Main.Interp);

        LinuxData->InterpreterBase = (PVOID)Interp.Bias;
        LinuxData->InterpreterEntry = (PVOID)Interp.Entry;
        LinuxData->InterpreterLow = (PVOID)Interp.Low;
        LinuxData->InterpreterSize = Interp.High - Interp.Low;
        LinuxData->NeedsInterpreter = TRUE;
        if (PathLength >= sizeof(LinuxData->InterpreterPath))
        {
            PathLength = sizeof(LinuxData->InterpreterPath) - 1;
        }
        RtlCopyMemory(LinuxData->InterpreterPath, Main.Interp, PathLength);
        Context->EntryPoint = (PVOID)Interp.Entry;
    }
    else
    {
        Context->EntryPoint = (PVOID)Main.Entry;
    }
    
    {
        PTM_LINUX_PROCESS_DATA OldData = (PTM_LINUX_PROCESS_DATA)Context->Process->AbiProcessData;

        if (OldData != NULL)
        {
            ULONG Sig;

            LinuxData->FdTable = OldData->FdTable;
            OldData->FdTable = NULL;
            LinuxData->ChildSubreaper = OldData->ChildSubreaper;
            LinuxData->NoNewPrivs = OldData->NoNewPrivs;
            /* seccomp stays through execve (the chain moves to the new data) */
            LinuxData->SeccompMode = OldData->SeccompMode;
            LinuxData->SeccompFilter = OldData->SeccompFilter;
            OldData->SeccompFilter = NULL;
            LinuxData->ParentDeathSignal = OldData->ParentDeathSignal;
            LinuxData->TimerSlack = OldData->TimerSlack;
            LinuxData->RealTimer = OldData->RealTimer;
            OldData->RealTimer = NULL;
            LinuxData->VirtTimer = OldData->VirtTimer;
            OldData->VirtTimer = NULL;
            LinuxData->ProfTimer = OldData->ProfTimer;
            OldData->ProfTimer = NULL;
            TmLinuxPosixTimersRelease(OldData);
            TmfsFdTableCloseOnExec(LinuxData->FdTable);
            LinuxData->CurrentWorkingDirectory = OldData->CurrentWorkingDirectory;
            LinuxData->MountNamespace = OldData->MountNamespace;
            LinuxData->RootDirectory = OldData->RootDirectory;
            LinuxData->CwdMountPoint = OldData->CwdMountPoint;
            LinuxData->CwdMountRoot = OldData->CwdMountRoot;
            LinuxData->ParentProcessId = OldData->ParentProcessId;
            LinuxData->ProcessGroupId = OldData->ProcessGroupId;
            LinuxData->SessionId = OldData->SessionId;
            LinuxData->IsSessionLeader = OldData->IsSessionLeader;
            LinuxData->ChildProcesses = OldData->ChildProcesses;
            /* The signal mask is the thread's and stays as it is */
            LinuxData->PendingSignals = OldData->PendingSignals;
            for (Sig = 1; Sig <= 64; Sig++)
            {
                if (OldData->SignalHandlers[Sig] == (PVOID)1)
                {
                    LinuxData->SignalHandlers[Sig] = (PVOID)1;
                }
            }
            LinuxData->Umask = OldData->Umask;
            RtlCopyMemory(LinuxData->Rlimit, OldData->Rlimit, sizeof(LinuxData->Rlimit));
            LinuxData->RlimitSet = OldData->RlimitSet;
            LinuxData->Nice = OldData->Nice;
            LinuxData->Personality = OldData->Personality;
            TmLinuxCredsExec(LinuxData, OldData);
            LinuxData->ChildUserTime = OldData->ChildUserTime;
            LinuxData->ChildSystemTime = OldData->ChildSystemTime;
            LinuxData->ChildMaxRssKb = OldData->ChildMaxRssKb;
            LinuxData->ChildMinorFaults = OldData->ChildMinorFaults;
            Context->Process->AbiProcessData = OldData;
            /* Other processes may be looking at the old data (signals) */
            TmLinuxSignalSetProcessData(Context->Process, LinuxData);
            /* The old address space is gone, and its mapping table with it */
            TmLinuxMmRelease(OldData->Mm);
            ExFreePoolWithTag(OldData, 'nLmT');
        }
        else
        {
            Status = TmfsFdTableCreate(&LinuxData->FdTable);
            if (NT_SUCCESS(Status))
            {
                /* Started by a terminal front end: that terminal. Otherwise
                 * the console. */
                Status = TmLinuxTtyStandardFds(LinuxData->FdTable, Context->Process, LinuxData);
                if (Status == STATUS_NOT_FOUND)
                {
#ifdef ENABLE_TM_LINUX_PE_EXEC
                    TmLinuxNtFileStandardFds(LinuxData->FdTable, Context->StdFiles);
#endif
                    Status = TmAbiLinuxInitStandardFds(LinuxData->FdTable);
                }
            }
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("TMABI LINUX: stdio setup failed: 0x%lx\n", Status);
                TmfsFdTableDestroy(LinuxData->FdTable);
                ExFreePoolWithTag(LinuxData, 'nLmT');
                ZwClose(ProcessHandle);
                return Status;
            }
        }
    }

    Context->Process->AbiProcessData = LinuxData;
    Context->Process->AbiFsBase = 0;
    Context->Process->AbiFsBaseValid = TRUE;
    if (Context->Process == PsGetCurrentProcess())
    {
        /* execve: the calling thread goes on with the new program */
        PsGetCurrentThread()->AbiFsBase = 0;
        PsGetCurrentThread()->AbiFsBaseValid = TRUE;
    }
    
    Context->ImageBase = LowestAddr;
    Context->ImageSize = LinuxData->ImageSize;
    
    DPRINT("TMABI LINUX: Entry point: 0x%p\n", Context->EntryPoint);
    DPRINT("TMABI LINUX: Image range: 0x%p - 0x%p\n", LowestAddr, HighestAddr);
    DPRINT("TMABI LINUX: Program headers at: 0x%p, count: %u\n", LinuxData->PhdrAddr, LinuxData->PhdrNum);
    
    ZwClose(ProcessHandle);
    return STATUS_SUCCESS;
}

/*
 * Exec function for Linux processes.
 * Sets up the initial stack with auxiliary vector and prepares for execution.
 * Linux stack layout (growing down):
 *   - padding for alignment
 *   - environment strings
 *   - argument strings
 *   - auxiliary vector (AT_NULL terminated)
 *   - NULL (envp terminator)
 *   - envp[n-1] ... envp[0]
 *   - NULL (argv terminator)
 *   - argv[argc-1] ... argv[0]
 *   - argc
 *   <- RSP points here
 */
NTSTATUS
TmLinuxSetupStack(
    _Inout_ PTM_ABI_EXEC_CONTEXT Context,
    _In_opt_ const TM_LINUX_EXEC_ARGS *Args)
{
    if (Context == NULL || Context->Process == NULL) return STATUS_INVALID_PARAMETER;
    
    DPRINT("TMABI LINUX: Exec context for image '%wZ'\n", 
            Context->ImagePath);
    
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)Context->Process->AbiProcessData;
    if (LinuxData == NULL)
    {
        DPRINT1("TMABI LINUX: No process data\n");
        return STATUS_INVALID_PARAMETER;
    }

    /* Remember where the program came from (/proc/self/exe) */
    if (Context->ImagePath != NULL && Context->ImagePath->Buffer != NULL)
    {
        ULONG Index;
        ULONG Chars = Context->ImagePath->Length / sizeof(WCHAR);

        if (Chars > sizeof(LinuxData->ExePath) - 1)
        {
            Chars = sizeof(LinuxData->ExePath) - 1;
        }
        for (Index = 0; Index < Chars; Index++)
        {
            WCHAR Char = Context->ImagePath->Buffer[Index];
            LinuxData->ExePath[Index] = (Char < 0x80) ? (CHAR)Char : '?';
        }
        LinuxData->ExePath[Chars] = '\0';
    }
    
    /* Get process handle */
    HANDLE ProcessHandle;
    NTSTATUS Status = ObOpenObjectByPointer(
        Context->Process,
        OBJ_KERNEL_HANDLE,
        NULL,
        PROCESS_ALL_ACCESS,
        PsProcessType,
        KernelMode,
        &ProcessHandle
    );
    
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    
    /* Allocate stack - use 1MB for reasonable Linux compatibility */
    SIZE_T StackSize = 1024 * 1024;  /* 1MB */
    PVOID StackBase = (PVOID)0x7FFFF0000000;  /* High address for stack */
    
    Status = ZwAllocateVirtualMemory(
        ProcessHandle,
        &StackBase,
        0,
        &StackSize,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_READWRITE
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to allocate stack: 0x%lx\n", Status);
        ZwClose(ProcessHandle);
        return Status;
    }
    
    LinuxData->StackBase = StackBase;
    LinuxData->StackSize = StackSize;
    
    /* Set up initial stack layout */
    ULONG_PTR StackTop = (ULONG_PTR)StackBase + StackSize;
    StackTop &= ~(16 - 1);  /* Align to 16 bytes */
    
    /* Write environment strings */
    /* In Layout E with Linux personality view:
     * - /bin and /usr/bin are synthesized from /Software/<Name>/<Version>-linux-x64/
     * - /home is synthesized from /Users/<name>/
     * - /etc is synthesized from /Settings/
     */
    static const char DefaultEnv[] = 
        "HOME=/home/root\0"
        "PATH=/bin:/usr/bin:/sbin:/usr/sbin\0"
        "USER=root\0"
        "LOGNAME=root\0"
        "SHELL=/bin/sh\0"
        "TERM=linux\0"
        "PWD=/\0"
        "LANG=C\0"
        "SHLVL=1\0";
    /* execve() brings its own environment; a process started from the NT
     * side gets the default one. Both are NUL-separated strings. */
    PCSTR EnvStrings = (Args != NULL) ? Args->EnvBlock : DefaultEnv;
    ULONG EnvSize = (Args != NULL) ? Args->EnvBlockLen : sizeof(DefaultEnv);
    ULONG EnvScan = (Args != NULL) ? Args->EnvBlockLen : sizeof(DefaultEnv) - 1;
    
    StackTop -= EnvSize;
    ULONG_PTR EnvBase = StackTop;
    
    Status = STATUS_SUCCESS;
    if (EnvSize != 0)
    {
        Status = TmLinuxCopyVm(
            PsGetCurrentProcess(),
            (PVOID)EnvStrings,
            Context->Process,
            (PVOID)EnvBase,
            EnvSize,
            KernelMode
        );
    }
    
    if (!NT_SUCCESS(Status))
    {
        ZwClose(ProcessHandle);
        return Status;
    }
    
    /* Store environment variables in process data for later access */
    LinuxData->EnvVars = (PVOID)EnvBase;
    LinuxData->EnvVarsSize = EnvSize;
    
    /* Calculate number of environment variables */
    ULONG EnvCount = 0;
    ULONG Offset = 0;
    while (Offset < EnvScan)
    {
        if (EnvStrings[Offset] == '\0')
        {
            EnvCount++;
        }
        Offset++;
    }
    
    PCHAR ArgBlock;
    ULONG ArgBlockLen;
    ULONG Argc;
    ULONG ArgOffsets[TM_LINUX_MAX_ARGS];

    if (Args != NULL)
    {
        /* execve(): argv was copied from the caller already */
        ArgBlock = Args->ArgBlock;
        ArgBlockLen = Args->ArgBlockLen;
        Argc = Args->Argc;
        RtlCopyMemory(ArgOffsets, Args->ArgOffsets, Argc * sizeof(ULONG));
    }
    else
    {
        Status = TmLinuxBuildArgBlock(Context->CommandLine, &ArgBlock, &ArgBlockLen, &Argc, ArgOffsets);
        if (!NT_SUCCESS(Status))
        {
            ZwClose(ProcessHandle);
            return Status;
        }
    }
    StackTop -= ArgBlockLen;
    ULONG_PTR ArgBase = StackTop;
    Status = TmLinuxCopyVm(
        PsGetCurrentProcess(),
        ArgBlock,
        Context->Process,
        (PVOID)ArgBase,
        ArgBlockLen,
        KernelMode
    );
    /* /proc/<pid>: the argument strings are cmdline (without the padding
     * after the last one) */
    {
        ULONG CmdlineLength = ArgBlockLen;

        while (CmdlineLength > 1 && ArgBlock[CmdlineLength - 1] == '\0' &&
               ArgBlock[CmdlineLength - 2] == '\0')
        {
            CmdlineLength--;
        }
        TmLinuxProcSetProcess(Context->Process, ArgBlock, CmdlineLength);
    }
    if (Args == NULL)
    {
        ExFreePoolWithTag(ArgBlock, 'aLmT');
    }
    if (!NT_SUCCESS(Status))
    {
        ZwClose(ProcessHandle);
        return Status;
    }
    
    /* Align stack to 8 bytes before writing pointers */
    StackTop &= ~(8 - 1);
    
    /* Write auxiliary vector - allocate space for all entries */
    /* Build auxiliary vector with dynamic linker support */
    ULONG AuxvCount = 0;
    AUXV_ENTRY Auxv[32];  /* Allocate enough space */
    
    /* Standard entries */
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_PHDR, (ULONG_PTR)LinuxData->PhdrAddr };
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_PHENT, sizeof(ELF64_PHDR) };
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_PHNUM, LinuxData->PhdrNum };
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_PAGESZ, PAGE_SIZE };
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_ENTRY, (ULONG_PTR)LinuxData->EntryPoint };
    
    /* Dynamic linker base address - critical for glibc */
    if (LinuxData->NeedsInterpreter && LinuxData->InterpreterBase != NULL)
    {
        Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_BASE, (ULONG_PTR)LinuxData->InterpreterBase };
        DPRINT("TMABI LINUX: AT_BASE set to dynamic linker at 0x%p\n", LinuxData->InterpreterBase);
    }
    else
    {
        Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_BASE, 0 };  /* Static binary */
    }
    
    /* User/group IDs */
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_UID, 0 };
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_EUID, 0 };
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_GID, 0 };
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_EGID, 0 };
    
    /* Platform and hardware capabilities */
    /* Write platform string "x86_64" */
    const char PlatformStr[] = "x86_64";
    StackTop -= sizeof(PlatformStr);
    ULONG_PTR PlatformBase = StackTop;
    Status = TmLinuxCopyVm(
        PsGetCurrentProcess(),
        (PVOID)PlatformStr,
        Context->Process,
        (PVOID)PlatformBase,
        sizeof(PlatformStr),
        KernelMode
    );
    if (NT_SUCCESS(Status))
    {
        Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_PLATFORM, PlatformBase };
    }
    else
    {
        Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_PLATFORM, 0 };
    }
    
    {
        INT CpuInfo[4];

        __cpuid(CpuInfo, 1);
        Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_HWCAP, (ULONG)CpuInfo[3] };
    }
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_HWCAP2, 0 };
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_FLAGS, 0 };
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_SECURE, 0 };
    {
        SIZE_T ExecFnLength = strlen(LinuxData->ExePath) + 1;
        ULONG_PTR ExecFnBase;

        StackTop -= ExecFnLength;
        ExecFnBase = StackTop;
        if (NT_SUCCESS(TmLinuxCopyVm(PsGetCurrentProcess(), LinuxData->ExePath, Context->Process,
                                     (PVOID)ExecFnBase, ExecFnLength, KernelMode)))
        {
            Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_EXECFN, ExecFnBase };
        }
    }

    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_CLKTCK, 100 };  /* Clock ticks per second */
#ifdef ENABLE_TM_LINUX_VDSO
    if (NT_SUCCESS(TmLinuxMapVdso(ProcessHandle, Context->Process, &LinuxData->VdsoBase, &LinuxData->VdsoSize)))
    {
        Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_SYSINFO_EHDR, (ULONG_PTR)LinuxData->VdsoBase };
    }
#endif
    
    UCHAR RandomData[16];

    TmRandomBytes(RandomData, sizeof(RandomData));
    StackTop -= sizeof(RandomData);
    StackTop &= ~(16 - 1);  /* Align to 16 bytes */
    ULONG_PTR RandomBase = StackTop;
    Status = TmLinuxCopyVm(
        PsGetCurrentProcess(),
        RandomData,
        Context->Process,
        (PVOID)RandomBase,
        sizeof(RandomData),
        KernelMode
    );
    RtlSecureZeroMemory(RandomData, sizeof(RandomData));
    if (NT_SUCCESS(Status))
    {
        Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_RANDOM, RandomBase };
    }
    else
    {
        Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_RANDOM, 0 };
    }
    
    /* NULL terminator */
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_NULL, 0 };
    
    /* Verify we didn't overflow */
    if (AuxvCount > 32)
    {
        DPRINT1("TMABI LINUX: ERROR: Auxiliary vector overflow!\n");
        ZwClose(ProcessHandle);
        return STATUS_BUFFER_OVERFLOW;
    }
    
    StackTop &= ~(16 - 1);
    if (((EnvCount + 1) + (Argc + 1) + 1) & 1)
    {
        StackTop -= sizeof(ULONG_PTR);
    }
    StackTop -= sizeof(Auxv);
    ULONG_PTR AuxvBase = StackTop;
    
    Status = TmLinuxCopyVm(
        PsGetCurrentProcess(),
        Auxv,
        Context->Process,
        (PVOID)AuxvBase,
        sizeof(Auxv),
        KernelMode
    );
    
    if (!NT_SUCCESS(Status))
    {
        ZwClose(ProcessHandle);
        return Status;
    }
    
    /* Write envp array (NULL terminated) */
    /* Calculate total size needed for envp array */
    StackTop -= (EnvCount + 1) * sizeof(ULONG_PTR);  /* env pointers + NULL terminator */
    ULONG_PTR EnvpArrayBase = StackTop;
    
    /* Build array of pointers to each environment string */
    ULONG_PTR *EnvpArray = ExAllocatePoolWithTag(NonPagedPool, (EnvCount + 1) * sizeof(ULONG_PTR), 'eLmT');
    if (EnvpArray == NULL)
    {
        ZwClose(ProcessHandle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Fill in pointers to each environment string */
    ULONG CurrentOffset = 0;
    for (ULONG i = 0; i < EnvCount; i++)
    {
        EnvpArray[i] = EnvBase + CurrentOffset;
        /* Skip to next string (find null terminator) */
        while (CurrentOffset < EnvSize && EnvStrings[CurrentOffset] != '\0')
        {
            CurrentOffset++;
        }
        CurrentOffset++;  /* Skip the null terminator */
    }
    EnvpArray[EnvCount] = 0;  /* NULL terminator */
    
    /* Copy envp array to process memory */
    Status = TmLinuxCopyVm(
        PsGetCurrentProcess(),
        EnvpArray,
        Context->Process,
        (PVOID)EnvpArrayBase,
        (EnvCount + 1) * sizeof(ULONG_PTR),
        KernelMode
    );
    
    ExFreePoolWithTag(EnvpArray, 'eLmT');
    
    if (!NT_SUCCESS(Status))
    {
        ZwClose(ProcessHandle);
        return Status;
    }
    
    {
        ULONG_PTR *ArgvArray;
        ULONG i;
        SIZE_T ArgvSize = (Argc + 2) * sizeof(ULONG_PTR);

        ArgvArray = ExAllocatePoolWithTag(PagedPool, ArgvSize, 'aLmT');
        if (ArgvArray == NULL)
        {
            ZwClose(ProcessHandle);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        ArgvArray[0] = Argc;
        for (i = 0; i < Argc; i++)
        {
            ArgvArray[i + 1] = ArgBase + ArgOffsets[i];
        }
        ArgvArray[Argc + 1] = 0;

        StackTop -= ArgvSize;
        Status = TmLinuxCopyVm(
            PsGetCurrentProcess(),
            ArgvArray,
            Context->Process,
            (PVOID)StackTop,
            ArgvSize,
            KernelMode
        );
        ExFreePoolWithTag(ArgvArray, 'aLmT');
        if (!NT_SUCCESS(Status))
        {
            ZwClose(ProcessHandle);
            return Status;
        }
    }
    
    /* Store the initial stack pointer */
    LinuxData->StackTop = (PVOID)StackTop;
    
    DPRINT("TMABI LINUX: Initial stack at 0x%p, stack pointer 0x%p\n", StackBase, StackTop);
    DPRINT("TMABI LINUX: argc=%lu, argv[0]=0x%p, envp[0]=0x%p, auxv=0x%p\n",
            Argc, ArgBase, EnvBase, AuxvBase);
    
    ZwClose(ProcessHandle);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
TmAbiLinuxInitStandardFds(
    _In_ PVOID FdTable)
{
    static const ULONG OpenFlags[3] = { 0, 1, 1 };
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMFS_DENTRY TtyDentry;
    PTMFS_FILE TtyFile;
    UNICODE_STRING TtyPath;
    NTSTATUS Status;
    ULONG Fd;

    if (Superblock == NULL || Superblock->Root == NULL)
    {
        return STATUS_DEVICE_NOT_READY;
    }

    RtlInitUnicodeString(&TtyPath, L"/Devices/Hardware/tty");
    Status = TmfsLookupPath(Superblock->Root, &TtyPath, &TtyDentry);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: /Devices/Hardware/tty not found: 0x%lx\n", Status);
        return Status;
    }

    for (Fd = 0; Fd < 3; Fd++)
    {
        PTMFS_FILE Existing = TmfsFdTableGetFile(FdTable, Fd);

        if (Existing != NULL)
        {
            TmfsCloseFile(Existing);
            continue;
        }
        Status = TmfsOpenFile(TtyDentry, OpenFlags[Fd], &TtyFile);
        if (!NT_SUCCESS(Status))
        {
            break;
        }
        Status = TmfsFdTableInstall(FdTable, TtyFile, Fd);
        if (!NT_SUCCESS(Status))
        {
            TmfsCloseFile(TtyFile);
            break;
        }
    }

    TmfsDereferenceDentry(TtyDentry);
    return Status;
}

/*
 * Exec hook of the personality: stack for a process started from the NT side
 * (command line string, default environment).
 */
static
NTSTATUS
NTAPI
TmAbiLinuxExec(
    _Inout_ PTM_ABI_EXEC_CONTEXT Context)
{
    return TmLinuxSetupStack(Context, NULL);
}

/*
 * Process create hook for Linux personality.
 * Initializes Linux-specific process state.
 */
static
NTSTATUS
NTAPI
TmAbiLinuxProcessCreate(
    _Inout_ PEPROCESS Process,
    _In_ PTM_ABI_CREATE_CONTEXT Context)
{
    UNREFERENCED_PARAMETER(Context);

    if (Process == NULL) return STATUS_INVALID_PARAMETER;

    DPRINT1("TMABI LINUX: Process create for PID %lu\n", Process->UniqueProcessId);
    return STATUS_SUCCESS;
}

/*
 * Process destroy hook for Linux personality.
 * Cleans up Linux-specific process state.
 */
static
VOID
NTAPI
TmAbiLinuxProcessDestroy(
    _Inout_ PEPROCESS Process)
{
    PTM_LINUX_PROCESS_DATA LinuxData;
    NTSTATUS ExitStatus;

    if (Process == NULL) return;

    /*
     * Called by the process manager when the last thread exits, in the
     * context of that process, whatever ended it: exit(), a fatal signal,
     * kernel termination or NT TerminateProcess. This is the only place the
     * Linux per-process state is released.
     */
    LinuxData = Process->AbiProcessData;
    if (LinuxData == NULL) return;

    DPRINT("TMABI LINUX: Process destroy for PID %lu\n",
            (ULONG)(ULONG_PTR)Process->UniqueProcessId);

    /* Tell the parent. exit() and the fatal-signal paths have recorded the
     * exact status already (this call then changes nothing); otherwise derive one from
     * the NT exit status, which is 128 + signal for those paths. */
    TmLinuxItimerRelease(LinuxData);
    TmLinuxPosixTimersRelease(LinuxData);
    {
        PVOID Table;

        /* /proc readers look at this table under the signal lock */
        TmLinuxSignalLockProcessData();
        Table = LinuxData->FdTable;
        LinuxData->FdTable = NULL;
        TmLinuxSignalUnlockProcessData();
        TmfsFdTableDestroy(Table);
    }
    ExitStatus = Process->ExitStatus;
    TmLinuxNoteProcessExit(Process,
                           LinuxData->ExitRecorded ? LinuxData->ExitWaitStatus :
                           (ExitStatus > 128 && ExitStatus <= 128 + 64)
                           ? (LONG)(ExitStatus - 128)
                           : (LONG)((ExitStatus & 0xFF) << 8));

    TmLinuxVforkRelease(Process, FALSE);    /* killed while a vfork child */
    TmLinuxProcRemoveProcess(Process);
    TmLinuxSignalSetProcessData(Process, NULL);
    if (LinuxData->CurrentWorkingDirectory != NULL)
    {
        TmfsDereferenceDentry(LinuxData->CurrentWorkingDirectory);
    }
    TmLinuxMountRelease(LinuxData);
    TmLinuxMmRelease(LinuxData->Mm);
    TmLinuxSeccompRelease(LinuxData->SeccompFilter);
    TmLinuxGroupsRelease(LinuxData->Groups);
    TmLinuxShmDetachAll((ULONG)(ULONG_PTR)Process->UniqueProcessId);
    TmLinuxSysvIpcExit((ULONG)(ULONG_PTR)Process->UniqueProcessId);   /* SEM_UNDO */
    ExFreePoolWithTag(LinuxData, 'nLmT');
}

/*
 * File descriptor table for Linux personality
 */
typedef struct _TM_LINUX_FD_ENTRY {
    BOOLEAN InUse;
    PTMFS_FILE File;
    ULONG Flags;
} TM_LINUX_FD_ENTRY, *PTM_LINUX_FD_ENTRY;

#define TM_LINUX_MAX_FDS 256

/*
 * Syscall dispatch hook for Linux personality.
 * Handles Linux syscalls with the x86-64 calling convention.
 */
static
VOID
TmAbiLinuxSyscallDispatchOne(
    _Inout_ PKTRAP_FRAME Frame);

static
VOID
NTAPI
TmAbiLinuxSyscallDispatch(
    _Inout_ PKTRAP_FRAME Frame)
{
    ULONG SyscallNum;

    if (Frame == NULL) return;

    /* Every thread that makes a Linux system call has its Linux data */
    if (TmLinuxCurrentThreadData() == NULL)
    {
        Frame->Rax = (ULONG_PTR)-12;   /* -ENOMEM */
        return;
    }

    /* A signal that arrived while the process ran in user mode is handled
     * first; the system call is then made again (tmabi_linux_signal.c). */
    if (TmLinuxSignalsBeforeSyscall(Frame))
    {
        return;
    }

    SyscallNum = (ULONG)Frame->Rax;
    TmAbiLinuxSyscallDispatchOne(Frame);
    TmLinuxSignalsAfterSyscall(Frame, SyscallNum);
}

static
VOID
TmAbiLinuxSyscallDispatchOne(
    _Inout_ PKTRAP_FRAME Frame)
{
    ULONG SyscallNum = (ULONG)Frame->Rax;
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    
    /* seccomp (tmabi_linux_seccomp.c): the filters decide before the call runs */
    if (LinuxData != NULL && LinuxData->SeccompMode != 0)
    {
        LONG_PTR SeccompResult;

        if (!TmLinuxSeccompEnter(Frame, SyscallNum, &SeccompResult))
        {
            Frame->Rax = (ULONG_PTR)SeccompResult;
            return;
        }
    }
    
    /* Extract arguments from x86-64 registers:
     * arg0: RDI
     * arg1: RSI
     * arg2: RDX
     * arg3: R10
     * arg4: R8
     * arg5: R9
     */
    
    switch (SyscallNum)
    {
        case 0:  /* sys_read */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysRead((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (SIZE_T)Frame->Rdx));
            break;
        }
        
        case 1:  /* sys_write */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysWrite((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (SIZE_T)Frame->Rdx));
            break;
        }
        
        case 3:  /* sys_close */
        {
            int fd = (int)Frame->Rdi;
            
            DPRINT("TMABI LINUX: sys_close(fd=%d)\n", fd);
            
            /* Drop the descriptor; the last reference closes the file,
             * including pipe ends (TmfsCloseFile) */
            LONG_PTR result = TmfsFreeFd((ULONG)fd);
            if (result == 0)
            {
                Frame->Rax = 0;  /* Success */
            }
            else
            {
                Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
            }
            break;
        }
        
        case 4:  /* sys_stat */
        case 6:  /* sys_lstat */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysFstatat(-100, (PCSTR)Frame->Rdi, (PVOID)Frame->Rsi, SyscallNum == 6 ? 0x100 : 0));
            break;
        }
        
        case 5:  /* sys_fstat */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysFstat((LONG)Frame->Rdi, (PVOID)Frame->Rsi));
            break;
        }
        
        case 19:  /* sys_readv */
        case 20:  /* sys_writev */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysReadvWritev((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (LONG)Frame->Rdx, SyscallNum == 20));
            break;
        }
        
        case 8:  /* sys_lseek */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysLseek((LONG)Frame->Rdi, (LONG64)Frame->Rsi, (ULONG)Frame->Rdx));
            break;
        }
        
        case 9:  /* sys_mmap */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysMmap((ULONG_PTR)Frame->Rdi, (SIZE_T)Frame->Rsi,
                                                   (ULONG)Frame->Rdx, (ULONG)Frame->R10,
                                                   (LONG)Frame->R8, (ULONG64)Frame->R9);
            if ((LONG_PTR)Frame->Rax >= 0 && LinuxData != NULL && LinuxData->MlockFuture)
            {
                TmLinuxMlockNewMapping((ULONG_PTR)Frame->Rax, (SIZE_T)Frame->Rsi);
            }
            break;
        }

        case 17:  /* sys_pread64 */
        case 18:  /* sys_pwrite64 */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysPread((LONG)Frame->Rdi, (PVOID)Frame->Rsi,
                                                    (SIZE_T)Frame->Rdx, (LONG64)Frame->R10,
                                                    (BOOLEAN)(SyscallNum == 18));
            break;
        }

        case 324:  /* sys_membarrier */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysMembarrier((LONG)Frame->Rdi, (ULONG)Frame->Rsi, (LONG)Frame->Rdx);
            break;
        }

        case 309:  /* sys_getcpu */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysGetcpu((PULONG)Frame->Rdi, (PULONG)Frame->Rsi);
            break;
        }

        case 203:  /* sys_sched_setaffinity */
        case 204:  /* sys_sched_getaffinity */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysSchedAffinity((LONG)Frame->Rdi, (SIZE_T)Frame->Rsi, (PVOID)Frame->Rdx,
                                                            (BOOLEAN)(SyscallNum == 203));
            break;
        }

        case 334:  /* sys_rseq */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysRseq((PVOID)Frame->Rdi, (ULONG)Frame->Rsi, (LONG)Frame->Rdx,
                                                   (ULONG)Frame->R10);
            break;
        }

        case 25:  /* sys_mremap */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysMremap((ULONG_PTR)Frame->Rdi, (SIZE_T)Frame->Rsi, (SIZE_T)Frame->Rdx,
                                                     (ULONG)Frame->R10, (ULONG_PTR)Frame->R8);
            break;
        }

        case 28:  /* sys_madvise */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysMadvise((ULONG_PTR)Frame->Rdi, (SIZE_T)Frame->Rsi, (ULONG)Frame->Rdx);
            break;
        }

        case 24:  /* sys_sched_yield */
        {
            ZwYieldExecution();
            Frame->Rax = 0;
            break;
        }

        case 26:  /* sys_msync */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysMsync((ULONG_PTR)Frame->Rdi, (SIZE_T)Frame->Rsi, (ULONG)Frame->Rdx);
            break;
        }

        case 10:  /* sys_mprotect */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysMprotect((ULONG_PTR)Frame->Rdi, (SIZE_T)Frame->Rsi, (ULONG)Frame->Rdx));
            break;
        }
        
        case 11:  /* sys_munmap */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysMunmap((ULONG_PTR)Frame->Rdi, (SIZE_T)Frame->Rsi));
            break;
        }
        
        case 12:  /* sys_brk */
        {
            PVOID brk_addr = (PVOID)Frame->Rdi;
            
            DPRINT("TMABI LINUX: sys_brk(addr=0x%p)\n", brk_addr);
            
            if (LinuxData != NULL)
            {
                /* Return current program break */
                Frame->Rax = (ULONG_PTR)LinuxData->ProgramBreak;
            }
            else
            {
                Frame->Rax = 0;
            }
            break;
        }
        
        case 16:  /* sys_ioctl */
        {
            int fd = (int)Frame->Rdi;
            ULONG request = (ULONG)Frame->Rsi;
            PVOID argp = (PVOID)Frame->Rdx;
            
            DPRINT("TMABI LINUX: sys_ioctl(fd=%d, request=0x%lx, argp=0x%p)\n", fd, request, argp);
            
            /* Get file from descriptor table */
            PTMFS_FILE file = TmfsGetFileFromFd((ULONG)fd);
            
            if (file != NULL && file->SpecialType == TM_SPECIAL_PTMX)
            {
                Frame->Rax = (ULONG_PTR)TmLinuxPtmxIoctl(file, request, argp);
                break;
            }
#ifdef ENABLE_TM_LINUX_INPUT
            if (file != NULL && file->SpecialType == TM_SPECIAL_EVDEV)
            {
                Frame->Rax = (ULONG_PTR)TmLinuxEvdevIoctl(file, request, argp);
                break;
            }
#endif
#ifdef ENABLE_TM_LINUX_DRM
            if (file != NULL && file->SpecialType == TM_SPECIAL_DRM)
            {
                Frame->Rax = (ULONG_PTR)TmLinuxDrmIoctl(file, request, argp);
                break;
            }
            if (file != NULL && file->SpecialType == TM_SPECIAL_DMABUF)
            {
                Frame->Rax = (ULONG_PTR)TmLinuxDmaBufIoctl(file, request, argp);
                break;
            }
#endif
            if (file != NULL && file->SpecialType == TM_SPECIAL_TTY)
            {
                Frame->Rax = (ULONG_PTR)TmLinuxTtyIoctl(file->SpecialContext, request, argp);
                break;
            }
            if (file != NULL && file->SpecialType == TM_SPECIAL_UNIX)
            {
                Frame->Rax = (ULONG_PTR)TmLinuxUnixIoctl(file, request, argp);
                break;
            }
            if (file != NULL && file->SpecialType == TM_SPECIAL_INET)
            {
                Frame->Rax = (ULONG_PTR)TmLinuxInetIoctl(file, request, argp);
                break;
            }
            if (file != NULL && file->SpecialType == TM_SPECIAL_NETLINK)
            {
                Frame->Rax = (ULONG_PTR)TmLinuxNetlinkIoctl(file, request, argp);
                break;
            }
            if (file != NULL && file->SpecialType == TM_SPECIAL_INOTIFY)
            {
                if (request == 0x541B)  /* FIONREAD */
                {
                    LONG Queued = (LONG)TmLinuxInotifyQueuedBytes(file);

                    Frame->Rax = (ULONG_PTR)TmLinuxCopyToUser(argp, &Queued, sizeof(Queued), 1);
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-25;    /* -ENOTTY */
                }
                break;
            }

            /* Handle PTY-specific ioctls */
            if (file != NULL && (file->IsPtyMaster || file->IsPtySlave))
            {
                ULONG Result;
                NTSTATUS Status = TmfsPtyIoctl(file, request, argp, &Result);
                
                if (NT_SUCCESS(Status))
                {
                    Frame->Rax = 0;
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-25;  /* -ENOTTY */
                }
                break;
            }
            
            if (file == NULL)
            {
                Frame->Rax = (ULONG_PTR)-9;   /* -EBADF */
                break;
            }
            if (file->Inode != NULL && file->Inode->FileType == TMFS_FILE_BLOCKDEV &&
                file->Inode->DevType == TMFS_DEV_DISK)
            {
                Frame->Rax = (ULONG_PTR)TmLinuxDiskIoctl(file, request, argp);
                break;
            }
            if (file->Inode == NULL || file->Inode->FileType != TMFS_FILE_CHARDEV ||
                file->Inode->DevType != TMFS_DEV_TTY)
            {
                /* Pipes, files and other devices are not terminals; isatty()
                 * depends on this answer */
                Frame->Rax = (ULONG_PTR)-25;  /* -ENOTTY */
                break;
            }

            /* Terminal I/O ioctls */
            switch (request)
            {
                case 0x5401:  /* TCGETS */
                case 0x5402:  /* TCSETS */
                case 0x5403:  /* TCSETSW */
                case 0x5404:  /* TCSETSF */
                {
                    /* The console (/dev/console, /dev/tty: output to the
                     * kernel log, no input) has one termios, as a Linux tty
                     * does. It is stored and returned; it changes nothing
                     * since the console has no line discipline (terminals
                     * from tmterm and ptys are TM_SPECIAL_TTY, above). */
                    LONG_PTR Result = 0;

                    ExAcquireFastMutex(&TmConsoleLock);
                    TmConsoleTermiosInit();
                    __try
                    {
                        if (request == 0x5401)
                        {
                            ProbeForWrite(argp, sizeof(TmConsoleTermios), 1);
                            RtlCopyMemory(argp, TmConsoleTermios, sizeof(TmConsoleTermios));
                        }
                        else
                        {
                            UCHAR New[sizeof(TmConsoleTermios)];

                            ProbeForRead(argp, sizeof(New), 1);
                            RtlCopyMemory(New, argp, sizeof(New));
                            RtlCopyMemory(TmConsoleTermios, New, sizeof(New));
                        }
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        Result = -14;   /* -EFAULT */
                    }
                    ExReleaseFastMutex(&TmConsoleLock);
                    Frame->Rax = (ULONG_PTR)Result;
                    break;
                }
                
                case 0x5409:  /* TIOCGPGRP - Get foreground process group */
                {
                    __try
                    {
                        ProbeForWrite(argp, sizeof(ULONG), sizeof(ULONG));
                        
                        /* Check if this is a PTY device */
                        PTMFS_FILE file = TmfsGetFileFromFd((ULONG)fd);
                        if (file != NULL && (file->IsPtyMaster || file->IsPtySlave))
                        {
                            ULONG Pgid;
                            NTSTATUS Status = TmLinuxTcgetpgrp(file, &Pgid);
                            if (NT_SUCCESS(Status))
                            {
                                *(PULONG)argp = Pgid;
                                Frame->Rax = 0;
                            }
                            else
                            {
                                Frame->Rax = (ULONG_PTR)-25;  /* -ENOTTY */
                            }
                        }
                        else if (LinuxData != NULL && LinuxData->ProcessGroupId != NULL)
                        {
                            *(PULONG)argp = (ULONG)(ULONG_PTR)LinuxData->ProcessGroupId;
                            Frame->Rax = 0;
                        }
                        else
                        {
                            *(PULONG)argp = (ULONG)(ULONG_PTR)Process->UniqueProcessId;
                            Frame->Rax = 0;
                        }
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
                    }
                    break;
                }
                
                case 0x540A:  /* TIOCSPGRP - Set foreground process group */
                {
                    __try
                    {
                        ProbeForRead(argp, sizeof(ULONG), sizeof(ULONG));
                        ULONG Pgid = *(PULONG)argp;
                        
                        /* Check if this is a PTY device */
                        PTMFS_FILE file = TmfsGetFileFromFd((ULONG)fd);
                        if (file != NULL && (file->IsPtyMaster || file->IsPtySlave))
                        {
                            NTSTATUS Status = TmLinuxTcsetpgrp(file, Pgid);
                            if (NT_SUCCESS(Status))
                            {
                                Frame->Rax = 0;
                            }
                            else
                            {
                                Frame->Rax = (ULONG_PTR)-25;  /* -ENOTTY */
                            }
                        }
                        else if (LinuxData != NULL)
                        {
                            LinuxData->ProcessGroupId = (PVOID)(ULONG_PTR)Pgid;
                            Frame->Rax = 0;
                        }
                        else
                        {
                            Frame->Rax = (ULONG_PTR)-3;  /* -ESRCH */
                        }
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
                    }
                    break;
                }
                
                case 0x5413:  /* TIOCGWINSZ */
                case 0x5414:  /* TIOCSWINSZ */
                {
                    LONG_PTR Result = 0;

                    ExAcquireFastMutex(&TmConsoleLock);
                    __try
                    {
                        if (request == 0x5413)
                        {
                            ProbeForWrite(argp, sizeof(TmConsoleWinsize), sizeof(USHORT));
                            RtlCopyMemory(argp, TmConsoleWinsize, sizeof(TmConsoleWinsize));
                        }
                        else
                        {
                            USHORT New[4];

                            ProbeForRead(argp, sizeof(New), sizeof(USHORT));
                            RtlCopyMemory(New, argp, sizeof(New));
                            RtlCopyMemory(TmConsoleWinsize, New, sizeof(New));
                        }
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        Result = -14;   /* -EFAULT */
                    }
                    ExReleaseFastMutex(&TmConsoleLock);
                    Frame->Rax = (ULONG_PTR)Result;
                    break;
                }
                
                default:
                    /* What Linux answers for a request a tty does not know */
                    Frame->Rax = (ULONG_PTR)-25;  /* -ENOTTY */
                    break;
            }
            break;
        }
        
        case 95:  /* sys_umask */
        {
            if (LinuxData == NULL)
            {
                Frame->Rax = 022;
                break;
            }
            Frame->Rax = LinuxData->Umask;
            LinuxData->Umask = (ULONG)Frame->Rdi & 0777;
            break;
        }
        
        case 21:  /* sys_access */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysFaccessat(-100, (PCSTR)Frame->Rdi, (ULONG)Frame->Rsi, 0));
            break;
        }
        
        case 269:  /* sys_faccessat */
        case 439:  /* sys_faccessat2 */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysFaccessat((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (ULONG)Frame->Rdx, SyscallNum == 439 ? (ULONG)Frame->R10 : 0));
            break;
        }
        
        case 81:  /* sys_fchdir */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysFchdir((LONG)Frame->Rdi));
            break;
        }
        
        case 302:  /* sys_prlimit64 */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysPrlimit64((LONG)Frame->Rdi, (ULONG)Frame->Rsi, (PVOID)Frame->Rdx, (PVOID)Frame->R10));
            break;
        }
        
        case 39:  /* sys_getpid */
        {
            Frame->Rax = (ULONG_PTR)Process->UniqueProcessId;
            break;
        }
        
        case 110:  /* sys_getppid */
        {
            if (LinuxData != NULL && LinuxData->ParentProcessId != NULL)
            {
                Frame->Rax = (ULONG_PTR)LinuxData->ParentProcessId;
            }
            else
            {
                /* Return init process (PID 1) if no parent */
                Frame->Rax = 1;
            }
            break;
        }
        
        case 111:  /* sys_getpgrp */
        {
            if (LinuxData != NULL && LinuxData->ProcessGroupId != NULL)
            {
                Frame->Rax = (ULONG_PTR)LinuxData->ProcessGroupId;
            }
            else
            {
                /* Default to own PID */
                Frame->Rax = (ULONG_PTR)Process->UniqueProcessId;
            }
            break;
        }
        
        case 186:  /* sys_gettid */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysGettid();
            break;
        }
        
        case 96:
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysGettimeofday((PVOID)Frame->Rdi, (PVOID)Frame->Rsi);
            break;
        }

        case 201:
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysTime((PVOID)Frame->Rdi);
            break;
        }

        case 228:  /* sys_clock_gettime */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysClockGettime((LONG)Frame->Rdi, (PVOID)Frame->Rsi);
            break;
        }
        
        case 158:  /* sys_arch_prctl */
        {
            int code = (int)Frame->Rdi;
            ULONG64 addr = (ULONG64)Frame->Rsi;
            
            DPRINT("TMABI LINUX: sys_arch_prctl(code=0x%x, addr=0x%llx)\n", code, addr);
            
            /* ARCH_SET_FS = 0x1002 */
            if (code == 0x1002)
            {
                if (addr >= (ULONG64)MmUserProbeAddress)
                {
                    Frame->Rax = (ULONG_PTR)-1;
                }
                else if (LinuxData != NULL)
                {
                    /* Per thread (TLS); a new process's first thread
                     * starts from the process value */
                    PsGetCurrentThread()->AbiFsBase = addr;
                    PsGetCurrentThread()->AbiFsBaseValid = TRUE;
                    __writemsr(MSR_FS_BASE, addr);
                    DPRINT("TMABI LINUX: FS base set to 0x%llx\n", addr);
                    Frame->Rax = 0;
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-22;  /* -EINVAL */
                }
            }
            /* ARCH_GET_FS = 0x1003 */
            else if (code == 0x1003)
            {
                if (LinuxData != NULL)
                {
                    __try
                    {
                        ProbeForWrite((PVOID)addr, sizeof(ULONG64), sizeof(ULONG64));
                        *(PULONG64)addr = PsGetCurrentThread()->AbiFsBase;
                        Frame->Rax = 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
                    }
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-22;  /* -EINVAL */
                }
            }
            else
            {
                Frame->Rax = (ULONG_PTR)-22;  /* -EINVAL */
            }
            break;
        }
        
        case 60:  /* sys_exit */
        {
            int status = (int)Frame->Rdi;
            
            DPRINT1("TMABI LINUX: sys_exit(status=%d)\n", status);
            
            /*
             * exit() ends the calling thread; the last thread ending is
             * the end of the process (tmabi_linux_thread.c).
             */
            TmLinuxSysExitThread(status);
            
            /* Should not reach here */
            Frame->Rax = (ULONG_PTR)-3;  /* -ESRCH */
            break;
        }
        
        case 63:  /* sys_uname */
        {
            PVOID buf = (PVOID)Frame->Rdi;
            
            DPRINT("TMABI LINUX: sys_uname(buf=0x%p)\n", buf);
            
            /* Return Linux-compatible uname structure */
            /* struct utsname has 6 fields of 65 bytes each */
            CHAR Uts[65 * 6];

            /* sysname, nodename, release, version, machine, domainname */
            RtlZeroMemory(Uts, sizeof(Uts));
            RtlCopyMemory(Uts, "Linux", 6);
            TmLinuxUtsNames(Uts + 65, Uts + 325);
            RtlCopyMemory(Uts + 130, TM_LINUX_UNAME_RELEASE, sizeof(TM_LINUX_UNAME_RELEASE));
            RtlCopyMemory(Uts + 195, TM_LINUX_UNAME_VERSION, sizeof(TM_LINUX_UNAME_VERSION));
            RtlCopyMemory(Uts + 260, "x86_64", 7);
            __try
            {
                ProbeForWrite(buf, sizeof(Uts), 1);
                RtlCopyMemory(buf, Uts, sizeof(Uts));
                Frame->Rax = 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 72:  /* sys_fcntl */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysFcntl((LONG)Frame->Rdi, (ULONG)Frame->Rsi, (ULONG64)Frame->Rdx));
            break;
        }
        
        case 76:
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysTruncate((PCSTR)Frame->Rdi, (LONG64)Frame->Rsi);
            break;
        }

        case 77:
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysFtruncate((LONG)Frame->Rdi, (LONG64)Frame->Rsi);
            break;
        }

        case 258:
            Frame->Rax = (ULONG_PTR)TmLinuxSysMkdirat((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (ULONG)Frame->Rdx);
            break;

        case 64:   /* semget */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSemget((LONG)Frame->Rdi, (LONG)Frame->Rsi, (ULONG)Frame->Rdx);
            break;

        case 65:   /* semop */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSemtimedop((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (ULONG)Frame->Rdx, NULL);
            break;

        case 220:  /* semtimedop */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSemtimedop((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (ULONG)Frame->Rdx,
                                                         (PVOID)Frame->R10);
            break;

        case 66:   /* semctl */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSemctl((LONG)Frame->Rdi, (LONG)Frame->Rsi, (LONG)Frame->Rdx,
                                                     (ULONG_PTR)Frame->R10);
            break;

        case 68:   /* msgget */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMsgget((LONG)Frame->Rdi, (ULONG)Frame->Rsi);
            break;

        case 69:   /* msgsnd */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMsgsnd((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (SIZE_T)Frame->Rdx,
                                                     (ULONG)Frame->R10);
            break;

        case 70:   /* msgrcv */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMsgrcv((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (SIZE_T)Frame->Rdx,
                                                     (LONG64)Frame->R10, (ULONG)Frame->R8);
            break;

        case 71:   /* msgctl */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMsgctl((LONG)Frame->Rdi, (LONG)Frame->Rsi, (PVOID)Frame->Rdx);
            break;

        case 29:   /* shmget */
            Frame->Rax = (ULONG_PTR)TmLinuxSysShmget((LONG)Frame->Rdi, (ULONG64)Frame->Rsi, (ULONG)Frame->Rdx);
            break;

        case 30:   /* shmat */
            Frame->Rax = (ULONG_PTR)TmLinuxSysShmat((LONG)Frame->Rdi, (ULONG_PTR)Frame->Rsi, (ULONG)Frame->Rdx);
            break;

        case 67:   /* shmdt */
            Frame->Rax = (ULONG_PTR)TmLinuxSysShmdt((ULONG_PTR)Frame->Rdi);
            break;

        case 31:   /* shmctl */
            Frame->Rax = (ULONG_PTR)TmLinuxSysShmctl((LONG)Frame->Rdi, (LONG)Frame->Rsi, (PVOID)Frame->Rdx);
            break;

        case 125:  /* capget */
            Frame->Rax = (ULONG_PTR)TmLinuxSysCapget((PVOID)Frame->Rdi, (PVOID)Frame->Rsi);
            break;

        case 126:  /* capset */
            Frame->Rax = (ULONG_PTR)TmLinuxSysCapset((PVOID)Frame->Rdi, (PVOID)Frame->Rsi);
            break;

        case 149:  /* mlock */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMlock((ULONG_PTR)Frame->Rdi, (SIZE_T)Frame->Rsi, 0);
            break;

        case 325:  /* mlock2 */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMlock((ULONG_PTR)Frame->Rdi, (SIZE_T)Frame->Rsi, (ULONG)Frame->Rdx);
            break;

        case 150:  /* munlock */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMunlock((ULONG_PTR)Frame->Rdi, (SIZE_T)Frame->Rsi);
            break;

        case 151:  /* mlockall */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMlockall((ULONG)Frame->Rdi);
            break;

        case 152:  /* munlockall */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMunlockall();
            break;

        case 103:  /* syslog */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSyslog((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (LONG)Frame->Rdx);
            break;

        case 170:  /* sethostname */
        case 171:  /* setdomainname */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSetUtsName(SyscallNum == 171, (PCSTR)Frame->Rdi, (LONG)Frame->Rsi);
            break;

        case 133:  /* mknod */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMknodat(-100, (PCSTR)Frame->Rdi, (ULONG)Frame->Rsi, (ULONG)Frame->Rdx);
            break;

        case 259:  /* mknodat */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMknodat((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (ULONG)Frame->Rdx,
                                                      (ULONG)Frame->R10);
            break;

        case 263:
            Frame->Rax = (ULONG_PTR)TmLinuxSysUnlinkat((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (ULONG)Frame->Rdx);
            break;

        case 264:
            Frame->Rax = (ULONG_PTR)TmLinuxSysRenameat2((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (LONG)Frame->Rdx,
                                                         (PCSTR)Frame->R10, 0);
            break;

        case 316:
            Frame->Rax = (ULONG_PTR)TmLinuxSysRenameat2((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (LONG)Frame->Rdx,
                                                         (PCSTR)Frame->R10, (ULONG)Frame->R8);
            break;

        case 266:
            Frame->Rax = (ULONG_PTR)TmLinuxSysSymlinkat((PCSTR)Frame->Rdi, (LONG)Frame->Rsi, (PCSTR)Frame->Rdx);
            break;

        case 94:
            Frame->Rax = (ULONG_PTR)TmLinuxSysFchownat(-100, (PCSTR)Frame->Rdi, (ULONG)Frame->Rsi, (ULONG)Frame->Rdx, 0x100);
            break;

        case 260:
            Frame->Rax = (ULONG_PTR)TmLinuxSysFchownat((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (ULONG)Frame->Rdx,
                                                        (ULONG)Frame->R10, (ULONG)Frame->R8);
            break;

        case 452:  /* sys_fchmodat2 */
            Frame->Rax = (ULONG_PTR)TmLinuxSysFchmodat((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (ULONG)Frame->Rdx,
                                                      (ULONG)Frame->R10);
            break;

        case 268:
            Frame->Rax = (ULONG_PTR)TmLinuxSysFchmodat((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (ULONG)Frame->Rdx, 0);
            break;

        case 74:
        case 75:
            Frame->Rax = (ULONG_PTR)TmLinuxSysSyncFd((LONG)Frame->Rdi, TRUE);
            break;

        case 306:
            Frame->Rax = (ULONG_PTR)TmLinuxSysSyncFd((LONG)Frame->Rdi, FALSE);
            break;

        case 162:
            Frame->Rax = (ULONG_PTR)TmLinuxSysSync();
            break;

        case 221:
            Frame->Rax = (ULONG_PTR)TmLinuxSysFadvise((LONG)Frame->Rdi, (LONG64)Frame->Rsi, (LONG64)Frame->Rdx,
                                                       (LONG)Frame->R10);
            break;

        case 118:
        case 120:
            Frame->Rax = (ULONG_PTR)TmLinuxSysGetresid(SyscallNum, (PULONG)Frame->Rdi, (PULONG)Frame->Rsi,
                                                       (PULONG)Frame->Rdx);
            break;

        case 222:
            Frame->Rax = (ULONG_PTR)TmLinuxSysTimerCreate((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (PLONG)Frame->Rdx);
            break;

        case 223:
            Frame->Rax = (ULONG_PTR)TmLinuxSysTimerSettime((LONG)Frame->Rdi, (ULONG)Frame->Rsi, (PVOID)Frame->Rdx,
                                                            (PVOID)Frame->R10);
            break;

        case 224:
            Frame->Rax = (ULONG_PTR)TmLinuxSysTimerGettime((LONG)Frame->Rdi, (PVOID)Frame->Rsi);
            break;

        case 225:
            Frame->Rax = (ULONG_PTR)TmLinuxSysTimerGetoverrun((LONG)Frame->Rdi);
            break;

        case 226:
            Frame->Rax = (ULONG_PTR)TmLinuxSysTimerDelete((LONG)Frame->Rdi);
            break;

        case 326:
            Frame->Rax = (ULONG_PTR)TmLinuxSysCopyFileRange((LONG)Frame->Rdi, (PLONG64)Frame->Rsi, (LONG)Frame->Rdx,
                                                             (PLONG64)Frame->R10, (SIZE_T)Frame->R8, (ULONG)Frame->R9);
            break;

        case 188: case 189: case 190:   /* setxattr, lsetxattr, fsetxattr */
        case 191: case 192: case 193:   /* getxattr, lgetxattr, fgetxattr */
            Frame->Rax = (ULONG_PTR)TmLinuxSysXattr((ULONG)SyscallNum,
                                                    (SyscallNum % 3 == 1) ? NULL : (PCSTR)Frame->Rdi,
                                                    (LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (PVOID)Frame->Rdx,
                                                    (SIZE_T)Frame->R10, (ULONG)Frame->R8);
            break;

        case 194: case 195: case 196:   /* listxattr, llistxattr, flistxattr */
            Frame->Rax = (ULONG_PTR)TmLinuxSysXattr((ULONG)SyscallNum,
                                                    (SyscallNum == 196) ? NULL : (PCSTR)Frame->Rdi,
                                                    (LONG)Frame->Rdi, NULL, (PVOID)Frame->Rsi,
                                                    (SIZE_T)Frame->Rdx, 0);
            break;

        case 197: case 198: case 199:   /* removexattr, lremovexattr, fremovexattr */
            Frame->Rax = (ULONG_PTR)TmLinuxSysXattr((ULONG)SyscallNum,
                                                    (SyscallNum == 199) ? NULL : (PCSTR)Frame->Rdi,
                                                    (LONG)Frame->Rdi, (PCSTR)Frame->Rsi, NULL, 0, 0);
            break;

        case 253:  /* sys_inotify_init */
            Frame->Rax = (ULONG_PTR)TmLinuxSysInotifyInit1(0);
            break;

        case 294:  /* sys_inotify_init1 */
            Frame->Rax = (ULONG_PTR)TmLinuxSysInotifyInit1((ULONG)Frame->Rdi);
            break;

        case 254:  /* sys_inotify_add_watch */
            Frame->Rax = (ULONG_PTR)TmLinuxSysInotifyAddWatch((LONG)Frame->Rdi, (PCSTR)Frame->Rsi,
                                                              (ULONG)Frame->Rdx);
            break;

        case 255:  /* sys_inotify_rm_watch */
            Frame->Rax = (ULONG_PTR)TmLinuxSysInotifyRmWatch((LONG)Frame->Rdi, (LONG)Frame->Rsi);
            break;

        case 276:  /* sys_tee */
            Frame->Rax = (ULONG_PTR)TmLinuxSysTee((LONG)Frame->Rdi, (LONG)Frame->Rsi, (SIZE_T)Frame->Rdx,
                                                  (ULONG)Frame->R10);
            break;

        case 278:  /* sys_vmsplice */
            Frame->Rax = (ULONG_PTR)TmLinuxSysVmsplice((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (ULONG64)Frame->Rdx,
                                                       (ULONG)Frame->R10);
            break;

        case 275:
            Frame->Rax = (ULONG_PTR)TmLinuxSysSplice((LONG)Frame->Rdi, (PLONG64)Frame->Rsi, (LONG)Frame->Rdx,
                                                      (PLONG64)Frame->R10, (SIZE_T)Frame->R8, (ULONG)Frame->R9);
            break;

        case 38:
            Frame->Rax = (ULONG_PTR)TmLinuxSysSetitimer((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (PVOID)Frame->Rdx);
            break;

        case 36:
            Frame->Rax = (ULONG_PTR)TmLinuxSysGetitimer((LONG)Frame->Rdi, (PVOID)Frame->Rsi);
            break;

        case 37:
            Frame->Rax = (ULONG_PTR)TmLinuxSysAlarm((ULONG)Frame->Rdi);
            break;

        case 73:
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysFlock((LONG)Frame->Rdi, (ULONG)Frame->Rsi);
            break;
        }

        case 319:
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysMemfdCreate((PCSTR)Frame->Rdi, (ULONG)Frame->Rsi);
            break;
        }
        
        case 82:
            Frame->Rax = (ULONG_PTR)TmLinuxSysRenameat2(-100, (PCSTR)Frame->Rdi, -100, (PCSTR)Frame->Rsi, 0);
            break;

        case 83:
            Frame->Rax = (ULONG_PTR)TmLinuxSysMkdirat(-100, (PCSTR)Frame->Rdi, (ULONG)Frame->Rsi);
            break;

        case 84:
            Frame->Rax = (ULONG_PTR)TmLinuxSysUnlinkat(-100, (PCSTR)Frame->Rdi, 0x200);
            break;

        case 86:  /* sys_link */
            Frame->Rax = (ULONG_PTR)TmLinuxSysLinkat(-100, (PCSTR)Frame->Rdi, -100, (PCSTR)Frame->Rsi, 0);
            break;

        case 265:  /* sys_linkat */
            Frame->Rax = (ULONG_PTR)TmLinuxSysLinkat((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (LONG)Frame->Rdx,
                                                     (PCSTR)Frame->R10, (ULONG)Frame->R8);
            break;

        case 87:
            Frame->Rax = (ULONG_PTR)TmLinuxSysUnlinkat(-100, (PCSTR)Frame->Rdi, 0);
            break;

        case 88:
            Frame->Rax = (ULONG_PTR)TmLinuxSysSymlinkat((PCSTR)Frame->Rdi, -100, (PCSTR)Frame->Rsi);
            break;

        case 90:
            Frame->Rax = (ULONG_PTR)TmLinuxSysFchmodat(-100, (PCSTR)Frame->Rdi, (ULONG)Frame->Rsi, 0);
            break;

        case 91:  /* sys_fchmod */
        {
            int fd = (int)Frame->Rdi;
            int mode = (int)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_fchmod(fd=%d, mode=%d)\n", fd, mode);
            
            PTMFS_FILE file = TmfsGetFileFromFd((ULONG)fd);
            if (file == NULL || file->Inode == NULL)
            {
                Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
                break;
            }
            
            __try
            {
                NTSTATUS status = TmfsSetMode(file->Inode, (ULONG)mode);
                if (NT_SUCCESS(status))
                {
                    TmLinuxNotifyDentry(file->Dentry, TM_IN_ATTRIB);
                    Frame->Rax = 0;
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-5;  /* -EIO */
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 92:
            Frame->Rax = (ULONG_PTR)TmLinuxSysFchownat(-100, (PCSTR)Frame->Rdi, (ULONG)Frame->Rsi, (ULONG)Frame->Rdx, 0);
            break;

        case 93:  /* sys_fchown */
        {
            int fd = (int)Frame->Rdi;
            ULONG uid = (ULONG)Frame->Rsi;
            ULONG gid = (ULONG)Frame->Rdx;
            
            DPRINT1("TMABI LINUX: sys_fchown(fd=%d, uid=%lu, gid=%lu)\n", fd, uid, gid);
            
            PTMFS_FILE file = TmfsGetFileFromFd((ULONG)fd);
            if (file == NULL || file->Inode == NULL)
            {
                Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
                break;
            }
            
            __try
            {
                NTSTATUS status = TmLinuxChownInode(file->Inode, uid, gid);
                if (NT_SUCCESS(status))
                {
                    TmLinuxNotifyDentry(file->Dentry, TM_IN_ATTRIB);
                    Frame->Rax = 0;
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-5;  /* -EIO */
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 137:
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysStatfs((PCSTR)Frame->Rdi, (PVOID)Frame->Rsi);
            break;
        }

        case 138:
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysFstatfs((LONG)Frame->Rdi, (PVOID)Frame->Rsi);
            break;
        }
        
        case 79:  /* sys_getcwd */
            Frame->Rax = (ULONG_PTR)TmLinuxSysGetcwd((PVOID)Frame->Rdi, (SIZE_T)Frame->Rsi);
            break;
        
        case 80:  /* sys_chdir */
            Frame->Rax = (ULONG_PTR)TmLinuxSysChdir((PCSTR)Frame->Rdi);
            break;

        case 89:  /* sys_readlink */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysReadlinkat(-100, (PCSTR)Frame->Rdi, (PVOID)Frame->Rsi,
                                                          (SIZE_T)Frame->Rdx));
            break;
        }

        case 267:  /* sys_readlinkat */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysReadlinkat((LONG)Frame->Rdi, (PCSTR)Frame->Rsi,
                                                          (PVOID)Frame->Rdx, (SIZE_T)Frame->R10));
            break;
        }

        case 280:  /* sys_utimensat */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysUtimensat((LONG)Frame->Rdi, (PCSTR)Frame->Rsi,
                                                         (PVOID)Frame->Rdx, (ULONG)Frame->R10));
            break;
        }

        case 99:  /* sys_sysinfo */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysSysinfo((PVOID)Frame->Rdi));
            break;
        }
        
        case 102:  /* sys_getuid */
        case 104:  /* sys_getgid */
        case 107:  /* sys_geteuid */
        case 108:  /* sys_getegid */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysGetId(SyscallNum);
            break;
        }
        
        case 217:  /* sys_getdents64 */
        {
            int fd = (int)Frame->Rdi;
            PVOID dirp = (PVOID)Frame->Rsi;
            ULONG count = (ULONG)Frame->Rdx;
            
            DPRINT("TMABI LINUX: sys_getdents64(fd=%d, dirp=0x%p, count=%u)\n", fd, dirp, count);
            
            /* Get file from descriptor table */
            PTMFS_FILE file = TmfsGetFileFromFd((ULONG)fd);
            if (file == NULL)
            {
                Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
                break;
            }
            
            /* Check if it's a directory */
            if (file->Inode == NULL || file->Inode->FileType != TMFS_FILE_DIRECTORY)
            {
                Frame->Rax = (ULONG_PTR)-20;  /* -ENOTDIR */
                break;
            }
            
            __try
            {
                ProbeForWrite(dirp, count, 1);
                
                ULONG bytesRead;
                NTSTATUS status = TmfsReadDirectory(file, dirp, count, &bytesRead);
                
                if (NT_SUCCESS(status))
                {
                    Frame->Rax = (LONG_PTR)bytesRead;
                }
                else if (status == STATUS_NO_MORE_ENTRIES)
                {
                    Frame->Rax = 0;  /* EOF */
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-5;  /* -EIO */
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 231:  /* sys_exit_group */
        {
            int status = (int)Frame->Rdi;
            
            DPRINT("TMABI LINUX: sys_exit_group(status=%d)\n", status);
            
            /* Call Linux-specific exit function */
            TmLinuxExit(status);
            
            /* Should not reach here, but if we do, return error */
            Frame->Rax = (ULONG_PTR)-3;  /* -ESRCH */
            break;
        }
        
        case 2:  /* sys_open */
        case 85:  /* sys_creat */
        case 257:  /* sys_openat */
        {
            BOOLEAN IsOpen = (SyscallNum == 2 || SyscallNum == 85);
            int dfd = IsOpen ? -100 : (int)Frame->Rdi;
            PVOID filename = (PVOID)(IsOpen ? Frame->Rdi : Frame->Rsi);
            int flags = (SyscallNum == 85) ? 01101 : (int)(IsOpen ? Frame->Rsi : Frame->Rdx);
            int mode = (SyscallNum == 85) ? (int)Frame->Rsi : (int)(IsOpen ? Frame->Rdx : Frame->R10);
            
            DPRINT("TMABI LINUX: sys_openat(dfd=%d, filename=0x%p, flags=%d, mode=%d)\n",
                    dfd, filename, flags, mode);
            
            if (flags & 020000000)
            {
                Frame->Rax = (ULONG_PTR)TmLinuxOpenTmpfile(dfd, (PCSTR)filename, (ULONG)flags, (ULONG)mode);
                break;
            }

            __try
            {
                /* Read the filename from user space */
                ProbeForRead(filename, 1, 1);
                
                /* Calculate string length */
                ULONG PathLen = 0;
                while (PathLen < 4096)
                {
                    if (((PUCHAR)filename)[PathLen] == '\0')
                        break;
                    PathLen++;
                }
                
                if (PathLen >= 4096)
                {
                    Frame->Rax = (ULONG_PTR)-36;  /* -ENAMETOOLONG */
                    break;
                }
                
                /* Allocate kernel buffer for path */
                PCHAR PathBuffer = ExAllocatePoolWithTag(NonPagedPool, PathLen + 1, 'PabT');
                if (PathBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                    break;
                }
                
                RtlCopyMemory(PathBuffer, filename, PathLen);
                PathBuffer[PathLen] = '\0';
                
                DPRINT("TMABI LINUX: Opening path '%s'\n", PathBuffer);

                /* /dev/pts/N of a terminal (not a TMFS pty) */
                if (strncmp(PathBuffer, "/dev/pts/", 9) == 0 && PathBuffer[9] >= '0' &&
                    PathBuffer[9] <= '9')
                {
                    ULONG Index = 0;
                    PCHAR Digit = PathBuffer + 9;

                    while (*Digit >= '0' && *Digit <= '9' && Index < 100000)
                    {
                        Index = Index * 10 + (ULONG)(*Digit++ - '0');
                    }
                    if (*Digit == '\0')
                    {
                        LONG_PTR TtyFd = TmLinuxTtyOpenIndex(Index, (ULONG)flags);

                        if (TtyFd != -6)
                        {
                            ExFreePoolWithTag(PathBuffer, 'PabT');
                            Frame->Rax = (ULONG_PTR)TtyFd;
                            break;
                        }
                    }
                }

                {
                    LONG_PTR FdResult;

                    if (TmLinuxOpenFdPath(PathBuffer, (ULONG)flags, &FdResult))
                    {
                        ExFreePoolWithTag(PathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)FdResult;
                        break;
                    }
                }

                /* /dev/tty is the caller's own controlling terminal */
                if (strcmp(PathBuffer, "/dev/tty") == 0)
                {
                    LONG_PTR TtyFd = TmLinuxTtyOpenControlling((ULONG)flags);

                    if (TtyFd != -6 /* -ENXIO: none, use the console node */)
                    {
                        ExFreePoolWithTag(PathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)TtyFd;
                        break;
                    }
                }
                
                /* Get TMFS superblock and root */
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;  /* -ENOENT */
                    break;
                }
                
                /* Resolve the path */
                UNICODE_STRING UnicodePath;
                ANSI_STRING AnsiPath;
                RtlInitAnsiString(&AnsiPath, PathBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodePath, &AnsiPath, TRUE);
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                    break;
                }
                
                PTMFS_DENTRY TargetDentry;
                PTMFS_FILE OpenedFile = NULL;
                if (dfd == -100 || PathBuffer[0] == '/' || PathBuffer[0] == '\0')
                {
                    Status = TmLinuxLookupFromCwd(Superblock->Root, &UnicodePath, &TargetDentry);
                }
                else
                {
                    /* Relative to an open directory (openat with a real dirfd) */
                    Status = TmLinuxLookupAt(dfd, PathBuffer, 0, &TargetDentry);
                    if (Status == STATUS_INVALID_HANDLE || Status == STATUS_NOT_A_DIRECTORY)
                    {
                        RtlFreeUnicodeString(&UnicodePath);
                        ExFreePoolWithTag(PathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)TmLinuxErrno(Status);
                        break;
                    }
                }
                
                RtlFreeUnicodeString(&UnicodePath);
                
                if (!NT_SUCCESS(Status))
                {
                    /* Check if we should create the file */
                    if (Status == STATUS_OBJECT_NAME_NOT_FOUND && (flags & 0x40))  /* O_CREAT */
                    {
                        /* Split path into directory and filename */
                        PCHAR LastSlash = NULL;
                        PCHAR ScanPtr = PathBuffer;
                        while (*ScanPtr != '\0')
                        {
                            if (*ScanPtr == '/')
                                LastSlash = ScanPtr;
                            ScanPtr++;
                        }
                        
                        PTMFS_DENTRY ParentDentry;
                        PCHAR FileName;
                        
                        if (LastSlash != NULL)
                        {
                            /* Extract parent directory path */
                            ULONG DirPathLen = (ULONG)(LastSlash - PathBuffer);
                            if (DirPathLen == 0) DirPathLen = 1;  /* Root directory */
                            
                            PCHAR DirPath = ExAllocatePoolWithTag(NonPagedPool, DirPathLen + 1, 'DpaT');
                            if (DirPath == NULL)
                            {
                                ExFreePoolWithTag(PathBuffer, 'PabT');
                                Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                                break;
                            }
                            
                            RtlCopyMemory(DirPath, PathBuffer, DirPathLen);
                            DirPath[DirPathLen] = '\0';
                            
                            Status = TmLinuxLookupAt(dfd, DirPath, 0, &ParentDentry);
                            ExFreePoolWithTag(DirPath, 'DpaT');
                            FileName = LastSlash + 1;
                        }
                        else
                        {
                            Status = TmLinuxLookupAt(dfd, "", 0x1000, &ParentDentry);
                            FileName = PathBuffer;
                        }
                        if (NT_SUCCESS(Status) && ParentDentry->Inode->FileType != TMFS_FILE_DIRECTORY)
                        {
                            TmfsDereferenceDentry(ParentDentry);
                            Status = STATUS_NOT_A_DIRECTORY;
                        }
                        if (!NT_SUCCESS(Status))
                        {
                            ExFreePoolWithTag(PathBuffer, 'PabT');
                            Frame->Rax = (ULONG_PTR)((Status == STATUS_INVALID_HANDLE) ? -9 :
                                                     (Status == STATUS_NOT_A_DIRECTORY) ? -20 : -2);
                            break;
                        }
                        
                        /* Create the file */
                        PTMFS_DENTRY NewDentry;
                        Status = TmfsCreateFile(ParentDentry, FileName, (ULONG)strlen(FileName),
                                                (ULONG)mode & 07777 & ~(LinuxData != NULL ? LinuxData->Umask : 0),
                                                &NewDentry);
                        if (NT_SUCCESS(Status))
                        {
                            TmLinuxNotifyEntry(ParentDentry, FileName, (ULONG)strlen(FileName), TM_IN_CREATE, 0,
                                               FALSE);
                        }
                        
                        TmfsDereferenceDentry(ParentDentry);
                        ExFreePoolWithTag(PathBuffer, 'PabT');
                        
                        if (!NT_SUCCESS(Status))
                        {
                            Frame->Rax = (ULONG_PTR)-17;  /* -EEXIST or -ENOMEM */
                            break;
                        }
                        
                        /* Open the newly created file */
                        Status = TmfsOpenFile(NewDentry, flags, &OpenedFile);
                        if (!NT_SUCCESS(Status))
                        {
                            TmfsDereferenceDentry(NewDentry);
                            Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                            break;
                        }
                        
                        TargetDentry = NewDentry;
                    }
                    else
                    {
                        ExFreePoolWithTag(PathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)-2;  /* -ENOENT */
                        break;
                    }
                }
                else
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');

                    if ((flags & 0x40) && (flags & 0x80))   /* O_CREAT | O_EXCL */
                    {
                        TmfsDereferenceDentry(TargetDentry);
                        Frame->Rax = (ULONG_PTR)-17;  /* -EEXIST */
                        break;
                    }
                    
                    /* A socket file cannot be opened, only connected to (open(2): ENXIO) */
                    if (TargetDentry->Inode->FileType == TMFS_FILE_SOCKET)
                    {
                        TmfsDereferenceDentry(TargetDentry);
                        Frame->Rax = (ULONG_PTR)-6;  /* -ENXIO */
                        break;
                    }

                    /* /dev/ptmx (or a char 5:2 node made by mknod): a new
                     * terminal with this open file as its master */
                    if (TargetDentry->Inode->FileType == TMFS_FILE_CHARDEV &&
                        TargetDentry->Inode->DevType == TMFS_DEV_PTMX)
                    {
                        TmfsDereferenceDentry(TargetDentry);
                        Frame->Rax = (ULONG_PTR)TmLinuxPtmxOpen((ULONG)flags);
                        break;
                    }
#ifdef ENABLE_TM_LINUX_INPUT
                    if (TargetDentry->Inode->FileType == TMFS_FILE_CHARDEV &&
                        TargetDentry->Inode->DevType == TMFS_DEV_EVDEV)
                    {
                        ULONG64 Rdev = TargetDentry->Inode->Rdev;

                        TmfsDereferenceDentry(TargetDentry);
                        Frame->Rax = (ULONG_PTR)TmLinuxEvdevOpen(Rdev, (ULONG)flags);
                        break;
                    }
#endif
#ifdef ENABLE_TM_LINUX_VT
                    if (TargetDentry->Inode->FileType == TMFS_FILE_CHARDEV &&
                        TargetDentry->Inode->DevType == TMFS_DEV_VT)
                    {
                        ULONG Minor = (ULONG)(TargetDentry->Inode->Rdev & 0xff);

                        TmfsDereferenceDentry(TargetDentry);
                        Frame->Rax = (ULONG_PTR)TmLinuxVtOpen(Minor, (ULONG)flags);
                        break;
                    }
#endif
#ifdef ENABLE_TM_LINUX_DRM
                    if (TargetDentry->Inode->FileType == TMFS_FILE_CHARDEV &&
                        TargetDentry->Inode->DevType == TMFS_DEV_DRM)
                    {
                        TmfsDereferenceDentry(TargetDentry);
                        Frame->Rax = (ULONG_PTR)TmLinuxDrmOpen((ULONG)flags);
                        break;
                    }
#endif

                    /* A read-only /proc or /sys file cannot be opened for
                     * writing, even by root (as on Linux) */
                    if ((flags & 3) != 0 && TmLinuxKernelFileReadOnly(TargetDentry))
                    {
                        TmfsDereferenceDentry(TargetDentry);
                        Frame->Rax = (ULONG_PTR)-13;  /* -EACCES */
                        break;
                    }

                    /* Open the existing file */
                    if (TargetDentry->Inode->FileType == TMFS_FILE_DIRECTORY)
                    {
                        Status = TmfsOpenDirectory(TargetDentry, &OpenedFile);
                    }
                    else
                    {
                        Status = TmfsOpenFile(TargetDentry, flags, &OpenedFile);
                    }
                    
                    if (!NT_SUCCESS(Status))
                    {
                        /* -ENXIO (FIFO without a reader, device without a
                         * driver), -ERESTARTSYS (a FIFO open interrupted),
                         * -EINVAL, -ENOMEM */
                        TmfsDereferenceDentry(TargetDentry);
                        Frame->Rax = (ULONG_PTR)TmLinuxErrno(Status);
                        break;
                    }
                    if ((flags & 01000) &&     /* O_TRUNC, whatever the access mode, as Linux does */
                        TargetDentry->Inode->FileType == TMFS_FILE_REGULAR && TargetDentry->Inode->DevType == 0)
                    {
                        Status = (TargetDentry->Inode->Size != 0) ? TmfsTruncateFile(OpenedFile, 0) : STATUS_SUCCESS;
                        if (!NT_SUCCESS(Status))
                        {
                            TmfsCloseFile(OpenedFile);
                            TmfsDereferenceDentry(TargetDentry);
                            Frame->Rax = (ULONG_PTR)TmLinuxErrno(Status);
                            break;
                        }
                        TmLinuxNotifyDentry(TargetDentry, TM_IN_MODIFY);
                    }
                }
                
                /* Allocate file descriptor */
                ULONG Fd;
                Status = TmfsAllocateFd(OpenedFile, flags, &Fd);
                if (!NT_SUCCESS(Status))
                {
                    TmfsCloseFile(OpenedFile);
                    TmfsDereferenceDentry(TargetDentry);
                    Frame->Rax = (ULONG_PTR)-24;  /* -EMFILE */
                    break;
                }
                
                if (TargetDentry->NameLength == 2 && TargetDentry->Name[0] == 'f' && TargetDentry->Name[1] == 'd' &&
                    TargetDentry->Inode->FileType == TMFS_FILE_DIRECTORY && TargetDentry->Parent != NULL &&
                    TargetDentry->Parent->Parent != NULL && TargetDentry->Parent->Parent->Name != NULL &&
                    strcmp(TargetDentry->Parent->Parent->Name, "proc") == 0 && TargetDentry->Parent->Name != NULL &&
                    strtoul(TargetDentry->Parent->Name, NULL, 10) != 0)
                {
                    TmLinuxProcRefreshFds(UlongToHandle(strtoul(TargetDentry->Parent->Name, NULL, 10)));
                }
                TmLinuxNotifyDentry(TargetDentry, TM_IN_OPEN);
                TmfsDereferenceDentry(TargetDentry);
                DPRINT("TMABI LINUX: openat returned fd %lu\n", Fd);
                
                Frame->Rax = (LONG_PTR)Fd;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 40:  /* sys_sendfile */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysSendfile((LONG)Frame->Rdi, (LONG)Frame->Rsi, (PLONG64)Frame->Rdx,
                                                       (SIZE_T)Frame->R10);
            break;
        }

        case 332:  /* sys_statx */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysStatx((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (ULONG)Frame->Rdx,
                                                    (ULONG)Frame->R10, (PVOID)Frame->R8);
            break;
        }

        case 262:  /* sys_newfstatat */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysFstatat((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (PVOID)Frame->Rdx, (ULONG)Frame->R10));
            break;
        }
        
        case 13:  /* sys_rt_sigaction */
        {
            int sig = (int)Frame->Rdi;
            PVOID act = (PVOID)Frame->Rsi;
            PVOID oldact = (PVOID)Frame->Rdx;
            SIZE_T sigsetsize = (SIZE_T)Frame->R10;
            
            DPRINT("TMABI LINUX: sys_rt_sigaction(sig=%d, act=0x%p, oldact=0x%p, sigsetsize=%llu)\n", 
                    sig, act, oldact, sigsetsize);
            
            if (sig < 1 || sig > 64 || ((sig == 9 || sig == 19) && act != NULL))
            {
                Frame->Rax = (ULONG_PTR)-22;
                break;
            }
            if (sigsetsize != 8)
            {
                Frame->Rax = (ULONG_PTR)-22;
                break;
            }
            if (LinuxData == NULL)
            {
                Frame->Rax = (ULONG_PTR)-22;
                break;
            }

            {
                ULONG64 NewAct[4] = {0};
                ULONG64 OldAct[4];

                OldAct[0] = (ULONG64)LinuxData->SignalHandlers[sig];
                OldAct[1] = LinuxData->SignalFlags[sig];
                OldAct[2] = (ULONG64)LinuxData->SignalRestorers[sig];
                OldAct[3] = LinuxData->SignalActMasks[sig];

                __try
                {
                    if (act != NULL)
                    {
                        ProbeForRead(act, sizeof(NewAct), 1);
                        RtlCopyMemory(NewAct, act, sizeof(NewAct));
                    }
                    if (oldact != NULL)
                    {
                        ProbeForWrite(oldact, sizeof(OldAct), 1);
                        RtlCopyMemory(oldact, OldAct, sizeof(OldAct));
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    Frame->Rax = (ULONG_PTR)-14;
                    break;
                }

                if (act != NULL)
                {
                    LinuxData->SignalHandlers[sig] = (PVOID)NewAct[0];
                    LinuxData->SignalFlags[sig] = NewAct[1];
                    LinuxData->SignalRestorers[sig] = (PVOID)NewAct[2];
                    LinuxData->SignalActMasks[sig] = NewAct[3] & ~((1ULL << 8) | (1ULL << 18));
                    DPRINT("TMABI LINUX: Set signal %d handler to 0x%p, flags=0x%llx\n",
                            sig, (PVOID)NewAct[0], NewAct[1]);
                }
            }

            Frame->Rax = 0;
            break;
        }
        
        case 14:  /* sys_rt_sigprocmask: the calling thread's mask */
        {
            int how = (int)Frame->Rdi;
            PVOID set = (PVOID)Frame->Rsi;
            PVOID oldset = (PVOID)Frame->Rdx;
            SIZE_T sigsetsize = (SIZE_T)Frame->R10;
            PTM_LINUX_THREAD_DATA ThreadData = TmLinuxCurrentThreadData();
            ULONG64 NewMask = 0, OldMask;

            if (ThreadData == NULL || sigsetsize != sizeof(ULONG64) ||
                (set != NULL && (how < 0 || how > 2)))
            {
                Frame->Rax = (ULONG_PTR)-22;  /* -EINVAL */
                break;
            }
            if (set != NULL)
            {
                __try
                {
                    ProbeForRead(set, sizeof(ULONG64), 1);
                    NewMask = *(ULONG64 UNALIGNED *)set;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
                    break;
                }
            }
            OldMask = ThreadData->SignalMask;
            if (oldset != NULL)
            {
                __try
                {
                    ProbeForWrite(oldset, sizeof(ULONG64), 1);
                    *(ULONG64 UNALIGNED *)oldset = OldMask;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
                    break;
                }
            }
            if (set != NULL)
            {
                /* SIG_BLOCK = 0, SIG_UNBLOCK = 1, SIG_SETMASK = 2; SIGKILL
                 * and SIGSTOP cannot be blocked */
                if (how == 0)
                    NewMask = OldMask | NewMask;
                else if (how == 1)
                    NewMask = OldMask & ~NewMask;
                ThreadData->SignalMask = NewMask & ~((1ULL << (9 - 1)) | (1ULL << (19 - 1)));
            }
            Frame->Rax = 0;
            break;
        }
        
        case 15:  /* sys_rt_sigreturn */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysRtSigreturn(Frame);
            break;
        }
        
        case 22:  /* sys_pipe */
        case 293: /* sys_pipe2 */
        {
            PVOID pipefd = (PVOID)Frame->Rdi;
            int flags = (SyscallNum == 293) ? (int)Frame->Rsi : 0;
            
            DPRINT("TMABI LINUX: sys_pipe%s(pipefd=0x%p, flags=%d)\n", 
                    SyscallNum == 293 ? "2" : "", pipefd, flags);
            
            PTMFS_FILE ReadFile = NULL;
            PTMFS_FILE WriteFile = NULL;
            
            if (flags & ~(0x80000 | 0x800 | 0x4000))
            {
                Frame->Rax = (ULONG_PTR)-22;
                break;
            }
            __try
            {
                ProbeForWrite(pipefd, 2 * sizeof(int), sizeof(int));
                
                NTSTATUS status = TmfsCreatePipe(&ReadFile, &WriteFile, flags);
                
                if (NT_SUCCESS(status))
                {
                    ULONG readFd, writeFd;
                    
                    status = TmfsAllocateFd(ReadFile, (ULONG)flags & 0x80000, &readFd);
                    if (NT_SUCCESS(status))
                    {
                        status = TmfsAllocateFd(WriteFile, (ULONG)flags & 0x80000, &writeFd);
                        if (NT_SUCCESS(status))
                        {
                            int fds[2] = { (int)readFd, (int)writeFd };
                            RtlCopyMemory(pipefd, fds, sizeof(fds));
                            Frame->Rax = 0;
                        }
                        else
                        {
                            TmfsFreeFd(readFd);
                            TmfsCloseFile(ReadFile);
                            TmfsCloseFile(WriteFile);
                            Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                        }
                    }
                    else
                    {
                        TmfsCloseFile(ReadFile);
                        TmfsCloseFile(WriteFile);
                        Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                    }
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (ReadFile) TmfsCloseFile(ReadFile);
                if (WriteFile) TmfsCloseFile(WriteFile);
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 32:  /* sys_dup */
        case 33:  /* sys_dup2 */
        case 292: /* sys_dup3 */
        {
            int oldfd = (int)Frame->Rdi;
            int newfd = (SyscallNum == 32) ? -1 : (int)Frame->Rsi;
            int flags = (SyscallNum == 292) ? (int)Frame->Rdx : 0;
            
            DPRINT("TMABI LINUX: sys_dup%s(oldfd=%d, newfd=%d, flags=%d)\n", 
                    SyscallNum == 292 ? "3" : (SyscallNum == 33 ? "2" : ""), 
                    oldfd, newfd, flags);
            
            /* Get the file from the old file descriptor */
            PTMFS_FILE oldFile = TmfsGetFileFromFd((ULONG)oldfd);
            if (oldFile == NULL)
            {
                Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
                break;
            }
            
            /* Increment reference count on the file */
            InterlockedIncrement(&oldFile->RefCount);
            
            /* For dup(), allocate a new file descriptor */
            if (SyscallNum == 32)
            {
                ULONG allocatedFd;
                /* The new descriptor never inherits FD_CLOEXEC */
                NTSTATUS status = TmfsAllocateFd(oldFile, 0, &allocatedFd);
                
                if (NT_SUCCESS(status))
                {
                    Frame->Rax = (LONG_PTR)allocatedFd;
                }
                else
                {
                    /* Failed to allocate, decrement ref count */
                    InterlockedDecrement(&oldFile->RefCount);
                    Frame->Rax = (ULONG_PTR)-24;  /* -EMFILE */
                }
            }
            else
            {
                /* For dup2/dup3, check if newfd is valid */
                if (newfd < 0 || (ULONG)newfd >= TmLinuxNofileLimit())
                {
                    InterlockedDecrement(&oldFile->RefCount);
                    Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
                    break;
                }
                
                /* dup2(fd, fd) returns fd; dup3(fd, fd) is EINVAL */
                if (oldfd == newfd)
                {
                    InterlockedDecrement(&oldFile->RefCount);
                    Frame->Rax = (SyscallNum == 292) ? (ULONG_PTR)-22 : (LONG_PTR)newfd;
                    break;
                }
                
                /* If newfd is already open, close it first */
                PTMFS_FILE existingFile = TmfsGetFileFromFd((ULONG)newfd);
                if (existingFile != NULL)
                {
                    /* Last reference closes it (pipe ends included) */
                    TmfsFreeFd((ULONG)newfd);
                }
                
                /* Allocate the specific file descriptor */
                ULONG allocatedFd;
                NTSTATUS status = TmfsAllocateFdAt(oldFile, (ULONG)flags, (ULONG)newfd, &allocatedFd);
                
                if (NT_SUCCESS(status))
                {
                    Frame->Rax = (LONG_PTR)newfd;
                }
                else
                {
                    /* Failed to allocate, decrement ref count */
                    InterlockedDecrement(&oldFile->RefCount);
                    Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
                }
            }
            break;
        }
        
        case 56:  /* sys_clone */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysClone(Frame);
            break;
        }

        case 57:  /* sys_fork */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysFork(Frame, 0, 0, NULL, NULL);
            break;
        }

        case 58:  /* sys_vfork: the parent sleeps until the child execs or exits */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysFork(Frame, 0x00000100 | 0x00004000 /* CLONE_VM | CLONE_VFORK */,
                                                   0, NULL, NULL);
            break;
        }
        
        case 59:  /* sys_execve */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysExecve(Frame);
            break;
        }

        case 322:  /* sys_execveat */
            Frame->Rax = (ULONG_PTR)TmLinuxSysExecveat(Frame);
            break;
        
        case 61:  /* sys_wait4 */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysWait4((LONG)Frame->Rdi, (PVOID)Frame->Rsi,
                                                    (ULONG)Frame->Rdx, (PVOID)Frame->R10);
            break;
        }
        
        case 247:  /* sys_waitid */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysWaitid((LONG)Frame->Rdi, (LONG)Frame->Rsi,
                                                     (PVOID)Frame->Rdx, (ULONG)Frame->R10,
                                                     (PVOID)Frame->R8);
            break;
        }

        case 62:  /* sys_kill */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysKill((LONG)Frame->Rdi, (LONG)Frame->Rsi));
            break;
        }
        
        case 35:  /* sys_nanosleep */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysNanosleep((PVOID)Frame->Rdi, (PVOID)Frame->Rsi));
            break;
        }
        
        case 230:  /* sys_clock_nanosleep */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysClockNanosleep((ULONG)Frame->Rdi, (ULONG)Frame->Rsi, (PVOID)Frame->Rdx, (PVOID)Frame->R10));
            break;
        }
        
        case 157:
            Frame->Rax = (ULONG_PTR)TmLinuxSysPrctl((LONG)Frame->Rdi, Frame->Rsi, Frame->Rdx, Frame->R10, Frame->R8);
            break;
        
        case 218:  /* sys_set_tid_address */
        {
            PVOID tidptr = (PVOID)Frame->Rdi;
            
            DPRINT("TMABI LINUX: sys_set_tid_address(tidptr=0x%p)\n", tidptr);
            
            Frame->Rax = (ULONG_PTR)TmLinuxSysSetTidAddress(tidptr);
            break;
        }
        
        case 317:  /* sys_seccomp */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSeccomp((ULONG)Frame->Rdi, (ULONG)Frame->Rsi, (PVOID)Frame->Rdx);
            break;
        
        case 229:
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysClockGetres((LONG)Frame->Rdi, (PVOID)Frame->Rsi);
            break;
        }
        
        case 7:  /* sys_poll */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysPoll((PVOID)Frame->Rdi, (ULONG64)Frame->Rsi, (LONG64)(LONG)Frame->Rdx));
            break;
        }
        
        case 271:  /* sys_ppoll */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysPpoll((PVOID)Frame->Rdi, (ULONG64)Frame->Rsi, (PVOID)Frame->Rdx, (PVOID)Frame->R10, (SIZE_T)Frame->R8));
            break;
        }
        
        case 213:  /* sys_epoll_create */
        {
            /* The size argument is ignored but must be positive (epoll_create(2)) */
            Frame->Rax = ((LONG)Frame->Rdi <= 0) ? (ULONG_PTR)-22
                                                 : (ULONG_PTR)TmLinuxSysEpollCreate1(0);
            break;
        }

        case 291: /* sys_epoll_create1 */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysEpollCreate1((ULONG)Frame->Rdi);
            break;
        }

        case 233:  /* sys_epoll_ctl */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysEpollCtl((LONG)Frame->Rdi, (LONG)Frame->Rsi,
                                                       (LONG)Frame->Rdx, (PVOID)Frame->R10);
            break;
        }

        case 232:  /* sys_epoll_wait */
        case 281:  /* sys_epoll_pwait */
        {
            if (SyscallNum == 281 && Frame->R8 != 0)
            {
                DPRINT1("TMABI LINUX: epoll_pwait with a signal mask is not supported: -ENOSYS\n");
                Frame->Rax = (ULONG_PTR)-38;
                break;
            }
            Frame->Rax = (ULONG_PTR)TmLinuxSysEpollWait((LONG)Frame->Rdi, (PVOID)Frame->Rsi,
                                                        (LONG)Frame->Rdx, (LONG)Frame->R10);
            break;
        }

        case 283:  /* sys_timerfd_create */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysTimerfdCreate((LONG)Frame->Rdi, (ULONG)Frame->Rsi);
            break;
        }

        case 286:  /* sys_timerfd_settime */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysTimerfdSettime((LONG)Frame->Rdi, (ULONG)Frame->Rsi,
                                                             (PVOID)Frame->Rdx, (PVOID)Frame->R10);
            break;
        }

        case 287:  /* sys_timerfd_gettime */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysTimerfdGettime((LONG)Frame->Rdi, (PVOID)Frame->Rsi);
            break;
        }

        case 282:  /* sys_signalfd */
        case 289:  /* sys_signalfd4 */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysSignalfd4((LONG)Frame->Rdi, (PVOID)Frame->Rsi,
                                                        (SIZE_T)Frame->Rdx,
                                                        (SyscallNum == 289) ? (ULONG)Frame->R10 : 0);
            break;
        }

        case 41:  /* sys_socket */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysSocket((LONG)Frame->Rdi, (ULONG)Frame->Rsi,
                                                     (LONG)Frame->Rdx);
            break;
        }

        case 42:  /* sys_connect */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysConnect((LONG)Frame->Rdi, (PVOID)Frame->Rsi,
                                                      (ULONG)Frame->Rdx);
            break;
        }

        case 43:  /* sys_accept */
        case 288: /* sys_accept4 */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysAccept4((LONG)Frame->Rdi, (PVOID)Frame->Rsi,
                                                      (PVOID)Frame->Rdx,
                                                      (SyscallNum == 288) ? (ULONG)Frame->R10 : 0);
            break;
        }

        case 49:  /* sys_bind */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysBind((LONG)Frame->Rdi, (PVOID)Frame->Rsi,
                                                   (ULONG)Frame->Rdx);
            break;
        }

        case 50:  /* sys_listen */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysListen((LONG)Frame->Rdi, (LONG)Frame->Rsi);
            break;
        }

        case 44:  /* sys_sendto */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysSendto((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (SIZE_T)Frame->Rdx,
                                                     (ULONG)Frame->R10, (PVOID)Frame->R8, (LONG)Frame->R9);
            break;
        }

        case 45:  /* sys_recvfrom */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysRecvfrom((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (SIZE_T)Frame->Rdx,
                                                       (ULONG)Frame->R10, (PVOID)Frame->R8, (PLONG)Frame->R9);
            break;
        }

        case 46:  /* sys_sendmsg */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysSendmsg((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (ULONG)Frame->Rdx);
            break;
        }

        case 434:  /* pidfd_open */
            Frame->Rax = (ULONG_PTR)TmLinuxSysPidfdOpen((LONG)Frame->Rdi, (ULONG)Frame->Rsi);
            break;

        case 424:  /* pidfd_send_signal */
            Frame->Rax = (ULONG_PTR)TmLinuxSysPidfdSendSignal((LONG)Frame->Rdi, (LONG)Frame->Rsi, (PVOID)Frame->Rdx,
                                                              (ULONG)Frame->R10);
            break;

        case 438:  /* pidfd_getfd */
            Frame->Rax = (ULONG_PTR)TmLinuxSysPidfdGetfd((LONG)Frame->Rdi, (LONG)Frame->Rsi, (ULONG)Frame->Rdx);
            break;

        case 307:  /* sendmmsg */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMmsg((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (ULONG)Frame->Rdx,
                                                   (ULONG)Frame->R10, NULL, FALSE);
            break;

        case 299:  /* recvmmsg */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMmsg((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (ULONG)Frame->Rdx,
                                                   (ULONG)Frame->R10, (PVOID)Frame->R8, TRUE);
            break;

        case 47:  /* sys_recvmsg */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysRecvmsg((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (ULONG)Frame->Rdx);
            break;
        }

        case 48:  /* sys_shutdown */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysShutdown((LONG)Frame->Rdi, (LONG)Frame->Rsi);
            break;
        }

        case 51:  /* sys_getsockname */
        case 52:  /* sys_getpeername */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysGetsockname((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (PVOID)Frame->Rdx,
                                                          SyscallNum == 52);
            break;
        }

        case 53:  /* sys_socketpair */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysSocketpair((LONG)Frame->Rdi, (ULONG)Frame->Rsi, (LONG)Frame->Rdx,
                                                         (PLONG)Frame->R10);
            break;
        }

        case 54:  /* sys_setsockopt */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysSetsockopt((LONG)Frame->Rdi, (LONG)Frame->Rsi, (LONG)Frame->Rdx,
                                                         (PVOID)Frame->R10, (LONG)Frame->R8);
            break;
        }

        case 55:  /* sys_getsockopt */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysGetsockopt((LONG)Frame->Rdi, (LONG)Frame->Rsi, (LONG)Frame->Rdx,
                                                         (PVOID)Frame->R10, (PLONG)Frame->R8);
            break;
        }

        case 23:  /* sys_select */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSelect((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (PVOID)Frame->Rdx,
                                                     (PVOID)Frame->R10, (PVOID)Frame->R8, FALSE, NULL);
            break;

        case 270:  /* sys_pselect6 */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSelect((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (PVOID)Frame->Rdx,
                                                     (PVOID)Frame->R10, (PVOID)Frame->R8, TRUE, (PVOID)Frame->R9);
            break;

        case 98:  /* sys_getrusage */
            Frame->Rax = (ULONG_PTR)TmLinuxSysGetrusage((LONG)Frame->Rdi, (PVOID)Frame->Rsi);
            break;

        case 100:  /* sys_times */
            Frame->Rax = (ULONG_PTR)TmLinuxSysTimes((PVOID)Frame->Rdi);
            break;

        case 436:  /* sys_close_range */
            Frame->Rax = (ULONG_PTR)TmLinuxSysCloseRange((ULONG)Frame->Rdi, (ULONG)Frame->Rsi, (ULONG)Frame->Rdx);
            break;

        case 295:  /* sys_preadv */
        case 296:  /* sys_pwritev */
            Frame->Rax = (ULONG_PTR)TmLinuxSysPreadvPwritev((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (LONG)Frame->Rdx,
                                                            (LONG64)Frame->R10, 0, SyscallNum == 296, FALSE);
            break;

        case 327:  /* sys_preadv2 */
        case 328:  /* sys_pwritev2 */
            Frame->Rax = (ULONG_PTR)TmLinuxSysPreadvPwritev((LONG)Frame->Rdi, (PVOID)Frame->Rsi, (LONG)Frame->Rdx,
                                                            (LONG64)Frame->R10, (ULONG)Frame->R9,
                                                            SyscallNum == 328, TRUE);
            break;

        case 285:  /* sys_fallocate */
            Frame->Rax = (ULONG_PTR)TmLinuxSysFallocate((LONG)Frame->Rdi, (ULONG)Frame->Rsi, (LONG64)Frame->Rdx,
                                                        (LONG64)Frame->R10);
            break;

        case 132:  /* sys_utime */
            Frame->Rax = (ULONG_PTR)TmLinuxSysUtimes(-100, (PCSTR)Frame->Rdi, (PVOID)Frame->Rsi, TRUE);
            break;

        case 235:  /* sys_utimes */
            Frame->Rax = (ULONG_PTR)TmLinuxSysUtimes(-100, (PCSTR)Frame->Rdi, (PVOID)Frame->Rsi, FALSE);
            break;

        case 261:  /* sys_futimesat */
            Frame->Rax = (ULONG_PTR)TmLinuxSysUtimes((LONG)Frame->Rdi, (PCSTR)Frame->Rsi, (PVOID)Frame->Rdx, FALSE);
            break;

        case 34:  /* sys_pause */
            Frame->Rax = (ULONG_PTR)TmLinuxSysPause();
            break;

        case 135:  /* sys_personality */
            Frame->Rax = (ULONG_PTR)TmLinuxSysPersonality((ULONG)Frame->Rdi);
            break;

        case 105:  /* sys_setuid */
        case 106:  /* sys_setgid */
        case 113:  /* sys_setreuid */
        case 114:  /* sys_setregid */
        case 117:  /* sys_setresuid */
        case 119:  /* sys_setresgid */
        case 122:  /* sys_setfsuid */
        case 123:  /* sys_setfsgid */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSetIds(SyscallNum, (ULONG)Frame->Rdi, (ULONG)Frame->Rsi,
                                                     (ULONG)Frame->Rdx);
            break;

        case 115:  /* sys_getgroups */
            Frame->Rax = (ULONG_PTR)TmLinuxSysGetgroups((LONG)Frame->Rdi, (PULONG)Frame->Rsi);
            break;

        case 116:  /* sys_setgroups */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSetgroups((LONG)Frame->Rdi, (PULONG)Frame->Rsi);
            break;

        case 140:  /* sys_getpriority */
            Frame->Rax = (ULONG_PTR)TmLinuxSysPriority((LONG)Frame->Rdi, (LONG)Frame->Rsi, 0, FALSE);
            break;

        case 141:  /* sys_setpriority */
            Frame->Rax = (ULONG_PTR)TmLinuxSysPriority((LONG)Frame->Rdi, (LONG)Frame->Rsi, (LONG)Frame->Rdx, TRUE);
            break;

        case 142:  /* sys_sched_setparam */
        case 143:  /* sys_sched_getparam */
        case 145:  /* sys_sched_getscheduler */
        case 146:  /* sys_sched_get_priority_max */
        case 147:  /* sys_sched_get_priority_min */
        case 148:  /* sys_sched_rr_get_interval */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSched(SyscallNum, (LONG)Frame->Rdi, 0, (PVOID)Frame->Rsi);
            break;

        case 144:  /* sys_sched_setscheduler */
            Frame->Rax = (ULONG_PTR)TmLinuxSysSched(SyscallNum, (LONG)Frame->Rdi, (LONG)Frame->Rsi,
                                                    (PVOID)Frame->Rdx);
            break;

        case 284:  /* sys_eventfd */
            Frame->Rax = (ULONG_PTR)TmLinuxSysEventfd2((ULONG)Frame->Rdi, 0);
            break;

        case 290:  /* sys_eventfd2 */
            Frame->Rax = (ULONG_PTR)TmLinuxSysEventfd2((ULONG)Frame->Rdi, (ULONG)Frame->Rsi);
            break;

        case 165:  /* sys_mount */
            Frame->Rax = (ULONG_PTR)TmLinuxSysMount((PCSTR)Frame->Rdi, (PCSTR)Frame->Rsi, (PCSTR)Frame->Rdx,
                                                    (ULONG)Frame->R10, (PCSTR)Frame->R8);
            break;

        case 166:  /* sys_umount2 */
            Frame->Rax = (ULONG_PTR)TmLinuxSysUmount2((PCSTR)Frame->Rdi, (ULONG)Frame->Rsi);
            break;

        case 161:  /* sys_chroot */
            Frame->Rax = (ULONG_PTR)TmLinuxSysChroot((PCSTR)Frame->Rdi);
            break;

        case 155:  /* sys_pivot_root */
            Frame->Rax = (ULONG_PTR)TmLinuxSysPivotRoot((PCSTR)Frame->Rdi, (PCSTR)Frame->Rsi);
            break;

        case 202:  /* sys_futex */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysFutex((PVOID)Frame->Rdi, (ULONG)Frame->Rsi,
                                                    (ULONG)Frame->Rdx, (PVOID)Frame->R10,
                                                    (PVOID)Frame->R8, (ULONG)Frame->R9);
            break;
        }

        case 131:  /* sys_sigaltstack */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysSigaltstack(Frame, (PVOID)Frame->Rdi, (PVOID)Frame->Rsi);
            break;
        }

        case 273:  /* sys_set_robust_list */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysSetRobustList((PVOID)Frame->Rdi, (SIZE_T)Frame->Rsi);
            break;
        }

        case 274:  /* sys_get_robust_list */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysGetRobustList((LONG)Frame->Rdi, (PVOID)Frame->Rsi,
                                                            (PVOID)Frame->Rdx);
            break;
        }

        case 435:  /* sys_clone3 */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysClone3(Frame);
            break;
        }

        case 234:  /* sys_tgkill */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysTgkill((LONG)Frame->Rdi, (LONG)Frame->Rsi,
                                                     (LONG)Frame->Rdx);
            break;
        }

        case 200:  /* sys_tkill */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysTgkill(0, (LONG)Frame->Rdi, (LONG)Frame->Rsi);
            break;
        }

        case 318:  /* sys_getrandom */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysGetrandom((PVOID)Frame->Rdi, (SIZE_T)Frame->Rsi,
                                                        (ULONG)Frame->Rdx);
            break;
        }
        
        case 272:  /* sys_unshare */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysUnshare((ULONG)Frame->Rdi);
            break;
        }
        
        case 109:  /* sys_setpgid */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysSetpgid((LONG)Frame->Rdi, (LONG)Frame->Rsi);
            break;
        }

        case 121:  /* sys_getpgid */
        {
            LONG pid = (LONG)Frame->Rdi;
            LONG pgid;
            
            DPRINT1("TMABI LINUX: sys_getpgid(pid=%ld)\n", pid);
            
            NTSTATUS Status = TmLinuxGetpgid(pid, &pgid);
            
            if (NT_SUCCESS(Status))
            {
                Frame->Rax = (ULONG_PTR)pgid;
            }
            else
            {
                Frame->Rax = (ULONG_PTR)-3;  /* -ESRCH */
            }
            break;
        }
        
        case 112:  /* sys_setsid */
        {
            DPRINT1("TMABI LINUX: sys_setsid()\n");
            
            NTSTATUS Status = TmLinuxSetsid();
            
            if (NT_SUCCESS(Status))
            {
                Frame->Rax = (ULONG_PTR)Process->UniqueProcessId;
            }
            else
            {
                Frame->Rax = (ULONG_PTR)-1;  /* -EPERM */
            }
            break;
        }
        
        case 124:  /* sys_getsid */
        {
            LONG pid = (LONG)Frame->Rdi;
            LONG sid;
            
            DPRINT1("TMABI LINUX: sys_getsid(pid=%ld)\n", pid);
            
            NTSTATUS Status = TmLinuxGetsid(pid, &sid);
            
            if (NT_SUCCESS(Status))
            {
                Frame->Rax = (ULONG_PTR)sid;
            }
            else
            {
                Frame->Rax = (ULONG_PTR)-3;  /* -ESRCH */
            }
            break;
        }
        
        case 97:  /* sys_getrlimit */
        {
            ULONG resource = (ULONG)Frame->Rdi;
            PVOID rlimit = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_getrlimit(resource=%lu, rlimit=0x%p)\n", resource, rlimit);
            
            NTSTATUS Status = TmLinuxGetrlimit(resource, rlimit);
            
            Frame->Rax = NT_SUCCESS(Status) ? 0 :
                         (ULONG_PTR)((Status == STATUS_ACCESS_VIOLATION) ? -14 : -22);  /* -EFAULT, -EINVAL */
            break;
        }
        
        case 160:  /* sys_setrlimit */
        {
            ULONG resource = (ULONG)Frame->Rdi;
            PVOID rlimit = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_setrlimit(resource=%lu, rlimit=0x%p)\n", resource, rlimit);
            
            NTSTATUS Status = TmLinuxSetrlimit(resource, rlimit);
            
            Frame->Rax = NT_SUCCESS(Status) ? 0 :
                         (ULONG_PTR)((Status == STATUS_ACCESS_VIOLATION) ? -14 :     /* -EFAULT */
                                     (Status == STATUS_ACCESS_DENIED) ? -1 : -22);    /* -EPERM, -EINVAL */
            break;
        }
        
        case 127:  /* sys_rt_sigpending */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysRtSigpending((PVOID)Frame->Rdi, (SIZE_T)Frame->Rsi);
            break;
        }

        case 128:  /* sys_rt_sigtimedwait */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysRtSigtimedwait((PVOID)Frame->Rdi, (PVOID)Frame->Rsi,
                                                             (PVOID)Frame->Rdx, (SIZE_T)Frame->R10);
            break;
        }

        case 129:  /* sys_rt_sigqueueinfo */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysRtSigqueueinfo((LONG)Frame->Rdi, -1, (LONG)Frame->Rsi,
                                                             (PVOID)Frame->Rdx);
            break;
        }

        case 297:  /* sys_rt_tgsigqueueinfo */
        {
            Frame->Rax = (ULONG_PTR)TmLinuxSysRtSigqueueinfo((LONG)Frame->Rdi, (LONG)Frame->Rsi,
                                                             (LONG)Frame->Rdx, (PVOID)Frame->R10);
            break;
        }

        case 130:  /* sys_rt_sigsuspend */
        {
            Frame->Rax = (ULONG_PTR)(TmLinuxSysRtSigsuspend((PVOID)Frame->Rdi, (SIZE_T)Frame->Rsi));
            break;
        }

        default:
        {
            /* Logged once per system call number per boot, with the process */
            static LONG Logged[512 / 32];

            if (SyscallNum >= 512 ||
                !(InterlockedOr(&Logged[SyscallNum / 32], 1L << (SyscallNum % 32)) &
                  (1L << (SyscallNum % 32))))
            {
                DPRINT1("TMABI LINUX: Unknown syscall %lu from pid %lu (%s): -ENOSYS\n",
                        SyscallNum, (ULONG)(ULONG_PTR)Process->UniqueProcessId,
                        LinuxData != NULL ? LinuxData->ExePath : "?");
                TmLinuxKlog(4, "%s[%lu]: system call %lu is not implemented (-ENOSYS)",
                            LinuxData != NULL ? LinuxData->ExePath : "?",
                            (ULONG)(ULONG_PTR)Process->UniqueProcessId, SyscallNum);
            }
            Frame->Rax = (ULONG_PTR)-38;  /* -ENOSYS */
            break;
        }
    }
}

/*
 * Build namespace hook for Linux personality.
 * Sets up the Linux filesystem namespace using TMFS.
 */
static
NTSTATUS
NTAPI
TmAbiLinuxBuildNamespace(
    _Inout_ PEPROCESS Process,
    _Outptr_ PTM_ABI_NAMESPACE_VIEW *View)
{
    if (Process == NULL || View == NULL) return STATUS_INVALID_PARAMETER;
    
    DPRINT1("TMABI LINUX: Building namespace for PID %lu\n", Process->UniqueProcessId);
    
    /* The namespace is provided by the global TMFS filesystem */
    /* For now, we just return success - the actual filesystem */
    /* operations will be handled by the syscall implementations */
    *View = NULL;
    
    return STATUS_SUCCESS;
}

/*
 * Linux personality descriptor.
 */
static const TM_ABI_PERSONALITY TmAbiLinuxPersonalityDescriptor =
{
    TM_LINUX_FRAMEWORK_VERSION,
    TM_LINUX_ID,
    "linux",
    TmAbiLinuxProbe,
    TmAbiLinuxLoadImage,
    TmAbiLinuxExec,
    TmAbiLinuxProcessCreate,
    TmAbiLinuxProcessDestroy,
    TmAbiLinuxSyscallDispatch,
    TmAbiLinuxBuildNamespace,
    TM_ABI_FLAG_LINUX_LAYOUT,
    TmLinuxThreadExit
};

/*
 * Get the Linux personality descriptor.
 */
PTM_ABI_PERSONALITY
NTAPI
TmAbiLinuxPersonality(VOID)
{
    return (PTM_ABI_PERSONALITY)&TmAbiLinuxPersonalityDescriptor;
}
