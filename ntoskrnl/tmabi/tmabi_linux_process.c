/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_process.c
 * PURPOSE:         TimeOS Linux ABI personality - Process Management
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "../tmfs/tmfs.h"
#define NDEBUG
#include <debug.h>

/*
 * Linux clone flags
 */
#define CLONE_VM             0x00000100
#define CLONE_FS             0x00000200
#define CLONE_FILES          0x00000400
#define CLONE_SIGHAND        0x00000800
#define CLONE_PTRACE         0x00002000
#define CLONE_VFORK          0x00004000
#define CLONE_PARENT         0x00008000
#define CLONE_THREAD         0x00010000
#define CLONE_NEWNS          0x00020000
#define CLONE_SYSVSEM        0x00040000
#define CLONE_SETTLS         0x00080000
#define CLONE_PARENT_SETTID  0x00100000
#define CLONE_CHILD_CLEARTID 0x00200000
#define CLONE_DETACHED       0x00400000
#define CLONE_CHILD_SETTID   0x01000000

/*
 * Process state tracking for wait4()
 */
typedef struct _TM_LINUX_CHILD_ENTRY {
    LIST_ENTRY ListEntry;
    HANDLE ProcessHandle;
    ULONG ProcessId;
    LONG ExitStatus;
    BOOLEAN Terminated;
} TM_LINUX_CHILD_ENTRY, *PTM_LINUX_CHILD_ENTRY;

/*
 * TmLinuxFork
 * 
 * Implement fork() syscall for Linux personality.
 * Creates a new process that is a copy of the current process.
 */
