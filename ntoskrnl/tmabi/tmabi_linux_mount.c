/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_mount.c
 * PURPOSE:         Linux personality mounts: mount, umount2, chroot,
 *                  pivot_root, unshare(CLONE_NEWNS), the paths a process sees
 *                  through its namespace and root, /proc/<pid>/mounts and
 *                  mountinfo. The mount table itself is the native TmNs object
 *                  (ntoskrnl/tmfs/tmfs_mount.c).
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/linux-fs-breadth.md section 4 (approved 2026-11-14).
 * Written from the man pages mount(2), umount(2), chroot(2), pivot_root(2),
 * mount_namespaces(7), proc(5); checked against Linux by
 * tests/linux-abi/l18_mount.c. No Linux source was used.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EPERM        1
#define TM_ENOENT       2
#define TM_EFAULT       14
#define TM_EBUSY        16
#define TM_ENODEV       19
#define TM_ENOTDIR      20
#define TM_EINVAL       22
#define TM_ENOMEM       12

#define TM_MS_RDONLY        0x00000001
#define TM_MS_NOSUID        0x00000002
#define TM_MS_NODEV         0x00000004
#define TM_MS_NOEXEC        0x00000008
#define TM_MS_SYNCHRONOUS   0x00000010
#define TM_MS_REMOUNT       0x00000020
#define TM_MS_MANDLOCK      0x00000040
#define TM_MS_DIRSYNC       0x00000080
#define TM_MS_NOSYMFOLLOW   0x00000100
#define TM_MS_NOATIME       0x00000400
#define TM_MS_NODIRATIME    0x00000800
#define TM_MS_BIND          0x00001000
#define TM_MS_MOVE          0x00002000
#define TM_MS_REC           0x00004000
#define TM_MS_SILENT        0x00008000
#define TM_MS_POSIXACL      0x00010000
#define TM_MS_UNBINDABLE    0x00020000
#define TM_MS_PRIVATE       0x00040000
#define TM_MS_SLAVE         0x00080000
#define TM_MS_SHARED        0x00100000
#define TM_MS_RELATIME      0x00200000
#define TM_MS_STRICTATIME   0x01000000
#define TM_MS_LAZYTIME      0x02000000
#define TM_MS_MGC_MSK       0xFFFF0000
#define TM_MS_MGC_VAL       0xC0ED0000
#define TM_MS_PROPAGATION   (TM_MS_UNBINDABLE | TM_MS_PRIVATE | TM_MS_SLAVE | TM_MS_SHARED)
#define TM_MS_UNENFORCED    (TM_MS_RDONLY | TM_MS_NOEXEC | TM_MS_NOSYMFOLLOW | TM_MS_MANDLOCK)

#define TM_MNT_FORCE        1
#define TM_MNT_DETACH       2
#define TM_MNT_EXPIRE       4
#define TM_UMOUNT_NOFOLLOW  8

#define TM_AT_SYMLINK_NOFOLLOW 0x100

static FAST_MUTEX TmLinuxViewLock;
static LONG TmLinuxMountLogged;

static
VOID
TmLinuxMountLog(
    _In_ ULONG Key,
    _In_ PCSTR What,
    _In_opt_ PCSTR Detail,
    _In_ ULONG Value)
{
    CHAR Comm[16];

    if (Key < 32 && !InterlockedBitTestAndSet(&TmLinuxMountLogged, Key))
    {
        TmLinuxThreadComm(PsGetCurrentThread()->AbiThreadData, Comm);
        DPRINT1("TMABI LINUX: %s (%s%s%s, 0x%lx) by %s: refused\n", What, Detail ? "\"" : "",
                Detail ? Detail : "", Detail ? "\"" : "", Value, Comm);
    }
}

