/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_at.c
 * PURPOSE:         Linux "*at" path system calls (mkdirat, unlinkat, renameat,
 *                  renameat2, symlinkat, fchmodat), the sync family, fadvise64,
 *                  getresuid/getresgid, and opening /dev/fd/N, /dev/std*,
 *                  /proc/self/fd/N, linkat and O_TMPFILE. Written from the man pages of each call;
 *                  checked against Linux by tests/linux-abi/pkg_test.sh and
 *                  l12_at.c.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EPERM        1
#define TM_ENOENT       2
#define TM_EIO          5
#define TM_EBADF        9
#define TM_ENOMEM       12
#define TM_EFAULT       14
#define TM_EBUSY        16
#define TM_EEXIST       17
#define TM_ENOTDIR      20
#define TM_EISDIR       21
#define TM_EINVAL       22
#define TM_ESPIPE       29
#define TM_ENAMETOOLONG 36
#define TM_ENOTEMPTY    39
#define TM_EMFILE       24

#define TM_AT_FDCWD             (-100)
#define TM_AT_REMOVEDIR         0x200
#define TM_AT_EMPTY_PATH        0x1000
#define TM_AT_SYMLINK_NOFOLLOW  0x100
#define TM_AT_SYMLINK_FOLLOW    0x400
#define TM_O_EXCL               0200
#define TM_O_CREAT              0100
#define TM_O_APPEND             02000
#define TM_O_NONBLOCK           04000
#define TM_O_DIRECTORY          0200000
#define TM_O_TMPFILE_BASE       020000000
#define TM_RENAME_NOREPLACE     1
#define TM_RENAME_EXCHANGE      2
#define TM_RENAME_WHITEOUT      4
#define TM_O_ACCMODE            3
#define TM_O_TRUNC              01000
#define TM_O_CLOEXEC            02000000

typedef struct _TM_AT_PATH
{
    PCHAR Buffer;
    PTMFS_DENTRY Parent;
    PCSTR Leaf;
    ULONG LeafLength;
    BOOLEAN TrailingSlash;
} TM_AT_PATH, *PTM_AT_PATH;

static
VOID
TmAtRelease(
    _Inout_ PTM_AT_PATH At)
{
    if (At->Parent != NULL)
    {
        TmfsDereferenceDentry(At->Parent);
        At->Parent = NULL;
    }
    if (At->Buffer != NULL)
    {
        TmLinuxFreeUserPath(At->Buffer);
        At->Buffer = NULL;
    }
}

static
LONG_PTR
TmAtResolve(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _Out_ PTM_AT_PATH At)
{
    NTSTATUS Status;
    SIZE_T Length;
    PCHAR Slash;

    RtlZeroMemory(At, sizeof(*At));
    Status = TmLinuxCopyUserPath(UserPath, &At->Buffer);
    if (!NT_SUCCESS(Status))
    {
        At->Buffer = NULL;
        return (Status == STATUS_ACCESS_VIOLATION) ? -TM_EFAULT : TmLinuxErrno(Status);
    }
    Length = strlen(At->Buffer);
    if (Length == 0)
    {
        TmAtRelease(At);
        return -TM_ENOENT;
    }
    while (Length > 1 && At->Buffer[Length - 1] == '/')
    {
        At->Buffer[--Length] = '\0';
        At->TrailingSlash = TRUE;
    }
    Slash = strrchr(At->Buffer, '/');
    if (Slash == NULL)
    {
        Status = TmLinuxLookupAt(Dfd, "", TM_AT_EMPTY_PATH, &At->Parent);
        At->Leaf = At->Buffer;
    }
    else if (Slash == At->Buffer)
    {
        Status = TmLinuxLookupAt(Dfd, "/", 0, &At->Parent);
        At->Leaf = Slash + 1;
    }
    else
    {
        *Slash = '\0';
        Status = TmLinuxLookupAt(Dfd, At->Buffer, 0, &At->Parent);
        At->Leaf = Slash + 1;
    }
    if (!NT_SUCCESS(Status))
    {
        At->Parent = NULL;
        TmAtRelease(At);
        return (Status == STATUS_INVALID_HANDLE) ? -TM_EBADF : TmLinuxErrno(Status);
    }
    if (At->Parent->Inode == NULL || At->Parent->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        TmAtRelease(At);
        return -TM_ENOTDIR;
    }
    At->LeafLength = (ULONG)strlen(At->Leaf);
    if (At->LeafLength > 255)
    {
        TmAtRelease(At);
        return -TM_ENAMETOOLONG;
    }
    return 0;
}

static
BOOLEAN
TmAtIsDot(
    _In_ PTM_AT_PATH At)
{
    return (BOOLEAN)(At->LeafLength == 0 ||
                     (At->LeafLength == 1 && At->Leaf[0] == '.') ||
                     (At->LeafLength == 2 && At->Leaf[0] == '.' && At->Leaf[1] == '.'));
}

