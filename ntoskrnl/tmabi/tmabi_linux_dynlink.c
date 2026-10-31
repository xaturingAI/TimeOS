/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_dynlink.c
 * PURPOSE:         TimeOS Linux ABI - Dynamic Linker for glibc support
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "../tmfs/tmfs.h"
#include "tmabi_linux_dynlink.h"
#define NDEBUG
#include <debug.h>

/*
 * TmDynLinkInitialize
 * 
 * Initialize dynamic linking context for a Linux process.
 */
NTSTATUS
TmDynLinkInitialize(
    _In_ PEPROCESS Process)
{
    PTM_DYNLINK_CONTEXT DynContext;
    PTM_LINUX_PROCESS_DATA LinuxData;
    
    DPRINT1("TMABI LINUX: Initializing dynamic linker context\n");
    
    /* Get Linux process data */
    LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    if (LinuxData == NULL)
    {
        DPRINT1("TMABI LINUX: No Linux process data found\n");
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Check if already initialized */
    if (LinuxData->DynLinkContext != NULL)
    {
        DPRINT1("TMABI LINUX: Dynamic linker context already initialized\n");
        return STATUS_SUCCESS;
    }
    
    DynContext = ExAllocatePoolWithTag(
        NonPagedPool,
        sizeof(TM_DYNLINK_CONTEXT),
        'dLmT'
    );
    
    if (DynContext == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    InitializeListHead(&DynContext->LoadedLibraries);
    ExInitializeFastMutex(&DynContext->Lock);
    DynContext->DynamicLinkerBase = NULL;
    DynContext->EntryPoint = NULL;
    
    /* Store context in process data */
    LinuxData->DynLinkContext = DynContext;
    
    DPRINT1("TMABI LINUX: Dynamic linker context initialized at %p\n", DynContext);
    
    return STATUS_SUCCESS;
}

/*
 * TmDynLinkCleanup
 * 
 * Clean up dynamic linking resources when process exits.
 */
VOID
TmDynLinkCleanup(
    _In_ PEPROCESS Process)
{
    PTM_LINUX_PROCESS_DATA LinuxData;
    PTM_DYNLINK_CONTEXT DynContext;
    PLIST_ENTRY Entry;
    
    DPRINT1("TMABI LINUX: Cleaning up dynamic linker context\n");
    
    /* Get process data */
    LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    if (LinuxData == NULL)
    {
        return;
    }
    
    /* Get dynamic linker context */
    DynContext = (PTM_DYNLINK_CONTEXT)LinuxData->DynLinkContext;
    if (DynContext == NULL)
    {
        return;
    }
    
    /* Lock the library list */
    ExAcquireFastMutex(&DynContext->Lock);
    
    /* Unload all libraries in reverse order */
    while (!IsListEmpty(&DynContext->LoadedLibraries))
    {
        Entry = RemoveTailList(&DynContext->LoadedLibraries);
        PTM_LOADED_LIBRARY Library = CONTAINING_RECORD(Entry, TM_LOADED_LIBRARY, ListEntry);
        
        DPRINT1("TMABI LINUX: Unloading library at 0x%p\n", Library->BaseAddress);
        
        /* Call destructor if present */
        if (Library->FiniFunction != NULL)
        {
            DPRINT1("TMABI LINUX: Calling fini function at 0x%p\n", Library->FiniFunction);
            /* TODO: Call fini function in user mode context */
        }
        
        /* Free string table */
        if (Library->StringTable != NULL)
        {
            ExFreePoolWithTag(Library->StringTable, 'tLmT');
        }
        
        /* Free symbol table */
        if (Library->SymbolTable != NULL)
        {
            ExFreePoolWithTag(Library->SymbolTable, 'yLmT');
        }
        
        /* Free hash table */
        if (Library->HashTable != NULL)
        {
            ExFreePoolWithTag(Library->HashTable, 'hLmT');
        }
        
        /* Free version symbol table */
        if (Library->VersionSymbolTable != NULL)
        {
            ExFreePoolWithTag(Library->VersionSymbolTable, 'vLmT');
        }
        
        /* Free library name */
        if (Library->Name.Buffer != NULL)
        {
            ExFreePoolWithTag(Library->Name.Buffer, 'nLmT');
        }
        
        /* Unmap library from process address space */
        if (Library->BaseAddress != NULL && Library->Size > 0)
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
            
            if (NT_SUCCESS(Status))
            {
                PVOID BaseAddress = Library->BaseAddress;
                SIZE_T RegionSize = 0;  /* 0 means free the entire region */
                
                Status = ZwFreeVirtualMemory(
                    ProcessHandle,
                    &BaseAddress,
                    &RegionSize,
                    MEM_RELEASE
                );
                
                if (!NT_SUCCESS(Status))
                {
                    DPRINT1("TMABI LINUX: Warning: Failed to unmap library at 0x%p: 0x%lx\n",
                            Library->BaseAddress, Status);
                }
                else
                {
                    DPRINT1("TMABI LINUX: Unmapped library at 0x%p (size 0x%lx)\n",
                            Library->BaseAddress, Library->Size);
                }
                
                ZwClose(ProcessHandle);
            }
            else
            {
                DPRINT1("TMABI LINUX: Warning: Failed to open process handle for unmapping: 0x%lx\n", Status);
            }
        }
        
        /* Free library structure */
        ExFreePoolWithTag(Library, 'lLmT');
    }
    
    ExReleaseFastMutex(&DynContext->Lock);
    
    /* Free the dynamic linker context */
    ExFreePoolWithTag(DynContext, 'dLmT');
    LinuxData->DynLinkContext = NULL;
    
    DPRINT1("TMABI LINUX: Dynamic linker context cleaned up\n");
}

/*
 * TmElfHash
 * 
 * Compute ELF hash for symbol lookup.
 */
static
ULONG
TmElfHash(
    _In_ PCHAR Name)
{
    ULONG Hash = 0;
    ULONG Temp;
    
    while (*Name)
    {
        Hash = (Hash << 4) + *Name++;
        if ((Temp = Hash & 0xf0000000) != 0)
        {
            Hash ^= Temp >> 24;
        }
        Hash &= ~Temp;
    }
    
    return Hash;
}

/*
 * TmDynLinkMatchSymbolVersion
 * 
 * Match a symbol with its version requirement.
 * This is a simplified implementation - full glibc versioning is complex.
 */
static
BOOLEAN
TmDynLinkMatchSymbolVersion(
    _In_ PTM_LOADED_LIBRARY Library,
    _In_ ULONG SymbolIndex,
    _In_ PCHAR RequiredVersion)
{
    /* If no version information, accept any symbol */
    if (Library->VersionSymbolTable == NULL || RequiredVersion == NULL)
    {
        return TRUE;
    }
    
    /* Get version index for this symbol */
    USHORT VersionIndex = Library->VersionSymbolTable[SymbolIndex];
    
    /* VER_NDX_LOCAL (0) and VER_NDX_GLOBAL (1) are special */
    if (VersionIndex <= 1)
    {
        return TRUE;  /* Accept local and global symbols */
    }
    
    /* TODO: Full version matching would:
     * 1. Look up the version definition for this index
     * 2. Compare version strings
     * 3. Handle version inheritance
     * 
     * For now, we accept all versioned symbols.
     * This is a simplification that works for most cases.
     */
    
    DPRINT1("TMABI LINUX: Symbol %u has version index %u (required: %s)\n",
            SymbolIndex, VersionIndex, RequiredVersion);
    
    return TRUE;
}

/*
 * TmDynLinkFindSymbolInLibrary
 * 
 * Find a symbol in a specific loaded library.
 */
static
PVOID
TmDynLinkFindSymbolInLibrary(
    _In_ PTM_LOADED_LIBRARY Library,
    _In_ PCHAR SymbolName)
{
    ULONG Hash;
    ULONG BucketIndex;
    ULONG ChainIndex;
    ULONG NumBuckets;
    ULONG NumChains;
    PELF64_SYM Symbol;
    
    if (Library == NULL || Library->HashTable == NULL || 
        Library->SymbolTable == NULL || Library->StringTable == NULL)
    {
        return NULL;
    }
    
    /* Hash table layout: [nbuckets, nchains, buckets..., chains...] */
    NumBuckets = Library->HashTable[0];
    NumChains = Library->HashTable[1];
    
    Hash = TmElfHash(SymbolName);
    BucketIndex = Hash % NumBuckets;
    
    /* Walk the chain */
    ChainIndex = Library->HashTable[2 + BucketIndex];
    while (ChainIndex != 0)
    {
        Symbol = &Library->SymbolTable[ChainIndex];
        
        /* Check if symbol name matches */
        PCHAR SymbolStr = Library->StringTable + Symbol->st_name;
        if (strcmp(SymbolStr, SymbolName) == 0)
        {
            /* Check version compatibility */
            if (TmDynLinkMatchSymbolVersion(Library, ChainIndex, NULL))
            {
                /* Found it - return address if defined */
                if (Symbol->st_shndx != 0 && Symbol->st_value != 0)
                {
                    return (PVOID)((ULONG64)Library->BaseAddress + Symbol->st_value);
                }
            }
        }
        
        /* Move to next in chain */
        ChainIndex = Library->HashTable[2 + NumBuckets + ChainIndex];
    }
    
    return NULL;
}

/*
 * TmDynLinkResolveSymbol
 * 
 * Resolve a symbol by searching all loaded libraries.
 */
NTSTATUS
TmDynLinkResolveSymbol(
    _In_ PEPROCESS Process,
    _In_ PCHAR SymbolName,
    _Out_ PVOID *SymbolAddress)
{
    PTM_LINUX_PROCESS_DATA LinuxData;
    PTM_DYNLINK_CONTEXT DynContext;
    PLIST_ENTRY Entry;
    
    DPRINT1("TMABI LINUX: Resolving symbol '%s'\n", SymbolName);
    
    *SymbolAddress = NULL;
    
    /* Get process data */
    LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    if (LinuxData == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Get dynamic linker context */
    DynContext = (PTM_DYNLINK_CONTEXT)LinuxData->DynLinkContext;
    if (DynContext == NULL)
    {
        return STATUS_NOT_FOUND;
    }
    
    /* Lock the library list */
    ExAcquireFastMutex(&DynContext->Lock);
    
    /* Search through all loaded libraries */
    for (Entry = DynContext->LoadedLibraries.Flink; 
         Entry != &DynContext->LoadedLibraries; 
         Entry = Entry->Flink)
    {
        PTM_LOADED_LIBRARY Library = CONTAINING_RECORD(Entry, TM_LOADED_LIBRARY, ListEntry);
        
        /* Try to find symbol in this library */
        PVOID Symbol = TmDynLinkFindSymbolInLibrary(Library, SymbolName);
        if (Symbol != NULL)
        {
            *SymbolAddress = Symbol;
            ExReleaseFastMutex(&DynContext->Lock);
            
            DPRINT1("TMABI LINUX: Symbol '%s' found at 0x%p in library at 0x%p\n",
                    SymbolName, Symbol, Library->BaseAddress);
            return STATUS_SUCCESS;
        }
    }
    
    ExReleaseFastMutex(&DynContext->Lock);
    
    DPRINT1("TMABI LINUX: Symbol '%s' not found\n", SymbolName);
    return STATUS_NOT_FOUND;
}

/*
 * TmDynLinkApplyRelocations
 * 
 * Apply relocations to a loaded library.
 */
static
NTSTATUS
TmDynLinkApplyRelocations(
    _In_ PEPROCESS Process,
    _In_ PTM_LOADED_LIBRARY Library)
{
    PELF64_DYN DynEntry;
    PELF64_RELA RelaEntries = NULL;
    SIZE_T RelaSize = 0;
    PELF64_RELA JumpRela = NULL;
    SIZE_T JumpRelaSize = 0;
    
    DPRINT1("TMABI LINUX: Applying relocations to library at 0x%p\n", 
            Library->BaseAddress);
    
    /* Find relocation entries in dynamic section */
    if (Library->DynamicSection != NULL)
    {
        DynEntry = Library->DynamicSection;
        while (DynEntry->d_tag != DT_NULL)
        {
            switch (DynEntry->d_tag)
            {
                case DT_RELA:
                    RelaEntries = (PELF64_RELA)((ULONG64)Library->BaseAddress + 
                                                DynEntry->d_un.d_ptr);
                    break;
                case DT_RELASZ:
                    RelaSize = (SIZE_T)DynEntry->d_un.d_val;
                    break;
                case DT_JMPREL:
                    JumpRela = (PELF64_RELA)((ULONG64)Library->BaseAddress + 
                                             DynEntry->d_un.d_ptr);
                    break;
                case DT_PLTRELSZ:
                    JumpRelaSize = (SIZE_T)DynEntry->d_un.d_val;
                    break;
            }
            DynEntry++;
        }
    }
    
    /* Apply RELA relocations */
    if (RelaEntries != NULL && RelaSize > 0)
    {
        SIZE_T NumRelocs = RelaSize / sizeof(ELF64_RELA);
        for (SIZE_T i = 0; i < NumRelocs; i++)
        {
            PELF64_RELA Rela = &RelaEntries[i];
            ULONG RelocType = ELF64_R_TYPE(Rela->r_info);
            ULONG SymbolIndex = ELF64_R_SYM(Rela->r_info);
            PVOID *RelocAddr = (PVOID *)((ULONG64)Library->BaseAddress + Rela->r_offset);
            
            switch (RelocType)
            {
                case R_X86_64_RELATIVE:
                    /* Base + Addend */
                    *RelocAddr = (PVOID)((ULONG64)Library->BaseAddress + Rela->r_addend);
                    break;
                    
                case R_X86_64_GLOB_DAT:
                case R_X86_64_JUMP_SLOT:
                {
                    /* Resolve symbol */
                    if (SymbolIndex != 0 && Library->SymbolTable != NULL)
                    {
                        PELF64_SYM Symbol = &Library->SymbolTable[SymbolIndex];
                        PCHAR SymbolName = Library->StringTable + Symbol->st_name;
                        
                        PVOID SymbolAddr;
                        NTSTATUS Status = TmDynLinkResolveSymbol(Process, SymbolName, &SymbolAddr);
                        
                        if (NT_SUCCESS(Status))
                        {
                            *RelocAddr = SymbolAddr;
                        }
                        else
                        {
                            DPRINT1("TMABI LINUX: Failed to resolve symbol '%s'\n", SymbolName);
                            return Status;
                        }
                    }
                    break;
                }
                
                case R_X86_64_64:
                {
                    /* Symbol + Addend */
                    if (SymbolIndex != 0 && Library->SymbolTable != NULL)
                    {
                        PELF64_SYM Symbol = &Library->SymbolTable[SymbolIndex];
                        PCHAR SymbolName = Library->StringTable + Symbol->st_name;
                        
                        PVOID SymbolAddr;
                        NTSTATUS Status = TmDynLinkResolveSymbol(Process, SymbolName, &SymbolAddr);
                        
                        if (NT_SUCCESS(Status))
                        {
                            *RelocAddr = (PVOID)((ULONG64)SymbolAddr + Rela->r_addend);
                        }
                        else
                        {
                            DPRINT1("TMABI LINUX: Failed to resolve symbol '%s'\n", SymbolName);
                            return Status;
                        }
                    }
                    break;
                }
                
                case R_X86_64_TPOFF32:
                {
                    /* Thread Pointer offset - TLS */
                    /* For now, use a simple TLS implementation */
                    /* TODO: Implement proper TLS block management */
                    if (SymbolIndex != 0 && Library->SymbolTable != NULL)
                    {
                        PELF64_SYM Symbol = &Library->SymbolTable[SymbolIndex];
                        PCHAR SymbolName = Library->StringTable + Symbol->st_name;
                        
                        /* TLS offset calculation - simplified */
                        LONG64 TlsOffset = (LONG64)Symbol->st_value + Rela->r_addend;
                        *(PLONG)RelocAddr = (LONG)TlsOffset;
                        
                        DPRINT1("TMABI LINUX: TLS relocation for '%s' offset 0x%llx\n", 
                                SymbolName, TlsOffset);
                    }
                    break;
                }
                
                case R_X86_64_DTPMOD64:
                {
                    /* Module ID for TLS */
                    /* Return the module ID (simplified - just use library index) */
                    *RelocAddr = (PVOID)1;  /* Simplified: always return module 1 */
                    break;
                }
                
                case R_X86_64_DTPOFF64:
                {
                    /* TLS data offset */
                    if (SymbolIndex != 0 && Library->SymbolTable != NULL)
                    {
                        PELF64_SYM Symbol = &Library->SymbolTable[SymbolIndex];
                        *RelocAddr = (PVOID)(Symbol->st_value + Rela->r_addend);
                    }
                    break;
                }
                
                case R_X86_64_PC32:
                {
                    /* 32-bit PC-relative */
                    if (SymbolIndex != 0 && Library->SymbolTable != NULL)
                    {
                        PELF64_SYM Symbol = &Library->SymbolTable[SymbolIndex];
                        PCHAR SymbolName = Library->StringTable + Symbol->st_name;
                        
                        PVOID SymbolAddr;
                        NTSTATUS Status = TmDynLinkResolveSymbol(Process, SymbolName, &SymbolAddr);
                        
                        if (NT_SUCCESS(Status))
                        {
                            ULONG64 SymAddr = (ULONG64)SymbolAddr;
                            ULONG64 RelocAddrVal = (ULONG64)RelocAddr;
                            LONG32 Offset = (LONG32)(SymAddr + Rela->r_addend - RelocAddrVal);
                            *(PLONG32)RelocAddr = Offset;
                        }
                        else
                        {
                            DPRINT1("TMABI LINUX: Failed to resolve PC32 symbol '%s'\n", SymbolName);
                            return Status;
                        }
                    }
                    break;
                }
                
                default:
                    DPRINT1("TMABI LINUX: Unsupported relocation type %u at offset 0x%llx\n", 
                            RelocType, Rela->r_offset);
                    /* Don't fail on unknown relocations - just skip them */
                    break;
            }
        }
    }
    
    /* Apply PLT relocations (lazy binding) */
    if (JumpRela != NULL && JumpRelaSize > 0)
    {
        SIZE_T NumRelocs = JumpRelaSize / sizeof(ELF64_RELA);
        for (SIZE_T i = 0; i < NumRelocs; i++)
        {
            PELF64_RELA Rela = &JumpRela[i];
            ULONG RelocType = ELF64_R_TYPE(Rela->r_info);
            
            if (RelocType == R_X86_64_JUMP_SLOT)
            {
                ULONG SymbolIndex = ELF64_R_SYM(Rela->r_info);
                PVOID *RelocAddr = (PVOID *)((ULONG64)Library->BaseAddress + Rela->r_offset);
                
                if (SymbolIndex != 0 && Library->SymbolTable != NULL)
                {
                    PELF64_SYM Symbol = &Library->SymbolTable[SymbolIndex];
                    PCHAR SymbolName = Library->StringTable + Symbol->st_name;
                    
                    PVOID SymbolAddr;
                    NTSTATUS Status = TmDynLinkResolveSymbol(Process, SymbolName, &SymbolAddr);
                    
                    if (NT_SUCCESS(Status))
                    {
                        *RelocAddr = SymbolAddr;
                    }
                    else
                    {
                        DPRINT1("TMABI LINUX: Failed to resolve PLT symbol '%s'\n", SymbolName);
                        /* Continue - might be resolved later */
                    }
                }
            }
        }
    }
    
    DPRINT1("TMABI LINUX: Relocations applied successfully\n");
    
    return STATUS_SUCCESS;
}

/*
 * TmDynLinkLoadLibrary
 * 
 * Load a shared library into the process address space.
 */
NTSTATUS
TmDynLinkLoadLibrary(
    _In_ PEPROCESS Process,
    _In_ PUNICODE_STRING LibraryPath,
    _Out_ PTM_LOADED_LIBRARY *LoadedLibrary)
{
    PTM_LOADED_LIBRARY Library = NULL;
    PTMFS_DENTRY LibraryDentry;
    PTMFS_FILE LibraryFile;
    NTSTATUS Status;
    HANDLE ProcessHandle;
    UNICODE_STRING SearchPath;
    BOOLEAN UseSearchPath = FALSE;
    
    DPRINT1("TMABI LINUX: Loading library '%wZ'\n", LibraryPath);
    
    /* Allocate library structure */
    Library = ExAllocatePoolWithTag(
        NonPagedPool,
        sizeof(TM_LOADED_LIBRARY),
        'lLmT'
    );
    
    if (Library == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    RtlZeroMemory(Library, sizeof(TM_LOADED_LIBRARY));
    
    /* Look up library file in TMFS */
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    if (Superblock == NULL || Superblock->Root == NULL)
    {
        ExFreePoolWithTag(Library, 'lLmT');
        return STATUS_UNSUCCESSFUL;
    }
    
    /* First try the direct path */
    Status = TmfsLookupPath(Superblock->Root, LibraryPath, &LibraryDentry);
    
    /* If not found and path is not absolute, try search paths */
    if (!NT_SUCCESS(Status) && LibraryPath->Buffer[0] != L'/')
    {
        /* Convert to ANSI for search */
        ANSI_STRING AnsiLibName;
        Status = RtlUnicodeStringToAnsiString(&AnsiLibName, LibraryPath, TRUE);
        
        if (NT_SUCCESS(Status))
        {
            /* Search in standard paths */
            Status = TmDynLinkSearchLibrary(AnsiLibName.Buffer, &SearchPath);
            RtlFreeAnsiString(&AnsiLibName);
            
            if (NT_SUCCESS(Status))
            {
                /* Found in search path, try to look it up */
                Status = TmfsLookupPath(Superblock->Root, &SearchPath, &LibraryDentry);
                if (NT_SUCCESS(Status))
                {
                    UseSearchPath = TRUE;
                    DPRINT1("TMABI LINUX: Found library via search: '%wZ'\n", &SearchPath);
                }
            }
        }
    }
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to find library '%wZ': 0x%lx\n", 
                LibraryPath, Status);
        if (UseSearchPath && SearchPath.Buffer != NULL)
        {
            RtlFreeUnicodeString(&SearchPath);
        }
        ExFreePoolWithTag(Library, 'lLmT');
        return Status;
    }
    
    /* Ensure SearchPath is cleaned up even if we don't use it */
    if (UseSearchPath && SearchPath.Buffer != NULL)
    {
        RtlFreeUnicodeString(&SearchPath);
    }
    
    /* Open the library file */
    Status = TmfsOpenFile(LibraryDentry, 0, &LibraryFile);
    if (!NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(LibraryDentry);
        if (UseSearchPath && SearchPath.Buffer != NULL)
        {
            RtlFreeUnicodeString(&SearchPath);
        }
        ExFreePoolWithTag(Library, 'lLmT');
        return Status;
    }
    
    /* Read ELF header */
    ULONG BytesRead;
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
    } ELF64_EHDR;
    
    ELF64_EHDR ElfHeader;
    Status = TmfsReadFile(LibraryFile, &ElfHeader, sizeof(ElfHeader), &BytesRead);
    
    if (!NT_SUCCESS(Status) || BytesRead != sizeof(ElfHeader))
    {
        DPRINT1("TMABI LINUX: Failed to read ELF header: 0x%lx\n", Status);
        TmfsCloseFile(LibraryFile);
        TmfsDereferenceDentry(LibraryDentry);
        ExFreePoolWithTag(Library, 'lLmT');
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    
    /* Validate ELF header */
    if (ElfHeader.e_ident[0] != 0x7f ||
        ElfHeader.e_ident[1] != 'E' ||
        ElfHeader.e_ident[2] != 'L' ||
        ElfHeader.e_ident[3] != 'F')
    {
        DPRINT1("TMABI LINUX: Invalid ELF magic\n");
        TmfsCloseFile(LibraryFile);
        TmfsDereferenceDentry(LibraryDentry);
        ExFreePoolWithTag(Library, 'lLmT');
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    
    /* Check if it's a shared library */
    if (ElfHeader.e_type != 3)  /* ET_DYN */
    {
        DPRINT1("TMABI LINUX: Not a shared library (type=%u)\n", ElfHeader.e_type);
        TmfsCloseFile(LibraryFile);
        TmfsDereferenceDentry(LibraryDentry);
        ExFreePoolWithTag(Library, 'lLmT');
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    
    /* Get process handle for memory operations */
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
        TmfsCloseFile(LibraryFile);
        TmfsDereferenceDentry(LibraryDentry);
        ExFreePoolWithTag(Library, 'lLmT');
        return Status;
    }
    
    /* Read program headers */
    typedef struct {
        unsigned long p_type;
        unsigned long p_flags;
        unsigned long long p_offset;
        unsigned long long p_vaddr;
        unsigned long long p_paddr;
        unsigned long long p_filesz;
        unsigned long long p_memsz;
        unsigned long long p_align;
    } ELF64_PHDR;
    
    ULONG PhdrSize = ElfHeader.e_phnum * sizeof(ELF64_PHDR);
    PELF64_PHDR Phdrs = ExAllocatePoolWithTag(NonPagedPool, PhdrSize, 'hLmT');
    
    if (Phdrs == NULL)
    {
        ZwClose(ProcessHandle);
        TmfsCloseFile(LibraryFile);
        TmfsDereferenceDentry(LibraryDentry);
        ExFreePoolWithTag(Library, 'lLmT');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    LibraryFile->Offset = ElfHeader.e_phoff;
    Status = TmfsReadFile(LibraryFile, Phdrs, PhdrSize, &BytesRead);
    
    if (!NT_SUCCESS(Status) || BytesRead != PhdrSize)
    {
        DPRINT1("TMABI LINUX: Failed to read program headers: 0x%lx\n", Status);
        ExFreePoolWithTag(Phdrs, 'hLmT');
        ZwClose(ProcessHandle);
        TmfsCloseFile(LibraryFile);
        TmfsDereferenceDentry(LibraryDentry);
        ExFreePoolWithTag(Library, 'lLmT');
        return Status;
    }
    
    /* Find address range and load PT_LOAD segments */
    ULONG_PTR LowestAddr = (ULONG_PTR)-1;
    ULONG_PTR HighestAddr = 0;
    ULONG_PTR DynamicAddr = 0;
    
    for (ULONG i = 0; i < ElfHeader.e_phnum; i++)
    {
        if (Phdrs[i].p_type == 1)  /* PT_LOAD */
        {
            /* Calculate aligned addresses */
            ULONG_PTR SegBase = Phdrs[i].p_vaddr & ~(Phdrs[i].p_align - 1);
            ULONG_PTR SegEnd = (Phdrs[i].p_vaddr + Phdrs[i].p_memsz + Phdrs[i].p_align - 1) & 
                               ~(Phdrs[i].p_align - 1);
            
            if (SegBase < LowestAddr) LowestAddr = SegBase;
            if (SegEnd > HighestAddr) HighestAddr = SegEnd;
            
            /* Allocate memory for segment */
            PVOID BaseAddr = (PVOID)SegBase;
            SIZE_T RegionSize = SegEnd - SegBase;
            
            Status = ZwAllocateVirtualMemory(
                ProcessHandle,
                &BaseAddr,
                0,
                &RegionSize,
                MEM_COMMIT | MEM_RESERVE,
                PAGE_READWRITE  /* TODO: Set proper protection based on p_flags */
            );
            
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("TMABI LINUX: Failed to allocate segment memory: 0x%lx\n", Status);
                ExFreePoolWithTag(Phdrs, 'hLmT');
                ZwClose(ProcessHandle);
                TmfsCloseFile(LibraryFile);
                TmfsDereferenceDentry(LibraryDentry);
                ExFreePoolWithTag(Library, 'lLmT');
                return Status;
            }
            
            /* Read segment data from file */
            if (Phdrs[i].p_filesz > 0)
            {
                PVOID SegBuffer = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)Phdrs[i].p_filesz, 'sLmT');
                if (SegBuffer == NULL)
                {
                    ExFreePoolWithTag(Phdrs, 'hLmT');
                    ZwClose(ProcessHandle);
                    TmfsCloseFile(LibraryFile);
                    TmfsDereferenceDentry(LibraryDentry);
                    ExFreePoolWithTag(Library, 'lLmT');
                    return STATUS_INSUFFICIENT_RESOURCES;
                }
                
                LibraryFile->Offset = Phdrs[i].p_offset;
                Status = TmfsReadFile(LibraryFile, SegBuffer, (ULONG)Phdrs[i].p_filesz, &BytesRead);
                
                if (NT_SUCCESS(Status) && BytesRead == (ULONG)Phdrs[i].p_filesz)
                {
                    Status = MmCopyVirtualMemory(
                        PsGetCurrentProcess(),
                        SegBuffer,
                        Process,
                        (PVOID)Phdrs[i].p_vaddr,
                        BytesRead,
                        KernelMode
                    );
                }
                
                ExFreePoolWithTag(SegBuffer, 'sLmT');
                
                if (!NT_SUCCESS(Status))
                {
                    DPRINT1("TMABI LINUX: Failed to copy segment data: 0x%lx\n", Status);
                    ExFreePoolWithTag(Phdrs, 'hLmT');
                    ZwClose(ProcessHandle);
                    TmfsCloseFile(LibraryFile);
                    TmfsDereferenceDentry(LibraryDentry);
                    ExFreePoolWithTag(Library, 'lLmT');
                    return Status;
                }
            }
        }
        else if (Phdrs[i].p_type == 2)  /* PT_DYNAMIC */
        {
            DynamicAddr = Phdrs[i].p_vaddr;
        }
    }
    
    /* Set up library structure */
    Library->Name = *LibraryPath;
    Library->BaseAddress = (PVOID)LowestAddr;
    Library->Size = (SIZE_T)(HighestAddr - LowestAddr);
    Library->RefCount = 1;
    
    /* Parse dynamic section to extract important tables */
    if (DynamicAddr != 0)
    {
        /* Read dynamic section from process memory */
        PELF64_DYN DynSection = (PELF64_DYN)DynamicAddr;
        Library->DynamicSection = DynSection;
        
        ULONG_PTR StrTabAddr = 0;
        ULONG_PTR SymTabAddr = 0;
        ULONG_PTR HashAddr = 0;
        ULONG_PTR VerSymAddr = 0;
        ULONG_PTR VerDefAddr = 0;
        ULONG_PTR VerNeedAddr = 0;
        ULONG StrTabSize = 0;
        ULONG VerDefCount = 0;
        ULONG VerNeedCount = 0;
        
        /* Parse all dynamic entries */
        PELF64_DYN DynEntry = DynSection;
        ULONG_PTR InitArrayAddr = 0;
        ULONG_PTR FiniArrayAddr = 0;
        SIZE_T InitArraySize = 0;
        SIZE_T FiniArraySize = 0;
        
        while (DynEntry->d_tag != DT_NULL)
        {
            switch (DynEntry->d_tag)
            {
                case DT_STRTAB:
                    StrTabAddr = (ULONG_PTR)Library->BaseAddress + DynEntry->d_un.d_ptr;
                    break;
                case DT_SYMTAB:
                    SymTabAddr = (ULONG_PTR)Library->BaseAddress + DynEntry->d_un.d_ptr;
                    break;
                case DT_HASH:
                    HashAddr = (ULONG_PTR)Library->BaseAddress + DynEntry->d_un.d_ptr;
                    break;
                case DT_STRSZ:
                    StrTabSize = (ULONG)DynEntry->d_un.d_val;
                    break;
                case DT_INIT:
                    Library->InitFunction = (PVOID)((ULONG_PTR)Library->BaseAddress + DynEntry->d_un.d_ptr);
                    break;
                case DT_FINI:
                    Library->FiniFunction = (PVOID)((ULONG_PTR)Library->BaseAddress + DynEntry->d_un.d_ptr);
                    break;
                case DT_INIT_ARRAY:
                    InitArrayAddr = (ULONG_PTR)Library->BaseAddress + DynEntry->d_un.d_ptr;
                    break;
                case DT_FINI_ARRAY:
                    FiniArrayAddr = (ULONG_PTR)Library->BaseAddress + DynEntry->d_un.d_ptr;
                    break;
                case DT_INIT_ARRAYSZ:
                    InitArraySize = (SIZE_T)DynEntry->d_un.d_val;
                    break;
                case DT_FINI_ARRAYSZ:
                    FiniArraySize = (SIZE_T)DynEntry->d_un.d_val;
                    break;
                case DT_VERSYM:
                    VerSymAddr = (ULONG_PTR)Library->BaseAddress + DynEntry->d_un.d_ptr;
                    break;
                case DT_VERDEF:
                    VerDefAddr = (ULONG_PTR)Library->BaseAddress + DynEntry->d_un.d_ptr;
                    break;
                case DT_VERDEFNUM:
                    VerDefCount = (ULONG)DynEntry->d_un.d_val;
                    break;
                case DT_VERNEED:
                    VerNeedAddr = (ULONG_PTR)Library->BaseAddress + DynEntry->d_un.d_ptr;
                    break;
                case DT_VERNEEDNUM:
                    VerNeedCount = (ULONG)DynEntry->d_un.d_val;
                    break;
                case DT_SONAME:
                    /* Library name - can be used for debugging */
                    break;
                case DT_NEEDED:
                {
                    /* Dependent library - need to load it */
                    /* The d_un.d_val is an index into the string table */
                    /* We'll handle this after we've parsed the string table */
                    break;
                }
            }
            DynEntry++;
        }
        
        /* Store init/fini array pointers */
        if (InitArrayAddr != 0 && InitArraySize > 0)
        {
            Library->InitArray = (PVOID)InitArrayAddr;
            Library->InitArraySize = InitArraySize;
            DPRINT1("TMABI LINUX: Init array at 0x%p, size 0x%lx\n", 
                    Library->InitArray, Library->InitArraySize);
        }
        
        if (FiniArrayAddr != 0 && FiniArraySize > 0)
        {
            Library->FiniArray = (PVOID)FiniArrayAddr;
            Library->FiniArraySize = FiniArraySize;
            DPRINT1("TMABI LINUX: Fini array at 0x%p, size 0x%lx\n", 
                    Library->FiniArray, Library->FiniArraySize);
        }
        
        /* Store table pointers */
        if (StrTabAddr != 0)
        {
            /* Read string table from process memory */
            Library->StringTable = ExAllocatePoolWithTag(NonPagedPool, StrTabSize, 'tLmT');
            if (Library->StringTable != NULL)
            {
                Status = MmCopyVirtualMemory(
                    Process,
                    (PVOID)StrTabAddr,
                    PsGetCurrentProcess(),
                    Library->StringTable,
                    StrTabSize,
                    KernelMode
                );
                
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(Library->StringTable, 'tLmT');
                    Library->StringTable = NULL;
                }
            }
        }
        
        if (SymTabAddr != 0 && HashAddr != 0)
        {
            /* Read hash table to determine symbol table size */
            ULONG HashTable[2];
            Status = MmCopyVirtualMemory(
                Process,
                (PVOID)HashAddr,
                PsGetCurrentProcess(),
                HashTable,
                sizeof(HashTable),
                KernelMode
            );
            
            if (NT_SUCCESS(Status))
            {
                ULONG NumSymbols = HashTable[1];  /* nchain = number of symbols */
                SIZE_T SymTabSize = NumSymbols * sizeof(ELF64_SYM);
                
                /* Read symbol table */
                Library->SymbolTable = ExAllocatePoolWithTag(NonPagedPool, SymTabSize, 'yLmT');
                if (Library->SymbolTable != NULL)
                {
                    Status = MmCopyVirtualMemory(
                        Process,
                        (PVOID)SymTabAddr,
                        PsGetCurrentProcess(),
                        Library->SymbolTable,
                        SymTabSize,
                        KernelMode
                    );
                    
                    if (!NT_SUCCESS(Status))
                    {
                        ExFreePoolWithTag(Library->SymbolTable, 'yLmT');
                        Library->SymbolTable = NULL;
                    }
                }
                
                /* Read hash table */
                SIZE_T HashSize = (2 + HashTable[0] + NumSymbols) * sizeof(ULONG);
                Library->HashTable = ExAllocatePoolWithTag(NonPagedPool, HashSize, 'hLmT');
                if (Library->HashTable != NULL)
                {
                    Status = MmCopyVirtualMemory(
                        Process,
                        (PVOID)HashAddr,
                        PsGetCurrentProcess(),
                        Library->HashTable,
                        HashSize,
                        KernelMode
                    );
                    
                    if (!NT_SUCCESS(Status))
                    {
                        ExFreePoolWithTag(Library->HashTable, 'hLmT');
                        Library->HashTable = NULL;
                    }
                }
            }
        }
        
        DPRINT1("TMABI LINUX: Dynamic section parsed - StrTab: 0x%p, SymTab: 0x%p, Hash: 0x%p\n",
                Library->StringTable, Library->SymbolTable, Library->HashTable);
        
        /* Read symbol versioning tables if present */
        if (VerSymAddr != 0 && SymTabAddr != 0 && HashAddr != 0)
        {
            /* Read version symbol table (one entry per symbol) */
            ULONG NumSymbols = Library->HashTable[1];  /* nchain from hash table */
            SIZE_T VerSymSize = NumSymbols * sizeof(USHORT);
            
            Library->VersionSymbolTable = ExAllocatePoolWithTag(NonPagedPool, VerSymSizes, 'vLmT');
            if (Library->VersionSymbolTable != NULL)
            {
                Status = MmCopyVirtualMemory(
                    Process,
                    (PVOID)VerSymAddr,
                    PsGetCurrentProcess(),
                    Library->VersionSymbolTable,
                    VerSymSize,
                    KernelMode
                );
                
                if (!NT_SUCCESS(Status))
                {
                    ExFreePoolWithTag(Library->VersionSymbolTable, 'vLmT');
                    Library->VersionSymbolTable = NULL;
                    DPRINT1("TMABI LINUX: Failed to read version symbol table: 0x%lx\n", Status);
                }
                else
                {
                    DPRINT1("TMABI LINUX: Version symbol table loaded, %u entries\n", NumSymbols);
                }
            }
        }
        
        /* Read version definitions (DT_VERDEF) */
        if (VerDefAddr != 0 && VerDefCount > 0 && Library->StringTable != NULL)
        {
            /* For now, just log that we have version definitions */
            /* Full implementation would parse the VERDEF structures */
            DPRINT1("TMABI LINUX: Library has %u version definitions\n", VerDefCount);
            Library->VersionDefinitionCount = VerDefCount;
            /* Store base address for later parsing */
            Library->VersionDefinitions = (PVER_DEF)VerDefAddr;
        }
        
        /* Read version requirements (DT_VERNEED) */
        if (VerNeedAddr != 0 && VerNeedCount > 0 && Library->StringTable != NULL)
        {
            /* For now, just log that we have version requirements */
            /* Full implementation would parse the VERNEED structures */
            DPRINT1("TMABI LINUX: Library requires %u versions\n", VerNeedCount);
            Library->VersionNeedCount = VerNeedCount;
            Library->VersionNeeds = (PVER_NEED)VerNeedAddr;
        }
        
        /* Load dependent libraries (DT_NEEDED entries) */
        if (Library->StringTable != NULL)
        {
            DynEntry = DynSection;
            while (DynEntry->d_tag != DT_NULL)
            {
                if (DynEntry->d_tag == DT_NEEDED)
                {
                    /* Get library name from string table */
                    PCHAR LibName = Library->StringTable + DynEntry->d_un.d_val;
                    DPRINT1("TMABI LINUX: Library depends on: %s\n", LibName);
                    
                    /* Construct full path for the library */
                    CHAR LibPathBuffer[256];
                    UNICODE_STRING LibPath;
                    
                    /* Try common library paths */
                    _snprintf(LibPathBuffer, sizeof(LibPathBuffer), "/lib/%s", LibName);
                    RtlCreateUnicodeStringFromAsciiz(&LibPath, LibPathBuffer);
                    
                    /* Check if already loaded */
                    BOOLEAN AlreadyLoaded = FALSE;
                    PTM_DYNLINK_CONTEXT DynContext = (PTM_DYNLINK_CONTEXT)LinuxData->DynLinkContext;
                    
                    ExAcquireFastMutex(&DynContext->Lock);
                    PLIST_ENTRY Entry;
                    for (Entry = DynContext->LoadedLibraries.Flink; 
                         Entry != &DynContext->LoadedLibraries; 
                         Entry = Entry->Flink)
                    {
                        PTM_LOADED_LIBRARY LoadedLib = CONTAINING_RECORD(Entry, TM_LOADED_LIBRARY, ListEntry);
                        if (LoadedLib->Name.Buffer != NULL)
                        {
                            /* Simple check - in production would need proper path comparison */
                            ANSI_STRING LoadedName;
                            RtlUnicodeStringToAnsiString(&LoadedName, &LoadedLib->Name, TRUE);
                            if (strstr(LoadedName.Buffer, LibName) != NULL)
                            {
                                AlreadyLoaded = TRUE;
                                RtlFreeAnsiString(&LoadedName);
                                break;
                            }
                            RtlFreeAnsiString(&LoadedName);
                        }
                    }
                    ExReleaseFastMutex(&DynContext->Lock);
                    
                    if (!AlreadyLoaded)
                    {
                        /* Load the dependent library */
                        PTM_LOADED_LIBRARY DepLib = NULL;
                        Status = TmDynLinkLoadLibrary(Process, &LibPath, &DepLib);
                        
                        if (NT_SUCCESS(Status))
                        {
                            DPRINT1("TMABI LINUX: Loaded dependent library '%s' at 0x%p\n", 
                                    LibName, DepLib->BaseAddress);
                            
                            /* Apply relocations to the dependent library */
                            Status = TmDynLinkApplyRelocations(Process, DepLib);
                            if (!NT_SUCCESS(Status))
                            {
                                DPRINT1("TMABI LINUX: Warning: Failed to relocate '%s': 0x%lx\n", 
                                        LibName, Status);
                            }
                        }
                        else
                        {
                            DPRINT1("TMABI LINUX: Warning: Failed to load dependency '%s': 0x%lx\n", 
                                    LibName, Status);
                            /* Continue anyway - symbol resolution might still work */
                        }
                    }
                    else
                    {
                        DPRINT1("TMABI LINUX: Dependency '%s' already loaded\n", LibName);
                    }
                    
                    RtlFreeUnicodeString(&LibPath);
                }
                DynEntry++;
            }
        }
    }
    
    /* Add library to the loaded libraries list */
    PTM_LINUX_PROCESS_DATA LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    if (LinuxData != NULL && LinuxData->DynLinkContext != NULL)
    {
        PTM_DYNLINK_CONTEXT DynContext = (PTM_DYNLINK_CONTEXT)LinuxData->DynLinkContext;
        ExAcquireFastMutex(&DynContext->Lock);
        InsertTailList(&DynContext->LoadedLibraries, &Library->ListEntry);
        ExReleaseFastMutex(&DynContext->Lock);
    }
    
    ExFreePoolWithTag(Phdrs, 'hLmT');
    ZwClose(ProcessHandle);
    TmfsCloseFile(LibraryFile);
    TmfsDereferenceDentry(LibraryDentry);
    
    /* Free search path if it was used */
    if (UseSearchPath && SearchPath.Buffer != NULL)
    {
        RtlFreeUnicodeString(&SearchPath);
    }
    
    *LoadedLibrary = Library;
    
    DPRINT1("TMABI LINUX: Library loaded at 0x%p, size 0x%lx\n", 
            Library->BaseAddress, Library->Size);
    
    return STATUS_SUCCESS;
}

