/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmfs/tmfs_mount.c
 * PURPOSE:         TimeOS In-Memory Filesystem - mount namespaces (TmNs):
 *                  the mount table of a namespace, bind mounts, filesystem
 *                  instances, moving and removing mounts, and the paths a
 *                  process sees through its namespace and root
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/linux-fs-breadth.md section 4 (approved 2026-11-14).
 */

#include "tmfs.h"
#define NDEBUG
#include <debug.h>

#define TMNS_TAG            'sNmT'
#define TMNS_MAX_DEPTH      8

PTMFS_VIEW_HOOK TmfsViewHook;

static FAST_MUTEX TmNsInitialLock;
static PTMNS_NAMESPACE TmNsInitialNamespace;
static LONG TmNsNextId = 1;
static BOOLEAN TmNsReady;

static
VOID
TmNsCopyString(
    _Out_writes_(Size) PCHAR Destination,
    _In_ ULONG Size,
    _In_opt_ PCSTR Source)
{
    ULONG i = 0;

    if (Source != NULL)
    {
        for (; i + 1 < Size && Source[i] != '\0'; i++)
        {
            Destination[i] = Source[i];
        }
    }
    Destination[i] = '\0';
}

static
PTMNS_MOUNT
TmNsAllocateMount(VOID)
{
    PTMNS_MOUNT Mount = ExAllocatePoolWithTag(PagedPool, sizeof(*Mount), TMNS_TAG);

    if (Mount != NULL)
    {
        RtlZeroMemory(Mount, sizeof(*Mount));
        Mount->Id = (ULONG)InterlockedIncrement(&TmNsNextId);
    }
    return Mount;
}

static
VOID
TmNsFreeMount(
    _In_ PTMNS_MOUNT Mount)
{
    if (Mount->MountPoint != NULL)
    {
        if (!Mount->ListingOnly)
        {
            InterlockedDecrement(&Mount->MountPoint->MountCount);
        }
        TmfsDereferenceDentry(Mount->MountPoint);
    }
    if (Mount->Root != NULL)
    {
        TmfsDereferenceDentry(Mount->Root);
    }
    ExFreePoolWithTag(Mount, TMNS_TAG);
}

static
PTMNS_MOUNT
TmNsAddListing(
    _Inout_ PTMNS_NAMESPACE Ns,
    _In_ ULONG ParentId,
    _In_ PCSTR Path,
    _In_ PCSTR FsType,
    _In_ PCSTR Source,
    _In_ PCSTR Options,
    _In_ PCSTR SuperOptions)
{
    PTMNS_MOUNT Mount = TmNsAllocateMount();

    if (Mount == NULL)
    {
        return NULL;
    }
    Mount->ListingOnly = TRUE;
    Mount->ParentId = ParentId ? ParentId : Mount->Id;
    Mount->Propagation = TMNS_PROPAGATION_SHARED;
    TmNsCopyString(Mount->Path, sizeof(Mount->Path), Path);
    TmNsCopyString(Mount->FsRoot, sizeof(Mount->FsRoot), "/");
    TmNsCopyString(Mount->FsType, sizeof(Mount->FsType), FsType);
    TmNsCopyString(Mount->Source, sizeof(Mount->Source), Source);
    TmNsCopyString(Mount->Options, sizeof(Mount->Options), Options);
    TmNsCopyString(Mount->SuperOptions, sizeof(Mount->SuperOptions), SuperOptions);
    InsertTailList(&Ns->Mounts, &Mount->Entry);
    return Mount;
}

static
PTMNS_NAMESPACE
TmNsAllocateNamespace(
    _In_ PTMFS_DENTRY Root)
{
    PTMNS_NAMESPACE Ns = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Ns), TMNS_TAG);

    if (Ns != NULL)
    {
        RtlZeroMemory(Ns, sizeof(*Ns));
        Ns->RefCount = 1;
        ExInitializeFastMutex(&Ns->Lock);
        InitializeListHead(&Ns->Mounts);
        Ns->Root = TmfsReferenceDentry(Root);
    }
    return Ns;
}