static
BOOLEAN
TmAtExists(
    _In_ PTM_AT_PATH At)
{
    PTMFS_DENTRY Existing = TmfsLookupDentry(At->Parent, (PCHAR)At->Leaf, At->LeafLength);

    if (Existing == NULL)
    {
        return FALSE;
    }
    TmfsDereferenceDentry(Existing);
    return TRUE;
}

static
ULONG
TmAtUmask(VOID)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;

    return (Data != NULL) ? Data->Umask : 022;
}

LONG_PTR
TmLinuxSysMkdirat(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _In_ ULONG Mode)
{
    TM_AT_PATH At;
    PTMFS_DENTRY Dentry;
    LONG_PTR Result = TmAtResolve(Dfd, UserPath, &At);
    NTSTATUS Status;

    if (Result != 0)
    {
        return Result;
    }
    if (TmAtIsDot(&At) || TmAtExists(&At))
    {
        TmAtRelease(&At);
        return -TM_EEXIST;
    }
    Status = TmfsCreateDirectory(At.Parent, (PCHAR)At.Leaf, At.LeafLength, (Mode & 07777) & ~TmAtUmask(), &Dentry);
    if (NT_SUCCESS(Status))
    {
        TmLinuxNotifyEntry(At.Parent, At.Leaf, At.LeafLength, TM_IN_CREATE, 0, TRUE);
        TmfsDereferenceDentry(Dentry);
    }
    TmAtRelease(&At);
    return NT_SUCCESS(Status) ? 0 : (Status == STATUS_OBJECT_NAME_COLLISION ? -TM_EEXIST : TmLinuxErrno(Status));
}

/*
 * mknodat(2) / mknod(2): a regular file, FIFO, socket node, or character or
 * block device node. Every process is root (CAP_MKNOD) until users exist. A
 * device node gets its number (st_rdev); opening it reaches the TimeOS
 * driver for that number, or fails with -ENXIO when there is none, as on
 * Linux. Directories: -EPERM; other types: -EINVAL.
 */
LONG_PTR
TmLinuxSysMknodat(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _In_ ULONG Mode,
    _In_ ULONG Dev)
{
    TM_AT_PATH At;
    PTMFS_DENTRY Dentry;
    PTMFS_INODE Inode;
    TMFS_FILE_TYPE Type;
    LONG_PTR Result;
    NTSTATUS Status;

    switch (Mode & 0170000)
    {
        case 0:
        case 0100000: Type = TMFS_FILE_REGULAR; break;
        case 0010000: Type = TMFS_FILE_FIFO; break;
        case 0140000: Type = TMFS_FILE_SOCKET; break;
        case 0020000: Type = TMFS_FILE_CHARDEV; break;
        case 0060000: Type = TMFS_FILE_BLOCKDEV; break;
        case 0040000: return -TM_EPERM;
        default:      return -TM_EINVAL;
    }
    Result = TmAtResolve(Dfd, UserPath, &At);
    if (Result != 0)
    {
        return Result;
    }
    if (TmAtIsDot(&At) || TmAtExists(&At))
    {
        TmAtRelease(&At);
        return -TM_EEXIST;
    }
    if (At.TrailingSlash)
    {
        TmAtRelease(&At);
        return -TM_ENOENT;
    }
    if (Type != TMFS_FILE_REGULAR && TmfsIsHost(At.Parent))
    {
        TmAtRelease(&At);
        return -TM_EPERM;     /* an NT drive holds no FIFOs, sockets or device nodes */
    }
    Status = TmfsCreateFile(At.Parent, (PCHAR)At.Leaf, At.LeafLength, (Mode & 07777) & ~TmAtUmask(), &Dentry);
    if (!NT_SUCCESS(Status))
    {
        TmAtRelease(&At);
        return (Status == STATUS_OBJECT_NAME_COLLISION) ? -TM_EEXIST : TmLinuxErrno(Status);
    }
    Inode = Dentry->Inode;
    ExAcquireFastMutex(&Inode->Lock);
    Inode->FileType = Type;
    if (Type == TMFS_FILE_CHARDEV || Type == TMFS_FILE_BLOCKDEV)
    {
        /* The kernel ABI's 32-bit dev has the same bits as st_rdev here */
        Inode->Rdev = Dev;
        Inode->DevType = (Type == TMFS_FILE_CHARDEV) ? TmfsDevTypeFromRdev(Dev) : TMFS_DEV_NODRIVER;
    }
    ExReleaseFastMutex(&Inode->Lock);
    TmLinuxNotifyEntry(At.Parent, At.Leaf, At.LeafLength, TM_IN_CREATE, 0, FALSE);
    TmfsDereferenceDentry(Dentry);
    TmAtRelease(&At);
    return 0;
}

