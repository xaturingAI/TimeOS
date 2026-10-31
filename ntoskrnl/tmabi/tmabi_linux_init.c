/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_init.c
 * PURPOSE:         TimeOS Linux ABI - Library Initialization and TLS Support
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_dynlink.h"
#define NDEBUG
#include <debug.h>

/*
 * TmDynLinkCallInitArray
 * 
 * Call the DT_INIT_ARRAY constructor functions.
 * These are an array of function pointers that must all be called.
 * 
 * Note: Actual function calls in user mode are handled by ld-linux.
 * This function prepares the init array information for ld-linux.
 */
NTSTATUS
TmDynLinkCallInitArray(
    _In_ PEPROCESS Process,
    _In_ PTM_LOADED_LIBRARY Library)
{
    if (Library == NULL || Library->InitArray == NULL || Library->InitArraySize == 0)
    {
        return STATUS_SUCCESS;
    }
    
    DPRINT1("TMABI LINUX: Init array at 0x%p, size %llu bytes (%u functions)\n",
            Library->InitArray, Library->InitArraySize,
            (ULONG)(Library->InitArraySize / sizeof(PVOID)));
    
    /* Log all init functions for debugging */
    ULONG NumInitFunctions = (ULONG)(Library->InitArraySize / sizeof(PVOID));
    PVOID *InitFunctions = (PVOID *)Library->InitArray;
    
    for (ULONG i = 0; i < NumInitFunctions; i++)
    {
        if (InitFunctions[i] != NULL)
        {
            DPRINT1("TMABI LINUX: Init function[%u] at 0x%p\n", i, InitFunctions[i]);
        }
    }
    
    /* The actual calls will be made by ld-linux in user mode */
    /* We've already set up the DT_INIT_ARRAY pointer in the dynamic section */
    /* which ld-linux will read and call during initialization */
    
    DPRINT1("TMABI LINUX: Init array prepared for ld-linux execution\n");
    
    return STATUS_SUCCESS;
}

/*
 * TmDynLinkCallFiniArray
 * 
 * Call the DT_FINI_ARRAY destructor functions.
 * These are called during process cleanup.
 * 
 * Note: Actual function calls in user mode are handled by ld-linux.
 * This function prepares the fini array information for ld-linux.
 */
NTSTATUS
TmDynLinkCallFiniArray(
    _In_ PEPROCESS Process,
    _In_ PTM_LOADED_LIBRARY Library)
{
    if (Library == NULL || Library->FiniArray == NULL || Library->FiniArraySize == 0)
    {
        return STATUS_SUCCESS;
    }
    
    DPRINT1("TMABI LINUX: Fini array at 0x%p, size %llu bytes (%u functions)\n",
            Library->FiniArray, Library->FiniArraySize,
            (ULONG)(Library->FiniArraySize / sizeof(PVOID)));
    
    /* Log all fini functions for debugging */
    ULONG NumFiniFunctions = (ULONG)(Library->FiniArraySize / sizeof(PVOID));
    PVOID *FiniFunctions = (PVOID *)Library->FiniArray;
    
    for (ULONG i = NumFiniFunctions; i > 0; i--)
    {
        if (FiniFunctions[i - 1] != NULL)
        {
            DPRINT1("TMABI LINUX: Fini function[%u] at 0x%p\n", i - 1, FiniFunctions[i - 1]);
        }
    }
    
    /* The actual calls will be made by ld-linux in user mode during cleanup */
    /* We've already set up the DT_FINI_ARRAY pointer in the dynamic section */
    
    DPRINT1("TMABI LINUX: Fini array prepared for ld-linux execution\n");
    
    return STATUS_SUCCESS;
}

/*
 * TLS (Thread Local Storage) Support
 * 
 * glibc uses TLS extensively. We need to support:
 * - R_X86_64_TPOFF32 relocations
 * - R_X86_64_DTPMOD64 relocations  
 * - R_X86_64_DTPOFF64 relocations
 * - FS register setup for TLS access
 */

typedef struct _TM_TLS_BLOCK {
    PVOID TlsBase;
    SIZE_T TlsSize;
    ULONG TlsModuleCount;
} TM_TLS_BLOCK, *PTM_TLS_BLOCK;

/*
 * TmDynLinkInitializeTls
 * 
 * Initialize Thread Local Storage for a process.
 * This sets up the TLS area and configures the FS register.
 * 
 * x86-64 TLS Model:
 * - FS register points to the Thread Pointer (TP)
 * - TP points to a tcbhead_t structure
 * - TLS variables are at negative offsets from TP
 */