PTMNS_NAMESPACE
TmNsInitial(VOID)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMNS_NAMESPACE Ns;

    if (!TmNsReady)
    {
        return NULL;
    }
    ExAcquireFastMutex(&TmNsInitialLock);
    Ns = TmNsInitialNamespace;
    if (Ns == NULL && Superblock != NULL && Superblock->Root != NULL)
    {
        Ns = TmNsAllocateNamespace(Superblock->Root);
        if (Ns != NULL)
        {
            PTMNS_MOUNT Root = TmNsAddListing(Ns, 0, "/", "tmpfs", "rootfs", "rw,noatime", "rw");
            ULONG RootId = (Root != NULL) ? Root->Id : 1;
            PTMNS_MOUNT Dev;

            TmNsAddListing(Ns, RootId, "/proc", "proc", "proc", "rw,nosuid,nodev,noexec,noatime", "rw");
            TmNsAddListing(Ns, RootId, "/sys", "sysfs", "sysfs", "rw,nosuid,nodev,noexec,noatime", "rw");
            Dev = TmNsAddListing(Ns, RootId, "/dev", "devtmpfs", "devtmpfs", "rw,nosuid,noatime", "rw,mode=755");
            TmNsAddListing(Ns, Dev ? Dev->Id : RootId, "/dev/pts", "devpts", "devpts", "rw,nosuid,noexec,noatime",
                           "rw,mode=620,ptmxmode=666");
            TmNsAddListing(Ns, Dev ? Dev->Id : RootId, "/dev/shm", "tmpfs", "tmpfs", "rw,nosuid,nodev,noatime",
                           "rw");
            TmNsInitialNamespace = Ns;
        }
    }
    if (Ns != NULL)
    {
        InterlockedIncrement(&Ns->RefCount);
    }
    ExReleaseFastMutex(&TmNsInitialLock);
    return Ns;
}

VOID
TmNsInitialize(VOID)
{
    ExInitializeFastMutex(&TmNsInitialLock);
    TmNsReady = TRUE;
}

VOID
TmNsReference(
    _In_ PTMNS_NAMESPACE Ns)
{
    InterlockedIncrement(&Ns->RefCount);
}

VOID
TmNsRelease(
    _In_opt_ PTMNS_NAMESPACE Ns)
{
    if (Ns == NULL || InterlockedDecrement(&Ns->RefCount) != 0)
    {
        return;
    }
    while (!IsListEmpty(&Ns->Mounts))
    {
        TmNsFreeMount(CONTAINING_RECORD(RemoveHeadList(&Ns->Mounts), TMNS_MOUNT, Entry));
    }
    TmfsDereferenceDentry(Ns->Root);
    ExFreePoolWithTag(Ns, TMNS_TAG);
}

NTSTATUS
TmNsCopy(
    _In_ PTMNS_NAMESPACE Source,
    _Out_ PTMNS_NAMESPACE *Copy)
{
    PTMNS_NAMESPACE Ns;
    PLIST_ENTRY Entry;
    NTSTATUS Status = STATUS_SUCCESS;

    *Copy = NULL;
    ExAcquireFastMutex(&Source->Lock);
    Ns = TmNsAllocateNamespace(Source->Root);
    if (Ns == NULL)
    {
        ExReleaseFastMutex(&Source->Lock);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    for (Entry = Source->Mounts.Flink; Entry != &Source->Mounts; Entry = Entry->Flink)
    {
        PTMNS_MOUNT From = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);
        PTMNS_MOUNT To = ExAllocatePoolWithTag(PagedPool, sizeof(*To), TMNS_TAG);

        if (To == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        RtlCopyMemory(To, From, sizeof(*To));
        if (To->MountPoint != NULL)
        {
            TmfsReferenceDentry(To->MountPoint);
            if (!To->ListingOnly)
            {
                InterlockedIncrement(&To->MountPoint->MountCount);
            }
        }
        if (To->Root != NULL)
        {
            TmfsReferenceDentry(To->Root);
        }
        InsertTailList(&Ns->Mounts, &To->Entry);
    }
    ExReleaseFastMutex(&Source->Lock);
    if (!NT_SUCCESS(Status))
    {
        TmNsRelease(Ns);
        return Status;
    }
    *Copy = Ns;
    return STATUS_SUCCESS;
}

static
PTMNS_MOUNT
TmNsTopMountOnLocked(
    _In_ PTMNS_NAMESPACE Ns,
    _In_ PTMFS_DENTRY MountPoint)
{
    PLIST_ENTRY Entry;

    for (Entry = Ns->Mounts.Blink; Entry != &Ns->Mounts; Entry = Entry->Blink)
    {
        PTMNS_MOUNT Mount = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);

        if (!Mount->ListingOnly && Mount->MountPoint == MountPoint)
        {
            return Mount;
        }
    }
    return NULL;
}

static
PTMNS_MOUNT
TmNsTopMountOfRootLocked(
    _In_ PTMNS_NAMESPACE Ns,
    _In_ PTMFS_DENTRY Root)
{
    PLIST_ENTRY Entry;

    for (Entry = Ns->Mounts.Blink; Entry != &Ns->Mounts; Entry = Entry->Blink)
    {
        PTMNS_MOUNT Mount = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);

        if (!Mount->ListingOnly && Mount->Root == Root)
        {
            return Mount;
        }
    }
    return NULL;
}