LONG_PTR
TmLinuxSysUnlinkat(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _In_ ULONG Flags)
{
    TM_AT_PATH At;
    PTMFS_DENTRY Child;
    LONG_PTR Result;
    NTSTATUS Status;

    if (Flags & ~TM_AT_REMOVEDIR)
    {
        return -TM_EINVAL;
    }
    Result = TmAtResolve(Dfd, UserPath, &At);
    if (Result != 0)
    {
        return Result;
    }
    if (TmAtIsDot(&At))
    {
        Result = (Flags & TM_AT_REMOVEDIR) ? ((At.LeafLength == 1) ? -TM_EINVAL : -TM_ENOTEMPTY) : -TM_EISDIR;
        TmAtRelease(&At);
        return Result;
    }
    Child = TmfsLookupDentry(At.Parent, (PCHAR)At.Leaf, At.LeafLength);
    if (Child == NULL)
    {
        Result = -TM_ENOENT;
    }
    else if (Flags & TM_AT_REMOVEDIR)
    {
        if (Child->Inode->FileType != TMFS_FILE_DIRECTORY)
        {
            Result = -TM_ENOTDIR;
        }
        else
        {
            Status = TmfsRemoveDirectory(At.Parent, Child);
            Result = NT_SUCCESS(Status) ? 0 : (Status == STATUS_DIRECTORY_NOT_EMPTY ? -TM_ENOTEMPTY : TmLinuxErrno(Status));
            if (Result == 0)
            {
                TmLinuxNotifyInode(Child->Inode, TM_IN_DELETE_SELF);
                TmLinuxNotifyEntry(At.Parent, At.Leaf, At.LeafLength, TM_IN_DELETE, 0, TRUE);
            }
        }
    }
    else if (Child->Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        Result = -TM_EISDIR;
    }
    else if (At.TrailingSlash)
    {
        Result = -TM_ENOTDIR;
    }
    else
    {
        Status = TmfsUnlinkFile(At.Parent, Child);
        Result = NT_SUCCESS(Status) ? 0 : TmLinuxErrno(Status);
        if (Result == 0)
        {
            TmLinuxNotifyInode(Child->Inode, TM_IN_ATTRIB);
            if (Child->Inode->Nlink == 0)
            {
                TmLinuxNotifyInode(Child->Inode, TM_IN_DELETE_SELF);
            }
            TmLinuxNotifyEntry(At.Parent, At.Leaf, At.LeafLength, TM_IN_DELETE, 0, FALSE);
        }
    }
    if (Child != NULL)
    {
        TmfsDereferenceDentry(Child);
    }
    TmAtRelease(&At);
    return Result;
}

