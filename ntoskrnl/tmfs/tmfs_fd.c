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

#define TMFS_FD_INITIAL     64
#define TMFS_FD_CLOEXEC     0x1
#define TMFS_O_CLOEXEC      0x80000
#define TMFS_FD_TAG         'TfmT'
#define TMFS_FD_ARRAY_TAG   'AfmT'

/*
 * A descriptor table. It starts with TMFS_FD_INITIAL slots and doubles when
 * a descriptor past the end is needed, up to TMFS_FD_NR_OPEN. The arrays
 * move when it grows, so they are only touched under Lock. Which numbers a
 * process may use is decided by TmfsFdLimitHook (RLIMIT_NOFILE).
 */
typedef struct _TMFS_FD_TABLE {
    PTMFS_FILE *Files;
    PULONG Flags;
    ULONG Capacity;
    FAST_MUTEX Lock;
} TMFS_FD_TABLE, *PTMFS_FD_TABLE;

PTMFS_FD_LIMIT_HOOK TmfsFdLimitHook;

/* The first descriptor number a new open may not use */
static
ULONG
TmfsFdLimit(VOID)
{
    ULONG Limit = (TmfsFdLimitHook != NULL) ? TmfsFdLimitHook() : TMFS_FD_NR_OPEN;

    return min(Limit, (ULONG)TMFS_FD_NR_OPEN);
}

static
BOOLEAN
TmfsFdArrays(
    _In_ ULONG Capacity,
    _Out_ PTMFS_FILE **Files,
    _Out_ PULONG *Flags)
{
    *Files = ExAllocatePoolWithTag(NonPagedPool, Capacity * sizeof(PTMFS_FILE), TMFS_FD_ARRAY_TAG);
    *Flags = ExAllocatePoolWithTag(NonPagedPool, Capacity * sizeof(ULONG), TMFS_FD_ARRAY_TAG);
    if (*Files == NULL || *Flags == NULL)
    {
        if (*Files != NULL) ExFreePoolWithTag(*Files, TMFS_FD_ARRAY_TAG);
        if (*Flags != NULL) ExFreePoolWithTag(*Flags, TMFS_FD_ARRAY_TAG);
        return FALSE;
    }
    RtlZeroMemory(*Files, Capacity * sizeof(PTMFS_FILE));
    RtlZeroMemory(*Flags, Capacity * sizeof(ULONG));
    return TRUE;
}

/* Lock held. Make Fd a valid slot; FALSE if memory is short or Fd too big. */
static
BOOLEAN
TmfsFdTableGrowLocked(
    _Inout_ PTMFS_FD_TABLE FdTable,
    _In_ ULONG Fd)
{
    PTMFS_FILE *Files;
    PULONG Flags;
    ULONG Capacity = FdTable->Capacity;

    if (Fd < Capacity)
    {
        return TRUE;
    }
    if (Fd >= TMFS_FD_NR_OPEN)
    {
        return FALSE;
    }
    while (Capacity <= Fd)
    {
        Capacity *= 2;
    }
    Capacity = min(Capacity, (ULONG)TMFS_FD_NR_OPEN);
    if (!TmfsFdArrays(Capacity, &Files, &Flags))
    {
        return FALSE;
    }
    RtlCopyMemory(Files, FdTable->Files, FdTable->Capacity * sizeof(PTMFS_FILE));
    RtlCopyMemory(Flags, FdTable->Flags, FdTable->Capacity * sizeof(ULONG));
    ExFreePoolWithTag(FdTable->Files, TMFS_FD_ARRAY_TAG);
    ExFreePoolWithTag(FdTable->Flags, TMFS_FD_ARRAY_TAG);
    FdTable->Files = Files;
    FdTable->Flags = Flags;
    FdTable->Capacity = Capacity;
    return TRUE;
}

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

    if (FdTable == NULL)
    {
        return NULL;
    }
    ExAcquireFastMutex(&FdTable->Lock);
    File = (Fd < FdTable->Capacity) ? FdTable->Files[Fd] : NULL;
    if (File != NULL)
    {
        TmfsReferenceFile(File);
    }
    ExReleaseFastMutex(&FdTable->Lock);
    return File;
}

/* How many slots a table has (descriptors are below this) */
ULONG
TmfsFdTableCapacity(
    _In_opt_ PVOID Table)
{
    PTMFS_FD_TABLE FdTable = Table;
    ULONG Capacity;

    if (FdTable == NULL)
    {
        return 0;
    }
    ExAcquireFastMutex(&FdTable->Lock);
    Capacity = FdTable->Capacity;
    ExReleaseFastMutex(&FdTable->Lock);
    return Capacity;
}