PTMFS_DENTRY
TmNsCross(
    _In_opt_ PTMNS_NAMESPACE Ns,
    _In_ PTMFS_DENTRY Dentry,
    _Out_opt_ PTMFS_DENTRY *CrossedFrom)
{
    PTMFS_DENTRY Current = Dentry;
    ULONG Depth;

    if (CrossedFrom != NULL)
    {
        *CrossedFrom = NULL;
    }
    if (Ns == NULL || Dentry->MountCount == 0)
    {
        return NULL;
    }
    ExAcquireFastMutex(&Ns->Lock);
    for (Depth = 0; Depth < TMNS_MAX_DEPTH && Current->MountCount != 0; Depth++)
    {
        PTMNS_MOUNT Mount = TmNsTopMountOnLocked(Ns, Current);

        if (Mount == NULL || Mount->Root == Current)
        {
            break;
        }
        if (CrossedFrom != NULL && *CrossedFrom == NULL)
        {
            *CrossedFrom = Current;
        }
        Current = Mount->Root;
    }
    if (Current != Dentry)
    {
        TmfsReferenceDentry(Current);
        if (CrossedFrom != NULL && *CrossedFrom != NULL)
        {
            TmfsReferenceDentry(*CrossedFrom);
        }
    }
    ExReleaseFastMutex(&Ns->Lock);
    return (Current != Dentry) ? Current : NULL;
}

static
BOOLEAN
TmNsPlainReaches(
    _In_ PTMFS_DENTRY Dentry,
    _In_ PTMFS_DENTRY Root)
{
    ULONG Depth;

    for (Depth = 0; Dentry != NULL && Depth < 4096; Depth++, Dentry = Dentry->Parent)
    {
        if (Dentry == Root)
        {
            return TRUE;
        }
    }
    return FALSE;
}

PTMFS_DENTRY
TmNsViewParent(
    _In_opt_ PTMNS_NAMESPACE Ns,
    _In_ PTMFS_DENTRY ViewRoot,
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_DENTRY Current = Dentry;
    ULONG Depth;

    if (Ns != NULL)
    {
        ExAcquireFastMutex(&Ns->Lock);
    }
    for (Depth = 0; Depth < TMNS_MAX_DEPTH; Depth++)
    {
        PTMNS_MOUNT Mount = NULL;

        if (Current == ViewRoot)
        {
            break;
        }
        if (Ns != NULL && !TmNsPlainReaches(Current, ViewRoot))
        {
            Mount = TmNsTopMountOfRootLocked(Ns, Current);
        }
        if (Mount != NULL && Mount->MountPoint != NULL)
        {
            Current = Mount->MountPoint;
            continue;
        }
        if (Current->Parent != NULL)
        {
            Current = Current->Parent;
        }
        break;
    }
    TmfsReferenceDentry(Current);
    if (Ns != NULL)
    {
        ExReleaseFastMutex(&Ns->Lock);
    }
    return Current;
}

static
BOOLEAN
TmNsPathLocked(
    _In_opt_ PTMNS_NAMESPACE Ns,
    _In_ PTMFS_DENTRY ViewRoot,
    _In_ PTMFS_DENTRY Dentry,
    _Out_writes_(Size) PCHAR Path,
    _In_ ULONG Size,
    _In_ ULONG Depth)
{
    PTMFS_DENTRY Names[64], Walk;
    ULONG Count = 0, Pos = 0, i;

    for (Walk = Dentry; Walk != NULL && Walk != ViewRoot && Count < 64; Walk = Walk->Parent)
    {
        Names[Count++] = Walk;
    }
    if (Walk != ViewRoot)
    {
        if (Ns == NULL || Depth >= TMNS_MAX_DEPTH)
        {
            return FALSE;
        }
        for (Walk = Dentry, Count = 0; Walk != NULL && Count < 64; Walk = Walk->Parent, Count++)
        {
            PLIST_ENTRY Entry;

            Names[Count] = Walk;
            for (Entry = Ns->Mounts.Blink; Entry != &Ns->Mounts; Entry = Entry->Blink)
            {
                PTMNS_MOUNT Mount = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);

                if (Mount->ListingOnly || Mount->Root != Walk || Mount->MountPoint == NULL)
                {
                    continue;
                }
                if (TmNsPathLocked(Ns, ViewRoot, Mount->MountPoint, Path, Size, Depth + 1))
                {
                    Pos = (ULONG)strlen(Path);
                    if (Pos == 1)
                    {
                        Pos = 0;
                    }
                    Count++;
                    goto Append;
                }
            }
        }
        return FALSE;
    }
    if (Count == 0)
    {
        if (Size < 2)
        {
            return FALSE;
        }
        Path[0] = '/';
        Path[1] = '\0';
        return TRUE;
    }
    Count++;
