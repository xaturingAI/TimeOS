/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_search.c
 * PURPOSE:         TimeOS Linux ABI - Library Search Path Support
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "../tmfs/tmfs.h"
#include "tmabi_linux_dynlink.h"
#define NDEBUG
#include <debug.h>

/*
 * Standard library search paths for Linux
 */
static CONST PCHAR TmLinuxStandardSearchPaths[] = {
    "/lib",
    "/lib64",
    "/usr/lib",
    "/usr/lib64",
    "/lib/x86_64-linux-gnu",
    "/usr/lib/x86_64-linux-gnu",
    NULL
};

/*
 * TmLinuxGetEnvVar
 * 
 * Get environment variable value from process.
 * Returns allocated string that must be freed by caller.
 */
PCHAR
TmLinuxGetEnvVar(
    _In_ PEPROCESS Process,
    _In_ PCHAR VarName)
{
    PTM_LINUX_PROCESS_DATA LinuxData;
    PCHAR Result = NULL;
    
    if (Process == NULL || VarName == NULL)
    {
        return NULL;
    }
    
    LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    if (LinuxData == NULL || LinuxData->EnvVars == NULL)
    {
        return NULL;
    }
    
    /* Search through environment variables */
    /* Format: "VAR1=value1\0VAR2=value2\0..." */
    PCHAR EnvPtr = (PCHAR)LinuxData->EnvVars;
    ULONG VarNameLen = (ULONG)strlen(VarName);
    
    while (*EnvPtr != '\0')
    {
        /* Check if this variable matches */
        if (strncmp(EnvPtr, VarName, VarNameLen) == 0 && 
            EnvPtr[VarNameLen] == '=')
        {
            /* Found it, copy the value */
            PCHAR Value = EnvPtr + VarNameLen + 1;
            ULONG ValueLen = (ULONG)strlen(Value);
            
            Result = ExAllocatePoolWithTag(NonPagedPool, ValueLen + 1, 'eLmT');
            if (Result != NULL)
            {
                RtlCopyMemory(Result, Value, ValueLen);
                Result[ValueLen] = '\0';
            }
            
            return Result;
        }
        
        /* Move to next variable */
        EnvPtr += strlen(EnvPtr) + 1;
    }
    
    return NULL;
}

/*
 * TmDynLinkSearchLibrary
 * 
 * Search for a library in LD_LIBRARY_PATH, RPATH, and standard paths.
 * Returns the full path if found, NULL otherwise.
 */