LONG_PTR
TmLinuxSysRenameat2(
    _In_ LONG OldDfd,
    _In_ PCSTR UserOld,
    _In_ LONG NewDfd,
    _In_ PCSTR UserNew,
    _In_ ULONG Flags)
{
    TM_AT_PATH Old, New;
    PTMFS_DENTRY OldChild = NULL, NewChild = NULL, Walk;
    LONG_PTR Result;
    NTSTATUS Status;

    if (Flags & ~(ULONG)(TM_RENAME_NOREPLACE | TM_RENAME_EXCHANGE | TM_RENAME_WHITEOUT))
    {
        return -TM_EINVAL;
    }
    if ((Flags & TM_RENAME_EXCHANGE) && (Flags & (TM_RENAME_NOREPLACE | TM_RENAME_WHITEOUT)))
    {
        return -TM_EINVAL;
    }
    if (Flags & TM_RENAME_WHITEOUT)
    {
        DPRINT1("TMABI LINUX: renameat2 RENAME_WHITEOUT (overlay only) not supported: -EINVAL\n");
        return -TM_EINVAL;
    }
    Result = TmAtResolve(OldDfd, UserOld, &Old);
    if (Result != 0)
    {
        return Result;
    }
    Result = TmAtResolve(NewDfd, UserNew, &New);
    if (Result != 0)
    {
        TmAtRelease(&Old);
        return Result;
    }
    if (TmAtIsDot(&Old) || TmAtIsDot(&New))
    {
        Result = -TM_EBUSY;
        goto Done;
    }
    OldChild = TmfsLookupDentry(Old.Parent, (PCHAR)Old.Leaf, Old.LeafLength);
    if (OldChild == NULL)
    {
        Result = -TM_ENOENT;
        goto Done;
    }
    if ((Old.TrailingSlash || New.TrailingSlash) && OldChild->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        Result = -TM_ENOTDIR;
        goto Done;
    }
    NewChild = TmfsLookupDentry(New.Parent, (PCHAR)New.Leaf, New.LeafLength);
    if (Flags & TM_RENAME_EXCHANGE)
    {
        if (NewChild == NULL)
        {
            Result = -TM_ENOENT;
            goto Done;
        }
        if ((New.TrailingSlash || Old.TrailingSlash) && NewChild->Inode->FileType != TMFS_FILE_DIRECTORY)
        {
            Result = -TM_ENOTDIR;
            goto Done;
        }
        for (Walk = New.Parent; Walk != NULL; Walk = Walk->Parent)
        {
            if (Walk == OldChild)
            {
                Result = -TM_EINVAL;
                goto Done;
            }
        }
        for (Walk = Old.Parent; Walk != NULL; Walk = Walk->Parent)
        {
            if (Walk == NewChild)
            {
                Result = -TM_EINVAL;
                goto Done;
            }
        }
        Status = TmfsExchangeEntries(Old.Parent, OldChild, New.Parent, NewChild);
        Result = NT_SUCCESS(Status) ? 0 : TmLinuxErrno(Status);
        if (Result == 0)
        {
            ULONG Cookie = TmLinuxNotifyCookie();
            BOOLEAN OldDir = (BOOLEAN)(OldChild->Inode->FileType == TMFS_FILE_DIRECTORY);
            BOOLEAN NewDir = (BOOLEAN)(NewChild->Inode->FileType == TMFS_FILE_DIRECTORY);

            TmLinuxNotifyEntry(Old.Parent, Old.Leaf, Old.LeafLength, TM_IN_MOVED_FROM, Cookie, OldDir);
            TmLinuxNotifyEntry(New.Parent, New.Leaf, New.LeafLength, TM_IN_MOVED_TO, Cookie, OldDir);
            TmLinuxNotifyInode(OldChild->Inode, TM_IN_MOVE_SELF);
            Cookie = TmLinuxNotifyCookie();
            TmLinuxNotifyEntry(New.Parent, New.Leaf, New.LeafLength, TM_IN_MOVED_FROM, Cookie, NewDir);
            TmLinuxNotifyEntry(Old.Parent, Old.Leaf, Old.LeafLength, TM_IN_MOVED_TO, Cookie, NewDir);
            TmLinuxNotifyInode(NewChild->Inode, TM_IN_MOVE_SELF);
        }
        goto Done;
    }
    if (NewChild != NULL)
    {
        if (Flags & TM_RENAME_NOREPLACE)
        {
            Result = -TM_EEXIST;
            goto Done;
        }
        if (NewChild->Inode == OldChild->Inode)
        {
            Result = 0;
            goto Done;
        }
        if (OldChild->Inode->FileType == TMFS_FILE_DIRECTORY && NewChild->Inode->FileType != TMFS_FILE_DIRECTORY)
        {
            Result = -TM_ENOTDIR;
            goto Done;
        }
        if (OldChild->Inode->FileType != TMFS_FILE_DIRECTORY && NewChild->Inode->FileType == TMFS_FILE_DIRECTORY)
        {
            Result = -TM_EISDIR;
            goto Done;
        }
    }
    if (OldChild->Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        for (Walk = New.Parent; Walk != NULL; Walk = Walk->Parent)
        {
            if (Walk == OldChild)
            {
                Result = -TM_EINVAL;
                goto Done;
            }
        }
    }
    Status = TmfsRenameFile(Old.Parent, OldChild, New.Parent, (PCHAR)New.Leaf, New.LeafLength);
    Result = NT_SUCCESS(Status) ? 0 : (Status == STATUS_DIRECTORY_NOT_EMPTY ? -TM_ENOTEMPTY : TmLinuxErrno(Status));
    if (Result == 0)
    {
        ULONG Cookie = TmLinuxNotifyCookie();
        BOOLEAN IsDir = (BOOLEAN)(OldChild->Inode->FileType == TMFS_FILE_DIRECTORY);

        TmLinuxNotifyEntry(Old.Parent, Old.Leaf, Old.LeafLength, TM_IN_MOVED_FROM, Cookie, IsDir);
        TmLinuxNotifyEntry(New.Parent, New.Leaf, New.LeafLength, TM_IN_MOVED_TO, Cookie, IsDir);
        if (NewChild != NULL)
        {
            if (!IsDir)
            {
                TmLinuxNotifyInode(NewChild->Inode, TM_IN_ATTRIB);
            }
            if (IsDir || NewChild->Inode->Nlink == 0)
            {
                TmLinuxNotifyInode(NewChild->Inode, TM_IN_DELETE_SELF);
            }
        }
        TmLinuxNotifyInode(OldChild->Inode, TM_IN_MOVE_SELF);
    }
Done:
    if (NewChild != NULL)
    {
        TmfsDereferenceDentry(NewChild);
    }
    if (OldChild != NULL)
    {
        TmfsDereferenceDentry(OldChild);
    }
    TmAtRelease(&Old);
    TmAtRelease(&New);
    return Result;
}