NTSTATUS
TmDynLinkInitializeTls(
    _In_ PEPROCESS Process)
{
    PTM_LINUX_PROCESS_DATA LinuxData;
    PTM_TLS_BLOCK TlsBlock;
    NTSTATUS Status;
    
    DPRINT1("TMABI LINUX: Initializing TLS for process\n");
    
    LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    if (LinuxData == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Allocate TLS block structure */
    TlsBlock = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_TLS_BLOCK), 'tLmT');
    if (TlsBlock == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* 
     * Allocate TLS memory in process address space
     * Standard layout:
     * - tcbhead_t structure (at least 64 bytes for glibc)
     * - Static TLS blocks for loaded libraries
     * - DTV (Dynamic Thread Vector) pointer
     */
    SIZE_T TlsSize = 0x10000;  /* 64KB should be enough for most cases */
    PVOID TlsBase = (PVOID)0x7FFF00000000;  /* High address for TLS */
    
    HANDLE ProcessHandle;
    Status = ObOpenObjectByPointer(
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
        ExFreePoolWithTag(TlsBlock, 'tLmT');
        return Status;
    }
    
    Status = ZwAllocateVirtualMemory(
        ProcessHandle,
        &TlsBase,
        0,
        &TlsSize,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_READWRITE
    );
    
    ZwClose(ProcessHandle);
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to allocate TLS memory: 0x%lx\n", Status);
        ExFreePoolWithTag(TlsBlock, 'tLmT');
        return Status;
    }
    
    /* Store TLS info */
    TlsBlock->TlsBase = TlsBase;
    TlsBlock->TlsSize = TlsSize;
    TlsBlock->TlsModuleCount = 0;
    
    /* Store TLS block in process data */
    if (LinuxData != NULL)
    {
        /* Calculate Thread Pointer (TP) location */
        /* For x86-64, TP is at the beginning of TLS block + tcbhead_t size */
        /* tcbhead_t is typically 64 bytes */
        PVOID ThreadPointer = (PVOID)((ULONG_PTR)TlsBase + 0x40);
        
        /* Set FS base to point to Thread Pointer */
        LinuxData->FsBase = ThreadPointer;
        
        DPRINT1("TMABI LINUX: TLS block at 0x%p, TP at 0x%p\n", 
                TlsBase, ThreadPointer);
    }
    
    /* Store TLS block in process data for cleanup */
    /* TODO: Add TlsBlock field to TM_LINUX_PROCESS_DATA */
    
    DPRINT1("TMABI LINUX: TLS initialized successfully\n");
    
    return STATUS_SUCCESS;
}

/*
 * TmDynLinkHandleTlsRelocation
 * 
 * Handle TLS-related relocations (TPOFF32, DTPMOD64, DTPOFF64).
 */
NTSTATUS
TmDynLinkHandleTlsRelocation(
    _In_ PEPROCESS Process,
    _In_ PTM_LOADED_LIBRARY Library,
    _In_ ULONG RelocType,
    _In_ PVOID RelocAddr,
    _In_ LONG64 Addend)
{
    DPRINT1("TMABI LINUX: Handling TLS relocation type %u at 0x%p\n", 
            RelocType, RelocAddr);
    
    switch (RelocType)
    {
        case R_X86_64_TPOFF32:
            /* 
             * Thread Pointer offset (32-bit)
             * Used for Local Exec TLS model
             * Formula: *addr = tpoff(symbol) + addend
             * where tpoff = symbol_value - tls_offset
             */
            {
                /* For now, use a simplified calculation */
                /* In a full implementation, we would calculate the actual TLS offset */
                LONG32 TlsOffset = (LONG32)Addend;
                *(PLONG32)RelocAddr = TlsOffset;
                DPRINT1("TMABI LINUX: TPOFF32: wrote offset %d to 0x%p\n", 
                        TlsOffset, RelocAddr);
            }
            break;
            
        case R_X86_64_DTPMOD64:
            /* 
             * Module ID for TLS (64-bit)
             * Used for General Dynamic and Local Dynamic TLS models
             * Returns the module ID that contains the TLS symbol
             */
            {
                /* For static linking, module ID is 1 (main executable) */
                /* For dynamic linking, each shared library has a unique module ID */
                ULONG64 ModuleId = 1;  /* Simplified: assume main module */
                *(PULONG64)RelocAddr = ModuleId;
                DPRINT1("TMABI LINUX: DTPMOD64: wrote module ID %llu to 0x%p\n", 
                        ModuleId, RelocAddr);
            }
            break;
            
        case R_X86_64_DTPOFF64:
            /* 
             * TLS data offset (64-bit)
             * Used for General Dynamic and Local Dynamic TLS models
             * Formula: *addr = dtpoff(symbol) + addend
             * where dtpoff = symbol_value - tls_block_offset
             */
            {
                /* For now, use the addend as the offset */
                /* In a full implementation, we would calculate the actual TLS block offset */
                ULONG64 TlsOffset = (ULONG64)Addend;
                *(PULONG64)RelocAddr = TlsOffset;
                DPRINT1("TMABI LINUX: DTPOFF64: wrote offset %llu to 0x%p\n", 
                        TlsOffset, RelocAddr);
            }
            break;
            
        case R_X86_64_TPOFF64:
            /* 
             * Thread Pointer offset (64-bit)
             * Similar to TPOFF32 but 64-bit
             */
            {
                LONG64 TlsOffset = Addend;
                *(PLONG64)RelocAddr = TlsOffset;
                DPRINT1("TMABI LINUX: TPOFF64: wrote offset %lld to 0x%p\n", 
                        TlsOffset, RelocAddr);
            }
            break;
            
        case R_X86_64_GOTTPOFF:
            /* 
             * GOT entry for TP offset
             * Used for Initial Exec TLS model
             */
            {
                /* For now, just store the offset */
                LONG32 TlsOffset = (LONG32)Addend;
                *(PLONG32)RelocAddr = TlsOffset;
                DPRINT1("TMABI LINUX: GOTTPOFF: wrote offset %d to 0x%p\n", 
                        TlsOffset, RelocAddr);
            }
            break;
            
        default:
            DPRINT1("TMABI LINUX: Unknown TLS relocation type %u\n", RelocType);
            return STATUS_NOT_SUPPORTED;
    }
    
    return STATUS_SUCCESS;
}