static
VOID
NTAPI
TmLinuxView(
    _Outptr_result_maybenull_ PTMNS_NAMESPACE *Ns,
    _Outptr_result_maybenull_ PTMFS_DENTRY *Root)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA Data;

    *Ns = NULL;
    *Root = NULL;
    if (Process->AbiPersonality == NULL || Process->AbiPersonality->Id != TM_ABI_ID_LINUX)
    {
        return;
    }
    ExAcquireFastMutex(&TmLinuxViewLock);
    Data = Process->AbiProcessData;
    if (Data != NULL)
    {
        if (Data->MountNamespace != NULL)
        {
            *Ns = Data->MountNamespace;
            TmNsReference(*Ns);
        }
        if (Data->RootDirectory != NULL)
        {
            *Root = TmfsReferenceDentry(Data->RootDirectory);
        }
    }
    ExReleaseFastMutex(&TmLinuxViewLock);
    if (*Ns == NULL)
    {
        *Ns = TmNsInitial();
    }
    if (*Root == NULL && *Ns != NULL)
    {
        *Root = TmfsReferenceDentry((*Ns)->Root);
    }
}

VOID
TmLinuxMountInitialize(VOID)
{
    ExInitializeFastMutex(&TmLinuxViewLock);
    TmfsViewHook = TmLinuxView;
}

VOID
TmLinuxMountFork(
    _Inout_ PTM_LINUX_PROCESS_DATA ChildData)
{
    ExAcquireFastMutex(&TmLinuxViewLock);
    if (ChildData->MountNamespace != NULL)
    {
        TmNsReference(ChildData->MountNamespace);
    }
    if (ChildData->RootDirectory != NULL)
    {
        TmfsReferenceDentry(ChildData->RootDirectory);
    }
    if (ChildData->CwdMountPoint != NULL && ChildData->CwdMountRoot != NULL)
    {
        TmfsReferenceDentry(ChildData->CwdMountPoint);
        TmfsReferenceDentry(ChildData->CwdMountRoot);
    }
    else
    {
        ChildData->CwdMountPoint = NULL;
        ChildData->CwdMountRoot = NULL;
    }
    ExReleaseFastMutex(&TmLinuxViewLock);
}

VOID
TmLinuxMountRelease(
    _Inout_ PTM_LINUX_PROCESS_DATA Data)
{
    PTMNS_NAMESPACE Ns;
    PTMFS_DENTRY Root;
    TMFS_MOUNT_CONTEXT Cwd;

    ExAcquireFastMutex(&TmLinuxViewLock);
    Ns = Data->MountNamespace;
    Root = Data->RootDirectory;
    Cwd.MountPoint = Data->CwdMountPoint;
    Cwd.Root = Data->CwdMountRoot;
    Data->MountNamespace = NULL;
    Data->RootDirectory = NULL;
    Data->CwdMountPoint = NULL;
    Data->CwdMountRoot = NULL;
    ExReleaseFastMutex(&TmLinuxViewLock);
    TmfsReleaseMountContext(&Cwd);
    if (Root != NULL)
    {
        TmfsDereferenceDentry(Root);
    }
    TmNsRelease(Ns);
}

VOID
TmLinuxCwdContext(
    _Out_ PTMFS_MOUNT_CONTEXT Context)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    TMFS_MOUNT_CONTEXT Current = { NULL, NULL };

    Context->MountPoint = NULL;
    Context->Root = NULL;
    if (Data == NULL)
    {
        return;
    }
    ExAcquireFastMutex(&TmLinuxViewLock);
    Current.MountPoint = Data->CwdMountPoint;
    Current.Root = Data->CwdMountRoot;
    TmfsCopyMountContext(Context, &Current);
    ExReleaseFastMutex(&TmLinuxViewLock);
}

static
VOID
TmLinuxSetCwdContext(
    _In_opt_ PCTMFS_MOUNT_CONTEXT Context)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    TMFS_MOUNT_CONTEXT Old, New;

    if (Data == NULL)
    {
        return;
    }
    TmfsCopyMountContext(&New, Context);
    ExAcquireFastMutex(&TmLinuxViewLock);
    Old.MountPoint = Data->CwdMountPoint;
    Old.Root = Data->CwdMountRoot;
    Data->CwdMountPoint = New.MountPoint;
    Data->CwdMountRoot = New.Root;
    ExReleaseFastMutex(&TmLinuxViewLock);
    TmfsReleaseMountContext(&Old);
}