LONG_PTR
TmLinuxSysSymlinkat(
    _In_ PCSTR UserTarget,
    _In_ LONG NewDfd,
    _In_ PCSTR UserLink)
{
    TM_AT_PATH At;
    PCHAR Target;
    PTMFS_INODE Inode;
    PTMFS_DENTRY Dentry;
    SIZE_T TargetLength;
    LONG_PTR Result;
    NTSTATUS Status;

    Status = TmLinuxCopyUserPath(UserTarget, &Target);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_ACCESS_VIOLATION) ? -TM_EFAULT : TmLinuxErrno(Status);
    }
    TargetLength = strlen(Target);
    if (TargetLength == 0)
    {
        TmLinuxFreeUserPath(Target);
        return -TM_ENOENT;
    }
    Result = TmAtResolve(NewDfd, UserLink, &At);
    if (Result != 0)
    {
        TmLinuxFreeUserPath(Target);
        return Result;
    }
    if (TmAtIsDot(&At) || TmAtExists(&At))
    {
        Result = -TM_EEXIST;
        goto Done;
    }
    /* An NT drive holds no symbolic links (vfat: EPERM) */
    if (TmfsIsHost(At.Parent))
    {
        Result = -TM_EPERM;
        goto Done;
    }
    Inode = TmfsCreateInode(TmfsGetSuperblock(), TMFS_FILE_SYMLINK, 0777);
    if (Inode == NULL)
    {
        Result = -TM_ENOMEM;
        goto Done;
    }
    Inode->Data = ExAllocatePoolWithTag(NonPagedPool, TargetLength + 1, 'DfmT');
    if (Inode->Data == NULL)
    {
        TmfsDestroyInode(Inode);
        Result = -TM_ENOMEM;
        goto Done;
    }
    RtlCopyMemory(Inode->Data, Target, TargetLength + 1);
    Inode->Size = (ULONG)TargetLength;
    Dentry = TmfsCreateDentry((PCHAR)At.Leaf, At.LeafLength, Inode, At.Parent);
    if (Dentry == NULL)
    {
        TmfsDestroyInode(Inode);
        Result = -TM_ENOMEM;
        goto Done;
    }
    Status = TmfsAddDentry(At.Parent, Dentry);
    if (!NT_SUCCESS(Status))
    {
        TmfsDestroyDentry(Dentry);
        Result = (Status == STATUS_OBJECT_NAME_COLLISION) ? -TM_EEXIST : TmLinuxErrno(Status);
        goto Done;
    }
    TmLinuxNotifyEntry(At.Parent, At.Leaf, At.LeafLength, TM_IN_CREATE, 0, FALSE);
    TmfsDereferenceDentry(Dentry);
    TmfsDereferenceInode(Inode);
    Result = 0;
Done:
    TmAtRelease(&At);
    TmLinuxFreeUserPath(Target);
    return Result;
}

LONG_PTR
TmLinuxSysFchmodat(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _In_ ULONG Mode,
    _In_ ULONG Flags)
{
    PTMFS_DENTRY Dentry;
    PCHAR Path;
    NTSTATUS Status;

    if (Flags & ~(ULONG)(0x100 | TM_AT_EMPTY_PATH))
    {
        return -TM_EINVAL;
    }
    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_ACCESS_VIOLATION) ? -TM_EFAULT : TmLinuxErrno(Status);
    }
    if (Path[0] == '\0' && !(Flags & TM_AT_EMPTY_PATH))
    {
        TmLinuxFreeUserPath(Path);
        return -TM_ENOENT;
    }
    if (!(Flags & 0x100))
    {
        ULONG PathFd;

        if (TmLinuxFdOfPath(Path, &PathFd))
        {
            PTMFS_FILE File = TmfsGetFileFromFd(PathFd);

            TmLinuxFreeUserPath(Path);
            if (File == NULL || File->Inode == NULL)
            {
                return -TM_ENOENT;
            }
            Status = TmfsSetMode(File->Inode, Mode & 07777);
            if (NT_SUCCESS(Status) && File->Dentry != NULL)
            {
                TmLinuxNotifyDentry(File->Dentry, TM_IN_ATTRIB);
            }
            return NT_SUCCESS(Status) ? 0 : TmLinuxErrno(Status);
        }
    }
    Status = TmLinuxLookupAt(Dfd, Path, Flags, &Dentry);
    TmLinuxFreeUserPath(Path);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_INVALID_HANDLE) ? -TM_EBADF : TmLinuxErrno(Status);
    }
    if ((Flags & 0x100) && Dentry->Inode->FileType == TMFS_FILE_SYMLINK)
    {
        TmfsDereferenceDentry(Dentry);
        return -95;
    }
    Status = TmfsSetMode(Dentry->Inode, Mode & 07777);
    if (NT_SUCCESS(Status))
    {
        TmLinuxNotifyDentry(Dentry, TM_IN_ATTRIB);
    }
    TmfsDereferenceDentry(Dentry);
    return NT_SUCCESS(Status) ? 0 : TmLinuxErrno(Status);
}