/*
 * TmDynLinkCallInitFunction
 * 
 * Call the DT_INIT constructor function for a loaded library.
 */
NTSTATUS
TmDynLinkCallInitFunction(
    _In_ PEPROCESS Process,
    _In_ PTM_LOADED_LIBRARY Library)
{
    if (Library == NULL || Library->InitFunction == NULL)
    {
        return STATUS_SUCCESS;
    }
    
    DPRINT1("TMABI LINUX: Calling init function at 0x%p for library at 0x%p\n",
            Library->InitFunction, Library->BaseAddress);
    
    /* 
     * TODO: Actually call the init function in user mode
     * This requires creating a user-mode thread or using APC
     * For now, we defer this to process startup
     */
    
    return STATUS_SUCCESS;
}

/*
 * TmDynLinkCallFiniFunction
 * 
 * Call the DT_FINI destructor function for a loaded library.
 */
NTSTATUS
TmDynLinkCallFiniFunction(
    _In_ PEPROCESS Process,
    _In_ PTM_LOADED_LIBRARY Library)
{
    if (Library == NULL || Library->FiniFunction == NULL)
    {
        return STATUS_SUCCESS;
    }
    
    DPRINT1("TMABI LINUX: Calling fini function at 0x%p for library at 0x%p\n",
            Library->FiniFunction, Library->BaseAddress);
    
    /* TODO: Actually call the fini function in user mode */
    
    return STATUS_SUCCESS;
}