VOID
TmLinuxClearCwdContext(VOID)
{
    TmLinuxSetCwdContext(NULL);
}

static
VOID
TmLinuxViewOf(
    _In_ PEPROCESS Process,
    _Outptr_result_maybenull_ PTMNS_NAMESPACE *Ns,
    _Outptr_result_maybenull_ PTMFS_DENTRY *Root)
{
    PTM_LINUX_PROCESS_DATA Data;

    *Ns = NULL;
    *Root = NULL;
    ExAcquireFastMutex(&TmLinuxViewLock);
    Data = Process->AbiProcessData;
    if (Data != NULL && Data->MountNamespace != NULL)
    {
        *Ns = Data->MountNamespace;
        TmNsReference(*Ns);
    }
    if (Data != NULL && Data->RootDirectory != NULL)
    {
        *Root = TmfsReferenceDentry(Data->RootDirectory);
    }
    ExReleaseFastMutex(&TmLinuxViewLock);
    if (*Ns == NULL)
    {
        *Ns = TmNsInitial();
    }
    if (*Root == NULL && *Ns != NULL)
    {
        *Root = TmfsReferenceDentry((*Ns)->Root);
    }
}

static
VOID
TmLinuxViewRelease(
    _In_opt_ PTMNS_NAMESPACE Ns,
    _In_opt_ PTMFS_DENTRY Root)
{
    if (Root != NULL)
    {
        TmfsDereferenceDentry(Root);
    }
    TmNsRelease(Ns);
}

BOOLEAN
TmLinuxViewPath(
    _In_ PTMFS_DENTRY Dentry,
    _Out_writes_(Size) PCHAR Path,
    _In_ ULONG Size)
{
    PTMNS_NAMESPACE Ns;
    PTMFS_DENTRY Root;
    BOOLEAN Found;

    TmLinuxView(&Ns, &Root);
    if (Root == NULL)
    {
        return FALSE;
    }
    Found = TmNsDentryPath(Ns, Root, Dentry, Path, Size);
    TmLinuxViewRelease(Ns, Root);
    return Found;
}

ULONG
TmLinuxFormatMounts(
    _In_ PEPROCESS Process,
    _In_ BOOLEAN Mountinfo,
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    PTMNS_NAMESPACE Ns;
    PTMFS_DENTRY Root;
    ULONG Length = 0;

    TmLinuxViewOf(Process, &Ns, &Root);
    if (Ns != NULL && Root != NULL)
    {
        Length = TmNsFormat(Ns, Root, Mountinfo, Text, Size);
    }
    TmLinuxViewRelease(Ns, Root);
    return Length;
}

static
PTMNS_NAMESPACE
TmLinuxCurrentNamespace(VOID)
{
    PTMNS_NAMESPACE Ns;
    PTMFS_DENTRY Root;

    TmLinuxView(&Ns, &Root);
    if (Root != NULL)
    {
        TmfsDereferenceDentry(Root);
    }
    return Ns;
}

LONG_PTR
TmLinuxUnshareMountNamespace(VOID)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PTMNS_NAMESPACE Current, Copy, Old;
    NTSTATUS Status;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    Current = TmLinuxCurrentNamespace();
    if (Current == NULL)
    {
        return -TM_ENOMEM;
    }
    Status = TmNsCopy(Current, &Copy);
    TmNsRelease(Current);
    if (!NT_SUCCESS(Status))
    {
        return -TM_ENOMEM;
    }
    ExAcquireFastMutex(&TmLinuxViewLock);
    Old = Data->MountNamespace;
    Data->MountNamespace = Copy;
    ExReleaseFastMutex(&TmLinuxViewLock);
    TmNsRelease(Old);
    return 0;
}