LONG_PTR
TmLinuxSysSyncFd(
    _In_ LONG Fd,
    _In_ BOOLEAN FileOnly)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    if (File == NULL)
    {
        return -TM_EBADF;
    }
    if (FileOnly && (File->IsPipeReadEnd || File->IsPipeWriteEnd || File->SpecialType != 0 ||
                     (File->Inode != NULL && File->Inode->FileType == TMFS_FILE_SOCKET)))
    {
        return -TM_EINVAL;
    }
    /* A file of an NT drive: its data goes back to the drive */
    if (File->Dentry != NULL && TmfsIsHost(File->Dentry))
    {
        return NT_SUCCESS(TmfsHostSync(File->Dentry)) ? 0 : -TM_EIO;
    }
    /* With a persistent store, write the saved root now (everything, not
     * only this file: one consistent index); without one there is nothing
     * to write, as on tmpfs. */
    return NT_SUCCESS(TmfsStoreFlush()) ? 0 : -TM_EIO;
}

LONG_PTR
TmLinuxSysSync(VOID)
{
    /* sync(2) cannot fail */
    TmfsStoreFlush();
    return 0;
}

LONG_PTR
TmLinuxSysFadvise(
    _In_ LONG Fd,
    _In_ LONG64 Offset,
    _In_ LONG64 Length,
    _In_ LONG Advice)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    UNREFERENCED_PARAMETER(Offset);
    if (File == NULL)
    {
        return -TM_EBADF;
    }
    if (File->IsPipeReadEnd || File->IsPipeWriteEnd)
    {
        return -TM_ESPIPE;
    }
    if (Advice < 0 || Advice > 5 || Length < 0)
    {
        return -TM_EINVAL;
    }
    return 0;
}

BOOLEAN
TmLinuxFdOfPath(
    _In_ PCSTR Path,
    _Out_ PULONG FdOut)
{
    CHAR Prefix[32];
    SIZE_T PrefixLength;
    PCSTR Number = NULL;
    ULONG Fd = 0;

    if (strcmp(Path, "/dev/stdin") == 0)
    {
        Number = "0";
    }
    else if (strcmp(Path, "/dev/stdout") == 0)
    {
        Number = "1";
    }
    else if (strcmp(Path, "/dev/stderr") == 0)
    {
        Number = "2";
    }
    else if (strncmp(Path, "/dev/fd/", 8) == 0)
    {
        Number = Path + 8;
    }
    else if (strncmp(Path, "/proc/self/fd/", 14) == 0)
    {
        Number = Path + 14;
    }
    else
    {
        _snprintf(Prefix, sizeof(Prefix), "/proc/%lu/fd/", (ULONG)(ULONG_PTR)PsGetCurrentProcessId());
        Prefix[sizeof(Prefix) - 1] = '\0';
        PrefixLength = strlen(Prefix);
        if (strncmp(Path, Prefix, PrefixLength) == 0)
        {
            Number = Path + PrefixLength;
        }
    }
    if (Number == NULL || *Number == '\0')
    {
        return FALSE;
    }
    for (; *Number != '\0'; Number++)
    {
        if (*Number < '0' || *Number > '9' || Fd > 100000)
        {
            return FALSE;
        }
        Fd = Fd * 10 + (ULONG)(*Number - '0');
    }
    *FdOut = Fd;
    return TRUE;
}

BOOLEAN
TmLinuxOpenFdPath(
    _In_ PCSTR Path,
    _In_ ULONG Flags,
    _Out_ PLONG_PTR Result)
{
    PTMFS_FILE File, New;
    ULONG Fd, NewFd;
    NTSTATUS Status;

    if (!TmLinuxFdOfPath(Path, &Fd))
    {
        return FALSE;
    }
    File = TmfsGetFileFromFd(Fd);
    if (File == NULL)
    {
        *Result = -TM_ENOENT;
        return TRUE;
    }
    if (File->Inode != NULL && File->Inode->FileType == TMFS_FILE_REGULAR && File->Dentry != NULL &&
        File->SpecialType == 0 && !File->IsPipeReadEnd && !File->IsPipeWriteEnd)
    {
        Status = TmfsOpenFile(File->Dentry, Flags & ~(ULONG)TM_O_CLOEXEC, &New);
        if (!NT_SUCCESS(Status))
        {
            *Result = TmLinuxErrno(Status);
            return TRUE;
        }
        if (Flags & TM_O_TRUNC)
        {
            TmfsTruncateFile(New, 0);
            TmLinuxNotifyDentry(New->Dentry, TM_IN_MODIFY);
        }
        TmLinuxNotifyDentry(New->Dentry, TM_IN_OPEN);
    }
    else
    {
        TmfsReferenceFile(File);
        New = File;
    }
    Status = TmfsAllocateFd(New, Flags & TM_O_CLOEXEC, &NewFd);
    if (!NT_SUCCESS(Status))
    {
        TmfsCloseFile(New);
        *Result = -24;
        return TRUE;
    }
    *Result = (LONG_PTR)NewFd;
    return TRUE;
}