Append:
    for (i = Count - 1; i > 0; i--)
    {
        PTMFS_DENTRY Name = Names[i - 1];

        if (Pos + 1 + Name->NameLength + 1 > Size)
        {
            return FALSE;
        }
        Path[Pos++] = '/';
        RtlCopyMemory(Path + Pos, Name->Name, Name->NameLength);
        Pos += Name->NameLength;
    }
    if (Pos == 0)
    {
        Path[Pos++] = '/';
    }
    Path[Pos] = '\0';
    return TRUE;
}

BOOLEAN
TmNsDentryPath(
    _In_opt_ PTMNS_NAMESPACE Ns,
    _In_ PTMFS_DENTRY ViewRoot,
    _In_ PTMFS_DENTRY Dentry,
    _Out_writes_(Size) PCHAR Path,
    _In_ ULONG Size)
{
    BOOLEAN Found;

    if (Size == 0)
    {
        return FALSE;
    }
    if (Ns != NULL)
    {
        ExAcquireFastMutex(&Ns->Lock);
    }
    Found = TmNsPathLocked(Ns, ViewRoot, Dentry, Path, Size, 0);
    if (Ns != NULL)
    {
        ExReleaseFastMutex(&Ns->Lock);
    }
    if (!Found)
    {
        Path[0] = '\0';
    }
    return Found;
}

BOOLEAN
TmNsContextPath(
    _In_opt_ PTMNS_NAMESPACE Ns,
    _In_ PTMFS_DENTRY ViewRoot,
    _In_opt_ PCTMFS_MOUNT_CONTEXT Context,
    _In_ PTMFS_DENTRY Dentry,
    _Out_writes_(Size) PCHAR Path,
    _In_ ULONG Size)
{
    PTMFS_DENTRY Names[64], Walk;
    ULONG Count = 0, Pos, i;

    if (Context == NULL || Context->Root == NULL || Context->MountPoint == NULL ||
        !TmNsPlainReaches(Dentry, Context->Root))
    {
        return TmNsDentryPath(Ns, ViewRoot, Dentry, Path, Size);
    }
    for (Walk = Dentry; Walk != Context->Root && Count < 64; Walk = Walk->Parent)
    {
        Names[Count++] = Walk;
    }
    if (Walk != Context->Root || !TmNsDentryPath(Ns, ViewRoot, Context->MountPoint, Path, Size))
    {
        return TmNsDentryPath(Ns, ViewRoot, Dentry, Path, Size);
    }
    Pos = (ULONG)strlen(Path);
    if (Pos == 1)
    {
        Pos = 0;
    }
    for (i = Count; i > 0; i--)
    {
        PTMFS_DENTRY Name = Names[i - 1];

        if (Pos + 1 + Name->NameLength + 1 > Size)
        {
            Path[0] = '\0';
            return FALSE;
        }
        Path[Pos++] = '/';
        RtlCopyMemory(Path + Pos, Name->Name, Name->NameLength);
        Pos += Name->NameLength;
    }
    if (Pos == 0)
    {
        Path[Pos++] = '/';
    }
    Path[Pos] = '\0';
    return TRUE;
}

static
BOOLEAN
TmNsIsUnder(
    _In_ PCSTR Path,
    _In_ PCSTR Prefix,
    _In_ BOOLEAN Strict)
{
    SIZE_T Length = strlen(Prefix);

    if (Length == 1 && Prefix[0] == '/')
    {
        return !Strict || Path[1] != '\0';
    }
    if (strncmp(Path, Prefix, Length) != 0)
    {
        return FALSE;
    }
    if (Path[Length] == '\0')
    {
        return !Strict;
    }
    return Path[Length] == '/';
}

static
PTMNS_MOUNT
TmNsContainingLocked(
    _In_ PTMNS_NAMESPACE Ns,
    _In_ PCSTR Path)
{
    PTMNS_MOUNT Best = NULL;
    PLIST_ENTRY Entry;

    for (Entry = Ns->Mounts.Flink; Entry != &Ns->Mounts; Entry = Entry->Flink)
    {
        PTMNS_MOUNT Mount = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);

        if (TmNsIsUnder(Path, Mount->Path, FALSE) &&
            (Best == NULL || strlen(Mount->Path) >= strlen(Best->Path)))
        {
            Best = Mount;
        }
    }
    return Best;
}