static
LONG_PTR
TmLinuxMountLookup(
    _In_ PCSTR UserPath,
    _In_ BOOLEAN Follow,
    _In_opt_ PTMNS_NAMESPACE Ns,
    _Out_ PTMFS_DENTRY *Dentry,
    _Out_writes_opt_(TMNS_PATH_MAX) PCHAR NsPath)
{
    TMFS_MOUNT_CONTEXT Context;
    PCHAR Path;
    NTSTATUS Status;

    *Dentry = NULL;
    if (NsPath != NULL)
    {
        NsPath[0] = '\0';
    }
    if (UserPath == NULL)
    {
        return -TM_EFAULT;
    }
    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_ACCESS_VIOLATION) ? -TM_EFAULT : TmLinuxErrno(Status);
    }
    if (Path[0] == '\0')
    {
        TmLinuxFreeUserPath(Path);
        return -TM_ENOENT;
    }
    Status = TmLinuxLookupAtEx(-100, Path, Follow ? 0 : TM_AT_SYMLINK_NOFOLLOW, Dentry, &Context);
    TmLinuxFreeUserPath(Path);
    if (!NT_SUCCESS(Status))
    {
        *Dentry = NULL;
        return TmLinuxErrno(Status);
    }
    if (NsPath != NULL && Ns != NULL &&
        !TmNsContextPath(Ns, Ns->Root, &Context, *Dentry, NsPath, TMNS_PATH_MAX))
    {
        NsPath[0] = '\0';
    }
    TmfsReleaseMountContext(&Context);
    return 0;
}

static
LONG_PTR
TmLinuxCopyName(
    _In_opt_ PCSTR User,
    _Out_writes_(Size) PCHAR Name,
    _In_ ULONG Size)
{
    ULONG i;

    Name[0] = '\0';
    if (User == NULL)
    {
        return 0;
    }
    for (i = 0; i + 1 < Size; i++)
    {
        if (TmLinuxCopyFromUser(&Name[i], (PVOID)(User + i), 1, 1) != 0)
        {
            return -TM_EFAULT;
        }
        if (Name[i] == '\0')
        {
            return 0;
        }
    }
    Name[Size - 1] = '\0';
    return 0;
}

static
VOID
TmLinuxMountOptions(
    _In_ ULONG Flags,
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    _snprintf(Text, Size, "rw%s%s%s",
              (Flags & TM_MS_NOSUID) ? ",nosuid" : "",
              (Flags & TM_MS_NODEV) ? ",nodev" : "",
              (Flags & TM_MS_NOATIME) ? ",noatime" :
              (Flags & TM_MS_STRICTATIME) ? "" : ",relatime");
    Text[Size - 1] = '\0';
}

static
PTMFS_DENTRY
TmLinuxSystemDirectory(
    _In_ PCSTR First,
    _In_opt_ PCSTR Second)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMFS_DENTRY Dentry, Child;

    if (Superblock == NULL || Superblock->Root == NULL)
    {
        return NULL;
    }
    Dentry = TmfsLookupDentry(Superblock->Root, (PCHAR)First, (ULONG)strlen(First));
    if (Dentry != NULL && Second != NULL)
    {
        Child = TmfsLookupDentry(Dentry, (PCHAR)Second, (ULONG)strlen(Second));
        TmfsDereferenceDentry(Dentry);
        Dentry = Child;
    }
    return Dentry;
}