/*
 * TmDynLinkCallInitArray
 * 
 * Call the DT_INIT_ARRAY constructor functions.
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
    
    DPRINT1("TMABI LINUX: Calling init array (%llu entries) for library at 0x%p\n",
            Library->InitArraySize / sizeof(PVOID), Library->BaseAddress);
    
    /* TODO: Call each function in the init array */
    
    return STATUS_SUCCESS;
}

/*
 * TmDynLinkCallFiniArray
 * 
 * Call the DT_FINI_ARRAY destructor functions.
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
    
    DPRINT1("TMABI LINUX: Calling fini array (%llu entries) for library at 0x%p\n",
            Library->FiniArraySize / sizeof(PVOID), Library->BaseAddress);
    
    /* TODO: Call each function in the fini array (in reverse order) */
    
    return STATUS_SUCCESS;
}


/*
 * TmDynLinkRelocateLibrary
 * 
 * Apply all relocations to a loaded library and call constructors.
 */
NTSTATUS
TmDynLinkRelocateLibrary(
    _In_ PEPROCESS Process,
    _In_ PTM_LOADED_LIBRARY Library)
{
    NTSTATUS Status;
    
    /* Apply relocations */
    Status = TmDynLinkApplyRelocations(Process, Library);
    
    if (NT_SUCCESS(Status))
    {
        /* Call constructor function if present */
        Status = TmDynLinkCallInitFunction(Process, Library);
    }
    
    return Status;
}