static
PTMNS_MOUNT
TmNsExactLocked(
    _In_ PTMNS_NAMESPACE Ns,
    _In_ PCSTR Path)
{
    PLIST_ENTRY Entry;

    for (Entry = Ns->Mounts.Blink; Entry != &Ns->Mounts; Entry = Entry->Blink)
    {
        PTMNS_MOUNT Mount = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);

        if (strcmp(Mount->Path, Path) == 0)
        {
            return Mount;
        }
    }
    return NULL;
}

NTSTATUS
TmNsAdd(
    _Inout_ PTMNS_NAMESPACE Ns,
    _In_ PTMFS_DENTRY MountPoint,
    _In_ PCSTR TargetPath,
    _In_ PTMFS_DENTRY Root,
    _In_opt_ PCSTR SourcePath,
    _In_ BOOLEAN Recursive,
    _In_ PCTMNS_MOUNT_INFO Info)
{
    PTMNS_MOUNT Mount, Parent, Source;
    PLIST_ENTRY Entry, Last;
    BOOLEAN HaveSource = (SourcePath != NULL && SourcePath[0] == '/');

    Mount = TmNsAllocateMount();
    if (Mount == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Mount->MountPoint = TmfsReferenceDentry(MountPoint);
    Mount->Root = TmfsReferenceDentry(Root);
    Mount->Flags = Info->Flags;
    Mount->Propagation = TMNS_PROPAGATION_PRIVATE;
    TmNsCopyString(Mount->Path, sizeof(Mount->Path), TargetPath);
    TmNsCopyString(Mount->Options, sizeof(Mount->Options), Info->Options);
    TmNsCopyString(Mount->Source, sizeof(Mount->Source), Info->Source);

    ExAcquireFastMutex(&Ns->Lock);
    Parent = TmNsContainingLocked(Ns, TargetPath);
    Mount->ParentId = (Parent != NULL) ? Parent->Id : Mount->Id;
    Source = (HaveSource && Info->FsType == NULL) ? TmNsContainingLocked(Ns, SourcePath) : NULL;
    if (Info->FsType != NULL)
    {
        TmNsCopyString(Mount->FsType, sizeof(Mount->FsType), Info->FsType);
        TmNsCopyString(Mount->FsRoot, sizeof(Mount->FsRoot), "/");
        TmNsCopyString(Mount->SuperOptions, sizeof(Mount->SuperOptions), Info->SuperOptions);
    }
    else if (Source != NULL)
    {
        SIZE_T Skip = (strcmp(Source->Path, "/") == 0) ? 0 : strlen(Source->Path);

        TmNsCopyString(Mount->FsType, sizeof(Mount->FsType), Source->FsType);
        TmNsCopyString(Mount->FsRoot, sizeof(Mount->FsRoot),
                       (SourcePath[Skip] == '\0') ? "/" : SourcePath + Skip);
        TmNsCopyString(Mount->SuperOptions, sizeof(Mount->SuperOptions), Source->SuperOptions);
        if (Mount->Source[0] == '\0')
        {
            TmNsCopyString(Mount->Source, sizeof(Mount->Source), Source->Source);
        }
    }
    else
    {
        TmNsCopyString(Mount->FsType, sizeof(Mount->FsType), "tmpfs");
        TmNsCopyString(Mount->FsRoot, sizeof(Mount->FsRoot), "/");
        TmNsCopyString(Mount->SuperOptions, sizeof(Mount->SuperOptions), "rw");
    }
    InterlockedIncrement(&MountPoint->MountCount);
    Last = Ns->Mounts.Blink;
    InsertTailList(&Ns->Mounts, &Mount->Entry);

    if (Recursive && HaveSource && Info->FsType == NULL)
    {
        for (Entry = Ns->Mounts.Flink; Entry != &Mount->Entry; Entry = Entry->Flink)
        {
            PTMNS_MOUNT Sub = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);
            PTMNS_MOUNT Copy;
            SIZE_T Skip;

            if (!TmNsIsUnder(Sub->Path, SourcePath, TRUE))
            {
                continue;
            }
            Copy = TmNsAllocateMount();
            if (Copy == NULL)
            {
                break;
            }
            RtlCopyMemory(Copy->FsType, Sub->FsType, sizeof(Copy->FsType));
            RtlCopyMemory(Copy->FsRoot, Sub->FsRoot, sizeof(Copy->FsRoot));
            RtlCopyMemory(Copy->Source, Sub->Source, sizeof(Copy->Source));
            RtlCopyMemory(Copy->Options, Sub->Options, sizeof(Copy->Options));
            RtlCopyMemory(Copy->SuperOptions, Sub->SuperOptions, sizeof(Copy->SuperOptions));
            Copy->ListingOnly = TRUE;
            Copy->ParentId = Mount->Id;
            Copy->Propagation = TMNS_PROPAGATION_PRIVATE;
            Skip = (strcmp(SourcePath, "/") == 0) ? 0 : strlen(SourcePath);
            if (strcmp(TargetPath, "/") == 0)
            {
                TmNsCopyString(Copy->Path, sizeof(Copy->Path), Sub->Path + Skip);
            }
            else
            {
                _snprintf(Copy->Path, sizeof(Copy->Path), "%s%s", TargetPath, Sub->Path + Skip);
                Copy->Path[sizeof(Copy->Path) - 1] = '\0';
            }
            InsertTailList(&Ns->Mounts, &Copy->Entry);
        }
    }
    UNREFERENCED_PARAMETER(Last);
    ExReleaseFastMutex(&Ns->Lock);
    return STATUS_SUCCESS;
}