static
LONG_PTR
TmLinuxNewMount(
    _In_ PTMNS_NAMESPACE Ns,
    _In_ PTMFS_DENTRY Target,
    _In_ PCSTR TargetPath,
    _In_ PCSTR FsType,
    _In_ PCSTR Source,
    _In_ ULONG Flags,
    _In_opt_ PCSTR UserData)
{
    CHAR Data[256], Options[96], Super[64];
    TMNS_MOUNT_INFO Info;
    PTMFS_DENTRY Root = NULL;
    BOOLEAN Devices = FALSE;
    ULONG Mode = 01777;
    NTSTATUS Status;
    LONG_PTR Result;

    if (Target->Inode == NULL || Target->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        return -TM_ENOTDIR;
    }
    Result = TmLinuxCopyName(UserData, Data, sizeof(Data));
    if (Result != 0)
    {
        return Result;
    }
    TmLinuxMountOptions(Flags, Options, sizeof(Options));
    _snprintf(Super, sizeof(Super), "rw");
    Super[sizeof(Super) - 1] = '\0';

    if (strcmp(FsType, "tmpfs") == 0)
    {
        PCHAR Option = Data, Next;

        while (Option != NULL && *Option != '\0')
        {
            Next = strchr(Option, ',');
            if (Next != NULL)
            {
                *Next++ = '\0';
            }
            if (strncmp(Option, "mode=", 5) == 0)
            {
                Mode = (ULONG)strtoul(Option + 5, NULL, 8) & 07777;
            }
            else if (strncmp(Option, "size=", 5) == 0 || strncmp(Option, "nr_inodes=", 10) == 0 ||
                     strncmp(Option, "nr_blocks=", 10) == 0)
            {
                TmLinuxMountLog(0, "tmpfs size limits are not enforced (accepted)", Option, 0);
            }
            else if ((strncmp(Option, "uid=", 4) == 0 || strncmp(Option, "gid=", 4) == 0) &&
                     strtoul(Option + 4, NULL, 10) == 0)
            {
            }
            else if (*Option != '\0')
            {
                TmLinuxMountLog(1, "tmpfs option", Option, 0);
                return -TM_EINVAL;
            }
            Option = Next;
        }
        Root = TmNsCreateDetachedDirectory(Mode);
        _snprintf(Super, sizeof(Super), "rw,mode=%lo", Mode);
        Super[sizeof(Super) - 1] = '\0';
    }
    else if (strcmp(FsType, "proc") == 0)
    {
        Root = TmLinuxSystemDirectory("proc", NULL);
    }
    else if (strcmp(FsType, "sysfs") == 0)
    {
        Root = TmLinuxSystemDirectory("sys", NULL);
    }
    else if (strcmp(FsType, "devtmpfs") == 0)
    {
        Root = TmLinuxSystemDirectory("dev", NULL);
        Devices = TRUE;
    }
    else if (strcmp(FsType, "devpts") == 0)
    {
        Root = TmLinuxSystemDirectory("dev", "pts");
        Devices = TRUE;
    }
    else
    {
        TmLinuxMountLog(2, "mount of filesystem type", FsType, 0);
        return -TM_ENODEV;
    }
    if (Devices && (Flags & TM_MS_NODEV))
    {
        if (Root != NULL)
        {
            TmfsDereferenceDentry(Root);
        }
        TmLinuxMountLog(3, "nodev on a device filesystem is not enforced", FsType, Flags);
        return -TM_EINVAL;
    }
    if (Root == NULL)
    {
        return -TM_ENOMEM;
    }

    RtlZeroMemory(&Info, sizeof(Info));
    Info.FsType = FsType;
    Info.Source = Source;
    Info.Options = Options;
    Info.SuperOptions = Super;
    Info.Flags = Flags;
    Status = TmNsAdd(Ns, Target, TargetPath, Root, NULL, FALSE, &Info);
    TmfsDereferenceDentry(Root);
    return NT_SUCCESS(Status) ? 0 : TmLinuxErrno(Status);
}