NTSTATUS
NTAPI
TmLinuxFork(
    _Out_ PHANDLE ChildProcessHandle,
    _Out_ PCLIENT_ID ChildClientId)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    HANDLE NewProcessHandle = NULL;
    OBJECT_ATTRIBUTES ObjAttr;
    NTSTATUS Status;
    
    DPRINT1("TMABI LINUX: fork() called from PID %lu\n", 
            (ULONG)(ULONG_PTR)PsGetCurrentProcessId());
    
    /* Initialize object attributes */
    InitializeObjectAttributes(&ObjAttr, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    
    /* Create child process using NT API */
    Status = NtCreateProcess(
        &NewProcessHandle,
        PROCESS_ALL_ACCESS,
        &ObjAttr,
        NtCurrentProcess(),  /* Parent */
        TRUE,                /* Inherit handles */
        NULL,                /* Section handle */
        NULL,                /* Debug port */
        NULL                 /* Exception port */
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: fork() failed: 0x%lx\n", Status);
        return Status;
    }
    
    /* Get child process object */
    PEPROCESS ChildProcess;
    Status = ObReferenceObjectByHandle(
        NewProcessHandle,
        PROCESS_ALL_ACCESS,
        *PsProcessType,
        KernelMode,
        &ChildProcess,
        NULL
    );
    
    if (!NT_SUCCESS(Status))
    {
        NtClose(NewProcessHandle);
        return Status;
    }
    
    /* Copy Linux personality data */
    PTM_LINUX_PROCESS_DATA ParentData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    if (ParentData != NULL)
    {
        PTM_LINUX_PROCESS_DATA ChildData = ExAllocatePoolWithTag(
            NonPagedPool,
            sizeof(TM_LINUX_PROCESS_DATA),
            'nLmT'
        );
        
        if (ChildData != NULL)
        {
            RtlCopyMemory(ChildData, ParentData, sizeof(TM_LINUX_PROCESS_DATA));
            ChildProcess->AbiProcessData = ChildData;
            
            /* Copy file descriptor table */
            TmfsCopyFdTable(ChildProcess);
            
            /* Initialize child process list */
            ChildData->ChildProcesses = ExAllocatePoolWithTag(
                NonPagedPool,
                sizeof(LIST_ENTRY),
                'cLmT'
            );
            if (ChildData->ChildProcesses != NULL)
            {
                InitializeListHead((PLIST_ENTRY)ChildData->ChildProcesses);
            }
        }
    }
    
    /* Create initial thread for child process */
    HANDLE ThreadHandle;
    PETHREAD Thread;
    
    /* Get parent thread context to copy */
    PETHREAD CurrentThread = PsGetCurrentThread();
    PKTRAP_FRAME ParentFrame = KeGetTrapFrame(CurrentThread);
    
    /* Create child thread */
    Status = PsCreateSystemThread(
        &ThreadHandle,
        THREAD_ALL_ACCESS,
        NULL,
        NewProcessHandle,
        NULL,
        (PKSTART_ROUTINE)ParentFrame->Rip,  /* Start at same instruction */
        NULL
    );
    
    if (NT_SUCCESS(Status))
    {
        Status = ObReferenceObjectByHandle(
            ThreadHandle,
            THREAD_ALL_ACCESS,
            *PsThreadType,
            KernelMode,
            &Thread,
            NULL
        );
        
        if (NT_SUCCESS(Status))
        {
            /* Set up child thread context */
            PKTRAP_FRAME ChildFrame = KeGetTrapFrame(Thread);
            RtlCopyMemory(ChildFrame, ParentFrame, sizeof(KTRAP_FRAME));
            
            /* Child returns 0 from fork */
            ChildFrame->Rax = 0;
            
            ObDereferenceObject(Thread);
        }
        
        NtClose(ThreadHandle);
    }
    
    /* Return child process info */
    *ChildProcessHandle = NewProcessHandle;
    ChildClientId->UniqueProcess = ChildProcess->UniqueProcessId;
    ChildClientId->UniqueThread = NULL;
    
    ObDereferenceObject(ChildProcess);
    
    DPRINT1("TMABI LINUX: fork() succeeded, child PID=%lu\n", 
            (ULONG)(ULONG_PTR)ChildClientId->UniqueProcess);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxVfork
 * 
 * Implement vfork() syscall for Linux personality.
 * Similar to fork() but parent is suspended until child calls execve() or exit().
 */
NTSTATUS
NTAPI
TmLinuxVfork(
    _Out_ PHANDLE ChildProcessHandle,
    _Out_ PCLIENT_ID ChildClientId)
{
    /* For now, implement as fork() */
    /* TODO: Implement proper vfork() semantics with parent suspension */
    return TmLinuxFork(ChildProcessHandle, ChildClientId);
}

/*
 * TmLinuxClone
 * 
 * Implement clone() syscall for Linux personality.
 * Creates a new process or thread based on clone flags.
 */
NTSTATUS
NTAPI
TmLinuxClone(
    _In_ ULONG CloneFlags,
    _In_ PVOID ChildStack,
    _In_ PVOID ParentTid,
    _In_ PVOID ChildTid,
    _In_ PVOID Tls,
    _Out_ PHANDLE ChildHandle,
    _Out_ PCLIENT_ID ChildClientId)
{
    DPRINT1("TMABI LINUX: clone() called with flags=0x%lx\n", CloneFlags);
    
    /* Check if this is a thread creation */
    if (CloneFlags & CLONE_THREAD)
    {
        /* Thread creation - create new thread in same process */
        PEPROCESS CurrentProcess = PsGetCurrentProcess();
        HANDLE ThreadHandle;
        
        NTSTATUS Status = PsCreateSystemThread(
            &ThreadHandle,
            THREAD_ALL_ACCESS,
            NULL,
            NULL,
            NULL,
            (PKSTART_ROUTINE)ChildStack,  /* Start at child stack pointer */
            NULL
        );
        
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
        
        PETHREAD Thread;
        Status = ObReferenceObjectByHandle(
            ThreadHandle,
            THREAD_ALL_ACCESS,
            *PsThreadType,
            KernelMode,
            &Thread,
            NULL
        );
        
        if (NT_SUCCESS(Status))
        {
            /* Set up thread-local storage if requested */
            if (CloneFlags & CLONE_SETTLS)
            {
                /* TODO: Set FS/GS base for TLS */
            }
            
            /* Set parent TID if requested */
            if (CloneFlags & CLONE_PARENT_SETTID)
            {
                __try
                {
                    *(PULONG)ParentTid = (ULONG)(ULONG_PTR)Thread->Cid.UniqueThread;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    /* Ignore access errors */
                }
            }
            
            /* Set child TID if requested */
            if (CloneFlags & CLONE_CHILD_SETTID)
            {
                __try
                {
                    *(PULONG)ChildTid = (ULONG)(ULONG_PTR)Thread->Cid.UniqueThread;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    /* Ignore access errors */
                }
            }
            
            ObDereferenceObject(Thread);
        }
        
        *ChildHandle = ThreadHandle;
        ChildClientId->UniqueProcess = PsGetCurrentProcessId();
        ChildClientId->UniqueThread = Thread->Cid.UniqueThread;
        
        return STATUS_SUCCESS;
    }
    else
    {
        /* Process creation */
        NTSTATUS Status = TmLinuxFork(ChildHandle, ChildClientId);
        
        if (NT_SUCCESS(Status))
        {
            /* Handle CLONE_SETTLS */
            if (CloneFlags & CLONE_SETTLS)
            {
                /* TODO: Set TLS for child thread */
            }
            
            /* Handle CLONE_PARENT_SETTID */
            if (CloneFlags & CLONE_PARENT_SETTID)
            {
                __try
                {
                    *(PULONG)ParentTid = (ULONG)(ULONG_PTR)ChildClientId->UniqueThread;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    /* Ignore */
                }
            }
            
            /* Handle CLONE_CHILD_SETTID */
            if (CloneFlags & CLONE_CHILD_SETTID)
            {
                __try
                {
                    *(PULONG)ChildTid = (ULONG)(ULONG_PTR)ChildClientId->UniqueThread;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    /* Ignore */
                }
            }
        }
        
        return Status;
    }
}

/*
 * TmLinuxExecve
 * 
 * Implement execve() syscall for Linux personality.
 * Replaces the current process image with a new one.
 */
NTSTATUS
NTAPI
TmLinuxExecve(
    _In_ PUNICODE_STRING Filename,
    _In_ PVOID Argv,
    _In_ PVOID Envp)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    NTSTATUS Status;
    
    DPRINT1("TMABI LINUX: execve() called for '%wZ'\n", Filename);
    
    if (LinuxData == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Resolve filename to TMFS path */
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    if (Superblock == NULL || Superblock->Root == NULL)
    {
        return STATUS_OBJECT_PATH_NOT_FOUND;
    }
    
    PTMFS_DENTRY ExecDentry;
    Status = TmfsLookupPath(Superblock->Root, Filename, &ExecDentry);
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: execve() failed to find file: 0x%lx\n", Status);
        return Status;
    }
    
    /* Open the executable file */
    PTMFS_FILE ExecFile;
    Status = TmfsOpenFile(ExecDentry, 0, &ExecFile);
    
    if (!NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(ExecDentry);
        return Status;
    }
    
    /* Read ELF header */
    ULONG BytesRead;
    ULONG64 ElfHeaderBuf[64];  /* 512 bytes */
    
    Status = TmfsReadFile(ExecFile, ElfHeaderBuf, 64, &BytesRead);
    
    if (!NT_SUCCESS(Status) || BytesRead < 64)
    {
        TmfsCloseFile(ExecFile);
        TmfsDereferenceDentry(ExecDentry);
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    
    /* Verify ELF magic */
    PUCHAR ElfMagic = (PUCHAR)ElfHeaderBuf;
    if (ElfMagic[0] != 0x7f || ElfMagic[1] != 'E' || 
        ElfMagic[2] != 'L'  || ElfMagic[3] != 'F')
    {
        TmfsCloseFile(ExecFile);
        TmfsDereferenceDentry(ExecDentry);
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    
    /* Parse ELF64 header */
    typedef struct {
        unsigned char e_ident[16];
        unsigned short e_type;
        unsigned short e_machine;
        unsigned long e_version;
        unsigned long long e_entry;
        unsigned long long e_phoff;
        unsigned long long e_shoff;
        unsigned long e_flags;
        unsigned short e_ehsize;
        unsigned short e_phentsize;
        unsigned short e_phnum;
        unsigned short e_shentsize;
        unsigned short e_shnum;
        unsigned short e_shstrndx;
    } ELF64_EHDR;
    
    PELF64_EHDR ElfHeader = (PELF64_EHDR)ElfHeaderBuf;
    
    /* Clear current address space (keep kernel space) */
    HANDLE ProcessHandle;
    Status = ObOpenObjectByPointer(
        CurrentProcess,
        OBJ_KERNEL_HANDLE,
        NULL,
        PROCESS_ALL_ACCESS,
        *PsProcessType,
        KernelMode,
        &ProcessHandle
    );
    
    if (!NT_SUCCESS(Status))
    {
        TmfsCloseFile(ExecFile);
        TmfsDereferenceDentry(ExecDentry);
        return Status;
    }
    
    /* Free existing user space mappings */
    PVOID BaseAddress = NULL;
    SIZE_T RegionSize = 0;
    
    /* Allocate new memory for executable */
    BaseAddress = (PVOID)0x400000;  /* Default load address */
    RegionSize = 0x100000;  /* 1MB initial allocation */
    
    Status = ZwAllocateVirtualMemory(
        ProcessHandle,
        &BaseAddress,
        0,
        &RegionSize,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_EXECUTE_READWRITE
    );
    
    if (!NT_SUCCESS(Status))
    {
        ZwClose(ProcessHandle);
        TmfsCloseFile(ExecFile);
        TmfsDereferenceDentry(ExecDentry);
        return Status;
    }
    
    /* Read entire file into memory */
    ULONG FileSize = ExecDentry->Inode->Size;
    PVOID FileBuffer = ExAllocatePoolWithTag(NonPagedPool, FileSize, 'fLmT');
    
    if (FileBuffer == NULL)
    {
        ZwClose(ProcessHandle);
        TmfsCloseFile(ExecFile);
        TmfsDereferenceDentry(ExecDentry);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    ExecFile->Offset = 0;
    Status = TmfsReadFile(ExecFile, FileBuffer, FileSize, &BytesRead);
    
    TmfsCloseFile(ExecFile);
    
    if (!NT_SUCCESS(Status) || BytesRead != FileSize)
    {
        ExFreePoolWithTag(FileBuffer, 'fLmT');
        ZwClose(ProcessHandle);
        TmfsDereferenceDentry(ExecDentry);
        return STATUS_UNSUCCESSFUL;
    }
    
    /* Copy file content to process memory */
    RtlCopyMemory(BaseAddress, FileBuffer, FileSize);
    ExFreePoolWithTag(FileBuffer, 'fLmT');
    
    /* Allocate stack */
    PVOID StackBase = (PVOID)0x7ffffffde000ULL;  /* Typical Linux stack address */
    SIZE_T StackSize = 0x200000;  /* 2MB stack */
    
    Status = ZwAllocateVirtualMemory(
        ProcessHandle,
        &StackBase,
        0,
        &StackSize,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_READWRITE
    );
    
    ZwClose(ProcessHandle);
    
    if (!NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(ExecDentry);
        return Status;
    }
    
    /* Set up new stack with argv and envp */
    PVOID StackTop = (PVOID)((PUCHAR)StackBase + StackSize);
    
    /* TODO: Copy argv and envp to stack */
    /* For now, just set up basic stack frame */
    
    /* Update process data */
    LinuxData->ImageBase = BaseAddress;
    LinuxData->ImageSize = FileSize;
    LinuxData->EntryPoint = (PVOID)((PUCHAR)BaseAddress + ElfHeader->e_entry);
    LinuxData->StackBase = StackBase;
    LinuxData->StackSize = StackSize;
    LinuxData->StackTop = StackTop;
    
    /* Set up thread to start at new entry point */
    PETHREAD CurrentThread = PsGetCurrentThread();
    PKTRAP_FRAME Frame = KeGetTrapFrame(CurrentThread);
    
    Frame->Rip = (ULONG64)LinuxData->EntryPoint;
    Frame->Rsp = (ULONG64)StackTop;
    
    TmfsDereferenceDentry(ExecDentry);
    
    DPRINT1("TMABI LINUX: execve() succeeded, entry=0x%p, stack=0x%p\n",
            LinuxData->EntryPoint, StackTop);
    
    return STATUS_SUCCESS;
}

/*
 * TmLinuxWait4
 * 
 * Implement wait4() syscall for Linux personality.
 * Waits for a child process to change state.
 */
NTSTATUS
NTAPI
TmLinuxWait4(
    _In_ LONG Pid,
    _Out_ PLONG Status,
    _In_ ULONG Options,
    _Out_ PVOID Rusage,
    _Out_ PLONG ChildPid)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    
    DPRINT1("TMABI LINUX: wait4() called for PID=%ld, options=0x%lx\n", Pid, Options);
    
    if (LinuxData == NULL)
    {
        /* If there's no process data, still return success for WNOHANG */
        if (Options & 1)  /* WNOHANG */
        {
            if (ChildPid != NULL)
            {
                __try
                {
                    *ChildPid = 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return STATUS_ACCESS_VIOLATION;
                }
            }
            return STATUS_SUCCESS;
        }
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Handle WNOHANG option early */
    if (Options & 1)  /* WNOHANG */
    {
        if (LinuxData->ChildProcesses == NULL)
        {
            if (ChildPid != NULL)
            {
                __try
                {
                    *ChildPid = 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return STATUS_ACCESS_VIOLATION;
                }
            }
            return STATUS_SUCCESS;
        }
    }
    
    PLIST_ENTRY ChildList = (PLIST_ENTRY)LinuxData->ChildProcesses;
    
    /* Search for terminated child */
    PLIST_ENTRY Entry = ChildList->Flink;
    
    while (Entry != ChildList)
    {
        PTM_LINUX_CHILD_ENTRY ChildEntry = CONTAINING_RECORD(Entry, TM_LINUX_CHILD_ENTRY, ListEntry);
        
        /* Check if this is the child we're looking for */
        if (Pid == -1 || (LONG)ChildEntry->ProcessId == Pid)
        {
            /* Check if child has terminated */
            if (ChildEntry->Terminated)
            {
                /* Return child status */
                if (Status != NULL)
                {
                    __try
                    {
                        *Status = ChildEntry->ExitStatus;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        return STATUS_ACCESS_VIOLATION;
                    }
                }
                
                if (ChildPid != NULL)
                {
                    __try
                    {
                        *ChildPid = (LONG)ChildEntry->ProcessId;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        return STATUS_ACCESS_VIOLATION;
                    }
                }
                
                /* Remove from list and free */
                RemoveEntryList(&ChildEntry->ListEntry);
                
                if (ChildEntry->ProcessHandle != NULL)
                {
                    NtClose(ChildEntry->ProcessHandle);
                }
                
                ExFreePoolWithTag(ChildEntry, 'cLmT');
                
                return STATUS_SUCCESS;
            }
        }
        
        Entry = Entry->Flink;
    }
    
    /* No terminated child found */
    if (Options & 1)  /* WNOHANG */
    {
        if (ChildPid != NULL)
        {
            __try
            {
                *ChildPid = 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return STATUS_ACCESS_VIOLATION;
            }
        }
        
        return STATUS_SUCCESS;
    }
    
    /* Wait for child to terminate */
    /* TODO: Implement proper waiting with event/signaling */
    
    return STATUS_UNSUCCESSFUL;
}

/*
 * TmLinuxExit
 * 
 * Implement exit() syscall for Linux personality.
 * Terminates the current process.
 */
VOID
NTAPI
TmLinuxExit(
    _In_ LONG Status)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)CurrentProcess->AbiProcessData;
    
    DPRINT1("TMABI LINUX: exit(%ld) called\n", Status);
    
    /* Clean up file descriptor table */
    TmfsCleanupFdTable();
    
    /* Clean up child process list */
    if (LinuxData != NULL && LinuxData->ChildProcesses != NULL)
    {
        PLIST_ENTRY ChildList = (PLIST_ENTRY)LinuxData->ChildProcesses;
        PLIST_ENTRY Entry = ChildList->Flink;
        
        while (Entry != ChildList)
        {
            PTM_LINUX_CHILD_ENTRY ChildEntry = CONTAINING_RECORD(Entry, TM_LINUX_CHILD_ENTRY, ListEntry);
            Entry = Entry->Flink;
            
            RemoveEntryList(&ChildEntry->ListEntry);
            
            if (ChildEntry->ProcessHandle != NULL)
            {
                NtClose(ChildEntry->ProcessHandle);
            }
            
            ExFreePoolWithTag(ChildEntry, 'cLmT');
        }
        
        ExFreePoolWithTag(LinuxData->ChildProcesses, 'cLmT');
        LinuxData->ChildProcesses = NULL;
    }
    
    /* Clean up Linux process data */
    if (LinuxData != NULL)
    {
        ExFreePoolWithTag(LinuxData, 'nLmT');
        CurrentProcess->AbiProcessData = NULL;
    }
    
    /* Terminate the process */
    PsTerminateProcess(CurrentProcess, (NTSTATUS)Status);
}

/*
 * TmLinuxExitGroup
 * 
 * Implement exit_group() syscall for Linux personality.
 * Terminates all threads in the process group.
 */
VOID
NTAPI
TmLinuxExitGroup(
    _In_ LONG Status)
{
    /* For single-threaded processes, same as exit() */
    TmLinuxExit(Status);
}