PTMFS_DENTRY
TmNsCreateDetachedDirectory(
    _In_ ULONG Mode)
{
    PTMFS_INODE Inode = TmfsCreateInode(TmfsGetSuperblock(), TMFS_FILE_DIRECTORY, Mode & 07777);
    PTMFS_DENTRY Dentry;

    if (Inode == NULL)
    {
        return NULL;
    }
    Dentry = TmfsCreateDentry("tmpfs", 5, Inode, NULL);
    TmfsDereferenceInode(Inode);
    return Dentry;
}

BOOLEAN
TmNsIsMountPath(
    _In_ PTMNS_NAMESPACE Ns,
    _In_ PCSTR NsPath)
{
    PTMNS_MOUNT Mount;

    ExAcquireFastMutex(&Ns->Lock);
    Mount = TmNsExactLocked(Ns, NsPath);
    ExReleaseFastMutex(&Ns->Lock);
    return Mount != NULL;
}

NTSTATUS
TmNsSetPropagation(
    _Inout_ PTMNS_NAMESPACE Ns,
    _In_ PCSTR NsPath,
    _In_ ULONG Propagation,
    _In_ BOOLEAN Recursive)
{
    PLIST_ENTRY Entry;
    BOOLEAN Found = FALSE;

    ExAcquireFastMutex(&Ns->Lock);
    for (Entry = Ns->Mounts.Flink; Entry != &Ns->Mounts; Entry = Entry->Flink)
    {
        PTMNS_MOUNT Mount = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);

        if (strcmp(Mount->Path, NsPath) == 0 || (Recursive && TmNsIsUnder(Mount->Path, NsPath, TRUE)))
        {
            Mount->Propagation = Propagation;
            Found = TRUE;
        }
    }
    ExReleaseFastMutex(&Ns->Lock);
    return Found ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS
TmNsMove(
    _Inout_ PTMNS_NAMESPACE Ns,
    _In_ PCSTR FromPath,
    _In_ PTMFS_DENTRY NewMountPoint,
    _In_ PCSTR ToPath)
{
    CHAR Moved[TMNS_PATH_MAX];
    PTMNS_MOUNT Mount, Parent;
    PLIST_ENTRY Entry;
    SIZE_T FromLength = strlen(FromPath);

    if (strcmp(FromPath, "/") == 0 || TmNsIsUnder(ToPath, FromPath, FALSE))
    {
        return STATUS_INVALID_PARAMETER;
    }
    ExAcquireFastMutex(&Ns->Lock);
    Mount = TmNsExactLocked(Ns, FromPath);
    if (Mount == NULL || Mount->ListingOnly)
    {
        ExReleaseFastMutex(&Ns->Lock);
        return STATUS_INVALID_PARAMETER;
    }
    for (Entry = Ns->Mounts.Flink; Entry != &Ns->Mounts; Entry = Entry->Flink)
    {
        PTMNS_MOUNT Other = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);

        if (TmNsIsUnder(Other->Path, FromPath, FALSE))
        {
            _snprintf(Moved, sizeof(Moved), "%s%s", (strcmp(ToPath, "/") == 0) ? "" : ToPath,
                      Other->Path + FromLength);
            Moved[sizeof(Moved) - 1] = '\0';
            TmNsCopyString(Other->Path, sizeof(Other->Path), Moved);
        }
    }
    InterlockedDecrement(&Mount->MountPoint->MountCount);
    TmfsDereferenceDentry(Mount->MountPoint);
    Mount->MountPoint = TmfsReferenceDentry(NewMountPoint);
    InterlockedIncrement(&NewMountPoint->MountCount);
    RemoveEntryList(&Mount->Entry);
    Parent = TmNsContainingLocked(Ns, ToPath);
    Mount->ParentId = (Parent != NULL) ? Parent->Id : Mount->Id;
    InsertTailList(&Ns->Mounts, &Mount->Entry);
    ExReleaseFastMutex(&Ns->Lock);
    return STATUS_SUCCESS;
}