LONG_PTR
TmLinuxSysMount(
    _In_opt_ PCSTR UserSource,
    _In_ PCSTR UserTarget,
    _In_opt_ PCSTR UserType,
    _In_ ULONG Flags,
    _In_opt_ PCSTR UserData)
{
    CHAR FsType[32], Source[64], TargetPath[TMNS_PATH_MAX], SourcePath[TMNS_PATH_MAX];
    PTMNS_NAMESPACE Ns;
    PTMFS_DENTRY Target = NULL, From = NULL;
    TMNS_MOUNT_INFO Info;
    ULONG Propagation;
    LONG_PTR Result;
    NTSTATUS Status;

    if ((Flags & TM_MS_MGC_MSK) == TM_MS_MGC_VAL)
    {
        Flags &= ~TM_MS_MGC_MSK;
    }
    Flags &= ~TM_MS_SILENT;

    Ns = TmLinuxCurrentNamespace();
    if (Ns == NULL)
    {
        return -TM_ENOMEM;
    }
    Result = TmLinuxMountLookup(UserTarget, TRUE, Ns, &Target, TargetPath);
    if (Result != 0)
    {
        TmNsRelease(Ns);
        return Result;
    }
    if (TargetPath[0] != '/')
    {
        Result = -TM_EINVAL;
    }
    else if (Flags & TM_MS_REMOUNT)
    {
        if (Flags & TM_MS_UNENFORCED)
        {
            TmLinuxMountLog(4, "remount with ro, noexec or nosymfollow (not enforced)", NULL, Flags);
            Result = -TM_EINVAL;
        }
        else
        {
            Result = TmNsIsMountPath(Ns, TargetPath) ? 0 : -TM_EINVAL;
        }
    }
    else if (Flags & TM_MS_BIND)
    {
        Result = TmLinuxMountLookup(UserSource, TRUE, Ns, &From, SourcePath);
        if (Result == 0)
        {
            BOOLEAN SourceDir = From->Inode != NULL && From->Inode->FileType == TMFS_FILE_DIRECTORY;
            BOOLEAN TargetDir = Target->Inode != NULL && Target->Inode->FileType == TMFS_FILE_DIRECTORY;

            if (SourceDir != TargetDir)
            {
                Result = -TM_ENOTDIR;
            }
            else
            {
                RtlZeroMemory(&Info, sizeof(Info));
                Info.Options = "rw,relatime";
                Status = TmNsAdd(Ns, Target, TargetPath, From, SourcePath, (Flags & TM_MS_REC) != 0, &Info);
                Result = NT_SUCCESS(Status) ? 0 : TmLinuxErrno(Status);
            }
        }
    }
    else if (Flags & TM_MS_PROPAGATION)
    {
        ULONG Kind = Flags & TM_MS_PROPAGATION;

        if ((Kind & (Kind - 1)) != 0 || (Flags & ~(TM_MS_PROPAGATION | TM_MS_REC)) != 0)
        {
            Result = -TM_EINVAL;
        }
        else
        {
            Propagation = (Kind == TM_MS_SHARED) ? TMNS_PROPAGATION_SHARED :
                          (Kind == TM_MS_SLAVE) ? TMNS_PROPAGATION_SLAVE :
                          (Kind == TM_MS_UNBINDABLE) ? TMNS_PROPAGATION_UNBINDABLE : TMNS_PROPAGATION_PRIVATE;
            Status = TmNsSetPropagation(Ns, TargetPath, Propagation, (Flags & TM_MS_REC) != 0);
            Result = NT_SUCCESS(Status) ? 0 : -TM_EINVAL;
        }
    }
    else if (Flags & TM_MS_MOVE)
    {
        Result = TmLinuxMountLookup(UserSource, TRUE, Ns, &From, SourcePath);
        if (Result == 0)
        {
            Status = TmNsMove(Ns, SourcePath, Target, TargetPath);
            if (!NT_SUCCESS(Status))
            {
                TmLinuxMountLog(5, "MS_MOVE of a mount that is not a bind or new mount", SourcePath, Flags);
            }
            Result = NT_SUCCESS(Status) ? 0 : -TM_EINVAL;
        }
    }
    else if (Flags & TM_MS_UNENFORCED)
    {
        TmLinuxMountLog(6, "mount with ro, noexec or nosymfollow (not enforced)", NULL, Flags);
        Result = -TM_EINVAL;
    }
    else
    {
        Result = TmLinuxCopyName(UserType, FsType, sizeof(FsType));
        if (Result == 0)
        {
            Result = TmLinuxCopyName(UserSource, Source, sizeof(Source));
        }
        if (Result == 0 && FsType[0] == '\0')
        {
            Result = (UserType == NULL) ? -TM_EINVAL : -TM_ENODEV;
        }
        if (Result == 0)
        {
            Result = TmLinuxNewMount(Ns, Target, TargetPath, FsType, Source[0] ? Source : FsType, Flags, UserData);
        }
    }

    if (From != NULL)
    {
        TmfsDereferenceDentry(From);
    }
    TmfsDereferenceDentry(Target);
    TmNsRelease(Ns);
    return Result;
}

