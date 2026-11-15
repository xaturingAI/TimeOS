/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmfs/tmfs_fd.c
 * PURPOSE:         TimeOS In-Memory Filesystem - File Descriptor Management
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
#ifdef ENABLE_TM_LINUX_ABI
#include <internal/tmabi.h>
#endif
#define NDEBUG
#include <debug.h>

#define TMFS_MAX_FDS        256
#define TMFS_FD_CLOEXEC     0x1
#define TMFS_O_CLOEXEC      0x80000
typedef struct _TMFS_FD_TABLE {
    PTMFS_FILE Files[TMFS_MAX_FDS];
    ULONG Flags[TMFS_MAX_FDS];
    FAST_MUTEX Lock;
} TMFS_FD_TABLE, *PTMFS_FD_TABLE;

#ifndef ENABLE_TM_LINUX_ABI
static PTMFS_FD_TABLE TmfsFallbackFdTable = NULL;
#endif

PTMFS_FD_RELEASE_HOOK TmfsFdReleaseHook;

static
PVOID *
TmfsCurrentFdTableSlot(VOID)
{
#ifdef ENABLE_TM_LINUX_ABI
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA Data = (PTM_LINUX_PROCESS_DATA)Process->AbiProcessData;

    if (Process->AbiPersonality == NULL ||
        Process->AbiPersonality->Id != TM_ABI_ID_LINUX ||
        Data == NULL)
    {
        return NULL;
    }
    return &Data->FdTable;
#else
    return (PVOID *)&TmfsFallbackFdTable;
#endif
}

static
PTMFS_FD_TABLE
TmfsCurrentFdTable(VOID)
{
    PVOID *Slot = TmfsCurrentFdTableSlot();
    return Slot ? (PTMFS_FD_TABLE)*Slot : NULL;
}

VOID
TmfsReferenceFile(
    _In_ PTMFS_FILE File)
{
    InterlockedIncrement(&File->RefCount);
}

/* The file at Fd in a given table, referenced (TmfsCloseFile drops it) */
PTMFS_FILE
TmfsFdTableGetFile(
    _In_opt_ PVOID Table,
    _In_ ULONG Fd)
{
    PTMFS_FD_TABLE FdTable = Table;
    PTMFS_FILE File;

    if (FdTable == NULL || Fd >= TMFS_MAX_FDS)
    {
        return NULL;
    }
    ExAcquireFastMutex(&FdTable->Lock);
    File = FdTable->Files[Fd];
    if (File != NULL)
    {
        TmfsReferenceFile(File);
    }
    ExReleaseFastMutex(&FdTable->Lock);
    return File;
}