NTSTATUS
TmfsFdTableCreate(
    _Out_ PVOID *Table)
{
    PTMFS_FD_TABLE FdTable;

    FdTable = ExAllocatePoolWithTag(NonPagedPool, sizeof(TMFS_FD_TABLE), TMFS_FD_TAG);
    if (FdTable == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(FdTable, sizeof(TMFS_FD_TABLE));
    if (!TmfsFdArrays(TMFS_FD_INITIAL, &FdTable->Files, &FdTable->Flags))
    {
        ExFreePoolWithTag(FdTable, TMFS_FD_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    FdTable->Capacity = TMFS_FD_INITIAL;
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
    if (!TmfsFdTableGrowLocked(Dst, Src->Capacity - 1))
    {
        ExReleaseFastMutex(&Src->Lock);
        TmfsFdTableDestroy(Dst);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    for (i = 0; i < Src->Capacity; i++)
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

    /* The table is no longer reachable: no lock needed */
    for (i = 0; i < FdTable->Capacity; i++)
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

    ExFreePoolWithTag(FdTable->Files, TMFS_FD_ARRAY_TAG);
    ExFreePoolWithTag(FdTable->Flags, TMFS_FD_ARRAY_TAG);
    ExFreePoolWithTag(FdTable, TMFS_FD_TAG);
}

VOID
TmfsFdTableCloseOnExec(
    _In_opt_ PVOID Table)
{
    PTMFS_FD_TABLE FdTable = (PTMFS_FD_TABLE)Table;
    PTMFS_FILE ToClose[64];
    ULONG i, Count, Next = 0;

    if (FdTable == NULL)
    {
        return;
    }

    /* In batches: files are closed without the lock held */
    do
    {
        Count = 0;
        ExAcquireFastMutex(&FdTable->Lock);
        for (i = Next; i < FdTable->Capacity && Count < RTL_NUMBER_OF(ToClose); i++)
        {
            if (FdTable->Files[i] != NULL && (FdTable->Flags[i] & TMFS_FD_CLOEXEC))
            {
                ToClose[Count++] = FdTable->Files[i];
                FdTable->Files[i] = NULL;
                FdTable->Flags[i] = 0;
            }
        }
        Next = i;
        ExReleaseFastMutex(&FdTable->Lock);

        for (i = 0; i < Count; i++)
        {
            if (TmfsFdReleaseHook != NULL)
            {
                TmfsFdReleaseHook(FdTable, ToClose[i]);
            }
            TmfsCloseFile(ToClose[i]);
        }
    } while (Count == RTL_NUMBER_OF(ToClose));
}

NTSTATUS
TmfsFdTableInstall(
    _In_ PVOID Table,
    _In_ PTMFS_FILE File,
    _In_ ULONG Fd)
{
    PTMFS_FD_TABLE FdTable = (PTMFS_FD_TABLE)Table;

    if (FdTable == NULL || Fd >= TMFS_FD_NR_OPEN)
    {
        return STATUS_INVALID_PARAMETER;
    }

    ExAcquireFastMutex(&FdTable->Lock);
    if (!TmfsFdTableGrowLocked(FdTable, Fd))
    {
        ExReleaseFastMutex(&FdTable->Lock);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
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
    ULONG i, Limit = TmfsFdLimit();

    Status = TmfsInitializeFdTable();
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    FdTable = TmfsCurrentFdTable();

    /* The lowest free number from MinFd that is below the limit (EMFILE) */
    ExAcquireFastMutex(&FdTable->Lock);
    for (i = MinFd; i < Limit; i++)
    {
        if (i >= FdTable->Capacity && !TmfsFdTableGrowLocked(FdTable, i))
        {
            ExReleaseFastMutex(&FdTable->Lock);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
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

    if (DesiredFd >= TmfsFdLimit())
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
    if (!TmfsFdTableGrowLocked(FdTable, DesiredFd))
    {
        ExReleaseFastMutex(&FdTable->Lock);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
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

    if (FdTable == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }

    ExAcquireFastMutex(&FdTable->Lock);
    if (Fd >= FdTable->Capacity)
    {
        ExReleaseFastMutex(&FdTable->Lock);
        return STATUS_INVALID_HANDLE;
    }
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

    if (FdTable == NULL)
    {
        return NULL;
    }

    ExAcquireFastMutex(&FdTable->Lock);
    File = (Fd < FdTable->Capacity) ? FdTable->Files[Fd] : NULL;
    ExReleaseFastMutex(&FdTable->Lock);

    return File;
}

NTSTATUS
TmfsGetFdFlags(
    _In_ ULONG Fd,
    _Out_ PULONG Flags)
{
    PTMFS_FD_TABLE FdTable = TmfsCurrentFdTable();
    NTSTATUS Status = STATUS_INVALID_HANDLE;

    if (FdTable == NULL)
    {
        return Status;
    }
    ExAcquireFastMutex(&FdTable->Lock);
    if (Fd < FdTable->Capacity && FdTable->Files[Fd] != NULL)
    {
        *Flags = FdTable->Flags[Fd];
        Status = STATUS_SUCCESS;
    }
    ExReleaseFastMutex(&FdTable->Lock);
    return Status;
}

NTSTATUS
TmfsSetFdFlags(
    _In_ ULONG Fd,
    _In_ ULONG Flags)
{
    PTMFS_FD_TABLE FdTable = TmfsCurrentFdTable();
    NTSTATUS Status = STATUS_INVALID_HANDLE;

    if (FdTable == NULL)
    {
        return Status;
    }
    ExAcquireFastMutex(&FdTable->Lock);
    if (Fd < FdTable->Capacity && FdTable->Files[Fd] != NULL)
    {
        FdTable->Flags[Fd] = Flags & TMFS_FD_CLOEXEC;
        Status = STATUS_SUCCESS;
    }
    ExReleaseFastMutex(&FdTable->Lock);
    return Status;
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