LONG_PTR
TmLinuxSysUmount2(
    _In_ PCSTR UserTarget,
    _In_ ULONG Flags)
{
    CHAR NsPath[TMNS_PATH_MAX];
    PTMNS_NAMESPACE Ns;
    PTMFS_DENTRY Target;
    LONG_PTR Result;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;

    if (Flags & ~(TM_MNT_FORCE | TM_MNT_DETACH | TM_MNT_EXPIRE | TM_UMOUNT_NOFOLLOW))
    {
        return -TM_EINVAL;
    }
    if (Flags & TM_MNT_EXPIRE)
    {
        TmLinuxMountLog(7, "umount2(MNT_EXPIRE)", NULL, Flags);
        return -TM_EINVAL;
    }
    Ns = TmLinuxCurrentNamespace();
    if (Ns == NULL)
    {
        return -TM_ENOMEM;
    }
    Result = TmLinuxMountLookup(UserTarget, !(Flags & TM_UMOUNT_NOFOLLOW), Ns, &Target, NsPath);
    if (Result != 0)
    {
        TmNsRelease(Ns);
        return Result;
    }
    if (NsPath[0] == '/')
    {
        Status = TmNsRemove(Ns, NsPath, (Flags & TM_MNT_DETACH) != 0);
        if (Status == STATUS_NOT_SUPPORTED)
        {
            TmLinuxMountLog(8, "umount of a system mount", NsPath, 0);
        }
    }
    TmfsDereferenceDentry(Target);
    TmNsRelease(Ns);
    if (Status == STATUS_DEVICE_BUSY)
    {
        return -TM_EBUSY;
    }
    return NT_SUCCESS(Status) ? 0 : -TM_EINVAL;
}

LONG_PTR
TmLinuxSysChroot(
    _In_ PCSTR UserPath)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PTMFS_DENTRY Dentry, Old;
    LONG_PTR Result;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    Result = TmLinuxMountLookup(UserPath, TRUE, NULL, &Dentry, NULL);
    if (Result != 0)
    {
        return Result;
    }
    if (Dentry->Inode == NULL || Dentry->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        TmfsDereferenceDentry(Dentry);
        return -TM_ENOTDIR;
    }
    ExAcquireFastMutex(&TmLinuxViewLock);
    Old = Data->RootDirectory;
    Data->RootDirectory = Dentry;
    ExReleaseFastMutex(&TmLinuxViewLock);
    if (Old != NULL)
    {
        TmfsDereferenceDentry(Old);
    }
    return 0;
}

LONG_PTR
TmLinuxSysChdir(
    _In_ PCSTR UserPath)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    TMFS_MOUNT_CONTEXT Context;
    PTMFS_DENTRY Dentry, Old;
    PCHAR Path;
    NTSTATUS Status;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_ACCESS_VIOLATION) ? -TM_EFAULT : TmLinuxErrno(Status);
    }
    if (Path[0] == '\0')
    {
        TmLinuxFreeUserPath(Path);
        return -TM_ENOENT;
    }
    Status = TmLinuxLookupAtEx(-100, Path, 0, &Dentry, &Context);
    TmLinuxFreeUserPath(Path);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }
    if (Dentry->Inode == NULL || Dentry->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        TmfsReleaseMountContext(&Context);
        TmfsDereferenceDentry(Dentry);
        return -TM_ENOTDIR;
    }
    Old = Data->CurrentWorkingDirectory;
    Data->CurrentWorkingDirectory = Dentry;
    TmLinuxSetCwdContext(&Context);
    TmfsReleaseMountContext(&Context);
    if (Old != NULL)
    {
        TmfsDereferenceDentry(Old);
    }
    return 0;
}

