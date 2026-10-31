/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux.c
 * PURPOSE:         TimeOS Linux ABI personality (minimal implementation)
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "../tmfs/tmfs.h"
#include "tmabi_linux_dynlink.h"
#define NDEBUG
#include <debug.h>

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

/* Linux auxiliary vector types */
#define AT_NULL          0
#define AT_PHDR          3
#define AT_PHENT         4
#define AT_PHNUM         5
#define AT_PAGESZ        6
#define AT_BASE          7
#define AT_ENTRY         9
#define AT_RANDOM        25
#define AT_EXECFN        31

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

typedef struct {
    unsigned int p_type;
    unsigned int p_flags;
    unsigned long long p_offset;
    unsigned long long p_vaddr;
    unsigned long long p_paddr;
    unsigned long long p_filesz;
    unsigned long long p_memsz;
    unsigned long long p_align;
} ELF64_PHDR;

/*
 * Auxiliary vector entry
 */
typedef struct {
    unsigned long a_type;
    unsigned long a_val;
} AUXV_ENTRY;

/*
 * Linux per-process data
 */
typedef struct _TM_LINUX_PROCESS_DATA {
    PVOID StackBase;
    SIZE_T StackSize;
    PVOID StackTop;
    PVOID ImageBase;
    SIZE_T ImageSize;
    PVOID EntryPoint;          /* Original program entry point */
    PVOID PhdrAddr;
    ULONG PhdrNum;
    PVOID ProgramBreak;
    PTMFS_DENTRY CurrentWorkingDirectory;
    PVOID ChildProcesses;
    PVOID DynLinkContext;      /* Dynamic linker context for glibc support */
    PVOID InterpreterBase;     /* Base address of dynamic linker (ld-linux) */
    PVOID InterpreterEntry;    /* Entry point of dynamic linker */
    BOOLEAN NeedsInterpreter;  /* TRUE if binary requires dynamic linker */
    PVOID FsBase;              /* FS register base address for TLS (arch_prctl) */
    PVOID EnvVars;             /* Environment variables block (NULL-separated strings) */
    SIZE_T EnvVarsSize;        /* Size of environment variables block */
} TM_LINUX_PROCESS_DATA, *PTM_LINUX_PROCESS_DATA;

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
    
    DPRINT1("TMABI LINUX: Loading segment vaddr=0x%llx filesz=0x%llx memsz=0x%llx flags=0x%x\n",
            Phdr->p_vaddr, Phdr->p_filesz, Phdr->p_memsz, Phdr->p_flags);
    
    /* Allocate memory for the segment */
    SegmentBase = (PVOID)AlignedVaddr;
    Status = ZwAllocateVirtualMemory(
        ProcessHandle,
        &SegmentBase,
        0,
        &SegmentSize,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_READWRITE  /* Start with RW, will set protection later */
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
        Status = MmCopyVirtualMemory(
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
    
    DPRINT1("TMABI LINUX: Successfully loaded segment at 0x%llx\n", Phdr->p_vaddr);
    return STATUS_SUCCESS;
}

/*
 * Load image function for Linux ELF images.
 * Maps PT_LOAD segments and prepares the process for execution.
 */
static
NTSTATUS
NTAPI
TmAbiLinuxLoadImage(
    _Inout_ PTM_ABI_LOAD_CONTEXT Context)
{
    if (Context == NULL) return STATUS_INVALID_PARAMETER;
    if (Context->ImageBase == NULL || Context->ImageSize == 0) return STATUS_INVALID_PARAMETER;
    
    DPRINT1("TMABI LINUX: Loading image at 0x%p size 0x%llx\n", 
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
    
    /* Get program headers */
    ELF64_PHDR *phdr = (ELF64_PHDR *)((PUCHAR)Context->ImageBase + ehdr->e_phoff);
    
    /* Get process handle for memory operations */
    HANDLE ProcessHandle;
    NTSTATUS Status = ObOpenObjectByPointer(
        Context->Process,
        OBJ_KERNEL_HANDLE,
        NULL,
        PROCESS_ALL_ACCESS,
        *PsProcessType,
        KernelMode,
        &ProcessHandle
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to open process handle: 0x%lx\n", Status);
        return Status;
    }
    
    /* Find and load all PT_LOAD segments, and check for PT_INTERP */
    ULONG i;
    PVOID LowestAddr = (PVOID)-1;
    PVOID HighestAddr = 0;
    ULONG_PTR PhdrVaddr = 0;  /* Virtual address of program headers in process */
    PCHAR InterpreterPath = NULL;
    ULONG InterpreterPathLen = 0;
    
    /* First pass: find PT_INTERP if present */
    for (i = 0; i < ehdr->e_phnum; i++)
    {
        if (phdr[i].p_type == 3)  /* PT_INTERP */
        {
            /* Extract interpreter path */
            InterpreterPath = (PCHAR)Context->ImageBase + phdr[i].p_offset;
            InterpreterPathLen = phdr[i].p_filesz;
            DPRINT1("TMABI LINUX: Found PT_INTERP: %.*s\n", InterpreterPathLen, InterpreterPath);
            break;
        }
    }
    
    /* Load all PT_LOAD segments */
    for (i = 0; i < ehdr->e_phnum; i++)
    {
        if (phdr[i].p_type == 1)  /* PT_LOAD */
        {
            Status = TmLinuxLoadSegment(ProcessHandle, Context->Process, Context->ImageBase, &phdr[i]);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("TMABI LINUX: Failed to load segment %u: 0x%lx\n", i, Status);
                ZwClose(ProcessHandle);
                return Status;
            }
            
            /* Track address range */
            if (phdr[i].p_vaddr < (ULONG_PTR)LowestAddr)
                LowestAddr = (PVOID)phdr[i].p_vaddr;
            
            ULONG_PTR EndAddr = phdr[i].p_vaddr + phdr[i].p_memsz;
            if (EndAddr > (ULONG_PTR)HighestAddr)
                HighestAddr = (PVOID)EndAddr;
            
            /* Check if this segment contains the program headers */
            if (ehdr->e_phoff >= phdr[i].p_offset && 
                ehdr->e_phoff < phdr[i].p_offset + phdr[i].p_filesz)
            {
                /* Program headers are in this segment */
                PhdrVaddr = phdr[i].p_vaddr + (ehdr->e_phoff - phdr[i].p_offset);
            }
        }
    }
    
    /* If program headers weren't found in any PT_LOAD segment, use lowest address + offset */
    if (PhdrVaddr == 0)
    {
        PhdrVaddr = (ULONG_PTR)LowestAddr + ehdr->e_phoff;
    }
    
    /* Store program header info for auxiliary vector */
    PTM_LINUX_PROCESS_DATA LinuxData = ExAllocatePoolWithTag(
        NonPagedPool,
        sizeof(TM_LINUX_PROCESS_DATA),
        'nLmT'
    );
    
    if (LinuxData == NULL)
    {
        ZwClose(ProcessHandle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    LinuxData->StackBase = NULL;
    LinuxData->StackSize = 0;
    LinuxData->ImageBase = LowestAddr;
    LinuxData->ImageSize = (SIZE_T)((PUCHAR)HighestAddr - (PUCHAR)LowestAddr);
    LinuxData->EntryPoint = (PVOID)ehdr->e_entry;  /* Original program entry point */
    LinuxData->PhdrAddr = (PVOID)PhdrVaddr;
    LinuxData->PhdrNum = ehdr->e_phnum;
    LinuxData->ProgramBreak = HighestAddr;
    LinuxData->InterpreterBase = NULL;
    LinuxData->InterpreterEntry = NULL;
    LinuxData->NeedsInterpreter = FALSE;
    
    /* Load dynamic linker if needed */
    if (InterpreterPath != NULL)
    {
        DPRINT1("TMABI LINUX: Loading dynamic linker: %.*s\n", InterpreterPathLen, InterpreterPath);
        
        /* Convert interpreter path to UNICODE_STRING */
        ANSI_STRING AnsiInterpreterPath;
        UNICODE_STRING UnicodeInterpreterPath;
        
        RtlInitAnsiString(&AnsiInterpreterPath, InterpreterPath);
        Status = RtlAnsiStringToUnicodeString(&UnicodeInterpreterPath, &AnsiInterpreterPath, TRUE);
        
        if (NT_SUCCESS(Status))
        {
            PVOID InterpreterBase = NULL;
            PVOID InterpreterEntry = NULL;
            
            Status = TmDynLinkLoadInterpreter(
                Context->Process,
                &UnicodeInterpreterPath,
                &InterpreterBase,
                &InterpreterEntry
            );
            
            RtlFreeUnicodeString(&UnicodeInterpreterPath);
            
            if (NT_SUCCESS(Status))
            {
                LinuxData->InterpreterBase = InterpreterBase;
                LinuxData->InterpreterEntry = InterpreterEntry;
                LinuxData->NeedsInterpreter = TRUE;
                
                /* Entry point is now the dynamic linker */
                Context->EntryPoint = InterpreterEntry;
                
                DPRINT1("TMABI LINUX: Dynamic linker loaded at 0x%p, entry 0x%p\n",
                        InterpreterBase, InterpreterEntry);
            }
            else
            {
                DPRINT1("TMABI LINUX: Failed to load dynamic linker: 0x%lx\n", Status);
                /* Fall back to original entry point */
                Context->EntryPoint = (PVOID)ehdr->e_entry;
            }
        }
        else
        {
            DPRINT1("TMABI LINUX: Failed to convert interpreter path: 0x%lx\n", Status);
            Context->EntryPoint = (PVOID)ehdr->e_entry;
        }
    }
    else
    {
        /* Static binary - use original entry point */
        Context->EntryPoint = (PVOID)ehdr->e_entry;
    }
    
    Context->Process->AbiProcessData = LinuxData;
    
    Context->ImageBase = LowestAddr;
    Context->ImageSize = LinuxData->ImageSize;
    
    DPRINT1("TMABI LINUX: Entry point: 0x%p\n", Context->EntryPoint);
    DPRINT1("TMABI LINUX: Image range: 0x%p - 0x%p\n", LowestAddr, HighestAddr);
    DPRINT1("TMABI LINUX: Program headers at: 0x%p, count: %u\n", LinuxData->PhdrAddr, LinuxData->PhdrNum);
    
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
static
NTSTATUS
NTAPI
TmAbiLinuxExec(
    _Inout_ PTM_ABI_EXEC_CONTEXT Context)
{
    if (Context == NULL || Context->Process == NULL) return STATUS_INVALID_PARAMETER;
    
    DPRINT1("TMABI LINUX: Exec context for image '%wZ'\n", 
            Context->ImagePath);
    
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)Context->Process->AbiProcessData;
    if (LinuxData == NULL)
    {
        DPRINT1("TMABI LINUX: No process data\n");
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Get process handle */
    HANDLE ProcessHandle;
    NTSTATUS Status = ObOpenObjectByPointer(
        Context->Process,
        OBJ_KERNEL_HANDLE,
        NULL,
        PROCESS_ALL_ACCESS,
        *PsProcessType,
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
    const char EnvStrings[] = 
        "HOME=/home/root\0"
        "PATH=/bin:/usr/bin:/sbin:/usr/sbin\0"
        "USER=root\0"
        "LOGNAME=root\0"
        "SHELL=/bin/sh\0"
        "TERM=linux\0"
        "PWD=/\0"
        "LANG=C\0"
        "SHLVL=1\0";
    
    StackTop -= sizeof(EnvStrings);
    ULONG_PTR EnvBase = StackTop;
    
    Status = MmCopyVirtualMemory(
        PsGetCurrentProcess(),
        (PVOID)EnvStrings,
        Context->Process,
        (PVOID)EnvBase,
        sizeof(EnvStrings),
        KernelMode
    );
    
    if (!NT_SUCCESS(Status))
    {
        ZwClose(ProcessHandle);
        return Status;
    }
    
    /* Store environment variables in process data for later access */
    LinuxData->EnvVars = (PVOID)EnvBase;
    LinuxData->EnvVarsSize = sizeof(EnvStrings);
    
    /* Calculate number of environment variables */
    ULONG EnvCount = 0;
    ULONG Offset = 0;
    while (Offset < sizeof(EnvStrings))
    {
        if (EnvStrings[Offset] == '\0')
        {
            EnvCount++;
        }
        Offset++;
    }
    
    /* Write argument string (program name) */
    const char ArgStr[] = "linux-app\0";
    StackTop -= sizeof(ArgStr);
    ULONG_PTR ArgBase = StackTop;
    
    Status = MmCopyVirtualMemory(
        PsGetCurrentProcess(),
        (PVOID)ArgStr,
        Context->Process,
        (PVOID)ArgBase,
        sizeof(ArgStr),
        KernelMode
    );
    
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
        DPRINT1("TMABI LINUX: AT_BASE set to dynamic linker at 0x%p\n", LinuxData->InterpreterBase);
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
    Status = MmCopyVirtualMemory(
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
    
    /* CPU hardware capabilities - common x86-64 features */
    /* Bit flags: SSE, SSE2, FXSR, MMX, etc. */
    ULONG HwCap = 0;
    HwCap |= (1 << 0);   /* FPU */
    HwCap |= (1 << 1);   /* VME */
    HwCap |= (1 << 2);   /* DE */
    HwCap |= (1 << 3);   /* PSE */
    HwCap |= (1 << 4);   /* TSC */
    HwCap |= (1 << 5);   /* MSR */
    HwCap |= (1 << 6);   /* PAE */
    HwCap |= (1 << 8);   /* CX8 */
    HwCap |= (1 << 11);  /* SEP */
    HwCap |= (1 << 15);  /* CMOV */
    HwCap |= (1 << 23);  /* MMX */
    HwCap |= (1 << 24);  /* FXSR */
    HwCap |= (1 << 25);  /* SSE */
    HwCap |= (1 << 26);  /* SSE2 */
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_HWCAP, HwCap };
    Auxv[AuxvCount++] = (AUXV_ENTRY){ AT_CLKTCK, 100 };  /* Clock ticks per second */
    
    /* Random data for stack canaries (16 bytes) */
    ULONG RandomData[4];
    /* Use KeQueryInterruptTime as entropy source */
    ULONG64 InterruptTime = KeQueryInterruptTime();
    RandomData[0] = (ULONG)(InterruptTime & 0xFFFFFFFF);
    RandomData[1] = (ULONG)((InterruptTime >> 32) ^ 0xDEADBEEF);
    RandomData[2] = (ULONG)(KeQueryPerformanceCounter(NULL).QuadPart & 0xFFFFFFFF);
    RandomData[3] = (ULONG)((ULONG_PTR)Process ^ 0xCAFEBABE);
    
    StackTop -= sizeof(RandomData);
    StackTop &= ~(16 - 1);  /* Align to 16 bytes */
    ULONG_PTR RandomBase = StackTop;
    Status = MmCopyVirtualMemory(
        PsGetCurrentProcess(),
        RandomData,
        Context->Process,
        (PVOID)RandomBase,
        sizeof(RandomData),
        KernelMode
    );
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
    
    SIZE_T AuxvSize = AuxvCount * sizeof(AUXV_ENTRY);
    
    StackTop -= sizeof(Auxv);
    ULONG_PTR AuxvBase = StackTop;
    
    Status = MmCopyVirtualMemory(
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
        while (CurrentOffset < sizeof(EnvStrings) && EnvStrings[CurrentOffset] != '\0')
        {
            CurrentOffset++;
        }
        CurrentOffset++;  /* Skip the null terminator */
    }
    EnvpArray[EnvCount] = 0;  /* NULL terminator */
    
    /* Copy envp array to process memory */
    Status = MmCopyVirtualMemory(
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
    
    /* Write argv array (NULL terminated) */
    StackTop -= 2 * sizeof(ULONG_PTR);  /* argv[0] + NULL terminator */
    ULONG_PTR ArgvNull = 0;
    ULONG_PTR Argv0 = ArgBase;
    
    Status = MmCopyVirtualMemory(
        PsGetCurrentProcess(),
        &Argv0,
        Context->Process,
        (PVOID)StackTop,
        sizeof(ULONG_PTR),
        KernelMode
    );
    
    if (!NT_SUCCESS(Status))
    {
        ZwClose(ProcessHandle);
        return Status;
    }
    
    StackTop += sizeof(ULONG_PTR);
    Status = MmCopyVirtualMemory(
        PsGetCurrentProcess(),
        &ArgvNull,
        Context->Process,
        (PVOID)StackTop,
        sizeof(ULONG_PTR),
        KernelMode
    );
    
    if (!NT_SUCCESS(Status))
    {
        ZwClose(ProcessHandle);
        return Status;
    }
    
    StackTop -= sizeof(ULONG_PTR);
    
    /* Write argc = 1 */
    StackTop -= sizeof(ULONG_PTR);
    ULONG_PTR Argc = 1;
    
    Status = MmCopyVirtualMemory(
        PsGetCurrentProcess(),
        &Argc,
        Context->Process,
        (PVOID)StackTop,
        sizeof(ULONG_PTR),
        KernelMode
    );
    
    if (!NT_SUCCESS(Status))
    {
        ZwClose(ProcessHandle);
        return Status;
    }
    
    /* Store the initial stack pointer */
    LinuxData->StackTop = (PVOID)StackTop;
    
    DPRINT1("TMABI LINUX: Initial stack at 0x%p, stack pointer 0x%p\n", StackBase, StackTop);
    DPRINT1("TMABI LINUX: argc=1, argv[0]=0x%p, envp[0]=0x%p, auxv=0x%p\n", 
            ArgBase, EnvBase, AuxvBase);
    
    ZwClose(ProcessHandle);
    return STATUS_SUCCESS;
}

/*
 * Initialize standard file descriptors (stdin, stdout, stderr)
 * connected to the tty device.
 */
static
NTSTATUS
NTAPI
TmAbiLinuxInitStandardFds(VOID)
{
    PTMFS_DENTRY TtyDentry;
    PTMFS_FILE TtyFile;
    NTSTATUS Status;
    ULONG Fd;
    
    DPRINT1("TMABI LINUX: Initializing standard file descriptors\n");
    
    /* Initialize the file descriptor table */
    Status = TmfsInitializeFdTable();
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to initialize fd table: 0x%lx\n", Status);
        return Status;
    }
    
    /* Look up /Devices/Hardware/tty */
    UNICODE_STRING TtyPath;
    RtlInitUnicodeString(&TtyPath, L"/Devices/Hardware/tty");
    
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    if (Superblock == NULL || Superblock->Root == NULL)
    {
        DPRINT1("TMABI LINUX: TMFS not initialized\n");
        return STATUS_UNSUCCESSFUL;
    }
    
    Status = TmfsLookupPath(Superblock->Root, &TtyPath, &TtyDentry);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to lookup /Devices/Hardware/tty: 0x%lx\n", Status);
        return Status;
    }
    
    /* Open tty for stdin (read-only) */
    Status = TmfsOpenFile(TtyDentry, 0 /* O_RDONLY */, &TtyFile);
    if (!NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(TtyDentry);
        DPRINT1("TMABI LINUX: Failed to open tty for stdin: 0x%lx\n", Status);
        return Status;
    }
    
    Status = TmfsAllocateFdAt(TtyFile, 0, 0, &Fd);
    if (!NT_SUCCESS(Status))
    {
        TmfsCloseFile(TtyFile);
        TmfsDereferenceDentry(TtyDentry);
        DPRINT1("TMABI LINUX: Failed to allocate stdin fd: 0x%lx\n", Status);
        return Status;
    }
    
    /* Open tty for stdout (write-only) */
    Status = TmfsOpenFile(TtyDentry, 1 /* O_WRONLY */, &TtyFile);
    if (!NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(TtyDentry);
        DPRINT1("TMABI LINUX: Failed to open tty for stdout: 0x%lx\n", Status);
        return Status;
    }
    
    Status = TmfsAllocateFdAt(TtyFile, 1, 1, &Fd);
    if (!NT_SUCCESS(Status))
    {
        TmfsCloseFile(TtyFile);
        TmfsDereferenceDentry(TtyDentry);
        DPRINT1("TMABI LINUX: Failed to allocate stdout fd: 0x%lx\n", Status);
        return Status;
    }
    
    /* Open tty for stderr (write-only) */
    Status = TmfsOpenFile(TtyDentry, 1 /* O_WRONLY */, &TtyFile);
    if (!NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(TtyDentry);
        DPRINT1("TMABI LINUX: Failed to open tty for stderr: 0x%lx\n", Status);
        return Status;
    }
    
    Status = TmfsAllocateFdAt(TtyFile, 2, 2, &Fd);
    
    if (!NT_SUCCESS(Status))
    {
        TmfsCloseFile(TtyFile);
        TmfsDereferenceDentry(TtyDentry);
        DPRINT1("TMABI LINUX: Failed to allocate stderr fd: 0x%lx\n", Status);
        return Status;
    }
    
    TmfsDereferenceDentry(TtyDentry);
    
    DPRINT1("TMABI LINUX: Standard file descriptors initialized successfully\n");
    return STATUS_SUCCESS;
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
    NTSTATUS Status;
    
    if (Process == NULL) return STATUS_INVALID_PARAMETER;
    
    DPRINT1("TMABI LINUX: Process create for PID %lu\n", Process->UniqueProcessId);
    
    /* Initialize standard file descriptors */
    Status = TmAbiLinuxInitStandardFds();
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to initialize standard fds: 0x%lx\n", Status);
        return Status;
    }
    
    /* Initialize dynamic linker context for glibc support */
    Status = TmDynLinkInitialize(Process);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Warning: Failed to initialize dynamic linker: 0x%lx\n", Status);
        /* Non-fatal - static binaries will still work */
    }
    
    /* Process data will be initialized in LoadImage */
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
    if (Process == NULL) return;
    
    DPRINT1("TMABI LINUX: Process destroy for PID %lu\n", Process->UniqueProcessId);
    
    if (Process->AbiProcessData != NULL)
    {
        /* Clean up dynamic linker resources first */
        TmDynLinkCleanup(Process);
        
        ExFreePoolWithTag(Process->AbiProcessData, 'nLmT');
        Process->AbiProcessData = NULL;
    }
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
NTAPI
TmAbiLinuxSyscallDispatch(
    _Inout_ PKTRAP_FRAME Frame)
{
    if (Frame == NULL) return;
    
    ULONG SyscallNum = (ULONG)Frame->Rax;
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    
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
            int fd = (int)Frame->Rdi;
            PVOID buf = (PVOID)Frame->Rsi;
            SIZE_T count = (SIZE_T)Frame->Rdx;
            
            DPRINT1("TMABI LINUX: sys_read(fd=%d, buf=0x%p, count=%llu)\n", fd, buf, count);
            
            /* Get file from descriptor table */
            PTMFS_FILE file = TmfsGetFileFromFd((ULONG)fd);
            if (file == NULL)
            {
                Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
                break;
            }
            
            /* Check if this is a pipe */
            if (file->IsPipeReadEnd)
            {
                __try
                {
                    ProbeForWrite(buf, count, 1);
                    
                    ULONG bytesRead;
                    NTSTATUS status = TmfsReadPipe(file, buf, (ULONG)count, &bytesRead);
                    
                    if (NT_SUCCESS(status))
                    {
                        Frame->Rax = (LONG_PTR)bytesRead;
                    }
                    else if (status == STATUS_PIPE_BROKEN)
                    {
                        Frame->Rax = 0;  /* EOF */
                    }
                    else if (status == STATUS_PIPE_EMPTY)
                    {
                        Frame->Rax = (ULONG_PTR)-11;  /* -EAGAIN */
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
            
            /* Regular file/device read */
            __try
            {
                ProbeForWrite(buf, count, 1);
                
                ULONG bytesRead;
                NTSTATUS status = TmfsReadFile(file, buf, (ULONG)count, &bytesRead);
                
                if (NT_SUCCESS(status))
                {
                    Frame->Rax = (LONG_PTR)bytesRead;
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
        
        case 1:  /* sys_write */
        {
            int fd = (int)Frame->Rdi;
            PVOID buf = (PVOID)Frame->Rsi;
            SIZE_T count = (SIZE_T)Frame->Rdx;
            
            DPRINT1("TMABI LINUX: sys_write(fd=%d, buf=0x%p, count=%llu)\n", fd, buf, count);
            
            /* Get file from descriptor table */
            PTMFS_FILE file = TmfsGetFileFromFd((ULONG)fd);
            if (file == NULL)
            {
                Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
                break;
            }
            
            /* Check if this is a pipe */
            if (file->IsPipeWriteEnd)
            {
                __try
                {
                    ProbeForWrite(buf, count, 1);
                    
                    ULONG bytesWritten;
                    NTSTATUS status = TmfsWritePipe(file, buf, (ULONG)count, &bytesWritten);
                    
                    if (NT_SUCCESS(status))
                    {
                        Frame->Rax = (LONG_PTR)bytesWritten;
                    }
                    else if (status == STATUS_PIPE_BROKEN)
                    {
                        Frame->Rax = (ULONG_PTR)-32;  /* -EPIPE */
                    }
                    else if (status == STATUS_PIPE_BUSY)
                    {
                        Frame->Rax = (ULONG_PTR)-11;  /* -EAGAIN */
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
            
            /* Regular file/device write */
            __try
            {
                ProbeForWrite(buf, count, 1);
                
                ULONG bytesWritten;
                NTSTATUS status = TmfsWriteFile(file, buf, (ULONG)count, &bytesWritten);
                
                if (NT_SUCCESS(status))
                {
                    Frame->Rax = (LONG_PTR)bytesWritten;
                }
                else if (status == STATUS_ACCESS_DENIED)
                {
                    Frame->Rax = (ULONG_PTR)-13;  /* -EACCES */
                }
                else if (status == STATUS_NO_SUCH_FILE)
                {
                    Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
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
        
        case 3:  /* sys_close */
        {
            int fd = (int)Frame->Rdi;
            
            DPRINT1("TMABI LINUX: sys_close(fd=%d)\n", fd);
            
            /* Get file from descriptor table first to check if it's a pipe */
            PTMFS_FILE file = TmfsGetFileFromFd((ULONG)fd);
            
            /* Handle pipe close */
            if (file != NULL && (file->IsPipeReadEnd || file->IsPipeWriteEnd))
            {
                TmfsClosePipeEnd(file);
            }
            
            /* Free the file descriptor */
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
        case 5:  /* sys_fstat */
        case 6:  /* sys_lstat */
        {
            /* Return minimal stat structure */
            PVOID statbuf = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_stat/fstat/lstat(buf=0x%p)\n", statbuf);
            
            __try
            {
                ProbeForWrite(statbuf, 144, 8);
                RtlZeroMemory(statbuf, 144);
                Frame->Rax = 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 8:  /* sys_lseek */
        {
            int fd = (int)Frame->Rdi;
            LONG64 offset = (LONG64)Frame->Rsi;
            int whence = (int)Frame->Rdx;
            
            DPRINT1("TMABI LINUX: sys_lseek(fd=%d, offset=%lld, whence=%d)\n", fd, offset, whence);
            
            /* For now, return current offset */
            Frame->Rax = 0;
            break;
        }
        
        case 9:  /* sys_mmap */
        {
            PVOID addr = (PVOID)Frame->Rdi;
            SIZE_T length = (SIZE_T)Frame->Rsi;
            int prot = (int)Frame->Rdx;
            int flags = (int)Frame->R10;
            int fd = (int)Frame->R8;
            LONG64 offset = (LONG64)Frame->R9;
            
            DPRINT1("TMABI LINUX: sys_mmap(addr=0x%p, length=%llu, prot=%d, flags=%d, fd=%d, offset=%lld)\n",
                    addr, length, prot, flags, fd, offset);
            
            /* For anonymous mappings, allocate memory */
            if (flags & 0x20)  /* MAP_ANONYMOUS */
            {
                HANDLE ProcessHandle;
                NTSTATUS Status = ObOpenObjectByPointer(
                    Process,
                    OBJ_KERNEL_HANDLE,
                    NULL,
                    PROCESS_ALL_ACCESS,
                    *PsProcessType,
                    KernelMode,
                    &ProcessHandle
                );
                
                if (!NT_SUCCESS(Status))
                {
                    Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                    break;
                }
                
                PVOID BaseAddress = addr;
                SIZE_T RegionSize = length;
                
                /* Determine protection flags */
                ULONG Protect = PAGE_READWRITE;
                if (prot & 0x4)  /* PROT_EXEC */
                {
                    Protect = (prot & 0x2) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
                }
                else if (prot & 0x2)  /* PROT_WRITE */
                {
                    Protect = PAGE_READWRITE;
                }
                else  /* PROT_READ only */
                {
                    Protect = PAGE_READONLY;
                }
                
                Status = ZwAllocateVirtualMemory(
                    ProcessHandle,
                    &BaseAddress,
                    0,
                    &RegionSize,
                    MEM_COMMIT | MEM_RESERVE,
                    Protect
                );
                
                ZwClose(ProcessHandle);
                
                if (NT_SUCCESS(Status))
                {
                    /* Zero the memory for MAP_ANONYMOUS */
                    RtlZeroMemory(BaseAddress, RegionSize);
                    Frame->Rax = (ULONG_PTR)BaseAddress;
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                }
            }
            else
            {
                /* File-backed mappings not yet supported */
                DPRINT1("TMABI LINUX: File-backed mmap not yet supported\n");
                Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
            }
            break;
        }
        
        case 10:  /* sys_mprotect */
        {
            PVOID addr = (PVOID)Frame->Rdi;
            SIZE_T len = (SIZE_T)Frame->Rsi;
            int prot = (int)Frame->Rdx;
            
            DPRINT1("TMABI LINUX: sys_mprotect(addr=0x%p, len=%llu, prot=%d)\n", addr, len, prot);
            
            Frame->Rax = 0;  /* Success */
            break;
        }
        
        case 11:  /* sys_munmap */
        {
            PVOID addr = (PVOID)Frame->Rdi;
            SIZE_T length = (SIZE_T)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_munmap(addr=0x%p, length=%llu)\n", addr, length);
            
            Frame->Rax = 0;  /* Success */
            break;
        }
        
        case 12:  /* sys_brk */
        {
            PVOID brk_addr = (PVOID)Frame->Rdi;
            
            DPRINT1("TMABI LINUX: sys_brk(addr=0x%p)\n", brk_addr);
            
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
            
            DPRINT1("TMABI LINUX: sys_ioctl(fd=%d, request=0x%lx, argp=0x%p)\n", fd, request, argp);
            
            /* For now, return success for common ioctls */
            Frame->Rax = 0;
            break;
        }
        
        case 21:  /* sys_access */
        {
            PUNICODE_STRING pathname = (PUNICODE_STRING)Frame->Rdi;
            int mode = (int)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_access(path=0x%p, mode=%d)\n", pathname, mode);
            
            /* For now, return success */
            Frame->Rax = 0;
            break;
        }
        
        case 39:  /* sys_getpid */
        {
            Frame->Rax = (ULONG_PTR)Process->UniqueProcessId;
            break;
        }
        
        case 60:  /* sys_exit */
        {
            int status = (int)Frame->Rdi;
            
            DPRINT1("TMABI LINUX: sys_exit(status=%d)\n", status);
            
            /* Terminate the current thread */
            PsTerminateSystemThread(status);
            
            /* Should not reach here */
            Frame->Rax = (ULONG_PTR)-3;  /* -ESRCH */
            break;
        }
        
        case 63:  /* sys_uname */
        {
            PVOID buf = (PVOID)Frame->Rdi;
            
            DPRINT1("TMABI LINUX: sys_uname(buf=0x%p)\n", buf);
            
            /* Return Linux-compatible uname structure */
            /* struct utsname has 6 fields of 65 bytes each */
            __try
            {
                ProbeForWrite(buf, 65 * 6, 1);
                RtlZeroMemory(buf, 65 * 6);
                
                /* sysname */
                RtlCopyMemory(buf, "Linux", 6);
                /* nodename */
                RtlCopyMemory((PUCHAR)buf + 65, "timeos", 7);
                /* release */
                RtlCopyMemory((PUCHAR)buf + 130, "6.1.0-timeos", 13);
                /* version */
                RtlCopyMemory((PUCHAR)buf + 195, "#1 SMP Thu Jan 1 00:00:00 UTC 2026", 33);
                /* machine */
                RtlCopyMemory((PUCHAR)buf + 260, "x86_64", 7);
                /* domainname */
                RtlCopyMemory((PUCHAR)buf + 325, "(none)", 7);
                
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
            int fd = (int)Frame->Rdi;
            int cmd = (int)Frame->Rsi;
            PVOID arg = (PVOID)Frame->Rdx;
            
            DPRINT1("TMABI LINUX: sys_fcntl(fd=%d, cmd=%d, arg=0x%p)\n", fd, cmd, arg);
            
            Frame->Rax = 0;
            break;
        }
        
        case 76:  /* sys_truncate */
        {
            PVOID path = (PVOID)Frame->Rdi;
            LONG64 length = (LONG64)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_truncate(path=0x%p, length=%lld)\n", path, length);
            
            __try
            {
                ProbeForRead(path, 1, 1);
                
                ULONG PathLen = 0;
                while (PathLen < 4096)
                {
                    if (((PUCHAR)path)[PathLen] == '\0')
                        break;
                    PathLen++;
                }
                
                if (PathLen >= 4096 || PathLen == 0)
                {
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR PathBuffer = ExAllocatePoolWithTag(NonPagedPool, PathLen + 1, 'PabT');
                if (PathBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(PathBuffer, path, PathLen);
                PathBuffer[PathLen] = '\0';
                
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                UNICODE_STRING UnicodePath;
                ANSI_STRING AnsiPath;
                RtlInitAnsiString(&AnsiPath, PathBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodePath, &AnsiPath, TRUE);
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                PTMFS_DENTRY TargetDentry;
                Status = TmfsLookupPath(Superblock->Root, &UnicodePath, &TargetDentry);
                
                RtlFreeUnicodeString(&UnicodePath);
                ExFreePoolWithTag(PathBuffer, 'PabT');
                
                if (!NT_SUCCESS(Status))
                {
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                if (TargetDentry->Inode->FileType == TMFS_FILE_DIRECTORY)
                {
                    TmfsDereferenceDentry(TargetDentry);
                    Frame->Rax = (ULONG_PTR)-21;  /* -EISDIR */
                    break;
                }
                
                PTMFS_FILE OpenFile;
                Status = TmfsOpenFile(TargetDentry, 2, &OpenFile);  /* O_RDWR */
                
                if (NT_SUCCESS(Status))
                {
                    Status = TmfsTruncateFile(OpenFile, (ULONG64)length);
                    TmfsCloseFile(OpenFile);
                }
                
                TmfsDereferenceDentry(TargetDentry);
                
                Frame->Rax = NT_SUCCESS(Status) ? 0 : (ULONG_PTR)-5;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;
            }
            break;
        }
        
        case 77:  /* sys_ftruncate */
        {
            int fd = (int)Frame->Rdi;
            LONG64 length = (LONG64)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_ftruncate(fd=%d, length=%lld)\n", fd, length);
            
            PTMFS_FILE file = TmfsGetFileFromFd((ULONG)fd);
            if (file == NULL)
            {
                Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
                break;
            }
            
            __try
            {
                NTSTATUS status = TmfsTruncateFile(file, (ULONG64)length);
                if (NT_SUCCESS(status))
                {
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
        
        case 82:  /* sys_rename */
        {
            PVOID oldpath = (PVOID)Frame->Rdi;
            PVOID newpath = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_rename(oldpath=0x%p, newpath=0x%p)\n", oldpath, newpath);
            
            __try
            {
                ProbeForRead(oldpath, 1, 1);
                ProbeForRead(newpath, 1, 1);
                
                /* Read old path */
                ULONG OldPathLen = 0;
                while (OldPathLen < 4096)
                {
                    if (((PUCHAR)oldpath)[OldPathLen] == '\0')
                        break;
                    OldPathLen++;
                }
                
                if (OldPathLen >= 4096 || OldPathLen == 0)
                {
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR OldPathBuffer = ExAllocatePoolWithTag(NonPagedPool, OldPathLen + 1, 'PabT');
                if (OldPathBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(OldPathBuffer, oldpath, OldPathLen);
                OldPathBuffer[OldPathLen] = '\0';
                
                /* Read new path */
                ULONG NewPathLen = 0;
                while (NewPathLen < 4096)
                {
                    if (((PUCHAR)newpath)[NewPathLen] == '\0')
                        break;
                    NewPathLen++;
                }
                
                if (NewPathLen >= 4096 || NewPathLen == 0)
                {
                    ExFreePoolWithTag(OldPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR NewPathBuffer = ExAllocatePoolWithTag(NonPagedPool, NewPathLen + 1, 'PabT');
                if (NewPathBuffer == NULL)
                {
                    ExFreePoolWithTag(OldPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(NewPathBuffer, newpath, NewPathLen);
                NewPathBuffer[NewPathLen] = '\0';
                
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(OldPathBuffer, 'PabT');
                    ExFreePoolWithTag(NewPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                /* Resolve old path */
                UNICODE_STRING UnicodeOldPath;
                ANSI_STRING AnsiOldPath;
                RtlInitAnsiString(&AnsiOldPath, OldPathBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodeOldPath, &AnsiOldPath, TRUE);
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(OldPathBuffer, 'PabT');
                    ExFreePoolWithTag(NewPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                PTMFS_DENTRY OldDentry;
                Status = TmfsLookupPath(Superblock->Root, &UnicodeOldPath, &OldDentry);
                RtlFreeUnicodeString(&UnicodeOldPath);
                
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(OldPathBuffer, 'PabT');
                    ExFreePoolWithTag(NewPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                /* Parse new path to get parent and name */
                PCHAR LastSlash = strrchr(NewPathBuffer, '/');
                PTMFS_DENTRY NewParentDentry;
                PCHAR NewName;
                
                if (LastSlash != NULL)
                {
                    ULONG DirPathLen = (ULONG)(LastSlash - NewPathBuffer);
                    if (DirPathLen == 0) DirPathLen = 1;
                    
                    PCHAR DirPath = ExAllocatePoolWithTag(NonPagedPool, DirPathLen + 1, 'DpaT');
                    if (DirPath == NULL)
                    {
                        TmfsDereferenceDentry(OldDentry);
                        ExFreePoolWithTag(OldPathBuffer, 'PabT');
                        ExFreePoolWithTag(NewPathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)-12;
                        break;
                    }
                    
                    RtlCopyMemory(DirPath, NewPathBuffer, DirPathLen);
                    DirPath[DirPathLen] = '\0';
                    
                    UNICODE_STRING UnicodeDirPath;
                    ANSI_STRING AnsiDirPath;
                    RtlInitAnsiString(&AnsiDirPath, DirPath);
                    Status = RtlAnsiStringToUnicodeString(&UnicodeDirPath, &AnsiDirPath, TRUE);
                    
                    if (NT_SUCCESS(Status))
                    {
                        Status = TmfsLookupPath(Superblock->Root, &UnicodeDirPath, &NewParentDentry);
                        RtlFreeUnicodeString(&UnicodeDirPath);
                    }
                    
                    ExFreePoolWithTag(DirPath, 'DpaT');
                    
                    if (!NT_SUCCESS(Status))
                    {
                        TmfsDereferenceDentry(OldDentry);
                        ExFreePoolWithTag(OldPathBuffer, 'PabT');
                        ExFreePoolWithTag(NewPathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)-2;
                        break;
                    }
                    
                    NewName = LastSlash + 1;
                }
                else
                {
                    NewParentDentry = Superblock->Root;
                    TmfsReferenceDentry(NewParentDentry);
                    NewName = NewPathBuffer;
                }
                
                PTMFS_DENTRY OldParentDentry = OldDentry->Parent;
                Status = TmfsRenameFile(OldParentDentry, OldDentry, NewParentDentry, NewName, (ULONG)strlen(NewName));
                
                TmfsDereferenceDentry(OldDentry);
                TmfsDereferenceDentry(NewParentDentry);
                ExFreePoolWithTag(OldPathBuffer, 'PabT');
                ExFreePoolWithTag(NewPathBuffer, 'PabT');
                
                if (NT_SUCCESS(Status))
                {
                    Frame->Rax = 0;
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-5;  /* -EIO */
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;
            }
            break;
        }
        
        case 83:  /* sys_mkdir */
        {
            PVOID path = (PVOID)Frame->Rdi;
            int mode = (int)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_mkdir(path=0x%p, mode=%d)\n", path, mode);
            
            __try
            {
                ProbeForRead(path, 1, 1);
                
                ULONG PathLen = 0;
                while (PathLen < 4096)
                {
                    if (((PUCHAR)path)[PathLen] == '\0')
                        break;
                    PathLen++;
                }
                
                if (PathLen >= 4096 || PathLen == 0)
                {
                    Frame->Rax = (ULONG_PTR)-36;  /* -ENAMETOOLONG */
                    break;
                }
                
                PCHAR PathBuffer = ExAllocatePoolWithTag(NonPagedPool, PathLen + 1, 'PabT');
                if (PathBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                    break;
                }
                
                RtlCopyMemory(PathBuffer, path, PathLen);
                PathBuffer[PathLen] = '\0';
                
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;  /* -ENOENT */
                    break;
                }
                
                UNICODE_STRING UnicodePath;
                ANSI_STRING AnsiPath;
                RtlInitAnsiString(&AnsiPath, PathBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodePath, &AnsiPath, TRUE);
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                PTMFS_DENTRY ParentDentry;
                PCHAR LastSlash = strrchr(PathBuffer, '/');
                PCHAR DirName;
                
                if (LastSlash != NULL)
                {
                    ULONG DirPathLen = (ULONG)(LastSlash - PathBuffer);
                    if (DirPathLen == 0) DirPathLen = 1;
                    
                    PCHAR DirPath = ExAllocatePoolWithTag(NonPagedPool, DirPathLen + 1, 'DpaT');
                    if (DirPath == NULL)
                    {
                        RtlFreeUnicodeString(&UnicodePath);
                        ExFreePoolWithTag(PathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)-12;
                        break;
                    }
                    
                    RtlCopyMemory(DirPath, PathBuffer, DirPathLen);
                    DirPath[DirPathLen] = '\0';
                    
                    ANSI_STRING AnsiDirPath;
                    UNICODE_STRING UnicodeDirPath;
                    RtlInitAnsiString(&AnsiDirPath, DirPath);
                    Status = RtlAnsiStringToUnicodeString(&UnicodeDirPath, &AnsiDirPath, TRUE);
                    
                    if (NT_SUCCESS(Status))
                    {
                        Status = TmfsLookupPath(Superblock->Root, &UnicodeDirPath, &ParentDentry);
                        RtlFreeUnicodeString(&UnicodeDirPath);
                    }
                    
                    ExFreePoolWithTag(DirPath, 'DpaT');
                    
                    if (!NT_SUCCESS(Status))
                    {
                        RtlFreeUnicodeString(&UnicodePath);
                        ExFreePoolWithTag(PathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)-2;
                        break;
                    }
                    
                    DirName = LastSlash + 1;
                }
                else
                {
                    ParentDentry = Superblock->Root;
                    TmfsReferenceDentry(ParentDentry);
                    DirName = PathBuffer;
                }
                
                PTMFS_DENTRY NewDentry;
                Status = TmfsCreateDirectory(ParentDentry, DirName, (ULONG)strlen(DirName), (ULONG)mode, &NewDentry);
                
                TmfsDereferenceDentry(ParentDentry);
                RtlFreeUnicodeString(&UnicodePath);
                ExFreePoolWithTag(PathBuffer, 'PabT');
                
                if (NT_SUCCESS(Status))
                {
                    TmfsDereferenceDentry(NewDentry);
                    Frame->Rax = 0;
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-17;  /* -EEXIST or error */
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 84:  /* sys_rmdir */
        {
            PVOID path = (PVOID)Frame->Rdi;
            
            DPRINT1("TMABI LINUX: sys_rmdir(path=0x%p)\n", path);
            
            __try
            {
                ProbeForRead(path, 1, 1);
                
                ULONG PathLen = 0;
                while (PathLen < 4096)
                {
                    if (((PUCHAR)path)[PathLen] == '\0')
                        break;
                    PathLen++;
                }
                
                if (PathLen >= 4096 || PathLen == 0)
                {
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR PathBuffer = ExAllocatePoolWithTag(NonPagedPool, PathLen + 1, 'PabT');
                if (PathBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(PathBuffer, path, PathLen);
                PathBuffer[PathLen] = '\0';
                
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                UNICODE_STRING UnicodePath;
                ANSI_STRING AnsiPath;
                RtlInitAnsiString(&AnsiPath, PathBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodePath, &AnsiPath, TRUE);
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                PTMFS_DENTRY TargetDentry;
                Status = TmfsLookupPath(Superblock->Root, &UnicodePath, &TargetDentry);
                
                RtlFreeUnicodeString(&UnicodePath);
                ExFreePoolWithTag(PathBuffer, 'PabT');
                
                if (!NT_SUCCESS(Status))
                {
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                if (TargetDentry->Inode->FileType != TMFS_FILE_DIRECTORY)
                {
                    TmfsDereferenceDentry(TargetDentry);
                    Frame->Rax = (ULONG_PTR)-20;  /* -ENOTDIR */
                    break;
                }
                
                PTMFS_DENTRY ParentDentry = TargetDentry->Parent;
                if (ParentDentry == NULL)
                {
                    TmfsDereferenceDentry(TargetDentry);
                    Frame->Rax = (ULONG_PTR)-1;  /* -EPERM (can't rmdir root) */
                    break;
                }
                
                Status = TmfsRemoveDirectory(ParentDentry, TargetDentry);
                TmfsDereferenceDentry(TargetDentry);
                
                if (NT_SUCCESS(Status))
                {
                    Frame->Rax = 0;
                }
                else if (Status == STATUS_DIRECTORY_NOT_EMPTY)
                {
                    Frame->Rax = (ULONG_PTR)-39;  /* -ENOTEMPTY */
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-5;  /* -EIO */
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;
            }
            break;
        }
        
        case 86:  /* sys_link */
        {
            PVOID oldpath = (PVOID)Frame->Rdi;
            PVOID newpath = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_link(oldpath=0x%p, newpath=0x%p)\n", oldpath, newpath);
            
            __try
            {
                ProbeForRead(oldpath, 1, 1);
                ProbeForRead(newpath, 1, 1);
                
                ULONG OldPathLen = 0;
                while (OldPathLen < 4096)
                {
                    if (((PUCHAR)oldpath)[OldPathLen] == '\0')
                        break;
                    OldPathLen++;
                }
                
                if (OldPathLen >= 4096 || OldPathLen == 0)
                {
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR OldPathBuffer = ExAllocatePoolWithTag(NonPagedPool, OldPathLen + 1, 'PabT');
                if (OldPathBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(OldPathBuffer, oldpath, OldPathLen);
                OldPathBuffer[OldPathLen] = '\0';
                
                ULONG NewPathLen = 0;
                while (NewPathLen < 4096)
                {
                    if (((PUCHAR)newpath)[NewPathLen] == '\0')
                        break;
                    NewPathLen++;
                }
                
                if (NewPathLen >= 4096 || NewPathLen == 0)
                {
                    ExFreePoolWithTag(OldPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR NewPathBuffer = ExAllocatePoolWithTag(NonPagedPool, NewPathLen + 1, 'PabT');
                if (NewPathBuffer == NULL)
                {
                    ExFreePoolWithTag(OldPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(NewPathBuffer, newpath, NewPathLen);
                NewPathBuffer[NewPathLen] = '\0';
                
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(OldPathBuffer, 'PabT');
                    ExFreePoolWithTag(NewPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                /* Resolve old path */
                UNICODE_STRING UnicodeOldPath;
                ANSI_STRING AnsiOldPath;
                RtlInitAnsiString(&AnsiOldPath, OldPathBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodeOldPath, &AnsiOldPath, TRUE);
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(OldPathBuffer, 'PabT');
                    ExFreePoolWithTag(NewPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                PTMFS_DENTRY OldDentry;
                Status = TmfsLookupPath(Superblock->Root, &UnicodeOldPath, &OldDentry);
                RtlFreeUnicodeString(&UnicodeOldPath);
                
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(OldPathBuffer, 'PabT');
                    ExFreePoolWithTag(NewPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                if (OldDentry->Inode->FileType == TMFS_FILE_DIRECTORY)
                {
                    TmfsDereferenceDentry(OldDentry);
                    ExFreePoolWithTag(OldPathBuffer, 'PabT');
                    ExFreePoolWithTag(NewPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-1;  /* -EPERM */
                    break;
                }
                
                /* Parse new path to get parent and name */
                PCHAR LastSlash = strrchr(NewPathBuffer, '/');
                PTMFS_DENTRY NewParentDentry;
                PCHAR NewName;
                
                if (LastSlash != NULL)
                {
                    ULONG DirPathLen = (ULONG)(LastSlash - NewPathBuffer);
                    if (DirPathLen == 0) DirPathLen = 1;
                    
                    PCHAR DirPath = ExAllocatePoolWithTag(NonPagedPool, DirPathLen + 1, 'DpaT');
                    if (DirPath == NULL)
                    {
                        TmfsDereferenceDentry(OldDentry);
                        ExFreePoolWithTag(OldPathBuffer, 'PabT');
                        ExFreePoolWithTag(NewPathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)-12;
                        break;
                    }
                    
                    RtlCopyMemory(DirPath, NewPathBuffer, DirPathLen);
                    DirPath[DirPathLen] = '\0';
                    
                    UNICODE_STRING UnicodeDirPath;
                    ANSI_STRING AnsiDirPath;
                    RtlInitAnsiString(&AnsiDirPath, DirPath);
                    Status = RtlAnsiStringToUnicodeString(&UnicodeDirPath, &AnsiDirPath, TRUE);
                    
                    if (NT_SUCCESS(Status))
                    {
                        Status = TmfsLookupPath(Superblock->Root, &UnicodeDirPath, &NewParentDentry);
                        RtlFreeUnicodeString(&UnicodeDirPath);
                    }
                    
                    ExFreePoolWithTag(DirPath, 'DpaT');
                    
                    if (!NT_SUCCESS(Status))
                    {
                        TmfsDereferenceDentry(OldDentry);
                        ExFreePoolWithTag(OldPathBuffer, 'PabT');
                        ExFreePoolWithTag(NewPathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)-2;
                        break;
                    }
                    
                    NewName = LastSlash + 1;
                }
                else
                {
                    NewParentDentry = Superblock->Root;
                    TmfsReferenceDentry(NewParentDentry);
                    NewName = NewPathBuffer;
                }
                
                /* Create hard link - increment link count */
                OldDentry->Inode->Nlink++;
                
                /* Add new dentry pointing to same inode */
                PTMFS_DENTRY NewDentry = TmfsCreateDentry(NewName, (ULONG)strlen(NewName), OldDentry->Inode, NewParentDentry);
                
                if (NewDentry != NULL)
                {
                    Status = TmfsAddDentry(NewParentDentry, NewDentry);
                    if (NT_SUCCESS(Status))
                    {
                        TmfsDereferenceDentry(NewDentry);
                    }
                    else
                    {
                        OldDentry->Inode->Nlink--;
                        TmfsDestroyDentry(NewDentry);
                    }
                }
                else
                {
                    OldDentry->Inode->Nlink--;
                    Status = STATUS_INSUFFICIENT_RESOURCES;
                }
                
                TmfsDereferenceDentry(OldDentry);
                TmfsDereferenceDentry(NewParentDentry);
                ExFreePoolWithTag(OldPathBuffer, 'PabT');
                ExFreePoolWithTag(NewPathBuffer, 'PabT');
                
                Frame->Rax = NT_SUCCESS(Status) ? 0 : (ULONG_PTR)-17;  /* -EEXIST */
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;
            }
            break;
        }
        
        case 87:  /* sys_unlink */
        {
            PVOID path = (PVOID)Frame->Rdi;
            
            DPRINT1("TMABI LINUX: sys_unlink(path=0x%p)\n", path);
            
            __try
            {
                ProbeForRead(path, 1, 1);
                
                ULONG PathLen = 0;
                while (PathLen < 4096)
                {
                    if (((PUCHAR)path)[PathLen] == '\0')
                        break;
                    PathLen++;
                }
                
                if (PathLen >= 4096 || PathLen == 0)
                {
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR PathBuffer = ExAllocatePoolWithTag(NonPagedPool, PathLen + 1, 'PabT');
                if (PathBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(PathBuffer, path, PathLen);
                PathBuffer[PathLen] = '\0';
                
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                UNICODE_STRING UnicodePath;
                ANSI_STRING AnsiPath;
                RtlInitAnsiString(&AnsiPath, PathBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodePath, &AnsiPath, TRUE);
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                PTMFS_DENTRY TargetDentry;
                Status = TmfsLookupPath(Superblock->Root, &UnicodePath, &TargetDentry);
                
                RtlFreeUnicodeString(&UnicodePath);
                ExFreePoolWithTag(PathBuffer, 'PabT');
                
                if (!NT_SUCCESS(Status))
                {
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                if (TargetDentry->Inode->FileType == TMFS_FILE_DIRECTORY)
                {
                    TmfsDereferenceDentry(TargetDentry);
                    Frame->Rax = (ULONG_PTR)-1;  /* -EPERM (can't unlink directories) */
                    break;
                }
                
                PTMFS_DENTRY ParentDentry = TargetDentry->Parent;
                if (ParentDentry == NULL)
                {
                    TmfsDereferenceDentry(TargetDentry);
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                Status = TmfsUnlinkFile(ParentDentry, TargetDentry);
                TmfsDereferenceDentry(TargetDentry);
                
                if (NT_SUCCESS(Status))
                {
                    Frame->Rax = 0;
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-5;  /* -EIO */
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;
            }
            break;
        }
        
        case 88:  /* sys_symlink */
        {
            PVOID target = (PVOID)Frame->Rdi;
            PVOID linkpath = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_symlink(target=0x%p, linkpath=0x%p)\n", target, linkpath);
            
            __try
            {
                ProbeForRead(target, 1, 1);
                ProbeForRead(linkpath, 1, 1);
                
                ULONG TargetLen = 0;
                while (TargetLen < 4096)
                {
                    if (((PUCHAR)target)[TargetLen] == '\0')
                        break;
                    TargetLen++;
                }
                
                if (TargetLen >= 4096)
                {
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR TargetBuffer = ExAllocatePoolWithTag(NonPagedPool, TargetLen + 1, 'PabT');
                if (TargetBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(TargetBuffer, target, TargetLen);
                TargetBuffer[TargetLen] = '\0';
                
                ULONG LinkPathLen = 0;
                while (LinkPathLen < 4096)
                {
                    if (((PUCHAR)linkpath)[LinkPathLen] == '\0')
                        break;
                    LinkPathLen++;
                }
                
                if (LinkPathLen >= 4096 || LinkPathLen == 0)
                {
                    ExFreePoolWithTag(TargetBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR LinkPathBuffer = ExAllocatePoolWithTag(NonPagedPool, LinkPathLen + 1, 'PabT');
                if (LinkPathBuffer == NULL)
                {
                    ExFreePoolWithTag(TargetBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(LinkPathBuffer, linkpath, LinkPathLen);
                LinkPathBuffer[LinkPathLen] = '\0';
                
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(TargetBuffer, 'PabT');
                    ExFreePoolWithTag(LinkPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                /* Parse link path to get parent and name */
                PCHAR LastSlash = strrchr(LinkPathBuffer, '/');
                PTMFS_DENTRY ParentDentry;
                PCHAR LinkName;
                
                if (LastSlash != NULL)
                {
                    ULONG DirPathLen = (ULONG)(LastSlash - LinkPathBuffer);
                    if (DirPathLen == 0) DirPathLen = 1;
                    
                    PCHAR DirPath = ExAllocatePoolWithTag(NonPagedPool, DirPathLen + 1, 'DpaT');
                    if (DirPath == NULL)
                    {
                        ExFreePoolWithTag(TargetBuffer, 'PabT');
                        ExFreePoolWithTag(LinkPathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)-12;
                        break;
                    }
                    
                    RtlCopyMemory(DirPath, LinkPathBuffer, DirPathLen);
                    DirPath[DirPathLen] = '\0';
                    
                    UNICODE_STRING UnicodeDirPath;
                    ANSI_STRING AnsiDirPath;
                    RtlInitAnsiString(&AnsiDirPath, DirPath);
                    NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodeDirPath, &AnsiDirPath, TRUE);
                    
                    if (NT_SUCCESS(Status))
                    {
                        Status = TmfsLookupPath(Superblock->Root, &UnicodeDirPath, &ParentDentry);
                        RtlFreeUnicodeString(&UnicodeDirPath);
                    }
                    
                    ExFreePoolWithTag(DirPath, 'DpaT');
                    
                    if (!NT_SUCCESS(Status))
                    {
                        ExFreePoolWithTag(TargetBuffer, 'PabT');
                        ExFreePoolWithTag(LinkPathBuffer, 'PabT');
                        Frame->Rax = (ULONG_PTR)-2;
                        break;
                    }
                    
                    LinkName = LastSlash + 1;
                }
                else
                {
                    ParentDentry = Superblock->Root;
                    TmfsReferenceDentry(ParentDentry);
                    LinkName = LinkPathBuffer;
                }
                
                /* Create symlink inode */
                PTMFS_INODE SymlinkInode = TmfsCreateInode(Superblock, TMFS_FILE_SYMLINK, 0777);
                if (SymlinkInode == NULL)
                {
                    TmfsDereferenceDentry(ParentDentry);
                    ExFreePoolWithTag(TargetBuffer, 'PabT');
                    ExFreePoolWithTag(LinkPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                /* Store target path in inode data */
                SymlinkInode->Data = ExAllocatePoolWithTag(NonPagedPool, TargetLen + 1, 'DsmT');
                if (SymlinkInode->Data == NULL)
                {
                    TmfsDestroyInode(SymlinkInode);
                    TmfsDereferenceDentry(ParentDentry);
                    ExFreePoolWithTag(TargetBuffer, 'PabT');
                    ExFreePoolWithTag(LinkPathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(SymlinkInode->Data, TargetBuffer, TargetLen);
                ((PCHAR)SymlinkInode->Data)[TargetLen] = '\0';
                SymlinkInode->Size = TargetLen;
                
                /* Create dentry for symlink */
                PTMFS_DENTRY SymlinkDentry = TmfsCreateDentry(LinkName, (ULONG)strlen(LinkName), SymlinkInode, ParentDentry);
                
                NTSTATUS Status;
                if (SymlinkDentry != NULL)
                {
                    Status = TmfsAddDentry(ParentDentry, SymlinkDentry);
                    if (NT_SUCCESS(Status))
                    {
                        TmfsDereferenceDentry(SymlinkDentry);
                    }
                    else
                    {
                        TmfsDestroyInode(SymlinkInode);
                    }
                }
                else
                {
                    TmfsDestroyInode(SymlinkInode);
                    Status = STATUS_INSUFFICIENT_RESOURCES;
                }
                
                TmfsDereferenceDentry(ParentDentry);
                ExFreePoolWithTag(TargetBuffer, 'PabT');
                ExFreePoolWithTag(LinkPathBuffer, 'PabT');
                
                Frame->Rax = NT_SUCCESS(Status) ? 0 : (ULONG_PTR)-17;  /* -EEXIST */
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;
            }
            break;
        }
        
        case 90:  /* sys_chmod */
        {
            PVOID path = (PVOID)Frame->Rdi;
            int mode = (int)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_chmod(path=0x%p, mode=0%o)\n", path, mode);
            
            __try
            {
                ProbeForRead(path, 1, 1);
                
                ULONG PathLen = 0;
                while (PathLen < 4096)
                {
                    if (((PUCHAR)path)[PathLen] == '\0')
                        break;
                    PathLen++;
                }
                
                if (PathLen >= 4096 || PathLen == 0)
                {
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR PathBuffer = ExAllocatePoolWithTag(NonPagedPool, PathLen + 1, 'PabT');
                if (PathBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(PathBuffer, path, PathLen);
                PathBuffer[PathLen] = '\0';
                
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                UNICODE_STRING UnicodePath;
                ANSI_STRING AnsiPath;
                RtlInitAnsiString(&AnsiPath, PathBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodePath, &AnsiPath, TRUE);
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                PTMFS_DENTRY TargetDentry;
                Status = TmfsLookupPath(Superblock->Root, &UnicodePath, &TargetDentry);
                
                RtlFreeUnicodeString(&UnicodePath);
                ExFreePoolWithTag(PathBuffer, 'PabT');
                
                if (!NT_SUCCESS(Status))
                {
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                Status = TmfsSetMode(TargetDentry->Inode, (ULONG)mode);
                TmfsDereferenceDentry(TargetDentry);
                
                Frame->Rax = NT_SUCCESS(Status) ? 0 : (ULONG_PTR)-5;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;
            }
            break;
        }
        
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
        
        case 92:  /* sys_chown */
        {
            PVOID path = (PVOID)Frame->Rdi;
            ULONG uid = (ULONG)Frame->Rsi;
            ULONG gid = (ULONG)Frame->Rdx;
            
            DPRINT1("TMABI LINUX: sys_chown(path=0x%p, uid=%lu, gid=%lu)\n", path, uid, gid);
            
            __try
            {
                ProbeForRead(path, 1, 1);
                
                ULONG PathLen = 0;
                while (PathLen < 4096)
                {
                    if (((PUCHAR)path)[PathLen] == '\0')
                        break;
                    PathLen++;
                }
                
                if (PathLen >= 4096 || PathLen == 0)
                {
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR PathBuffer = ExAllocatePoolWithTag(NonPagedPool, PathLen + 1, 'PabT');
                if (PathBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(PathBuffer, path, PathLen);
                PathBuffer[PathLen] = '\0';
                
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                UNICODE_STRING UnicodePath;
                ANSI_STRING AnsiPath;
                RtlInitAnsiString(&AnsiPath, PathBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodePath, &AnsiPath, TRUE);
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                PTMFS_DENTRY TargetDentry;
                Status = TmfsLookupPath(Superblock->Root, &UnicodePath, &TargetDentry);
                
                RtlFreeUnicodeString(&UnicodePath);
                ExFreePoolWithTag(PathBuffer, 'PabT');
                
                if (!NT_SUCCESS(Status))
                {
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                Status = TmfsSetOwner(TargetDentry->Inode, uid, gid);
                TmfsDereferenceDentry(TargetDentry);
                
                Frame->Rax = NT_SUCCESS(Status) ? 0 : (ULONG_PTR)-5;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;
            }
            break;
        }
        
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
                NTSTATUS status = TmfsSetOwner(file->Inode, uid, gid);
                if (NT_SUCCESS(status))
                {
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
        
        case 137:  /* sys_statfs */
        {
            PUNICODE_STRING path = (PUNICODE_STRING)Frame->Rdi;
            PVOID buf = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_statfs(path=0x%p, buf=0x%p)\n", path, buf);
            
            /* Return minimal statfs structure */
            __try
            {
                ProbeForWrite(buf, 120, 8);
                RtlZeroMemory(buf, 120);
                /* Set some reasonable values */
                ((PULONG)buf)[0] = 0x01021994;  /* f_type = TMPFS_MAGIC */
                ((PULONG)buf)[1] = 4096;        /* f_bsize */
                ((PULONG)buf)[2] = 1024 * 1024; /* f_blocks */
                ((PULONG)buf)[3] = 512 * 1024;  /* f_bfree */
                ((PULONG)buf)[4] = 512 * 1024;  /* f_bavail */
                ((PULONG)buf)[5] = 10000;       /* f_files */
                ((PULONG)buf)[6] = 5000;        /* f_ffree */
                Frame->Rax = 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 138:  /* sys_fstatfs */
        {
            int fd = (int)Frame->Rdi;
            PVOID buf = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_fstatfs(fd=%d, buf=0x%p)\n", fd, buf);
            
            PTMFS_FILE file = TmfsGetFileFromFd((ULONG)fd);
            if (file == NULL)
            {
                Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
                break;
            }
            
            /* Return minimal statfs structure */
            __try
            {
                ProbeForWrite(buf, 120, 8);
                RtlZeroMemory(buf, 120);
                /* Set some reasonable values */
                ((PULONG)buf)[0] = 0x01021994;  /* f_type = TMPFS_MAGIC */
                ((PULONG)buf)[1] = 4096;        /* f_bsize */
                ((PULONG)buf)[2] = 1024 * 1024; /* f_blocks */
                ((PULONG)buf)[3] = 512 * 1024;  /* f_bfree */
                ((PULONG)buf)[4] = 512 * 1024;  /* f_bavail */
                ((PULONG)buf)[5] = 10000;       /* f_files */
                ((PULONG)buf)[6] = 5000;        /* f_ffree */
                Frame->Rax = 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 79:  /* sys_getcwd */
        {
            PVOID buf = (PVOID)Frame->Rdi;
            SIZE_T size = (SIZE_T)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_getcwd(buf=0x%p, size=%llu)\n", buf, size);
            
            __try
            {
                ProbeForWrite(buf, size, 1);
                
                PEPROCESS Process = PsGetCurrentProcess();
                PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
                
                if (LinuxData == NULL || LinuxData->CurrentWorkingDirectory == NULL)
                {
                    /* No working directory set, return "/" */
                    if (size < 2)
                    {
                        Frame->Rax = (ULONG_PTR)-34;  /* -ERANGE */
                        break;
                    }
                    RtlCopyMemory(buf, "/", 2);
                    Frame->Rax = (ULONG_PTR)buf;
                    break;
                }
                
                /* Build path by traversing up the dentry tree */
                CHAR PathBuffer[4096];
                ULONG PathLen = 0;
                PTMFS_DENTRY Current = LinuxData->CurrentWorkingDirectory;
                
                /* Start from the end of buffer and work backwards */
                ULONG BufferPos = sizeof(PathBuffer) - 1;
                PathBuffer[BufferPos] = '\0';
                
                while (Current != NULL && Current->Parent != NULL)
                {
                    /* Add directory name */
                    if (Current->Name != NULL && Current->NameLength > 0)
                    {
                        /* Check if we have space */
                        if (BufferPos < Current->NameLength + 1)
                        {
                            Frame->Rax = (ULONG_PTR)-34;  /* -ERANGE */
                            break;
                        }
                        
                        /* Copy name backwards */
                        BufferPos -= Current->NameLength;
                        RtlCopyMemory(&PathBuffer[BufferPos], Current->Name, Current->NameLength);
                        
                        /* Add slash */
                        BufferPos--;
                        PathBuffer[BufferPos] = '/';
                    }
                    
                    Current = Current->Parent;
                }
                
                /* If we didn't add anything, we're at root */
                if (BufferPos == sizeof(PathBuffer) - 1)
                {
                    BufferPos--;
                    PathBuffer[BufferPos] = '/';
                }
                
                /* Calculate final path length */
                PathLen = sizeof(PathBuffer) - 1 - BufferPos;
                
                /* Check if it fits in user buffer */
                if (PathLen + 1 > size)
                {
                    Frame->Rax = (ULONG_PTR)-34;  /* -ERANGE */
                    break;
                }
                
                /* Copy to user buffer */
                RtlCopyMemory(buf, &PathBuffer[BufferPos], PathLen + 1);
                Frame->Rax = (ULONG_PTR)buf;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 80:  /* sys_chdir */
        {
            PVOID path = (PVOID)Frame->Rdi;
            
            DPRINT1("TMABI LINUX: sys_chdir(path=0x%p)\n", path);
            
            __try
            {
                ProbeForRead(path, 1, 1);
                
                ULONG PathLen = 0;
                while (PathLen < 4096)
                {
                    if (((PUCHAR)path)[PathLen] == '\0')
                        break;
                    PathLen++;
                }
                
                if (PathLen >= 4096 || PathLen == 0)
                {
                    Frame->Rax = (ULONG_PTR)-36;  /* -ENAMETOOLONG */
                    break;
                }
                
                PCHAR PathBuffer = ExAllocatePoolWithTag(NonPagedPool, PathLen + 1, 'PabT');
                if (PathBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                    break;
                }
                
                RtlCopyMemory(PathBuffer, path, PathLen);
                PathBuffer[PathLen] = '\0';
                
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;  /* -ENOENT */
                    break;
                }
                
                UNICODE_STRING UnicodePath;
                ANSI_STRING AnsiPath;
                RtlInitAnsiString(&AnsiPath, PathBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodePath, &AnsiPath, TRUE);
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                PTMFS_DENTRY TargetDentry;
                Status = TmfsLookupPath(Superblock->Root, &UnicodePath, &TargetDentry);
                
                RtlFreeUnicodeString(&UnicodePath);
                ExFreePoolWithTag(PathBuffer, 'PabT');
                
                if (!NT_SUCCESS(Status))
                {
                    Frame->Rax = (ULONG_PTR)-2;  /* -ENOENT */
                    break;
                }
                
                if (TargetDentry->Inode->FileType != TMFS_FILE_DIRECTORY)
                {
                    TmfsDereferenceDentry(TargetDentry);
                    Frame->Rax = (ULONG_PTR)-20;  /* -ENOTDIR */
                    break;
                }
                
                /* Update current working directory */
                PEPROCESS Process = PsGetCurrentProcess();
                PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
                
                if (LinuxData != NULL)
                {
                    /* Release old working directory */
                    if (LinuxData->CurrentWorkingDirectory != NULL)
                    {
                        TmfsDereferenceDentry(LinuxData->CurrentWorkingDirectory);
                    }
                    
                    /* Set new working directory */
                    LinuxData->CurrentWorkingDirectory = TargetDentry;
                    Frame->Rax = 0;  /* Success */
                }
                else
                {
                    TmfsDereferenceDentry(TargetDentry);
                    Frame->Rax = (ULONG_PTR)-5;  /* -EIO */
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 89:  /* sys_readlink */
        {
            PVOID path = (PVOID)Frame->Rdi;
            PVOID buf = (PVOID)Frame->Rsi;
            SIZE_T bufsiz = (SIZE_T)Frame->Rdx;
            
            DPRINT1("TMABI LINUX: sys_readlink(path=0x%p, buf=0x%p, bufsiz=%llu)\n", path, buf, bufsiz);
            
            __try
            {
                ProbeForRead(path, 1, 1);
                ProbeForWrite(buf, bufsiz, 1);
                
                ULONG PathLen = 0;
                while (PathLen < 4096)
                {
                    if (((PUCHAR)path)[PathLen] == '\0')
                        break;
                    PathLen++;
                }
                
                if (PathLen >= 4096 || PathLen == 0)
                {
                    Frame->Rax = (ULONG_PTR)-36;
                    break;
                }
                
                PCHAR PathBuffer = ExAllocatePoolWithTag(NonPagedPool, PathLen + 1, 'PabT');
                if (PathBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                RtlCopyMemory(PathBuffer, path, PathLen);
                PathBuffer[PathLen] = '\0';
                
                PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
                if (Superblock == NULL || Superblock->Root == NULL)
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                UNICODE_STRING UnicodePath;
                ANSI_STRING AnsiPath;
                RtlInitAnsiString(&AnsiPath, PathBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodePath, &AnsiPath, TRUE);
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(PathBuffer, 'PabT');
                    Frame->Rax = (ULONG_PTR)-12;
                    break;
                }
                
                PTMFS_DENTRY TargetDentry;
                Status = TmfsLookupPath(Superblock->Root, &UnicodePath, &TargetDentry);
                
                RtlFreeUnicodeString(&UnicodePath);
                ExFreePoolWithTag(PathBuffer, 'PabT');
                
                if (!NT_SUCCESS(Status))
                {
                    Frame->Rax = (ULONG_PTR)-2;
                    break;
                }
                
                if (TargetDentry->Inode->FileType != TMFS_FILE_SYMLINK)
                {
                    TmfsDereferenceDentry(TargetDentry);
                    Frame->Rax = (ULONG_PTR)-22;  /* -EINVAL */
                    break;
                }
                
                if (TargetDentry->Inode->Data == NULL || TargetDentry->Inode->Size == 0)
                {
                    TmfsDereferenceDentry(TargetDentry);
                    Frame->Rax = (ULONG_PTR)-5;  /* -EIO */
                    break;
                }
                
                SIZE_T CopySize = (bufsiz < TargetDentry->Inode->Size) ? bufsiz : TargetDentry->Inode->Size;
                RtlCopyMemory(buf, TargetDentry->Inode->Data, CopySize);
                
                TmfsDereferenceDentry(TargetDentry);
                
                Frame->Rax = (LONG_PTR)CopySize;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;
            }
            break;
        }
        
        case 102:  /* sys_getuid */
        case 104:  /* sys_getgid */
        case 107:  /* sys_geteuid */
        case 108:  /* sys_getegid */
        {
            Frame->Rax = 0;  /* root */
            break;
        }
        
        case 110:  /* sys_getppid */
        {
            Frame->Rax = (ULONG_PTR)Process->InheritedFromUniqueProcessId;
            break;
        }
        
        case 217:  /* sys_getdents64 */
        {
            int fd = (int)Frame->Rdi;
            PVOID dirp = (PVOID)Frame->Rsi;
            ULONG count = (ULONG)Frame->Rdx;
            
            DPRINT1("TMABI LINUX: sys_getdents64(fd=%d, dirp=0x%p, count=%u)\n", fd, dirp, count);
            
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
            
            DPRINT1("TMABI LINUX: sys_exit_group(status=%d)\n", status);
            
            /* Call Linux-specific exit function */
            TmLinuxExit(status);
            
            /* Should not reach here, but if we do, return error */
            Frame->Rax = (ULONG_PTR)-3;  /* -ESRCH */
            break;
        }
        
        case 257:  /* sys_openat */
        {
            int dfd = (int)Frame->Rdi;
            PVOID filename = (PVOID)Frame->Rsi;
            int flags = (int)Frame->Rdx;
            int mode = (int)Frame->R10;
            
            DPRINT1("TMABI LINUX: sys_openat(dfd=%d, filename=0x%p, flags=%d, mode=%d)\n",
                    dfd, filename, flags, mode);
            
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
                
                DPRINT1("TMABI LINUX: Opening path '%s'\n", PathBuffer);
                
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
                Status = TmfsLookupPath(Superblock->Root, &UnicodePath, &TargetDentry);
                
                RtlFreeUnicodeString(&UnicodePath);
                ExFreePoolWithTag(PathBuffer, 'PabT');
                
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
                            
                            /* Resolve parent directory */
                            ANSI_STRING AnsiDirPath;
                            UNICODE_STRING UnicodeDirPath;
                            RtlInitAnsiString(&AnsiDirPath, DirPath);
                            Status = RtlAnsiStringToUnicodeString(&UnicodeDirPath, &AnsiDirPath, TRUE);
                            
                            if (NT_SUCCESS(Status))
                            {
                                Status = TmfsLookupPath(Superblock->Root, &UnicodeDirPath, &ParentDentry);
                                RtlFreeUnicodeString(&UnicodeDirPath);
                            }
                            
                            ExFreePoolWithTag(DirPath, 'DpaT');
                            
                            if (!NT_SUCCESS(Status))
                            {
                                ExFreePoolWithTag(PathBuffer, 'PabT');
                                Frame->Rax = (ULONG_PTR)-2;  /* -ENOENT */
                                break;
                            }
                            
                            FileName = LastSlash + 1;
                        }
                        else
                        {
                            /* File in root directory */
                            ParentDentry = Superblock->Root;
                            TmfsReferenceDentry(ParentDentry);
                            FileName = PathBuffer;
                        }
                        
                        /* Create the file */
                        PTMFS_DENTRY NewDentry;
                        Status = TmfsCreateFile(ParentDentry, FileName, (ULONG)strlen(FileName), (ULONG)mode, &NewDentry);
                        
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
                        TmfsDereferenceDentry(TargetDentry);
                        Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                        break;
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
                
                DPRINT1("TMABI LINUX: Opened '%s' as fd %u\n", PathBuffer, Fd);
                
                Frame->Rax = (LONG_PTR)Fd;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 262:  /* sys_fstatat */
        {
            int dfd = (int)Frame->Rdi;
            PUNICODE_STRING filename = (PUNICODE_STRING)Frame->Rsi;
            PVOID statbuf = (PVOID)Frame->Rdx;
            int flags = (int)Frame->R10;
            
            DPRINT1("TMABI LINUX: sys_fstatat(dfd=%d, filename=0x%p, statbuf=0x%p, flags=%d)\n",
                    dfd, filename, statbuf, flags);
            
            __try
            {
                ProbeForWrite(statbuf, 144, 8);
                RtlZeroMemory(statbuf, 144);
                Frame->Rax = 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 13:  /* sys_rt_sigaction */
        {
            int sig = (int)Frame->Rdi;
            PVOID act = (PVOID)Frame->Rsi;
            PVOID oldact = (PVOID)Frame->Rdx;
            SIZE_T sigsetsize = (SIZE_T)Frame->R10;
            
            DPRINT1("TMABI LINUX: sys_rt_sigaction(sig=%d, act=0x%p, oldact=0x%p)\n", 
                    sig, act, oldact);
            
            /* Stub: return success for now */
            if (oldact != NULL)
            {
                __try
                {
                    ProbeForWrite(oldact, sigsetsize, 1);
                    RtlZeroMemory(oldact, sigsetsize);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
                    break;
                }
            }
            Frame->Rax = 0;
            break;
        }
        
        case 14:  /* sys_rt_sigprocmask */
        {
            int how = (int)Frame->Rdi;
            PVOID set = (PVOID)Frame->Rsi;
            PVOID oldset = (PVOID)Frame->Rdx;
            SIZE_T sigsetsize = (SIZE_T)Frame->R10;
            
            DPRINT1("TMABI LINUX: sys_rt_sigprocmask(how=%d, set=0x%p, oldset=0x%p)\n", 
                    how, set, oldset);
            
            /* Stub: return success */
            if (oldset != NULL)
            {
                __try
                {
                    ProbeForWrite(oldset, sigsetsize, 1);
                    RtlZeroMemory(oldset, sigsetsize);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
                    break;
                }
            }
            Frame->Rax = 0;
            break;
        }
        
        case 15:  /* sys_rt_sigreturn */
        {
            DPRINT1("TMABI LINUX: sys_rt_sigreturn()\n");
            /* Stub: should restore signal context */
            Frame->Rax = 0;
            break;
        }
        
        case 22:  /* sys_pipe */
        case 293: /* sys_pipe2 */
        {
            PVOID pipefd = (PVOID)Frame->Rdi;
            int flags = (SyscallNum == 293) ? (int)Frame->Rsi : 0;
            
            DPRINT1("TMABI LINUX: sys_pipe%s(pipefd=0x%p, flags=%d)\n", 
                    SyscallNum == 293 ? "2" : "", pipefd, flags);
            
            PTMFS_FILE ReadFile = NULL;
            PTMFS_FILE WriteFile = NULL;
            
            __try
            {
                ProbeForWrite(pipefd, 2 * sizeof(int), sizeof(int));
                
                NTSTATUS status = TmfsCreatePipe(&ReadFile, &WriteFile, flags);
                
                if (NT_SUCCESS(status))
                {
                    ULONG readFd, writeFd;
                    
                    status = TmfsAllocateFd(ReadFile, 0, &readFd);
                    if (NT_SUCCESS(status))
                    {
                        status = TmfsAllocateFd(WriteFile, 1, &writeFd);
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
            
            DPRINT1("TMABI LINUX: sys_dup%s(oldfd=%d, newfd=%d, flags=%d)\n", 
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
                NTSTATUS status = TmfsAllocateFd(oldFile, oldFile->Flags, &allocatedFd);
                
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
                if (newfd < 0 || newfd >= 1024)
                {
                    InterlockedDecrement(&oldFile->RefCount);
                    Frame->Rax = (ULONG_PTR)-9;  /* -EBADF */
                    break;
                }
                
                /* If oldfd == newfd, just return newfd (no-op in Linux) */
                if (oldfd == newfd)
                {
                    InterlockedDecrement(&oldFile->RefCount);
                    Frame->Rax = (LONG_PTR)newfd;
                    break;
                }
                
                /* If newfd is already open, close it first */
                PTMFS_FILE existingFile = TmfsGetFileFromFd((ULONG)newfd);
                if (existingFile != NULL)
                {
                    /* Handle pipe close if needed */
                    if (existingFile->IsPipeReadEnd || existingFile->IsPipeWriteEnd)
                    {
                        TmfsClosePipeEnd(existingFile);
                    }
                    TmfsFreeFd((ULONG)newfd);
                }
                
                /* Allocate the specific file descriptor */
                ULONG allocatedFd;
                NTSTATUS status = TmfsAllocateFdAt(oldFile, oldFile->Flags, (ULONG)newfd, &allocatedFd);
                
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
            ULONG flags = (ULONG)Frame->Rdi;
            PVOID child_stack = (PVOID)Frame->Rsi;
            PVOID parent_tid = (PVOID)Frame->Rdx;
            PVOID child_tid = (PVOID)Frame->R10;
            PVOID tls = (PVOID)Frame->R8;
            
            DPRINT1("TMABI LINUX: sys_clone(flags=0x%lx, stack=0x%p)\n", flags, child_stack);
            
            HANDLE ChildHandle;
            CLIENT_ID ChildClientId;
            NTSTATUS Status = TmLinuxClone(flags, child_stack, parent_tid, child_tid, tls, &ChildHandle, &ChildClientId);
            
            if (NT_SUCCESS(Status))
            {
                /* Close the handle, we just need the PID */
                ZwClose(ChildHandle);
                /* Return child PID to parent */
                Frame->Rax = (ULONG_PTR)ChildClientId.UniqueProcess;
            }
            else
            {
                Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
            }
            break;
        }
        
        case 57:  /* sys_fork */
        {
            DPRINT1("TMABI LINUX: sys_fork()\n");
            
            HANDLE ChildHandle;
            CLIENT_ID ChildClientId;
            NTSTATUS Status = TmLinuxFork(&ChildHandle, &ChildClientId);
            
            if (NT_SUCCESS(Status))
            {
                /* Close the handle, we just need the PID */
                ZwClose(ChildHandle);
                /* Return child PID to parent */
                Frame->Rax = (ULONG_PTR)ChildClientId.UniqueProcess;
            }
            else
            {
                Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
            }
            break;
        }
        
        case 58:  /* sys_vfork */
        {
            DPRINT1("TMABI LINUX: sys_vfork()\n");
            
            HANDLE ChildHandle;
            CLIENT_ID ChildClientId;
            NTSTATUS Status = TmLinuxVfork(&ChildHandle, &ChildClientId);
            
            if (NT_SUCCESS(Status))
            {
                /* Close the handle, we just need the PID */
                ZwClose(ChildHandle);
                /* Return child PID to parent */
                Frame->Rax = (ULONG_PTR)ChildClientId.UniqueProcess;
            }
            else
            {
                Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
            }
            break;
        }
        
        case 59:  /* sys_execve */
        {
            PVOID filename = (PVOID)Frame->Rdi;
            PVOID argv = (PVOID)Frame->Rsi;
            PVOID envp = (PVOID)Frame->Rdx;
            
            DPRINT1("TMABI LINUX: sys_execve(filename=0x%p, argv=0x%p, envp=0x%p)\n", 
                    filename, argv, envp);
            
            __try
            {
                /* Read filename from user space */
                ProbeForRead(filename, 1, 1);
                
                ULONG FilenameLen = 0;
                while (FilenameLen < 4096)
                {
                    if (((PUCHAR)filename)[FilenameLen] == '\0')
                        break;
                    FilenameLen++;
                }
                
                if (FilenameLen >= 4096 || FilenameLen == 0)
                {
                    Frame->Rax = (ULONG_PTR)-36;  /* -ENAMETOOLONG */
                    break;
                }
                
                PCHAR FilenameBuffer = ExAllocatePoolWithTag(NonPagedPool, FilenameLen + 1, 'fLmT');
                if (FilenameBuffer == NULL)
                {
                    Frame->Rax = (ULONG_PTR)-12;  /* -ENOMEM */
                    break;
                }
                
                RtlCopyMemory(FilenameBuffer, filename, FilenameLen);
                FilenameBuffer[FilenameLen] = '\0';
                
                UNICODE_STRING UnicodeFilename;
                ANSI_STRING AnsiFilename;
                RtlInitAnsiString(&AnsiFilename, FilenameBuffer);
                
                NTSTATUS Status = RtlAnsiStringToUnicodeString(&UnicodeFilename, &AnsiFilename, TRUE);
                
                if (NT_SUCCESS(Status))
                {
                    Status = TmLinuxExecve(&UnicodeFilename, argv, envp);
                    RtlFreeUnicodeString(&UnicodeFilename);
                }
                
                ExFreePoolWithTag(FilenameBuffer, 'fLmT');
                
                if (NT_SUCCESS(Status))
                {
                    /* execve doesn't return on success - thread continues at new entry point */
                    Frame->Rax = 0;
                }
                else
                {
                    /* Return error code */
                    Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT for now */
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 61:  /* sys_wait4 */
        {
            LONG pid = (LONG)Frame->Rdi;
            PLONG status = (PLONG)Frame->Rsi;
            ULONG options = (ULONG)Frame->Rdx;
            PVOID rusage = (PVOID)Frame->R10;
            
            DPRINT1("TMABI LINUX: sys_wait4(pid=%ld, options=0x%lx)\n", pid, options);
            
            LONG ChildPid = 0;
            LONG ExitStatus = 0;
            
            __try
            {
                if (status != NULL)
                {
                    ProbeForWrite(status, sizeof(LONG), sizeof(LONG));
                }
                
                NTSTATUS WaitStatus = TmLinuxWait4(pid, &ExitStatus, options, rusage, &ChildPid);
                
                if (NT_SUCCESS(WaitStatus))
                {
                    if (status != NULL && ExitStatus != 0)
                    {
                        *status = ExitStatus;
                    }
                    Frame->Rax = (ULONG_PTR)ChildPid;
                }
                else
                {
                    Frame->Rax = (ULONG_PTR)-10;  /* -ECHILD */
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 62:  /* sys_kill */
        {
            LONG pid = (LONG)Frame->Rdi;
            int sig = (int)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_kill(pid=%ld, sig=%d)\n", pid, sig);
            
            /* Stub: return success */
            Frame->Rax = 0;
            break;
        }
        
        case 35:  /* sys_nanosleep */
        {
            PVOID req = (PVOID)Frame->Rdi;
            PVOID rem = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_nanosleep(req=0x%p, rem=0x%p)\n", req, rem);
            
            /* Stub: return immediately */
            Frame->Rax = 0;
            break;
        }
        
        case 157:  /* sys_prctl */
        {
            int option = (int)Frame->Rdi;
            ULONG arg2 = (ULONG)Frame->Rsi;
            ULONG arg3 = (ULONG)Frame->Rdx;
            ULONG arg4 = (ULONG)Frame->R10;
            ULONG arg5 = (ULONG)Frame->R8;
            
            DPRINT1("TMABI LINUX: sys_prctl(option=%d)\n", option);
            
            /* Stub: return success */
            Frame->Rax = 0;
            break;
        }
        
        case 158:  /* sys_arch_prctl */
        {
            int code = (int)Frame->Rdi;
            PVOID addr = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_arch_prctl(code=%d, addr=0x%p)\n", code, addr);
            
            /* Handle ARCH_SET_FS (0x1002) and ARCH_GET_FS (0x1003) */
            /* These are used by glibc for TLS (Thread Local Storage) */
            
            if (LinuxData == NULL)
            {
                Frame->Rax = (ULONG_PTR)-22;  /* -EINVAL */
                break;
            }
            
            switch (code)
            {
                case 0x1002:  /* ARCH_SET_FS */
                    /* Set FS base address for TLS */
                    __try
                    {
                        ProbeForWrite(addr, sizeof(PVOID), 1);
                        LinuxData->FsBase = *(PVOID*)addr;
                        DPRINT1("TMABI LINUX: ARCH_SET_FS: FS base set to 0x%p\n", LinuxData->FsBase);
                        Frame->Rax = 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        DPRINT1("TMABI LINUX: ARCH_SET_FS: Invalid address\n");
                        Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
                    }
                    break;
                    
                case 0x1003:  /* ARCH_GET_FS */
                    /* Get FS base address */
                    __try
                    {
                        ProbeForWrite(addr, sizeof(PVOID), 1);
                        *(PVOID*)addr = LinuxData->FsBase;
                        DPRINT1("TMABI LINUX: ARCH_GET_FS: FS base is 0x%p\n", LinuxData->FsBase);
                        Frame->Rax = 0;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        DPRINT1("TMABI LINUX: ARCH_GET_FS: Invalid address\n");
                        Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
                    }
                    break;
                    
                case 0x1001:  /* ARCH_SET_GS */
                case 0x1004:  /* ARCH_GET_GS */
                    /* GS register support - less commonly used */
                    /* For now, return success but don't actually implement */
                    DPRINT1("TMABI LINUX: ARCH_SET_GS/ARCH_GET_GS not fully implemented\n");
                    Frame->Rax = 0;
                    break;
                    
                default:
                    DPRINT1("TMABI LINUX: Unknown arch_prctl code: 0x%x\n", code);
                    Frame->Rax = (ULONG_PTR)-22;  /* -EINVAL */
                    break;
            }
            break;
        }
        
        case 186:  /* sys_gettid */
        {
            Frame->Rax = (ULONG_PTR)PsGetCurrentThreadId();
            break;
        }
        
        case 218:  /* sys_set_tid_address */
        {
            PVOID tidptr = (PVOID)Frame->Rdi;
            
            DPRINT1("TMABI LINUX: sys_set_tid_address(tidptr=0x%p)\n", tidptr);
            
            /* Return current TID */
            Frame->Rax = (ULONG_PTR)PsGetCurrentThreadId();
            break;
        }
        
        case 228:  /* sys_clock_gettime */
        {
            int clockid = (int)Frame->Rdi;
            PVOID tp = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_clock_gettime(clockid=%d, tp=0x%p)\n", clockid, tp);
            
            __try
            {
                ProbeForWrite(tp, 16, 8);
                
                /* Get current time */
                LARGE_INTEGER CurrentTime;
                KeQuerySystemTime(&CurrentTime);
                
                /* Convert to timespec (seconds + nanoseconds) */
                PLARGE_INTEGER timespec = (PLARGE_INTEGER)tp;
                timespec->QuadPart = CurrentTime.QuadPart / 10000000ULL;  /* seconds */
                ((PULONG)tp)[2] = (ULONG)((CurrentTime.QuadPart % 10000000ULL) * 100);  /* nanoseconds */
                
                Frame->Rax = 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
            }
            break;
        }
        
        case 230:  /* sys_clock_getres */
        {
            int clockid = (int)Frame->Rdi;
            PVOID res = (PVOID)Frame->Rsi;
            
            DPRINT1("TMABI LINUX: sys_clock_getres(clockid=%d, res=0x%p)\n", clockid, res);
            
            if (res != NULL)
            {
                __try
                {
                    ProbeForWrite(res, 16, 8);
                    /* Return 1 nanosecond resolution */
                    RtlZeroMemory(res, 16);
                    ((PULONG)res)[0] = 0;  /* seconds */
                    ((PULONG)res)[2] = 1;  /* nanoseconds */
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    Frame->Rax = (ULONG_PTR)-14;  /* -EFAULT */
                    break;
                }
            }
            Frame->Rax = 0;
            break;
        }
        
        case 25:  /* sys_fcntl64 */
        case 72:  /* sys_fcntl */
        {
            int fd = (int)Frame->Rdi;
            int cmd = (int)Frame->Rsi;
            PVOID arg = (PVOID)Frame->Rdx;
            
            DPRINT1("TMABI LINUX: sys_fcntl(fd=%d, cmd=%d, arg=0x%p)\n", fd, cmd, arg);
            
            /* Stub: return success */
            Frame->Rax = 0;
            break;
        }
        
        case 7:  /* sys_poll */
        case 270: /* sys_ppoll */
        {
            DPRINT1("TMABI LINUX: sys_poll/ppoll()\n");
            /* Stub: return 0 (no events) */
            Frame->Rax = 0;
            break;
        }
        
        case 232:  /* sys_epoll_create */
        case 291: /* sys_epoll_create1 */
        {
            DPRINT1("TMABI LINUX: sys_epoll_create()\n");
            /* Stub: return error */
            Frame->Rax = (ULONG_PTR)-38;  /* -ENOSYS */
            break;
        }
        
        default:
        {
            DPRINT1("TMABI LINUX: Unknown syscall %lu\n", SyscallNum);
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
    NULL,  /* DeliverException - not implemented yet */
    TmAbiLinuxBuildNamespace,
    TM_ABI_FLAG_LINUX_LAYOUT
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