NTSTATUS
TmLinuxChownInode(
    _Inout_ PTMFS_INODE Inode,
    _In_ ULONG Uid,
    _In_ ULONG Gid)
{
    NTSTATUS Status = TmfsSetOwner(Inode, (Uid == (ULONG)-1) ? Inode->Uid : Uid, (Gid == (ULONG)-1) ? Inode->Gid : Gid);

    if (NT_SUCCESS(Status) && Inode->FileType == TMFS_FILE_REGULAR)
    {
        ULONG Mode = Inode->Mode & ~(ULONG)04000;

        if (Mode & 010)
        {
            Mode &= ~(ULONG)02000;
        }
        TmfsSetMode(Inode, Mode);
    }
    return Status;
}

LONG_PTR
TmLinuxSysFchownat(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _In_ ULONG Uid,
    _In_ ULONG Gid,
    _In_ ULONG Flags)
{
    PTMFS_DENTRY Dentry;
    PTMFS_INODE Inode;
    PCHAR Path;
    NTSTATUS Status;

    if (Flags & ~(ULONG)(0x100 | TM_AT_EMPTY_PATH))
    {
        return -TM_EINVAL;
    }
    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_ACCESS_VIOLATION) ? -TM_EFAULT : TmLinuxErrno(Status);
    }
    if (Path[0] == '\0' && !(Flags & TM_AT_EMPTY_PATH))
    {
        TmLinuxFreeUserPath(Path);
        return -TM_ENOENT;
    }
    if (!(Flags & 0x100))
    {
        ULONG PathFd;

        if (TmLinuxFdOfPath(Path, &PathFd))
        {
            PTMFS_FILE File = TmfsGetFileFromFd(PathFd);

            TmLinuxFreeUserPath(Path);
            if (File == NULL || File->Inode == NULL)
            {
                return -TM_ENOENT;
            }
            Status = TmLinuxChownInode(File->Inode, Uid, Gid);
            if (NT_SUCCESS(Status) && File->Dentry != NULL)
            {
                TmLinuxNotifyDentry(File->Dentry, TM_IN_ATTRIB);
            }
            return NT_SUCCESS(Status) ? 0 : TmLinuxErrno(Status);
        }
    }
    Status = TmLinuxLookupAt(Dfd, Path, Flags, &Dentry);
    TmLinuxFreeUserPath(Path);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_INVALID_HANDLE) ? -TM_EBADF : TmLinuxErrno(Status);
    }
    Inode = Dentry->Inode;
    Status = TmLinuxChownInode(Inode, Uid, Gid);
    if (NT_SUCCESS(Status))
    {
        TmLinuxNotifyDentry(Dentry, TM_IN_ATTRIB);
    }
    TmfsDereferenceDentry(Dentry);
    return NT_SUCCESS(Status) ? 0 : TmLinuxErrno(Status);
}