NTSTATUS
TmDynLinkSearchLibrary(
    _In_ PCHAR LibraryName,
    _Out_ PUNICODE_STRING FullPath)
{
    PTMFS_SUPERBLOCK Superblock;
    PTMFS_DENTRY FoundDentry;
    NTSTATUS Status;
    PCHAR SearchPath;
    CHAR FullPathBuffer[512];
    ANSI_STRING AnsiPath;
    ULONG i;
    PTM_LINUX_PROCESS_DATA LinuxData;
    PEPROCESS Process;
    
    DPRINT1("TMABI LINUX: Searching for library '%s'\n", LibraryName);
    
    if (LibraryName == NULL || FullPath == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    Superblock = TmfsGetSuperblock();
    if (Superblock == NULL || Superblock->Root == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }
    
    Process = PsGetCurrentProcess();
    LinuxData = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;
    
    /* Check LD_LIBRARY_PATH environment variable first */
    if (LinuxData != NULL && LinuxData->EnvVars != NULL)
    {
        PCHAR LdLibraryPath = TmLinuxGetEnvVar(Process, "LD_LIBRARY_PATH");
        if (LdLibraryPath != NULL)
        {
            DPRINT1("TMABI LINUX: Checking LD_LIBRARY_PATH: %s\n", LdLibraryPath);
            
            /* Parse colon-separated paths */
            PCHAR PathStart = LdLibraryPath;
            while (*PathStart != '\0')
            {
                PCHAR PathEnd = strchr(PathStart, ':');
                ULONG PathLen;
                
                if (PathEnd == NULL)
                {
                    PathLen = (ULONG)strlen(PathStart);
                    PathEnd = PathStart + PathLen;
                }
                else
                {
                    PathLen = (ULONG)(PathEnd - PathStart);
                }
                
                if (PathLen > 0 && PathLen < sizeof(FullPathBuffer) - 256)
                {
                    /* Construct full path */
                    _snprintf(FullPathBuffer, sizeof(FullPathBuffer), "%.*s/%s", 
                              PathLen, PathStart, LibraryName);
                    FullPathBuffer[sizeof(FullPathBuffer) - 1] = '\0';
                    
                    RtlInitAnsiString(&AnsiPath, FullPathBuffer);
                    Status = RtlAnsiStringToUnicodeString(FullPath, &AnsiPath, TRUE);
                    
                    if (NT_SUCCESS(Status))
                    {
                        Status = TmfsLookupPath(Superblock->Root, FullPath, &FoundDentry);
                        
                        if (NT_SUCCESS(Status))
                        {
                            TmfsDereferenceDentry(FoundDentry);
                            ExFreePoolWithTag(LdLibraryPath, 'eLmT');
                            DPRINT1("TMABI LINUX: Found library via LD_LIBRARY_PATH: '%wZ'\n", FullPath);
                            return STATUS_SUCCESS;
                        }
                        
                        RtlFreeUnicodeString(FullPath);
                    }
                }
                
                if (*PathEnd == '\0')
                {
                    break;
                }
                PathStart = PathEnd + 1;
            }
            
            ExFreePoolWithTag(LdLibraryPath, 'eLmT');
        }
    }
    
    /* TODO: Check RPATH/RUNPATH from executable */
    /* TODO: Check /etc/ld.so.cache */
    
    /* Search in standard paths */
    for (i = 0; TmLinuxStandardSearchPaths[i] != NULL; i++)
    {
        SearchPath = TmLinuxStandardSearchPaths[i];
        
        /* Construct full path */
        _snprintf(FullPathBuffer, sizeof(FullPathBuffer), "%s/%s", 
                  SearchPath, LibraryName);
        FullPathBuffer[sizeof(FullPathBuffer) - 1] = '\0';
        
        DPRINT1("TMABI LINUX: Trying path '%s'\n", FullPathBuffer);
        
        /* Try to find the library */
        RtlInitAnsiString(&AnsiPath, FullPathBuffer);
        Status = RtlAnsiStringToUnicodeString(FullPath, &AnsiPath, TRUE);
        
        if (!NT_SUCCESS(Status))
        {
            continue;
        }
        
        /* Check if file exists */
        Status = TmfsLookupPath(Superblock->Root, FullPath, &FoundDentry);
        
        if (NT_SUCCESS(Status))
        {
            /* Found it! */
            TmfsDereferenceDentry(FoundDentry);
            DPRINT1("TMABI LINUX: Found library at '%wZ'\n", FullPath);
            return STATUS_SUCCESS;
        }
        
        /* Not found in this path, try next */
        RtlFreeUnicodeString(FullPath);
    }
    
    /* Not found in any standard path */
    DPRINT1("TMABI LINUX: Library '%s' not found\n", LibraryName);
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/*
 * TmDynLinkParseLdSoConf
 * 
 * Parse /etc/ld.so.conf for additional library paths.
 */
NTSTATUS
TmDynLinkParseLdSoConf(
    _Out_ PCHAR **SearchPaths,
    _Out_ PULONG PathCount)
{
    /* TODO: Implement ld.so.conf parsing */
    /* This file can contain additional library search paths */
    /* and 'include' directives for other config files */
    
    *SearchPaths = NULL;
    *PathCount = 0;
    
    return STATUS_NOT_IMPLEMENTED;
}

/*
 * TmDynLinkParseLdSoCache
 * 
 * Parse /etc/ld.so.cache for fast library lookup.
 */
NTSTATUS
TmDynLinkParseLdSoCache(
    _In_ PCHAR LibraryName,
    _Out_ PUNICODE_STRING FullPath)
{
    /* TODO: Implement ld.so.cache parsing */
    /* This is a binary cache file for fast library lookup */
    /* Format is documented in glibc source code */
    
    return STATUS_NOT_IMPLEMENTED;
}
