/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmfs/tmfs_proc.c
 * PURPOSE:         TimeOS In-Memory Filesystem - /proc Filesystem
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
#define NDEBUG
#include <debug.h>

/*
 * TmfsCreateProcStatus
 * 
 * Create /proc/[pid]/status file content.
 */
static
NTSTATUS
TmfsCreateProcStatus(
    _In_ PEPROCESS Process,
    _Out_ PVOID *Content,
    _Out_ PULONG ContentSize)
{
    CHAR StatusBuffer[512];
    ULONG Length;
    
    if (Process == NULL || Content == NULL || ContentSize == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Format status information */
    Length = _snprintf(
        StatusBuffer,
        sizeof(StatusBuffer),
        "Name:\t%.*s\n"
        "State:\tR (running)\n"
        "Tgid:\t%lu\n"
        "Pid:\t%lu\n"
        "PPid:\t%lu\n"
        "Uid:\t0\t0\t0\t0\n"
        "Gid:\t0\t0\t0\t0\n"
        "Threads:\t1\n",
        15,  /* Max process name length */
        "process",  /* TODO: Get actual process name */
        (ULONG)(ULONG_PTR)Process->UniqueProcessId,
        (ULONG)(ULONG_PTR)Process->UniqueProcessId,
        Process->InheritedFromUniqueProcessId ? 
            (ULONG)(ULONG_PTR)Process->InheritedFromUniqueProcessId : 0
    );
    
    /* Allocate buffer */
    *Content = ExAllocatePoolWithTag(NonPagedPool, Length + 1, 'PpmT');
    if (*Content == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    RtlCopyMemory(*Content, StatusBuffer, Length);
    ((PUCHAR)*Content)[Length] = '\0';
    *ContentSize = Length;
    
    return STATUS_SUCCESS;
}

/*
 * TmfsCreateProcCmdline
 * 
 * Create /proc/[pid]/cmdline file content.
 */
static
NTSTATUS
TmfsCreateProcCmdline(
    _In_ PEPROCESS Process,
    _Out_ PVOID *Content,
    _Out_ PULONG ContentSize)
{
    CHAR CmdlineBuffer[256];
    ULONG Length;
    
    if (Process == NULL || Content == NULL || ContentSize == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* For now, just return the process name */
    Length = _snprintf(
        CmdlineBuffer,
        sizeof(CmdlineBuffer),
        "%.*s",
        15,
        "linux-app"  /* TODO: Get actual command line */
    );
    
    /* Allocate buffer */
    *Content = ExAllocatePoolWithTag(NonPagedPool, Length + 1, 'CpmT');
    if (*Content == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    RtlCopyMemory(*Content, CmdlineBuffer, Length);
    ((PUCHAR)*Content)[Length] = '\0';
    *ContentSize = Length;
    
    return STATUS_SUCCESS;
}

/*
 * TmfsCreateProcPidDirectory
 * 
 * Create /proc/[pid] directory with status and cmdline files.
 */
NTSTATUS
TmfsCreateProcPidDirectory(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY ProcDir,
    _In_ PEPROCESS Process)
{
    CHAR PidName[32];
    PTMFS_DENTRY PidDir;
    PTMFS_DENTRY StatusFile;
    PTMFS_DENTRY CmdlineFile;
    PTMFS_INODE StatusInode;
    PTMFS_INODE CmdlineInode;
    PVOID Content;
    ULONG ContentSize;
    NTSTATUS Status;
    
    /* Format PID as string */
    _snprintf(PidName, sizeof(PidName), "%lu",
              (ULONG)(ULONG_PTR)Process->UniqueProcessId);
    
    /* Create PID directory */
    Status = TmfsCreateDirectory(
        ProcDir,
        PidName,
        (ULONG)strlen(PidName),
        0555,
        &PidDir
    );
    
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    
    /* Create status file */
    Status = TmfsCreateProcStatus(Process, &Content, &ContentSize);
    if (NT_SUCCESS(Status))
    {
        StatusInode = TmfsCreateInode(Superblock, TMFS_FILE_REGULAR, 0444);
        if (StatusInode != NULL)
        {
            StatusInode->Data = Content;
            StatusInode->DataSize = ContentSize;
            StatusInode->Size = ContentSize;
            
            StatusFile = TmfsCreateDentry(
                "status",
                6,
                StatusInode,
                PidDir
            );
            
            if (StatusFile != NULL)
            {
                TmfsAddDentry(PidDir, StatusFile);
                TmfsDereferenceDentry(StatusFile);   /* the directory now holds its own reference */
            }
            else
            {
                TmfsDereferenceInode(StatusInode);
            }
        }
    }
    
    /* Create cmdline file */
    Status = TmfsCreateProcCmdline(Process, &Content, &ContentSize);
    if (NT_SUCCESS(Status))
    {
        CmdlineInode = TmfsCreateInode(Superblock, TMFS_FILE_REGULAR, 0444);
        if (CmdlineInode != NULL)
        {
            CmdlineInode->Data = Content;
            CmdlineInode->DataSize = ContentSize;
            CmdlineInode->Size = ContentSize;
            
            CmdlineFile = TmfsCreateDentry(
                "cmdline",
                7,
                CmdlineInode,
                PidDir
            );
            
            if (CmdlineFile != NULL)
            {
                TmfsAddDentry(PidDir, CmdlineFile);
                TmfsDereferenceDentry(CmdlineFile);  /* the directory now holds its own reference */
            }
            else
            {
                TmfsDereferenceInode(CmdlineInode);
            }
        }
    }
    
    return STATUS_SUCCESS;
}

/*
 * TmfsCreateProcFilesystem
 * 
 * Create the /proc filesystem with process information.
 */
NTSTATUS
TmfsCreateProcFilesystem(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY Root)
{
    PTMFS_DENTRY ProcDir;
    NTSTATUS Status;
    
    DPRINT1("TMFS: Creating /proc filesystem\n");
    
    /* Create /proc directory */
    Status = TmfsCreateDirectory(
        Root,
        "proc",
        4,
        0555,
        &ProcDir
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /proc directory: 0x%lx\n", Status);
        return Status;
    }
    
    /* Create /proc/self symlink (points to current process) */
    /* TODO: Implement symlink support */
    
    /* TODO: Enumerate all processes and create /proc/[pid] directories */
    /* For now, just create a placeholder */
    
    DPRINT1("TMFS: /proc filesystem created successfully\n");
    
    return STATUS_SUCCESS;
}