NTSTATUS
TmNsRemove(
    _Inout_ PTMNS_NAMESPACE Ns,
    _In_ PCSTR NsPath,
    _In_ BOOLEAN Detach)
{
    LIST_ENTRY Removed;
    PTMNS_MOUNT Mount;
    PLIST_ENTRY Entry, Next;

    if (strcmp(NsPath, "/") == 0)
    {
        return STATUS_DEVICE_BUSY;
    }
    InitializeListHead(&Removed);
    ExAcquireFastMutex(&Ns->Lock);
    Mount = TmNsExactLocked(Ns, NsPath);
    if (Mount == NULL)
    {
        ExReleaseFastMutex(&Ns->Lock);
        return STATUS_INVALID_PARAMETER;
    }
    if (Mount->ListingOnly)
    {
        ExReleaseFastMutex(&Ns->Lock);
        return STATUS_NOT_SUPPORTED;
    }
    for (Entry = Ns->Mounts.Flink; Entry != &Ns->Mounts; Entry = Entry->Flink)
    {
        PTMNS_MOUNT Other = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);

        if (Other != Mount && TmNsIsUnder(Other->Path, NsPath, TRUE) && !Other->ListingOnly && !Detach)
        {
            ExReleaseFastMutex(&Ns->Lock);
            return STATUS_DEVICE_BUSY;
        }
    }
    for (Entry = Ns->Mounts.Flink; Entry != &Ns->Mounts; Entry = Next)
    {
        PTMNS_MOUNT Other = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);

        Next = Entry->Flink;
        if (Other == Mount || TmNsIsUnder(Other->Path, NsPath, TRUE))
        {
            RemoveEntryList(&Other->Entry);
            InsertTailList(&Removed, &Other->Entry);
        }
    }
    ExReleaseFastMutex(&Ns->Lock);
    while (!IsListEmpty(&Removed))
    {
        TmNsFreeMount(CONTAINING_RECORD(RemoveHeadList(&Removed), TMNS_MOUNT, Entry));
    }
    return STATUS_SUCCESS;
}

NTSTATUS
TmNsPivotRoot(
    _Inout_ PTMNS_NAMESPACE Ns,
    _In_ PTMFS_DENTRY NewRoot,
    _In_ PCSTR NewPath,
    _In_ PTMFS_DENTRY PutOld,
    _In_ PCSTR OldPath)
{
    CHAR Moved[TMNS_PATH_MAX];
    PTMNS_MOUNT NewMount, RootMount = NULL, OldMount;
    PTMFS_DENTRY OldRoot;
    PLIST_ENTRY Entry;
    SIZE_T NewLength;

    if (strcmp(NewPath, "/") == 0 || !TmNsIsUnder(OldPath, NewPath, FALSE))
    {
        return STATUS_INVALID_PARAMETER;
    }
    OldMount = TmNsAllocateMount();
    if (OldMount == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    ExAcquireFastMutex(&Ns->Lock);
    NewMount = TmNsExactLocked(Ns, NewPath);
    if (NewMount == NULL || NewMount->ListingOnly || NewMount->Root != NewRoot)
    {
        ExReleaseFastMutex(&Ns->Lock);
        ExFreePoolWithTag(OldMount, TMNS_TAG);
        return STATUS_INVALID_PARAMETER;
    }
    NewLength = strlen(NewPath);
    for (Entry = Ns->Mounts.Flink; Entry != &Ns->Mounts; Entry = Entry->Flink)
    {
        PTMNS_MOUNT Mount = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);

        if (strcmp(Mount->Path, "/") == 0 && RootMount == NULL)
        {
            RootMount = Mount;
        }
        if (TmNsIsUnder(Mount->Path, NewPath, FALSE))
        {
            TmNsCopyString(Moved, sizeof(Moved), (Mount->Path[NewLength] == '\0') ? "/" : Mount->Path + NewLength);
        }
        else
        {
            _snprintf(Moved, sizeof(Moved), "%s%s", OldPath + NewLength,
                      (strcmp(Mount->Path, "/") == 0) ? "" : Mount->Path);
            Moved[sizeof(Moved) - 1] = '\0';
        }
        TmNsCopyString(Mount->Path, sizeof(Mount->Path), Moved);
    }
    OldRoot = Ns->Root;
    Ns->Root = TmfsReferenceDentry(NewRoot);
    OldMount->MountPoint = TmfsReferenceDentry(PutOld);
    OldMount->Root = OldRoot;
    InterlockedIncrement(&PutOld->MountCount);
    if (RootMount != NULL)
    {
        RtlCopyMemory(OldMount->FsType, RootMount->FsType, sizeof(OldMount->FsType));
        RtlCopyMemory(OldMount->Source, RootMount->Source, sizeof(OldMount->Source));
        RtlCopyMemory(OldMount->Options, RootMount->Options, sizeof(OldMount->Options));
        RtlCopyMemory(OldMount->SuperOptions, RootMount->SuperOptions, sizeof(OldMount->SuperOptions));
        RtlCopyMemory(OldMount->Path, RootMount->Path, sizeof(OldMount->Path));
        OldMount->ParentId = NewMount->Id;
        RemoveEntryList(&RootMount->Entry);
        TmNsFreeMount(RootMount);
    }
    else
    {
        TmNsCopyString(OldMount->Path, sizeof(OldMount->Path), OldPath + NewLength);
        TmNsCopyString(OldMount->FsType, sizeof(OldMount->FsType), "tmpfs");
        OldMount->ParentId = NewMount->Id;
    }
    TmNsCopyString(OldMount->FsRoot, sizeof(OldMount->FsRoot), "/");
    InsertTailList(&Ns->Mounts, &OldMount->Entry);
    NewMount->ParentId = NewMount->Id;
    ExReleaseFastMutex(&Ns->Lock);
    return STATUS_SUCCESS;
}