/*
 * TmDynLinkLoadInterpreter
 * 
 * Load the dynamic linker/interpreter (ld-linux-x86-64.so.2).
 * This is similar to loading a shared library but we also need to
 * extract the entry point so we can transfer control to it.
 */
NTSTATUS
TmDynLinkLoadInterpreter(
    _In_ PEPROCESS Process,
    _In_ PUNICODE_STRING InterpreterPath,
    _Out_ PVOID *InterpreterBase,
    _Out_ PVOID *InterpreterEntry)
{
    PTM_LOADED_LIBRARY InterpreterLib = NULL;
    NTSTATUS Status;
    
    DPRINT1("TMABI LINUX: Loading interpreter '%wZ'\n", InterpreterPath);
    
    /* Load the interpreter as a shared library */
    Status = TmDynLinkLoadLibrary(Process, InterpreterPath, &InterpreterLib);
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to load interpreter: 0x%lx\n", Status);
        *InterpreterBase = NULL;
        *InterpreterEntry = NULL;
        return Status;
    }
    
    /* Read the ELF header again to get the entry point */
    PTMFS_DENTRY IntDentry;
    PTMFS_FILE IntFile;
    
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    Status = TmfsLookupPath(Superblock->Root, InterpreterPath, &IntDentry);
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: Failed to lookup interpreter: 0x%lx\n", Status);
        ExFreePoolWithTag(InterpreterLib, 'lLmT');
        *InterpreterBase = NULL;
        *InterpreterEntry = NULL;
        return Status;
    }
    
    Status = TmfsOpenFile(IntDentry, 0, &IntFile);
    if (!NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(IntDentry);
        ExFreePoolWithTag(InterpreterLib, 'lLmT');
        *InterpreterBase = NULL;
        *InterpreterEntry = NULL;
        return Status;
    }
    
    /* Read ELF header */
    typedef struct {
        unsigned char e_ident[16];
        unsigned short e_type;
        unsigned short e_machine;
        unsigned long e_version;
        unsigned long long e_entry;
    } ELF64_EHDR;
    
    ELF64_EHDR ElfHeader;
    ULONG BytesRead;
    Status = TmfsReadFile(IntFile, &ElfHeader, sizeof(ElfHeader), &BytesRead);
    
    TmfsCloseFile(IntFile);
    TmfsDereferenceDentry(IntDentry);
    
    if (!NT_SUCCESS(Status) || BytesRead != sizeof(ElfHeader))
    {
        DPRINT1("TMABI LINUX: Failed to read interpreter ELF header: 0x%lx\n", Status);
        ExFreePoolWithTag(InterpreterLib, 'lLmT');
        *InterpreterBase = NULL;
        *InterpreterEntry = NULL;
        return Status;
    }
    
    /* Calculate the actual entry point address */
    /* The entry point in the ELF header is relative to the load base */
    ULONG_PTR EntryAddr = (ULONG_PTR)InterpreterLib->BaseAddress + ElfHeader.e_entry;
    
    *InterpreterBase = InterpreterLib->BaseAddress;
    *InterpreterEntry = (PVOID)EntryAddr;
    
    DPRINT1("TMABI LINUX: Interpreter loaded at 0x%p, entry at 0x%p\n",
            *InterpreterBase, *InterpreterEntry);
    
    return STATUS_SUCCESS;
}
