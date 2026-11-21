/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_xattr.c
 * PURPOSE:         Linux extended attribute system calls (setxattr, getxattr,
 *                  listxattr, removexattr and their l and f forms) on TMFS.
 *                  Written from the man pages (xattr(7), setxattr(2),
 *                  getxattr(2), listxattr(2), removexattr(2)); checked against
 *                  Linux by tests/linux-abi/l15_gaps.c.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EPERM        1
#define TM_ENOENT       2
#define TM_E2BIG        7
#define TM_EBADF        9
#define TM_ENOMEM       12
#define TM_EFAULT       14
#define TM_EEXIST       17
#define TM_EINVAL       22
#define TM_ENOSPC       28
#define TM_ERANGE       34
#define TM_ENODATA      61
#define TM_EOPNOTSUPP   95

#define TM_AT_FDCWD             (-100)
#define TM_AT_SYMLINK_NOFOLLOW  0x100
#define TM_XATTR_NAME_MAX       255
#define TM_XATTR_SIZE_MAX       65536
#define TM_XATTR_LIST_MAX       65536

typedef enum _TM_XATTR_OP
{
    TmXattrSet,
    TmXattrGet,
    TmXattrList,
    TmXattrRemove
} TM_XATTR_OP;

/* The name from user memory: 1 to 255 bytes, else -ERANGE */
static
LONG_PTR
TmXattrCopyName(
    _In_ PCSTR UserName,
    _Out_writes_(TM_XATTR_NAME_MAX + 1) PCHAR Name)
{
    ULONG i;

    __try
    {
        for (i = 0; i <= TM_XATTR_NAME_MAX; i++)
        {
            ProbeForRead((PVOID)(UserName + i), 1, 1);
            Name[i] = UserName[i];
            if (Name[i] == '\0')
            {
                break;
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }
    if (i == 0 || i > TM_XATTR_NAME_MAX)
    {
        return -TM_ERANGE;
    }
    return 0;
}

/* The namespace rules: user. only on regular files and directories,
 * trusted. and security. anywhere, system. (ACLs) not supported */
static
LONG_PTR
TmXattrCheckName(
    _In_ PTMFS_INODE Inode,
    _In_ PCSTR Name,
    _In_ BOOLEAN Write)
{
    static const PCSTR Prefixes[] = { "user.", "trusted.", "security." };
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(Prefixes); i++)
    {
        SIZE_T Length = strlen(Prefixes[i]);

        if (strncmp(Name, Prefixes[i], Length) == 0)
        {
            if (Name[Length] == '\0')
            {
                return -TM_EINVAL;
            }
            if (i == 0 && Inode->FileType != TMFS_FILE_REGULAR && Inode->FileType != TMFS_FILE_DIRECTORY)
            {
                return Write ? -TM_EPERM : -TM_ENODATA;
            }
            return 0;
        }
    }
    return -TM_EOPNOTSUPP;
}

static
LONG_PTR
TmXattrDo(
    _In_ PTMFS_INODE Inode,
    _In_ TM_XATTR_OP Op,
    _In_opt_ PCSTR Name,
    _In_opt_ PVOID Value,
    _In_ SIZE_T Size,
    _In_ ULONG Flags,
    _In_opt_ PVOID UserValue)
{
    LONG_PTR Result;
    NTSTATUS Status;
    ULONG Got = 0;
    PVOID Buffer = NULL;

    if (Op != TmXattrList)
    {
        Result = TmXattrCheckName(Inode, Name, (BOOLEAN)(Op == TmXattrSet || Op == TmXattrRemove));
        if (Result != 0)
        {
            return Result;
        }
    }
    switch (Op)
    {
        case TmXattrSet:
            Status = TmfsXattrSet(Inode, Name, Value, (ULONG)Size,
                                  ((Flags & 1) ? TMFS_XATTR_CREATE : 0) | ((Flags & 2) ? TMFS_XATTR_REPLACE : 0));
            if (NT_SUCCESS(Status))
            {
                Inode->Ctime = (ULONG)(KeQueryInterruptTime() / 10000000ULL);
                TmLinuxNotifyInode(Inode, TM_IN_ATTRIB);
                return 0;
            }
            return (Status == STATUS_OBJECT_NAME_COLLISION) ? -TM_EEXIST :
                   (Status == STATUS_NOT_FOUND) ? -TM_ENODATA :
                   (Status == STATUS_DISK_FULL) ? -TM_ENOSPC : -TM_ENOMEM;

        case TmXattrRemove:
            Status = TmfsXattrRemove(Inode, Name);
            if (NT_SUCCESS(Status))
            {
                Inode->Ctime = (ULONG)(KeQueryInterruptTime() / 10000000ULL);
                TmLinuxNotifyInode(Inode, TM_IN_ATTRIB);
                return 0;
            }
            return -TM_ENODATA;

        case TmXattrGet:
        case TmXattrList:
        {
            SIZE_T Max = (Op == TmXattrGet) ? TM_XATTR_SIZE_MAX : TM_XATTR_LIST_MAX;

            Size = min(Size, Max);
            if (Size != 0)
            {
                Buffer = ExAllocatePoolWithTag(PagedPool, Size, 'xLmT');
                if (Buffer == NULL)
                {
                    return -TM_ENOMEM;
                }
            }
            Status = (Op == TmXattrGet) ? TmfsXattrGet(Inode, Name, Buffer, (ULONG)Size, &Got)
                                        : TmfsXattrList(Inode, Buffer, (ULONG)Size, &Got);
            if (Status == STATUS_NOT_FOUND)
            {
                Result = -TM_ENODATA;
            }
            else if (Status == STATUS_BUFFER_TOO_SMALL)
            {
                Result = (Size >= Max) ? -TM_E2BIG : -TM_ERANGE;
            }
            else if (Size != 0 && Got != 0 && TmLinuxCopyToUser(UserValue, Buffer, Got, 1) != 0)
            {
                Result = -TM_EFAULT;
            }
            else
            {
                Result = (LONG_PTR)Got;
            }
            if (Buffer != NULL)
            {
                ExFreePoolWithTag(Buffer, 'xLmT');
            }
            return Result;
        }
    }
    return -TM_EINVAL;
}

/*
 * One entry point for the twelve calls. Path is NULL for the f forms (Fd
 * names the file). Value is the user buffer (set: input; get/list: output).
 */
LONG_PTR
TmLinuxSysXattr(
    _In_ ULONG Number,
    _In_opt_ PCSTR UserPath,
    _In_ LONG Fd,
    _In_opt_ PCSTR UserName,
    _In_opt_ PVOID UserValue,
    _In_ SIZE_T Size,
    _In_ ULONG Flags)
{
    ULONG Kind = (Number - 188) % 3;     /* 0 path, 1 lpath (no follow), 2 fd */
    TM_XATTR_OP Op = (TM_XATTR_OP)((Number - 188) / 3);
    CHAR Name[TM_XATTR_NAME_MAX + 1];
    PVOID Value = NULL;
    PTMFS_DENTRY Dentry = NULL;
    PTMFS_INODE Inode;
    LONG_PTR Result = 0;

    if (Op == TmXattrSet)
    {
        if (Flags & ~3UL)
        {
            return -TM_EINVAL;
        }
    }
    if (Op != TmXattrList)
    {
        Result = TmXattrCopyName(UserName, Name);
        if (Result != 0)
        {
            return Result;
        }
    }
    if (Op == TmXattrSet)
    {
        if (Size > TM_XATTR_SIZE_MAX)
        {
            return -TM_E2BIG;
        }
        if (Size != 0)
        {
            Value = ExAllocatePoolWithTag(PagedPool, Size, 'xLmT');
            if (Value == NULL)
            {
                return -TM_ENOMEM;
            }
            if (TmLinuxCopyFromUser(Value, UserValue, Size, 1) != 0)
            {
                ExFreePoolWithTag(Value, 'xLmT');
                return -TM_EFAULT;
            }
        }
    }

    if (Kind == 2)
    {
        PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

        if (File == NULL)
        {
            Result = -TM_EBADF;
        }
        else if (File->Inode == NULL || File->SpecialType != 0)
        {
            Result = -TM_EOPNOTSUPP;
        }
        else
        {
            Inode = File->Inode;
            Result = Inode->Host ? -95 /* EOPNOTSUPP: no xattrs on an NT drive */
                                 : TmXattrDo(Inode, Op, Name, Value, Size, Flags, UserValue);
        }
    }
    else
    {
        PCHAR Path;
        NTSTATUS Status = TmLinuxCopyUserPath(UserPath, &Path);

        if (!NT_SUCCESS(Status))
        {
            Result = (Status == STATUS_ACCESS_VIOLATION) ? -TM_EFAULT : TmLinuxErrno(Status);
        }
        else
        {
            if (Path[0] == '\0')
            {
                Result = -TM_ENOENT;
            }
            else
            {
                Status = TmLinuxLookupAt(TM_AT_FDCWD, Path, (Kind == 1) ? TM_AT_SYMLINK_NOFOLLOW : 0, &Dentry);
                Result = NT_SUCCESS(Status) ? 0 : TmLinuxErrno(Status);
            }
            TmLinuxFreeUserPath(Path);
        }
        if (Result == 0)
        {
            Inode = Dentry->Inode;
            Result = Inode->Host ? -95 /* EOPNOTSUPP: no xattrs on an NT drive */
                                 : TmXattrDo(Inode, Op, Name, Value, Size, Flags, UserValue);
            TmfsDereferenceDentry(Dentry);
        }
    }
    if (Value != NULL)
    {
        ExFreePoolWithTag(Value, 'xLmT');
    }
    return Result;
}