NTSTATUS
TmfsFdTableCreate(
    _Out_ PVOID *Table)
{
    PTMFS_FD_TABLE FdTable;

    FdTable = ExAllocatePoolWithTag(NonPagedPool, sizeof(TMFS_FD_TABLE), 'TfmT');
    if (FdTable == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(FdTable, sizeof(TMFS_FD_TABLE));
    ExInitializeFastMutex(&FdTable->Lock);
    *Table = FdTable;
    return STATUS_SUCCESS;
}

NTSTATUS
TmfsFdTableClone(
    _In_ PVOID Source,
    _Out_ PVOID *Table)
{
    PTMFS_FD_TABLE Src = (PTMFS_FD_TABLE)Source;
    PTMFS_FD_TABLE Dst;
    NTSTATUS Status;
    ULONG i;

    Status = TmfsFdTableCreate((PVOID *)&Dst);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    ExAcquireFastMutex(&Src->Lock);
    for (i = 0; i < TMFS_MAX_FDS; i++)
    {
        if (Src->Files[i] != NULL)
        {
            TmfsReferenceFile(Src->Files[i]);
            Dst->Files[i] = Src->Files[i];
            Dst->Flags[i] = Src->Flags[i];
        }
    }
    ExReleaseFastMutex(&Src->Lock);

    *Table = Dst;
    return STATUS_SUCCESS;
}

VOID
TmfsFdTableDestroy(
    _In_opt_ PVOID Table)
{
    PTMFS_FD_TABLE FdTable = (PTMFS_FD_TABLE)Table;
    ULONG i;

    if (FdTable == NULL)
    {
        return;
    }

    for (i = 0; i < TMFS_MAX_FDS; i++)
    {
        if (FdTable->Files[i] != NULL)
        {
            if (TmfsFdReleaseHook != NULL)
            {
                TmfsFdReleaseHook(FdTable, FdTable->Files[i]);
            }
            TmfsCloseFile(FdTable->Files[i]);
            FdTable->Files[i] = NULL;
        }
    }

    ExFreePoolWithTag(FdTable, 'TfmT');
}

VOID
TmfsFdTableCloseOnExec(
    _In_opt_ PVOID Table)
{
    PTMFS_FD_TABLE FdTable = (PTMFS_FD_TABLE)Table;
    PTMFS_FILE ToClose[TMFS_MAX_FDS];
    ULONG i, Count = 0;

    if (FdTable == NULL)
    {
        return;
    }

    ExAcquireFastMutex(&FdTable->Lock);
    for (i = 0; i < TMFS_MAX_FDS; i++)
    {
        if (FdTable->Files[i] != NULL && (FdTable->Flags[i] & TMFS_FD_CLOEXEC))
        {
            ToClose[Count++] = FdTable->Files[i];
            FdTable->Files[i] = NULL;
            FdTable->Flags[i] = 0;
        }
    }
    ExReleaseFastMutex(&FdTable->Lock);

    for (i = 0; i < Count; i++)
    {
        if (TmfsFdReleaseHook != NULL)
        {
            TmfsFdReleaseHook(FdTable, ToClose[i]);
        }
        TmfsCloseFile(ToClose[i]);
    }
}

NTSTATUS
TmfsFdTableInstall(
    _In_ PVOID Table,
    _In_ PTMFS_FILE File,
    _In_ ULONG Fd)
{
    PTMFS_FD_TABLE FdTable = (PTMFS_FD_TABLE)Table;

    if (FdTable == NULL || Fd >= TMFS_MAX_FDS)
    {
        return STATUS_INVALID_PARAMETER;
    }

    ExAcquireFastMutex(&FdTable->Lock);
    if (FdTable->Files[Fd] != NULL)
    {
        ExReleaseFastMutex(&FdTable->Lock);
        return STATUS_OBJECT_NAME_COLLISION;
    }
    FdTable->Files[Fd] = File;
    FdTable->Flags[Fd] = 0;
    ExReleaseFastMutex(&FdTable->Lock);
    return STATUS_SUCCESS;
}

NTSTATUS
TmfsInitializeFdTable(VOID)
{
    PVOID *Slot = TmfsCurrentFdTableSlot();

    if (Slot == NULL)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (*Slot != NULL)
    {
        return STATUS_SUCCESS;
    }
    return TmfsFdTableCreate(Slot);
}

NTSTATUS
TmfsAllocateFd(
    _In_ PTMFS_FILE File,
    _In_ ULONG Flags,
    _Out_ PULONG Fd)
{
    return TmfsAllocateFdFrom(File, Flags, 0, Fd);
}

NTSTATUS
TmfsAllocateFdFrom(
    _In_ PTMFS_FILE File,
    _In_ ULONG Flags,
    _In_ ULONG MinFd,
    _Out_ PULONG Fd)
{
    PTMFS_FD_TABLE FdTable;
    NTSTATUS Status;
    ULONG i;

    Status = TmfsInitializeFdTable();
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    FdTable = TmfsCurrentFdTable();

    ExAcquireFastMutex(&FdTable->Lock);
    for (i = MinFd; i < TMFS_MAX_FDS; i++)
    {
        if (FdTable->Files[i] == NULL)
        {
            FdTable->Files[i] = File;
            FdTable->Flags[i] = (Flags & TMFS_O_CLOEXEC) ? TMFS_FD_CLOEXEC : 0;
            ExReleaseFastMutex(&FdTable->Lock);
            *Fd = i;
            DPRINT("TMFS: Allocated fd %lu\n", i);
            return STATUS_SUCCESS;
        }
    }
    ExReleaseFastMutex(&FdTable->Lock);

    return STATUS_TOO_MANY_OPENED_FILES;
}

NTSTATUS
TmfsAllocateFdAt(
    _In_ PTMFS_FILE File,
    _In_ ULONG Flags,
    _In_ ULONG DesiredFd,
    _Out_ PULONG Fd)
{
    PTMFS_FD_TABLE FdTable;
    NTSTATUS Status;

    if (DesiredFd >= TMFS_MAX_FDS)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Status = TmfsInitializeFdTable();
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    FdTable = TmfsCurrentFdTable();

    ExAcquireFastMutex(&FdTable->Lock);
    if (FdTable->Files[DesiredFd] != NULL)
    {
        ExReleaseFastMutex(&FdTable->Lock);
        return STATUS_OBJECT_NAME_COLLISION;
    }
    FdTable->Files[DesiredFd] = File;
    FdTable->Flags[DesiredFd] = (Flags & TMFS_O_CLOEXEC) ? TMFS_FD_CLOEXEC : 0;
    ExReleaseFastMutex(&FdTable->Lock);

    *Fd = DesiredFd;
    return STATUS_SUCCESS;
}

NTSTATUS
TmfsFreeFd(
    _In_ ULONG Fd)
{
    PTMFS_FD_TABLE FdTable = TmfsCurrentFdTable();
    PTMFS_FILE File;

    if (FdTable == NULL || Fd >= TMFS_MAX_FDS)
    {
        return STATUS_INVALID_HANDLE;
    }

    ExAcquireFastMutex(&FdTable->Lock);
    File = FdTable->Files[Fd];
    FdTable->Files[Fd] = NULL;
    FdTable->Flags[Fd] = 0;
    ExReleaseFastMutex(&FdTable->Lock);

    if (File == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }

    if (TmfsFdReleaseHook != NULL)
    {
        TmfsFdReleaseHook(FdTable, File);
    }
    TmfsCloseFile(File);
    return STATUS_SUCCESS;
}

PTMFS_FILE
TmfsGetFileFromFd(
    _In_ ULONG Fd)
{
    PTMFS_FD_TABLE FdTable = TmfsCurrentFdTable();
    PTMFS_FILE File;

    if (FdTable == NULL || Fd >= TMFS_MAX_FDS)
    {
        return NULL;
    }

    ExAcquireFastMutex(&FdTable->Lock);
    File = FdTable->Files[Fd];
    ExReleaseFastMutex(&FdTable->Lock);

    return File;
}

NTSTATUS
TmfsGetFdFlags(
    _In_ ULONG Fd,
    _Out_ PULONG Flags)
{
    PTMFS_FD_TABLE FdTable = TmfsCurrentFdTable();

    if (FdTable == NULL || Fd >= TMFS_MAX_FDS || FdTable->Files[Fd] == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }
    *Flags = FdTable->Flags[Fd];
    return STATUS_SUCCESS;
}

NTSTATUS
TmfsSetFdFlags(
    _In_ ULONG Fd,
    _In_ ULONG Flags)
{
    PTMFS_FD_TABLE FdTable = TmfsCurrentFdTable();

    if (FdTable == NULL || Fd >= TMFS_MAX_FDS || FdTable->Files[Fd] == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }
    FdTable->Flags[Fd] = Flags & TMFS_FD_CLOEXEC;
    return STATUS_SUCCESS;
}

NTSTATUS
TmfsCopyFdTable(
    _In_ PEPROCESS ChildProcess)
{
#ifdef ENABLE_TM_LINUX_ABI
    PTM_LINUX_PROCESS_DATA ChildData = (PTM_LINUX_PROCESS_DATA)ChildProcess->AbiProcessData;
    PTMFS_FD_TABLE Parent = TmfsCurrentFdTable();

    if (ChildData == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    ChildData->FdTable = NULL;
    if (Parent == NULL)
    {
        return TmfsFdTableCreate(&ChildData->FdTable);
    }
    return TmfsFdTableClone(Parent, &ChildData->FdTable);
#else
    UNREFERENCED_PARAMETER(ChildProcess);
    return STATUS_NOT_SUPPORTED;
#endif
}

VOID
TmfsCleanupFdTable(VOID)
{
    PVOID *Slot = TmfsCurrentFdTableSlot();
    PVOID Table;

    if (Slot == NULL)
    {
        return;
    }
    Table = InterlockedExchangePointer(Slot, NULL);
    TmfsFdTableDestroy(Table);
}