LONG_PTR
TmLinuxSysPivotRoot(
    _In_ PCSTR UserNewRoot,
    _In_ PCSTR UserPutOld)
{
    CHAR NewPath[TMNS_PATH_MAX], OldPath[TMNS_PATH_MAX];
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PTMNS_NAMESPACE Ns, Initial;
    PTMFS_DENTRY NewRoot, PutOld = NULL, ViewRoot = NULL, OldRoot;
    LONG_PTR Result;
    NTSTATUS Status;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    TmLinuxView(&Ns, &ViewRoot);
    if (Ns == NULL)
    {
        TmLinuxViewRelease(Ns, ViewRoot);
        return -TM_ENOMEM;
    }
    Result = TmLinuxMountLookup(UserNewRoot, TRUE, Ns, &NewRoot, NewPath);
    if (Result != 0)
    {
        TmLinuxViewRelease(Ns, ViewRoot);
        return Result;
    }
    Result = TmLinuxMountLookup(UserPutOld, TRUE, Ns, &PutOld, OldPath);
    if (Result != 0)
    {
        TmfsDereferenceDentry(NewRoot);
        TmLinuxViewRelease(Ns, ViewRoot);
        return Result;
    }
    Initial = TmNsInitial();
    if (NewRoot->Inode == NULL || NewRoot->Inode->FileType != TMFS_FILE_DIRECTORY ||
        PutOld->Inode == NULL || PutOld->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        Result = -TM_ENOTDIR;
    }
    else if (ViewRoot != Ns->Root || NewPath[0] != '/' || OldPath[0] != '/')
    {
        Result = -TM_EINVAL;
    }
    else if (Ns == Initial)
    {
        TmLinuxMountLog(9, "pivot_root in the initial mount namespace", NULL, 0);
        Result = -TM_EINVAL;
    }
    else
    {
        OldRoot = TmfsReferenceDentry(Ns->Root);
        Status = TmNsPivotRoot(Ns, NewRoot, NewPath, PutOld, OldPath);
        if (NT_SUCCESS(Status))
        {
            ExAcquireFastMutex(&TmLinuxViewLock);
            if (Data->RootDirectory == OldRoot)
            {
                Data->RootDirectory = NULL;
                TmfsDereferenceDentry(OldRoot);
            }
            ExReleaseFastMutex(&TmLinuxViewLock);
            if (Data->CurrentWorkingDirectory == OldRoot)
            {
                TmfsDereferenceDentry(Data->CurrentWorkingDirectory);
                Data->CurrentWorkingDirectory = TmfsReferenceDentry(NewRoot);
                TmLinuxClearCwdContext();
            }
            Result = 0;
        }
        else
        {
            Result = -TM_EINVAL;
        }
        TmfsDereferenceDentry(OldRoot);
    }
    TmNsRelease(Initial);
    TmLinuxViewRelease(Ns, ViewRoot);
    TmfsDereferenceDentry(PutOld);
    TmfsDereferenceDentry(NewRoot);
    return Result;
}

LONG_PTR
TmLinuxSysGetcwd(
    _Out_ PVOID UserBuffer,
    _In_ SIZE_T Size)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    TMFS_MOUNT_CONTEXT Context;
    PTMNS_NAMESPACE Ns;
    PTMFS_DENTRY Root, Cwd;
    PCHAR Path;
    SIZE_T Length;
    LONG_PTR Result;

    Path = ExAllocatePoolWithTag(PagedPool, 4096, 'dcmT');
    if (Path == NULL)
    {
        return -TM_ENOMEM;
    }
    TmLinuxView(&Ns, &Root);
    TmLinuxCwdContext(&Context);
    Cwd = (Data != NULL && Data->CurrentWorkingDirectory != NULL) ? Data->CurrentWorkingDirectory : Root;
    if (Cwd == NULL)
    {
        Path[0] = '/';
        Path[1] = '\0';
    }
    else if (!TmNsContextPath(Ns, Root, &Context, Cwd, Path, 4096))
    {
        PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();

        RtlCopyMemory(Path, "(unreachable)", 13);
        if (Superblock == NULL || !TmNsDentryPath(NULL, Superblock->Root, Cwd, Path + 13, 4096 - 13))
        {
            Path[13] = '\0';
        }
    }
    TmfsReleaseMountContext(&Context);
    TmLinuxViewRelease(Ns, Root);
    Length = strlen(Path) + 1;
    if (Length > Size)
    {
        Result = -34;
    }
    else
    {
        Result = (TmLinuxCopyToUser(UserBuffer, Path, Length, 1) == 0) ? (LONG_PTR)Length : -TM_EFAULT;
    }
    ExFreePoolWithTag(Path, 'dcmT');
    return Result;
}