static
ULONG
TmNsAppend(
    _Inout_updates_(Size) PCHAR Text,
    _In_ ULONG Size,
    _In_ ULONG Used,
    _In_ PCSTR Format,
    ...)
{
    va_list Arguments;
    LONG Written;

    if (Used >= Size)
    {
        return Used;
    }
    va_start(Arguments, Format);
    Written = _vsnprintf(Text + Used, Size - Used, Format, Arguments);
    va_end(Arguments);
    if (Written < 0 || (ULONG)Written >= Size - Used)
    {
        return Size;
    }
    return Used + (ULONG)Written;
}

ULONG
TmNsFormat(
    _In_ PTMNS_NAMESPACE Ns,
    _In_ PTMFS_DENTRY ViewRoot,
    _In_ BOOLEAN Mountinfo,
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    CHAR RootPath[TMNS_PATH_MAX];
    PLIST_ENTRY Entry;
    SIZE_T RootLength;
    ULONG Used = 0;
    static const PCSTR Propagation[] = { "", "shared:", "master:", "unbindable" };

    if (!TmNsDentryPath(Ns, Ns->Root, ViewRoot, RootPath, sizeof(RootPath)))
    {
        return 0;
    }
    RootLength = (strcmp(RootPath, "/") == 0) ? 0 : strlen(RootPath);
    ExAcquireFastMutex(&Ns->Lock);
    for (Entry = Ns->Mounts.Flink; Entry != &Ns->Mounts && Used < Size; Entry = Entry->Flink)
    {
        PTMNS_MOUNT Mount = CONTAINING_RECORD(Entry, TMNS_MOUNT, Entry);
        PCSTR Shown;

        if (RootLength != 0 && !TmNsIsUnder(Mount->Path, RootPath, FALSE))
        {
            continue;
        }
        Shown = (Mount->Path[RootLength] == '\0') ? "/" : Mount->Path + RootLength;
        if (Mountinfo)
        {
            Used = TmNsAppend(Text, Size, Used, "%lu %lu 0:1 %s %s %s", Mount->Id, Mount->ParentId,
                              Mount->FsRoot, Shown, Mount->Options[0] ? Mount->Options : "rw");
            if (Mount->Propagation == TMNS_PROPAGATION_SHARED || Mount->Propagation == TMNS_PROPAGATION_SLAVE)
            {
                Used = TmNsAppend(Text, Size, Used, " %s%lu", Propagation[Mount->Propagation], Mount->Id);
            }
            else if (Mount->Propagation == TMNS_PROPAGATION_UNBINDABLE)
            {
                Used = TmNsAppend(Text, Size, Used, " unbindable");
            }
            Used = TmNsAppend(Text, Size, Used, " - %s %s %s\n", Mount->FsType,
                              Mount->Source[0] ? Mount->Source : "none",
                              Mount->SuperOptions[0] ? Mount->SuperOptions : "rw");
        }
        else
        {
            Used = TmNsAppend(Text, Size, Used, "%s %s %s %s 0 0\n", Mount->Source[0] ? Mount->Source : "none",
                              Shown, Mount->FsType, Mount->Options[0] ? Mount->Options : "rw");
        }
    }
    ExReleaseFastMutex(&Ns->Lock);
    return min(Used, Size);
}