LONG_PTR
TmLinuxSysLinkat(
    _In_ LONG OldDfd,
    _In_ PCSTR UserOld,
    _In_ LONG NewDfd,
    _In_ PCSTR UserNew,
    _In_ ULONG Flags)
{
    PTMFS_DENTRY Source = NULL, Dentry;
    PTMFS_INODE Inode;
    TM_AT_PATH At;
    PCHAR OldPath;
    ULONG Fd;
    LONG_PTR Result;
    NTSTATUS Status;

    if (Flags & ~(TM_AT_SYMLINK_FOLLOW | TM_AT_EMPTY_PATH))
    {
        return -TM_EINVAL;
    }
    Status = TmLinuxCopyUserPath(UserOld, &OldPath);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_ACCESS_VIOLATION) ? -TM_EFAULT : TmLinuxErrno(Status);
    }
    if (OldPath[0] == '\0' && !(Flags & TM_AT_EMPTY_PATH))
    {
        TmLinuxFreeUserPath(OldPath);
        return -TM_ENOENT;
    }
    if ((Flags & TM_AT_SYMLINK_FOLLOW) && TmLinuxFdOfPath(OldPath, &Fd))
    {
        PTMFS_FILE File = TmfsGetFileFromFd(Fd);

        if (File == NULL || File->Dentry == NULL)
        {
            Status = (File == NULL) ? STATUS_INVALID_HANDLE : STATUS_OBJECT_NAME_NOT_FOUND;
        }
        else
        {
            Source = TmfsReferenceDentry(File->Dentry);
            Status = STATUS_SUCCESS;
        }
    }
    else
    {
        Status = TmLinuxLookupAt(OldDfd, OldPath,
                                 ((Flags & TM_AT_SYMLINK_FOLLOW) ? 0 : TM_AT_SYMLINK_NOFOLLOW) |
                                 (Flags & TM_AT_EMPTY_PATH), &Source);
    }
    TmLinuxFreeUserPath(OldPath);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_INVALID_HANDLE) ? -TM_EBADF : TmLinuxErrno(Status);
    }

    Inode = Source->Inode;
    if (Inode == NULL)
    {
        TmfsDereferenceDentry(Source);
        return -TM_ENOENT;
    }
    if (Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        TmfsDereferenceDentry(Source);
        return -TM_EPERM;
    }
    if (Inode->Nlink == 0 && !Inode->Linkable)
    {
        TmfsDereferenceDentry(Source);
        return -TM_ENOENT;
    }

    Result = TmAtResolve(NewDfd, UserNew, &At);
    if (Result != 0)
    {
        TmfsDereferenceDentry(Source);
        return Result;
    }
    /* No hard links on an NT drive, nor between it and the rest */
    if (Inode->Host || TmfsIsHost(At.Parent))
    {
        TmAtRelease(&At);
        TmfsDereferenceDentry(Source);
        return (Inode->Host && TmfsIsHost(At.Parent)) ? -TM_EPERM : -18 /* EXDEV */;
    }
    if (TmAtIsDot(&At) || TmAtExists(&At))
    {
        Result = -TM_EEXIST;
        goto Done;
    }
    if (At.TrailingSlash)
    {
        Result = -TM_ENOENT;
        goto Done;
    }
    Dentry = TmfsCreateDentry((PCHAR)At.Leaf, At.LeafLength, Inode, At.Parent);
    if (Dentry == NULL)
    {
        Result = -TM_ENOMEM;
        goto Done;
    }
    Status = TmfsAddDentry(At.Parent, Dentry);
    if (!NT_SUCCESS(Status))
    {
        TmfsDestroyDentry(Dentry);
        Result = (Status == STATUS_OBJECT_NAME_COLLISION) ? -TM_EEXIST : TmLinuxErrno(Status);
        goto Done;
    }
    Inode->Nlink++;
    Inode->Linkable = FALSE;
    TmLinuxNotifyInode(Inode, TM_IN_ATTRIB);
    TmLinuxNotifyEntry(At.Parent, At.Leaf, At.LeafLength, TM_IN_CREATE, 0, FALSE);
    TmfsDereferenceDentry(Dentry);
    Result = 0;
Done:
    TmAtRelease(&At);
    TmfsDereferenceDentry(Source);
    return Result;
}

LONG_PTR
TmLinuxOpenTmpfile(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _In_ ULONG Flags,
    _In_ ULONG Mode)
{
    PTMFS_DENTRY Directory, Dentry;
    PTMFS_INODE Inode;
    PTMFS_FILE File;
    PCHAR Path;
    CHAR Name[24];
    ULONG Fd, Length;
    NTSTATUS Status;

    if ((Flags & TM_O_DIRECTORY) == 0 || (Flags & TM_O_CREAT) ||
        ((Flags & TM_O_ACCMODE) != 1 && (Flags & TM_O_ACCMODE) != 2))
    {
        return -TM_EINVAL;
    }
    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_ACCESS_VIOLATION) ? -TM_EFAULT : TmLinuxErrno(Status);
    }
    Status = TmLinuxLookupAt(Dfd, Path, 0, &Directory);
    TmLinuxFreeUserPath(Path);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_INVALID_HANDLE) ? -TM_EBADF : TmLinuxErrno(Status);
    }
    if (Directory->Inode == NULL || Directory->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        TmfsDereferenceDentry(Directory);
        return -TM_ENOTDIR;
    }
    TmfsDereferenceDentry(Directory);

    Inode = TmfsCreateInode(TmfsGetSuperblock(), TMFS_FILE_REGULAR, Mode & 07777 & ~TmAtUmask());
    if (Inode == NULL)
    {
        return -TM_ENOMEM;
    }
    Inode->Nlink = 0;
    Inode->Linkable = (Flags & TM_O_EXCL) == 0;
    Length = (ULONG)_snprintf(Name, sizeof(Name), "#%lu", Inode->InodeNumber);
    Dentry = TmfsCreateDentry(Name, Length, Inode, NULL);
    TmfsDereferenceInode(Inode);
    if (Dentry == NULL)
    {
        return -TM_ENOMEM;
    }
    Status = TmfsOpenFile(Dentry, Flags & (TM_O_ACCMODE | TM_O_APPEND | TM_O_NONBLOCK), &File);
    TmfsDereferenceDentry(Dentry);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }
    if (!NT_SUCCESS(TmfsAllocateFd(File, Flags & TM_O_CLOEXEC, &Fd)))
    {
        TmfsCloseFile(File);
        return -TM_EMFILE;
    }
    return (LONG_PTR)Fd;
}
