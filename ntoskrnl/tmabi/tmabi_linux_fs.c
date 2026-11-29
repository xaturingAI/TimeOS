/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_fs.c
 * PURPOSE:         Linux personality file syscalls (stat, lseek, access, fcntl, readv, writev)
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_AT_FDCWD             (-100)
#define TM_AT_SYMLINK_NOFOLLOW  0x100
#define TM_AT_EACCESS           0x200
#define TM_AT_NO_AUTOMOUNT      0x800
#define TM_AT_EMPTY_PATH        0x1000
#define TM_PATH_MAX             4096
#define TM_IOV_MAX              1024
#define TM_SPLICE_F_NONBLOCK    2
#define TM_RW_MAX               0x7FFFF000

#define TM_O_ACCMODE            0x3
#define TM_O_APPEND             0x400
#define TM_O_NONBLOCK           0x800
#define TM_O_CLOEXEC            0x80000

#define TM_F_DUPFD              0
#define TM_F_GETFD              1
#define TM_F_SETFD              2
#define TM_F_GETFL              3
#define TM_F_SETFL              4
#define TM_F_DUPFD_CLOEXEC      1030
#define TM_F_ADD_SEALS          1033
#define TM_F_GET_SEALS          1034
#define TM_MFD_CLOEXEC          0x0001
#define TM_MFD_ALLOW_SEALING    0x0002
#define TM_MFD_HUGETLB          0x0004
#define TM_MFD_NAME_MAX         249

#define TM_S_IFIFO              0010000
#define TM_S_IFCHR              0020000
#define TM_S_IFDIR              0040000
#define TM_S_IFBLK              0060000
#define TM_S_IFREG              0100000
#define TM_S_IFLNK              0120000
#define TM_S_IFSOCK             0140000

LONG_PTR
TmLinuxErrno(
    _In_ NTSTATUS Status)
{
    switch (Status)
    {
        case STATUS_SUCCESS:                return 0;
        case STATUS_OBJECT_NAME_NOT_FOUND:
        case STATUS_OBJECT_PATH_NOT_FOUND:
        case STATUS_NO_SUCH_FILE:           return -2;
        case STATUS_INVALID_HANDLE:         return -9;
        case STATUS_NO_MEMORY:
        case STATUS_INSUFFICIENT_RESOURCES: return -12;
        case STATUS_ACCESS_DENIED:          return -13;
        case STATUS_ACCESS_VIOLATION:       return -14;
        case STATUS_OBJECT_NAME_COLLISION:  return -17;
        case STATUS_NOT_A_DIRECTORY:        return -20;
        case STATUS_FILE_IS_A_DIRECTORY:    return -21;
        case STATUS_INVALID_PARAMETER:      return -22;
        case STATUS_TOO_MANY_OPENED_FILES:  return -24;
        case STATUS_PIPE_BROKEN:            return -32;
        case STATUS_NAME_TOO_LONG:          return -36;
        case STATUS_TOO_MANY_LINKS:         return -40;     /* ELOOP: symbolic link loop */
        case STATUS_ALERTED:
        case STATUS_USER_APC:               return -4;      /* EINTR */
        case STATUS_DIRECTORY_NOT_EMPTY:    return -39;
        case STATUS_NOT_SUPPORTED:          return -95;
        case STATUS_NO_SUCH_DEVICE:         return -6;      /* ENXIO */
        case STATUS_PRIVILEGE_NOT_HELD:     return -1;      /* EPERM */
        case STATUS_CANNOT_DELETE:          return -13;     /* EACCES */
        case STATUS_SHARING_VIOLATION:      return -16;     /* EBUSY */
        case STATUS_NOT_SAME_DEVICE:        return -18;     /* EXDEV */
        case STATUS_FILE_TOO_LARGE:         return -27;     /* EFBIG */
        case STATUS_DISK_FULL:              return -28;     /* ENOSPC */
        case STATUS_OBJECT_NAME_INVALID:    return -22;     /* EINVAL */
        case TMFS_STATUS_SEALED:            return -1;
        case TMFS_STATUS_INTERRUPTED:       return -TM_ERESTARTSYS;
        case STATUS_PIPE_EMPTY:
        case STATUS_PIPE_BUSY:              return -11;
        default:                            return -5;
    }
}

NTSTATUS
TmLinuxCopyUserPath(
    _In_ PCSTR UserPath,
    _Outptr_ PCHAR *KernelPath)
{
    PCHAR Buffer;
    ULONG i;
    NTSTATUS Status = STATUS_NAME_TOO_LONG;

    Buffer = ExAllocatePoolWithTag(PagedPool, TM_PATH_MAX, 'pLmT');
    if (Buffer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    __try
    {
        for (i = 0; i < TM_PATH_MAX; i++)
        {
            if ((ULONG_PTR)(UserPath + i) >= (ULONG_PTR)MmUserProbeAddress)
            {
                Status = STATUS_ACCESS_VIOLATION;
                break;
            }
            Buffer[i] = UserPath[i];
            if (Buffer[i] == '\0')
            {
                Status = STATUS_SUCCESS;
                break;
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        Status = STATUS_ACCESS_VIOLATION;
    }

    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Buffer, 'pLmT');
        return Status;
    }

    *KernelPath = Buffer;
    return STATUS_SUCCESS;
}

VOID
TmLinuxFreeUserPath(
    _In_ PCHAR KernelPath)
{
    ExFreePoolWithTag(KernelPath, 'pLmT');
}

PTMFS_DENTRY
TmLinuxCwdOrRoot(
    _In_ PTMFS_DENTRY Root)
{
    PTM_LINUX_PROCESS_DATA Data =
        (PTM_LINUX_PROCESS_DATA)PsGetCurrentProcess()->AbiProcessData;

    if (Data != NULL && Data->CurrentWorkingDirectory != NULL)
    {
        return Data->CurrentWorkingDirectory;
    }
    return Root;
}

/*
 * "/proc/self" is the caller's own /proc/<pid> directory. It is not an entry
 * in the in-memory root (which is the same for every process): the prefix is
 * replaced here. Returns Path itself when there is nothing to replace.
 */
#define TM_PROC_SELF_BUFFER 320

static
PCSTR
TmLinuxResolveProcSelf(
    _In_ PCSTR Path,
    _Out_writes_(TM_PROC_SELF_BUFFER) PCHAR Buffer)
{
    int Length;

    if (strncmp(Path, "/proc/self", 10) != 0 || Path[10] != '/')
    {
        return Path;
    }
    Length = _snprintf(Buffer, TM_PROC_SELF_BUFFER, "/proc/%lu%s",
                       (ULONG)(ULONG_PTR)PsGetCurrentProcessId(), Path + 10);
    if (Length < 0 || Length >= TM_PROC_SELF_BUFFER)
    {
        return Path;
    }
    return Buffer;
}

NTSTATUS
TmLinuxLookupFromCwd(
    _In_ PTMFS_DENTRY Root,
    _In_ PUNICODE_STRING Path,
    _Out_ PTMFS_DENTRY *Dentry)
{
    PTMFS_DENTRY Base = Root;

    CHAR SelfBuffer[TM_PROC_SELF_BUFFER];
    PCHAR AnsiPath;
    ULONG AnsiLength;
    NTSTATUS Status;

    if (Path->Length == 0 || Path->Buffer[0] != L'/')
    {
        Base = TmLinuxCwdOrRoot(Root);
    }
    Status = TmfsUnicodeToAnsi(Path, &AnsiPath, &AnsiLength);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Status = TmfsLookupPathAnsi(Base, TmLinuxResolveProcSelf(AnsiPath, SelfBuffer), 0, Dentry);
    TmfsFreeAnsi(AnsiPath);
    return Status;
}

/* As TmLinuxLookupFromCwd, but a symbolic link as the last component is
 * returned itself (lstat, unlink, rename, readlink). */
NTSTATUS
TmLinuxLookupFromCwdNoFollow(
    _In_ PTMFS_DENTRY Root,
    _In_ PUNICODE_STRING Path,
    _Out_ PTMFS_DENTRY *Dentry)
{
    PTMFS_DENTRY Base = Root;
    CHAR SelfBuffer[TM_PROC_SELF_BUFFER];
    PCHAR AnsiPath;
    ULONG AnsiLength;
    NTSTATUS Status;

    if (Path->Length == 0 || Path->Buffer[0] != L'/')
    {
        Base = TmLinuxCwdOrRoot(Root);
    }
    Status = TmfsUnicodeToAnsi(Path, &AnsiPath, &AnsiLength);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Status = TmfsLookupPathAnsi(Base, TmLinuxResolveProcSelf(AnsiPath, SelfBuffer),
                                TMFS_LOOKUP_NOFOLLOW, Dentry);
    TmfsFreeAnsi(AnsiPath);
    return Status;
}

NTSTATUS
TmLinuxLookupAt(
    _In_ LONG Dfd,
    _In_ PCSTR Path,
    _In_ ULONG Flags,
    _Out_ PTMFS_DENTRY *Dentry)
{
    return TmLinuxLookupAtEx(Dfd, Path, Flags, Dentry, NULL);
}

NTSTATUS
TmLinuxLookupAtEx(
    _In_ LONG Dfd,
    _In_ PCSTR Path,
    _In_ ULONG Flags,
    _Out_ PTMFS_DENTRY *Dentry,
    _Out_opt_ PTMFS_MOUNT_CONTEXT Context)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMFS_DENTRY Base;
    CHAR SelfBuffer[TM_PROC_SELF_BUFFER];
    TMFS_MOUNT_CONTEXT BaseContext = { NULL, NULL };
    NTSTATUS Status;

    if (Context != NULL)
    {
        Context->MountPoint = NULL;
        Context->Root = NULL;
    }

    if (Superblock == NULL || Superblock->Root == NULL)
    {
        return STATUS_DEVICE_NOT_READY;
    }

    if (Path[0] == '/')
    {
        Base = Superblock->Root;
    }
    else if (Dfd == TM_AT_FDCWD)
    {
        Base = TmLinuxCwdOrRoot(Superblock->Root);
    }
    else
    {
        PTMFS_FILE DirFile = (Dfd >= 0) ? TmfsGetFileFromFd((ULONG)Dfd) : NULL;

        if (DirFile == NULL || DirFile->Dentry == NULL)
        {
            return STATUS_INVALID_HANDLE;
        }
        Base = DirFile->Dentry;
        if (Path[0] != '\0' && Base->Inode->FileType != TMFS_FILE_DIRECTORY)
        {
            return STATUS_NOT_A_DIRECTORY;
        }
    }

    if (Path[0] == '\0')
    {
        if (!(Flags & TM_AT_EMPTY_PATH))
        {
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }
        *Dentry = TmfsReferenceDentry(Base);
        return STATUS_SUCCESS;
    }

    if (Dfd == TM_AT_FDCWD && Path[0] != '/')
    {
        TmLinuxCwdContext(&BaseContext);
    }
    Status = TmfsLookupPathAnsiEx(Base, &BaseContext, TmLinuxResolveProcSelf(Path, SelfBuffer),
                                  (Flags & TM_AT_SYMLINK_NOFOLLOW) ? TMFS_LOOKUP_NOFOLLOW : 0,
                                  Dentry, Context);
    TmfsReleaseMountContext(&BaseContext);
    return Status;
}

/*
 * The Unix time of boot, in seconds. Inode times are stored relative to it.
 *
 * It is worked out from two clocks read one after the other, so a fresh value
 * can differ from the last one by a second; a time written with one value
 * and read back with the other would then be off by one. The first value is
 * therefore kept, and only replaced when the system clock has been set (a
 * difference of more than a second).
 */
static
ULONG64
TmLinuxUnixBootTime(VOID)
{
    static volatile LONG64 Kept;
    LARGE_INTEGER Now;
    LONG64 Fresh, Last;

    KeQuerySystemTime(&Now);
    Fresh = (LONG64)(((ULONG64)Now.QuadPart - KeQueryInterruptTime()) / 10000000ULL) -
            11644473600LL;
    Last = Kept;
    if (Last == 0 || Fresh - Last > 1 || Last - Fresh > 1)
    {
        Kept = Fresh;
        return (ULONG64)Fresh;
    }
    return (ULONG64)Last;
}

static
ULONG
TmLinuxModeOf(
    _In_ PTMFS_INODE Inode)
{
    ULONG Type;

    switch (Inode->FileType)
    {
        case TMFS_FILE_DIRECTORY: Type = TM_S_IFDIR; break;
        case TMFS_FILE_SYMLINK:   Type = TM_S_IFLNK; break;
        case TMFS_FILE_CHARDEV:   Type = TM_S_IFCHR; break;
        case TMFS_FILE_BLOCKDEV:  Type = TM_S_IFBLK; break;
        case TMFS_FILE_FIFO:      Type = TM_S_IFIFO; break;
        case TMFS_FILE_SOCKET:    Type = TM_S_IFSOCK; break;
        default:                  Type = TM_S_IFREG; break;
    }
    return Type | (Inode->Mode & 07777);
}

static
ULONG64
TmLinuxRdevOf(
    _In_ PTMFS_INODE Inode)
{
    if (Inode->FileType != TMFS_FILE_CHARDEV && Inode->FileType != TMFS_FILE_BLOCKDEV)
    {
        return 0;
    }
    if (Inode->Rdev != 0)
    {
        return Inode->Rdev;     /* made by mknod */
    }
    switch (Inode->DevType)
    {
        case TMFS_DEV_NULL:    return 0x103;
        case TMFS_DEV_ZERO:    return 0x105;
        case TMFS_DEV_URANDOM: return 0x109;
        case TMFS_DEV_TTY:     return 0x500;
        case TMFS_DEV_PTMX:    return 0x502;
        default:               return 0;
    }
}

static
VOID
TmLinuxBuildStat(
    _In_opt_ PTMFS_INODE Inode,
    _Out_writes_(18) ULONG64 *St)
{
    ULONG64 BootTime = TmLinuxUnixBootTime();
    ULONG64 Size;

    RtlZeroMemory(St, 18 * sizeof(ULONG64));
    St[0] = 1;
    St[7] = 4096;

    if (Inode == NULL)
    {
        St[2] = 1;
        St[3] = TM_S_IFIFO | 0600;
        return;
    }

    Size = Inode->Size;
    if (Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        Size = 4096;
    }
    else if (Inode->FileType == TMFS_FILE_SYMLINK && Inode->SymlinkTarget != NULL)
    {
        Size = strlen(Inode->SymlinkTarget);
    }

    St[1] = Inode->InodeNumber;
    St[2] = Inode->Nlink;
    St[3] = (ULONG64)TmLinuxModeOf(Inode) | ((ULONG64)Inode->Uid << 32);
    St[4] = Inode->Gid;
    St[5] = TmLinuxRdevOf(Inode);
    St[6] = Size;
    St[8] = (Size + 511) / 512;
    /* Inode times are seconds relative to boot; signed, so that a time set
     * with utimensat() may lie before boot */
    St[9] = BootTime + (LONG64)(LONG)Inode->Atime;
    St[11] = BootTime + (LONG64)(LONG)Inode->Mtime;
    St[13] = BootTime + (LONG64)(LONG)Inode->Ctime;
}
C_ASSERT(18 * sizeof(ULONG64) == 144);

static
LONG_PTR
TmLinuxCopyStatOut(
    _In_opt_ PTMFS_INODE Inode,
    _In_ PVOID UserBuffer)
{
    ULONG64 St[18];

    TmLinuxBuildStat(Inode, St);
    __try
    {
        ProbeForWrite(UserBuffer, sizeof(St), 8);
        RtlCopyMemory(UserBuffer, St, sizeof(St));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -14;
    }
    return 0;
}

LONG_PTR
TmLinuxSysFstat(
    _In_ LONG Fd,
    _In_ PVOID UserStat)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    if (File == NULL)
    {
        return -9;
    }
    if (File->IsPipeReadEnd || File->IsPipeWriteEnd)
    {
        return TmLinuxCopyStatOut(NULL, UserStat);
    }
    return TmLinuxCopyStatOut(File->Inode, UserStat);
}

LONG_PTR
TmLinuxSysFstatat(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _In_ PVOID UserStat,
    _In_ ULONG Flags)
{
    PTMFS_DENTRY Dentry;
    PCHAR Path;
    NTSTATUS Status;
    LONG_PTR Result;

    if (Flags & ~(TM_AT_SYMLINK_NOFOLLOW | TM_AT_NO_AUTOMOUNT | TM_AT_EMPTY_PATH))
    {
        return -22;
    }

    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }

    if (Path[0] == '\0' && (Flags & TM_AT_EMPTY_PATH) && Dfd != TM_AT_FDCWD)
    {
        TmLinuxFreeUserPath(Path);
        return TmLinuxSysFstat(Dfd, UserStat);
    }
    if (!(Flags & TM_AT_SYMLINK_NOFOLLOW))
    {
        ULONG PathFd;

        if (TmLinuxFdOfPath(Path, &PathFd))
        {
            TmLinuxFreeUserPath(Path);
            return (TmfsGetFileFromFd(PathFd) != NULL) ? TmLinuxSysFstat((LONG)PathFd, UserStat) : -2;
        }
    }

    Status = TmLinuxLookupAt(Dfd, Path, Flags, &Dentry);
    TmLinuxFreeUserPath(Path);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }

    Result = TmLinuxCopyStatOut(Dentry->Inode, UserStat);
    TmfsDereferenceDentry(Dentry);
    return Result;
}

LONG_PTR
TmLinuxSysStatx(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _In_ ULONG Flags,
    _In_ ULONG Mask,
    _In_ PVOID UserStatx)
{
    UCHAR Out[256];
    ULONG64 St[18];
    PTMFS_DENTRY Dentry = NULL;
    PTMFS_INODE Inode = NULL;
    PCHAR Path;
    NTSTATUS Status;
    ULONG64 Rdev;

    if ((Flags & ~(TM_AT_SYMLINK_NOFOLLOW | TM_AT_NO_AUTOMOUNT | TM_AT_EMPTY_PATH | 0x6000)) ||
        (Flags & 0x6000) == 0x6000 || (Mask & 0x80000000U))
    {
        return -22;
    }
    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }
    {
        ULONG PathFd;

        if (!(Flags & TM_AT_SYMLINK_NOFOLLOW) && TmLinuxFdOfPath(Path, &PathFd))
        {
            if (TmfsGetFileFromFd(PathFd) == NULL)
            {
                TmLinuxFreeUserPath(Path);
                return -2;
            }
            Path[0] = '\0';
            Dfd = (LONG)PathFd;
            Flags |= TM_AT_EMPTY_PATH;
        }
    }
    if (Path[0] == '\0' && (Flags & TM_AT_EMPTY_PATH) && Dfd != TM_AT_FDCWD)
    {
        PTMFS_FILE File = (Dfd >= 0) ? TmfsGetFileFromFd((ULONG)Dfd) : NULL;

        TmLinuxFreeUserPath(Path);
        if (File == NULL)
        {
            return -9;
        }
        if (!File->IsPipeReadEnd && !File->IsPipeWriteEnd)
        {
            Inode = File->Inode;
        }
        TmLinuxBuildStat(Inode, St);
    }
    else
    {
        Status = TmLinuxLookupAt(Dfd, (Path[0] == '\0' && (Flags & TM_AT_EMPTY_PATH)) ? "." : Path,
                                 Flags & TM_AT_SYMLINK_NOFOLLOW, &Dentry);
        TmLinuxFreeUserPath(Path);
        if (!NT_SUCCESS(Status))
        {
            return TmLinuxErrno(Status);
        }
        TmLinuxBuildStat(Dentry->Inode, St);
        TmfsDereferenceDentry(Dentry);
    }

    RtlZeroMemory(Out, sizeof(Out));
    *(PULONG)(Out + 0) = 0x7ff;
    *(PULONG)(Out + 4) = (ULONG)St[7];
    *(PULONG)(Out + 16) = (ULONG)St[2];
    *(PULONG)(Out + 20) = (ULONG)(St[3] >> 32);
    *(PULONG)(Out + 24) = (ULONG)St[4];
    *(PUSHORT)(Out + 28) = (USHORT)St[3];
    *(PULONG64)(Out + 32) = St[1];
    *(PULONG64)(Out + 40) = St[6];
    *(PULONG64)(Out + 48) = St[8];
    *(PULONG64)(Out + 64) = St[9];
    *(PULONG)(Out + 72) = (ULONG)St[10];
    *(PULONG64)(Out + 96) = St[13];
    *(PULONG)(Out + 104) = (ULONG)St[14];
    *(PULONG64)(Out + 112) = St[11];
    *(PULONG)(Out + 120) = (ULONG)St[12];
    Rdev = St[5];
    *(PULONG)(Out + 128) = (ULONG)(((Rdev >> 8) & 0xfff) | ((Rdev >> 32) & ~0xfffULL));
    *(PULONG)(Out + 132) = (ULONG)((Rdev & 0xff) | ((Rdev >> 12) & ~0xffULL));
    *(PULONG)(Out + 136) = (ULONG)(((St[0] >> 8) & 0xfff) | ((St[0] >> 32) & ~0xfffULL));
    *(PULONG)(Out + 140) = (ULONG)((St[0] & 0xff) | ((St[0] >> 12) & ~0xffULL));
    __try
    {
        ProbeForWrite(UserStatx, sizeof(Out), 8);
        RtlCopyMemory(UserStatx, Out, sizeof(Out));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -14;
    }
    return 0;
}

/* The path of a dentry as the caller sees it (its root and mounts), or from
 * the filesystem root, or FALSE if it no longer has one */
static
BOOLEAN
TmLinuxDentryPath(
    _In_ PTMFS_DENTRY Dentry,
    _Out_writes_(Size) PCHAR Path,
    _In_ ULONG Size)
{
    PTMFS_DENTRY Names[64];
    ULONG Depth = 0, Pos = 0, i;

    if (TmLinuxViewPath(Dentry, Path, Size))
    {
        return TRUE;
    }

    while (Dentry != NULL && Dentry->Parent != NULL && Depth < 64)
    {
        Names[Depth++] = Dentry;
        Dentry = Dentry->Parent;
    }
    if (Dentry == NULL || Depth == 64)
    {
        return FALSE;
    }
    if (Depth == 0)
    {
        Path[Pos++] = '/';
    }
    for (i = Depth; i > 0; i--)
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
    Path[Pos] = '\0';
    return TRUE;
}

static
VOID
TmLinuxFileTarget(
    _In_ PTMFS_FILE File,
    _Out_writes_(Size) PCHAR Target,
    _In_ ULONG Size)
{
    if (File->SpecialType == TM_SPECIAL_TTY)
    {
        TmLinuxTtyName(File->SpecialContext, Target, Size);
    }
    else if (File->SpecialType == TM_SPECIAL_PTMX)
    {
        _snprintf(Target, Size, "/dev/ptmx");
    }
    else if (File->SpecialType == TM_SPECIAL_PIDFD)
    {
        _snprintf(Target, Size, "anon_inode:[pidfd]");
    }
#ifdef ENABLE_TM_LINUX_INPUT
    else if (File->SpecialType == TM_SPECIAL_EVDEV)
    {
        TmLinuxEvdevName(File, Target, Size);
    }
#endif
#ifdef ENABLE_TM_LINUX_DRM
    else if (File->SpecialType == TM_SPECIAL_DRM)
    {
        TmLinuxDrmName(File, Target, Size);
    }
    else if (File->SpecialType == TM_SPECIAL_DMABUF)
    {
        _snprintf(Target, Size, "/dmabuf:");
    }
#endif
    else if (File->SpecialType == TM_SPECIAL_NTFILE)
    {
        _snprintf(Target, Size, "pipe:[nt]");
    }
    else if (File->IsPipeReadEnd || File->IsPipeWriteEnd)
    {
        _snprintf(Target, Size, "pipe:[%lu]", File->Inode != NULL ? File->Inode->InodeNumber : 0);
    }
    else if (File->Inode != NULL && File->Inode->FileType == TMFS_FILE_SOCKET)
    {
        _snprintf(Target, Size, "socket:[%lu]", File->Inode->InodeNumber);
    }
    else if (File->SpecialType != 0)
    {
        _snprintf(Target, Size, (File->SpecialType == TM_SPECIAL_INOTIFY) ? "anon_inode:%s" : "anon_inode:[%s]",
                  File->SpecialType == TM_SPECIAL_INOTIFY ? "inotify" :
                  File->SpecialType == 1 ? "eventpoll" :
                  File->SpecialType == 2 ? "timerfd" :
                  File->SpecialType == TM_SPECIAL_EVENTFD ? "eventfd" : "signalfd");
    }
    else if (File->Inode != NULL && File->Inode->Memfd && File->Dentry != NULL)
    {
        _snprintf(Target, Size, "/%s (deleted)", File->Dentry->Name);
    }
    else if (File->Dentry == NULL || !TmLinuxDentryPath(File->Dentry, Target, Size))
    {
        _snprintf(Target, Size, "anon_inode:[unknown]");
    }
    Target[Size - 1] = '\0';
}

BOOLEAN
TmLinuxFdTarget(
    _In_ ULONG Fd,
    _Out_writes_(Size) PCHAR Target,
    _In_ ULONG Size)
{
    PTMFS_FILE File = TmfsGetFileFromFd(Fd);

    if (File == NULL)
    {
        return FALSE;
    }
    TmLinuxFileTarget(File, Target, Size);
    return TRUE;
}

/* How many descriptor slots a Linux process's table has (0 if none) */
ULONG
TmLinuxProcessFdCapacity(
    _In_ HANDLE ProcessId)
{
    PEPROCESS Process;
    ULONG Capacity = 0;

    if (!NT_SUCCESS(PsLookupProcessByProcessId(ProcessId, &Process)))
    {
        return 0;
    }
    if (Process->AbiPersonality == PsGetCurrentProcess()->AbiPersonality)
    {
        PTM_LINUX_PROCESS_DATA Data;

        TmLinuxSignalLockProcessData();
        Data = Process->AbiProcessData;
        if (Data != NULL)
        {
            Capacity = TmfsFdTableCapacity(Data->FdTable);
        }
        TmLinuxSignalUnlockProcessData();
    }
    ObDereferenceObject(Process);
    return Capacity;
}

/* The same for a descriptor of any Linux process */
BOOLEAN
TmLinuxProcessFdTarget(
    _In_ HANDLE ProcessId,
    _In_ ULONG Fd,
    _Out_writes_(Size) PCHAR Target,
    _In_ ULONG Size)
{
    PEPROCESS Process;
    PTMFS_FILE File = NULL;

    if (ProcessId == PsGetCurrentProcessId())
    {
        return TmLinuxFdTarget(Fd, Target, Size);
    }
    if (!NT_SUCCESS(PsLookupProcessByProcessId(ProcessId, &Process)))
    {
        return FALSE;
    }
    if (Process->AbiPersonality == PsGetCurrentProcess()->AbiPersonality)
    {
        PTM_LINUX_PROCESS_DATA Data;

        TmLinuxSignalLockProcessData();
        Data = Process->AbiProcessData;
        if (Data != NULL)
        {
            File = TmfsFdTableGetFile(Data->FdTable, Fd);
        }
        TmLinuxSignalUnlockProcessData();
    }
    ObDereferenceObject(Process);
    if (File == NULL)
    {
        return FALSE;
    }
    TmLinuxFileTarget(File, Target, Size);
    TmfsCloseFile(File);
    return TRUE;
}

/*
 * The target of /proc/<caller's pid>/fd/N, as Linux names it: the file's
 * path, "/dev/pts/N", "pipe:[inode]", "socket:[inode]" or
 * "anon_inode:[kind]", for any Linux process.
 * Returns FALSE if Path is not such a name.
 */
static
BOOLEAN
TmLinuxProcFdTarget(
    _In_ PCSTR Path,
    _Out_writes_(Size) PCHAR Target,
    _In_ ULONG Size,
    _Out_ PLONG_PTR Error)
{
    ULONG Fd = 0, Pid = 0;
    PCSTR p;

    *Error = 0;
    if (strncmp(Path, "/proc/", 6) != 0)
    {
        return FALSE;
    }
    for (p = Path + 6; *p >= '0' && *p <= '9'; p++)
    {
        if (Pid > 100000000)
        {
            return FALSE;
        }
        Pid = Pid * 10 + (ULONG)(*p - '0');
    }
    if (p == Path + 6 || strncmp(p, "/fd/", 4) != 0 || p[4] == '\0')
    {
        return FALSE;
    }
    for (p += 4; *p != '\0'; p++)
    {
        if (*p < '0' || *p > '9' || Fd > 100000)
        {
            return FALSE;
        }
        Fd = Fd * 10 + (ULONG)(*p - '0');
    }
    if (!TmLinuxProcessFdTarget(UlongToHandle(Pid), Fd, Target, Size))
    {
        *Error = -2;    /* ENOENT */
    }
    return TRUE;
}

/*
 * readlink() and readlinkat(). The result is not NUL-terminated and is cut
 * to the buffer size, as on Linux.
 */
LONG_PTR
TmLinuxSysReadlinkat(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _Out_ PVOID UserBuffer,
    _In_ SIZE_T BufferSize)
{
    PTMFS_DENTRY Dentry = NULL;
    CHAR FdTarget[260];
    CHAR LinkTarget[64];
    PCSTR Target;
    PCHAR Path = NULL;
    SIZE_T Length;
    NTSTATUS Status;
    LONG_PTR Result;

    if ((LONG_PTR)BufferSize <= 0)
    {
        return -22;
    }
    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }

    {
        CHAR SelfBuffer[TM_PROC_SELF_BUFFER];
        LONG_PTR Error;

        if (TmLinuxProcFdTarget(TmLinuxResolveProcSelf(Path, SelfBuffer), FdTarget,
                                sizeof(FdTarget), &Error))
        {
            TmLinuxFreeUserPath(Path);
            Path = NULL;
            if (Error != 0)
            {
                return Error;
            }
            Target = FdTarget;
            goto Copy;
        }
    }

    Status = TmLinuxLookupAt(Dfd, Path, TM_AT_SYMLINK_NOFOLLOW, &Dentry);
    if (!NT_SUCCESS(Status))
    {
        TmLinuxFreeUserPath(Path);
        return TmLinuxErrno(Status);
    }
    if (Dentry->Inode->FileType == TMFS_FILE_SYMLINK && Dentry->Inode->DevType == TMFS_DEV_DYNLINK)
    {
        if (!TmfsLinkTarget(Dentry, LinkTarget, sizeof(LinkTarget)))
        {
            TmfsDereferenceDentry(Dentry);
            TmLinuxFreeUserPath(Path);
            return -2;
        }
        Target = LinkTarget;
        goto Copy;
    }
    if (Dentry->Inode->FileType != TMFS_FILE_SYMLINK || Dentry->Inode->Data == NULL)
    {
        TmfsDereferenceDentry(Dentry);
        TmLinuxFreeUserPath(Path);
        return -22;     /* EINVAL: not a symbolic link */
    }
    Target = (PCSTR)Dentry->Inode->Data;

Copy:
    Length = strlen(Target);
    if (Length > BufferSize)
    {
        Length = BufferSize;
    }
    Result = (LONG_PTR)Length;
    __try
    {
        ProbeForWrite(UserBuffer, Length, 1);
        RtlCopyMemory(UserBuffer, Target, Length);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        Result = -14;
    }

    if (Dentry != NULL)
    {
        TmfsDereferenceDentry(Dentry);
    }
    if (Path != NULL)
    {
        TmLinuxFreeUserPath(Path);
    }
    return Result;
}

/*
 * utimensat(dfd, path, times[2], flags). path == NULL changes the file open
 * as dfd (futimens). times == NULL sets both times to now. Only whole seconds
 * are kept (TMFS stores seconds).
 * struct timespec and UTIME_NOW / UTIME_OMIT: Linux UAPI include/uapi/linux/
 * time_types.h and include/linux/stat.h values, logged in THIRD_PARTY.md.
 */
#define TM_UTIME_NOW    0x3FFFFFFF
#define TM_UTIME_OMIT   0x3FFFFFFE

LONG_PTR
TmLinuxSysUtimensat(
    _In_ LONG Dfd,
    _In_opt_ PCSTR UserPath,
    _In_opt_ PVOID UserTimes,
    _In_ ULONG Flags)
{
    LONG64 Times[4];

    if (UserTimes != NULL)
    {
        __try
        {
            ProbeForRead(UserTimes, sizeof(Times), 1);
            RtlCopyMemory(Times, UserTimes, sizeof(Times));
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -14;
        }
    }
    return TmLinuxUtimensatTimes(Dfd, UserPath, (UserTimes != NULL) ? Times : NULL, Flags);
}

LONG_PTR
TmLinuxUtimensatTimes(
    _In_ LONG Dfd,
    _In_opt_ PCSTR UserPath,
    _In_reads_opt_(4) const LONG64 *KernelTimes,
    _In_ ULONG Flags)
{
    LONG64 Times[4] = { 0, TM_UTIME_NOW, 0, TM_UTIME_NOW };
    PTMFS_DENTRY Dentry = NULL;
    PTMFS_INODE Inode;
    LONG64 UnixNow, BootTime;
    NTSTATUS Status;
    ULONG Index;

    if (Flags & ~TM_AT_SYMLINK_NOFOLLOW)
    {
        return -22;
    }
    if (KernelTimes != NULL)
    {
        RtlCopyMemory(Times, KernelTimes, sizeof(Times));
    }
    for (Index = 1; Index < 4; Index += 2)
    {
        if (Times[Index] != TM_UTIME_NOW && Times[Index] != TM_UTIME_OMIT &&
            (Times[Index] < 0 || Times[Index] > 999999999))
        {
            return -22;
        }
    }

    if (UserPath == NULL)
    {
        PTMFS_FILE File = (Dfd >= 0) ? TmfsGetFileFromFd((ULONG)Dfd) : NULL;

        if (File == NULL || File->Inode == NULL)
        {
            return -9;
        }
        Inode = File->Inode;
    }
    else
    {
        PCHAR Path;

        Status = TmLinuxCopyUserPath(UserPath, &Path);
        if (!NT_SUCCESS(Status))
        {
            return TmLinuxErrno(Status);
        }
        Status = TmLinuxLookupAt(Dfd, Path, Flags, &Dentry);
        TmLinuxFreeUserPath(Path);
        if (!NT_SUCCESS(Status))
        {
            return TmLinuxErrno(Status);
        }
        Inode = Dentry->Inode;
    }

    BootTime = (LONG64)TmLinuxUnixBootTime();
    UnixNow = BootTime + (LONG64)(KeQueryInterruptTime() / 10000000ULL);

    if (Times[1] != TM_UTIME_OMIT)
    {
        Inode->Atime = (ULONG)(LONG)(((Times[1] == TM_UTIME_NOW) ? UnixNow : Times[0]) - BootTime);
    }
    if (Times[3] != TM_UTIME_OMIT)
    {
        Inode->Mtime = (ULONG)(LONG)(((Times[3] == TM_UTIME_NOW) ? UnixNow : Times[2]) - BootTime);
    }
    Inode->Ctime = (ULONG)(LONG)(UnixNow - BootTime);
    if (Inode->Host)
    {
        /* A file of an NT drive: the drive keeps the times */
        PTMFS_DENTRY Target = (Dentry != NULL) ? Dentry : TmfsGetFileFromFd((ULONG)Dfd)->Dentry;

        if (Target != NULL)
        {
            Status = TmfsHostSetTimes(Target,
                                      (Times[1] == TM_UTIME_OMIT) ? -1 : BootTime + (LONG)Inode->Atime,
                                      (Times[3] == TM_UTIME_OMIT) ? -1 : BootTime + (LONG)Inode->Mtime);
            if (!NT_SUCCESS(Status))
            {
                if (Dentry != NULL)
                {
                    TmfsDereferenceDentry(Dentry);
                }
                return TmLinuxErrno(Status);
            }
        }
    }

    if (Dentry != NULL)
    {
        TmLinuxNotifyDentry(Dentry, TM_IN_ATTRIB);
        TmfsDereferenceDentry(Dentry);
    }
    else
    {
        TmLinuxNotifyDentry(TmfsGetFileFromFd((ULONG)Dfd)->Dentry, TM_IN_ATTRIB);
    }
    return 0;
}

/*
 * sysinfo(). struct sysinfo for x86-64 is 112 bytes (Linux UAPI
 * include/uapi/linux/sysinfo.h, logged in THIRD_PARTY.md). Load averages,
 * shared, buffer and swap figures are reported as 0.
 */
LONG_PTR
TmLinuxSysSysinfo(
    _Out_ PVOID UserInfo)
{
    ULONG64 Info[14];
    PEPROCESS Process;
    USHORT Processes = 0;

    C_ASSERT(sizeof(Info) == 112);
    RtlZeroMemory(Info, sizeof(Info));

    for (Process = PsGetNextProcess(NULL); Process != NULL; Process = PsGetNextProcess(Process))
    {
        Processes++;
    }

    Info[0] = KeQueryInterruptTime() / 10000000ULL;             /* uptime, seconds */
    Info[4] = (ULONG64)MmNumberOfPhysicalPages * PAGE_SIZE;      /* totalram */
    Info[5] = (ULONG64)MmAvailablePages * PAGE_SIZE;             /* freeram */
    *(PUSHORT)&Info[10] = Processes;                             /* procs */
    *(PULONG)&Info[13] = 1;                                      /* mem_unit: bytes */

    __try
    {
        ProbeForWrite(UserInfo, sizeof(Info), 1);
        RtlCopyMemory(UserInfo, Info, sizeof(Info));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -14;
    }
    return 0;
}

#define TM_TMPFS_MAGIC          0x01021994
#define TM_PROC_SUPER_MAGIC     0x9fa0
#define TM_SYSFS_MAGIC          0x62656572
#define TM_DEVPTS_SUPER_MAGIC   0x1cd1
#define TM_PIPEFS_MAGIC         0x50495045
#define TM_SOCKFS_MAGIC         0x534F434B
#define TM_ANON_INODE_FS_MAGIC  0x09041934
#define TM_ST_VALID             0x0020

static
ULONG64
TmLinuxFsMagicOf(
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_DENTRY Top = Dentry;

    if (TmfsIsHost(Dentry))
    {
        return TmfsHostFsMagic(Dentry);
    }
    while (Top->Parent != NULL && Top->Parent->Parent != NULL)
    {
        Top = Top->Parent;
    }
    if (Top->Parent != NULL && Top->Name != NULL)
    {
        if (strcmp(Top->Name, "proc") == 0)
        {
            return TM_PROC_SUPER_MAGIC;
        }
        if (strcmp(Top->Name, "sys") == 0)
        {
            return TM_SYSFS_MAGIC;
        }
    }
    return TM_TMPFS_MAGIC;
}

static
LONG_PTR
TmLinuxCopyStatfs(
    _In_ ULONG64 Magic,
    _Out_ PVOID UserStatfs)
{
    ULONG64 Out[15];
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();

    C_ASSERT(sizeof(Out) == 120);
    RtlZeroMemory(Out, sizeof(Out));
    Out[0] = Magic;
    Out[1] = PAGE_SIZE;
    if (Magic == TM_TMPFS_MAGIC)
    {
        ULONG64 Total = (ULONG64)MmNumberOfPhysicalPages / 2;
        ULONG64 Used = (Superblock != NULL && Superblock->InodeCount > 0) ? (ULONG64)Superblock->InodeCount : 0;

        Out[2] = Total;
        Out[3] = min((ULONG64)MmAvailablePages, Total);
        Out[4] = Out[3];
        Out[5] = Total;
        Out[6] = Total - min(Used, Total);
    }
    Out[8] = 255;
    Out[9] = PAGE_SIZE;
    Out[10] = TM_ST_VALID | 0x0400;
    if (Magic == TM_PROC_SUPER_MAGIC || Magic == TM_SYSFS_MAGIC)
    {
        Out[10] |= 0x0002 | 0x0004 | 0x0008;
    }
    else if (Magic == TM_DEVPTS_SUPER_MAGIC)
    {
        Out[10] |= 0x0002 | 0x0008;
    }
    return TmLinuxCopyToUser(UserStatfs, Out, sizeof(Out), 8);
}

LONG_PTR
TmLinuxSysStatfs(
    _In_ PCSTR UserPath,
    _Out_ PVOID UserStatfs)
{
    PTMFS_DENTRY Dentry;
    PCHAR Path;
    ULONG64 Magic;
    NTSTATUS Status;

    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_ACCESS_VIOLATION) ? -14 : TmLinuxErrno(Status);
    }
    Status = TmLinuxLookupAt(TM_AT_FDCWD, Path, 0, &Dentry);
    TmLinuxFreeUserPath(Path);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }
    Magic = TmLinuxFsMagicOf(Dentry);
    TmfsDereferenceDentry(Dentry);
    return TmLinuxCopyStatfs(Magic, UserStatfs);
}

LONG_PTR
TmLinuxSysFstatfs(
    _In_ LONG Fd,
    _Out_ PVOID UserStatfs)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    ULONG64 Magic;

    if (File == NULL)
    {
        return -9;
    }
    if (File->IsPipeReadEnd || File->IsPipeWriteEnd)
    {
        Magic = TM_PIPEFS_MAGIC;
    }
    else if (File->Inode != NULL && File->Inode->FileType == TMFS_FILE_SOCKET)
    {
        Magic = TM_SOCKFS_MAGIC;
    }
    else if (File->Dentry != NULL)
    {
        Magic = TmLinuxFsMagicOf(File->Dentry);
    }
    else if (File->SpecialType == TM_SPECIAL_TTY)
    {
        Magic = TM_DEVPTS_SUPER_MAGIC;
    }
    else
    {
        Magic = TM_ANON_INODE_FS_MAGIC;
    }
    return TmLinuxCopyStatfs(Magic, UserStatfs);
}

LONG_PTR
TmLinuxSysLseek(
    _In_ LONG Fd,
    _In_ LONG64 Offset,
    _In_ ULONG Whence)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    ULONG64 NewOffset;
    NTSTATUS Status;

    if (File == NULL)
    {
        return -9;
    }
#ifdef ENABLE_TM_LINUX_DRM
    if (File->SpecialType == TM_SPECIAL_DMABUF)
    {
        return TmLinuxDmaBufLseek(File, Offset, Whence);
    }
#endif
    if (File->IsPipeReadEnd || File->IsPipeWriteEnd ||
        (File->Inode != NULL && File->Inode->FileType == TMFS_FILE_FIFO) ||
        File->IsPtyMaster || File->IsPtySlave ||
        (File->Inode != NULL && File->Inode->FileType == TMFS_FILE_CHARDEV &&
         File->Inode->DevType == TMFS_DEV_TTY))
    {
        return -29;
    }
    if (Whence > 2)
    {
        return -22;
    }

    Status = TmfsSeekFile(File, Offset, Whence, &NewOffset);
    if (!NT_SUCCESS(Status))
    {
        return -22;
    }
    return (LONG_PTR)NewOffset;
}

LONG_PTR
TmLinuxSysFaccessat(
    _In_ LONG Dfd,
    _In_ PCSTR UserPath,
    _In_ ULONG Mode,
    _In_ ULONG Flags)
{
    PTMFS_DENTRY Dentry;
    PCHAR Path;
    NTSTATUS Status;
    LONG_PTR Result = 0;

    if (Mode & ~7U)
    {
        return -22;
    }
    if (Flags & ~(TM_AT_EACCESS | TM_AT_SYMLINK_NOFOLLOW | TM_AT_EMPTY_PATH))
    {
        return -22;
    }

    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }
    Status = TmLinuxLookupAt(Dfd, Path, Flags, &Dentry);
    TmLinuxFreeUserPath(Path);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }

    if ((Mode & 1) && Dentry->Inode->FileType != TMFS_FILE_DIRECTORY &&
        !(Dentry->Inode->Mode & 0111))
    {
        Result = -13;
    }

    TmfsDereferenceDentry(Dentry);
    return Result;
}

LONG_PTR
TmLinuxSysFcntl(
    _In_ LONG Fd,
    _In_ ULONG Cmd,
    _In_ ULONG64 Arg)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    NTSTATUS Status;
    ULONG Flags;
    ULONG NewFd;

    if (File == NULL)
    {
        return -9;
    }

    switch (Cmd)
    {
        case TM_F_DUPFD:
        case TM_F_DUPFD_CLOEXEC:
            if (Arg >= TmLinuxNofileLimit())
            {
                return -22;
            }
            TmfsReferenceFile(File);
            Status = TmfsAllocateFdFrom(File,
                                        (Cmd == TM_F_DUPFD_CLOEXEC) ? TM_O_CLOEXEC : 0,
                                        (ULONG)Arg, &NewFd);
            if (!NT_SUCCESS(Status))
            {
                TmfsCloseFile(File);
                return -24;
            }
            return (LONG_PTR)NewFd;

        case TM_F_GETFD:
            Status = TmfsGetFdFlags((ULONG)Fd, &Flags);
            return NT_SUCCESS(Status) ? (LONG_PTR)Flags : -9;

        case TM_F_SETFD:
            Status = TmfsSetFdFlags((ULONG)Fd, (ULONG)Arg);
            return NT_SUCCESS(Status) ? 0 : -9;

        case TM_F_GETFL:
            return (LONG_PTR)(File->Flags & (TM_O_ACCMODE | TM_O_APPEND | TM_O_NONBLOCK));

        case TM_F_SETFL:
            File->Flags = (File->Flags & ~(TM_O_APPEND | TM_O_NONBLOCK)) |
                          ((ULONG)Arg & (TM_O_APPEND | TM_O_NONBLOCK));
            return 0;

        case 5:
        case 6:
        case 7:
        case 36:
        case 37:
        case 38:
            return TmLinuxSysFcntlLock(File, Cmd, (PVOID)(ULONG_PTR)Arg);

        case 1031:
        case 1032:
        {
            ULONG Size = 0, Want = 0;

            if (Cmd == 1031)
            {
                if (Arg > 0x80000000ULL)
                {
                    return -22;
                }
                for (Want = PAGE_SIZE; Want < (ULONG)Arg; Want <<= 1)
                {
                }
            }
            Status = TmfsPipeSize(File, Want, &Size);
            if (Status == STATUS_INVALID_HANDLE)
            {
                return -9;
            }
            if (Status == STATUS_DEVICE_BUSY)
            {
                return -16;
            }
            return NT_SUCCESS(Status) ? (LONG_PTR)Size : -12;
        }

        case TM_F_GET_SEALS:
        case TM_F_ADD_SEALS:
            if (File->SpecialType != 0 || File->IsPipeReadEnd || File->IsPipeWriteEnd ||
                File->Inode == NULL || File->Inode->FileType != TMFS_FILE_REGULAR || File->Inode->DevType != 0)
            {
                return -22;
            }
            if (Cmd == TM_F_GET_SEALS)
            {
                return File->Inode->Memfd ? (LONG_PTR)File->Inode->Seals : TMFS_SEAL_SEAL;
            }
            if ((File->Flags & TM_O_ACCMODE) == 0 || !File->Inode->Memfd)
            {
                return -1;
            }
            return TmLinuxMemfdAddSeals(File->Inode, (ULONG)Arg);

        default:
            DPRINT1("TMABI LINUX: fcntl cmd %lu not supported: -EINVAL\n", Cmd);
            return -22;
    }
}

LONG_PTR
TmLinuxReadFile(
    _In_ PTMFS_FILE File,
    _Out_writes_bytes_(Length) PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    ULONG Done = 0;
    NTSTATUS Status;

    if (File->SpecialType != 0)
    {
        return TmLinuxSpecialRead(File, UserBuffer, Length);
    }
    if ((File->Flags & TM_O_ACCMODE) == 1)
    {
        return -9;
    }
    if (File->Inode != NULL && File->Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        return -21;
    }
    if (Length > TM_RW_MAX)
    {
        Length = TM_RW_MAX;
    }
    if (Length == 0)
    {
        return 0;
    }

    __try
    {
        ProbeForWrite(UserBuffer, Length, 1);
        if (File->IsPipeReadEnd)
        {
            Status = TmfsReadPipe(File, UserBuffer, (ULONG)Length, &Done);
            if (Status == STATUS_PIPE_BROKEN)
            {
                Status = STATUS_SUCCESS;
                Done = 0;
            }
        }
        else if (File->IsPipeWriteEnd)
        {
            Status = STATUS_INVALID_HANDLE;
        }
        else
        {
            Status = TmfsReadFile(File, UserBuffer, (ULONG)Length, &Done);
            if (Status == STATUS_END_OF_FILE)
            {
                Status = STATUS_SUCCESS;
                Done = 0;
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -14;
    }

    if (NT_SUCCESS(Status) && Done != 0 && !File->IsPipeReadEnd)
    {
        TmLinuxNotifyDentry(File->Dentry, TM_IN_ACCESS);
    }
    return NT_SUCCESS(Status) ? (LONG_PTR)Done : TmLinuxErrno(Status);
}

LONG_PTR
TmLinuxWriteFile(
    _In_ PTMFS_FILE File,
    _In_reads_bytes_(Length) PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    ULONG Done = 0;
    ULONG64 Ignored;
    NTSTATUS Status;

    if (File->SpecialType != 0)
    {
        return TmLinuxSpecialWrite(File, UserBuffer, Length);
    }
    if ((File->Flags & TM_O_ACCMODE) == 0 && !File->IsPipeWriteEnd &&
        !(File->Inode != NULL && File->Inode->FileType == TMFS_FILE_CHARDEV))
    {
        return -9;
    }
    if (File->Inode != NULL && File->Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        return -21;
    }
    if (Length > TM_RW_MAX)
    {
        Length = TM_RW_MAX;
    }
    if (Length == 0)
    {
        return 0;
    }

    __try
    {
        ProbeForRead(UserBuffer, Length, 1);
        if (File->IsPipeWriteEnd)
        {
            Status = TmfsWritePipe(File, UserBuffer, (ULONG)Length, &Done);
        }
        else if (File->IsPipeReadEnd)
        {
            Status = STATUS_INVALID_HANDLE;
        }
        else
        {
            if ((File->Flags & TM_O_APPEND) && File->Inode != NULL &&
                File->Inode->FileType == TMFS_FILE_REGULAR)
            {
                TmfsSeekFile(File, 0, 2, &Ignored);
            }
            Status = TmfsWriteFile(File, UserBuffer, (ULONG)Length, &Done);
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -14;
    }

    if (NT_SUCCESS(Status) && Done != 0)
    {
        TmLinuxNotifyDentry(File->Dentry, TM_IN_MODIFY);
    }
    return NT_SUCCESS(Status) ? (LONG_PTR)Done : TmLinuxErrno(Status);
}

LONG_PTR
TmLinuxSysRead(
    _In_ LONG Fd,
    _Out_ PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    return File ? TmLinuxReadFile(File, UserBuffer, Length) : -9;
}

LONG_PTR
TmLinuxSysWrite(
    _In_ LONG Fd,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    return File ? TmLinuxWriteFile(File, UserBuffer, Length) : -9;
}

LONG_PTR
TmLinuxSysSendfile(
    _In_ LONG OutFd,
    _In_ LONG InFd,
    _Inout_opt_ PLONG64 UserOffset,
    _In_ SIZE_T Count)
{
    PTMFS_FILE In = (InFd >= 0) ? TmfsGetFileFromFd((ULONG)InFd) : NULL;
    PTMFS_FILE Out = (OutFd >= 0) ? TmfsGetFileFromFd((ULONG)OutFd) : NULL;
    const ULONG Chunk = 65536;
    PVOID Buffer = NULL, Scratch = NULL;
    SIZE_T ScratchSize = Chunk;
    LONG64 Offset = 0;
    LONG_PTR Total = 0, Result = 0;
    NTSTATUS Status;

    if (In == NULL || Out == NULL)
    {
        return -9;
    }
    if ((In->Flags & TM_O_ACCMODE) == 1 || (Out->Flags & TM_O_ACCMODE) == 0)
    {
        return -9;
    }
    if (In->Inode == NULL || In->Inode->FileType != TMFS_FILE_REGULAR || In->IsPipeReadEnd ||
        In->IsPipeWriteEnd || In->SpecialType != 0 || (Out->Flags & TM_O_APPEND))
    {
        return -22;
    }
    if (UserOffset != NULL)
    {
        __try
        {
            ProbeForWrite(UserOffset, sizeof(*UserOffset), 8);
            Offset = *UserOffset;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -14;
        }
        if (Offset < 0)
        {
            return -22;
        }
    }
    else
    {
        Offset = (LONG64)In->Offset;
    }
    if (Count > 0x7FFFF000)
    {
        Count = 0x7FFFF000;
    }
    if (Count == 0)
    {
        return 0;
    }

    Buffer = ExAllocatePoolWithTag(PagedPool, Chunk, 'fSmT');
    Status = ZwAllocateVirtualMemory(NtCurrentProcess(), &Scratch, 0, &ScratchSize, MEM_COMMIT | MEM_RESERVE,
                                     PAGE_READWRITE);
    if (Buffer == NULL || !NT_SUCCESS(Status))
    {
        if (Buffer != NULL)
        {
            ExFreePoolWithTag(Buffer, 'fSmT');
        }
        return -12;
    }

    while ((SIZE_T)Total < Count)
    {
        ULONG Want = (ULONG)min((SIZE_T)Chunk, Count - (SIZE_T)Total), Got = 0;
        LONG_PTR Written;

        Status = TmLinuxFileReadAt(In, (ULONG64)Offset + (ULONG64)Total, Buffer, Want, &Got);
        if (!NT_SUCCESS(Status) || Got == 0)
        {
            if (!NT_SUCCESS(Status) && Status != STATUS_END_OF_FILE && Total == 0)
            {
                Result = TmLinuxErrno(Status);
            }
            break;
        }
        __try
        {
            RtlCopyMemory(Scratch, Buffer, Got);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            Result = (Total == 0) ? -14 : 0;
            break;
        }
        Written = TmLinuxWriteFile(Out, Scratch, Got);
        if (Written < 0)
        {
            if (Total == 0)
            {
                Result = Written;
            }
            break;
        }
        Total += Written;
        if ((ULONG)Written < Got)
        {
            break;
        }
    }

    ScratchSize = 0;
    ZwFreeVirtualMemory(NtCurrentProcess(), &Scratch, &ScratchSize, MEM_RELEASE);
    RtlSecureZeroMemory(Buffer, Chunk);
    ExFreePoolWithTag(Buffer, 'fSmT');
    if (Result < 0)
    {
        return Result;
    }
    if (UserOffset != NULL)
    {
        __try
        {
            *UserOffset = Offset + Total;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -14;
        }
    }
    else
    {
        In->Offset = (ULONG64)(Offset + Total);
    }
    return Total;
}

LONG_PTR
TmLinuxSysReadvWritev(
    _In_ LONG Fd,
    _In_ PVOID UserIov,
    _In_ LONG IovCount,
    _In_ BOOLEAN IsWrite)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    ULONG64 (*Iov)[2];
    LONG_PTR Total = 0;
    LONG_PTR Result;
    LONG i;

    if (File == NULL)
    {
        return -9;
    }
    if (IovCount < 0 || IovCount > TM_IOV_MAX)
    {
        return -22;
    }
    if (IovCount == 0)
    {
        return 0;
    }

    Iov = ExAllocatePoolWithTag(PagedPool, (SIZE_T)IovCount * 16, 'vLmT');
    if (Iov == NULL)
    {
        return -12;
    }

    __try
    {
        ProbeForRead(UserIov, (SIZE_T)IovCount * 16, 8);
        RtlCopyMemory(Iov, UserIov, (SIZE_T)IovCount * 16);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ExFreePoolWithTag(Iov, 'vLmT');
        return -14;
    }

    if (File->SpecialType == TM_SPECIAL_INET)
    {
        ExFreePoolWithTag(Iov, 'vLmT');
        return TmLinuxInetReadvWritev(File, UserIov, (ULONG)IovCount, IsWrite);
    }
    if (File->SpecialType == TM_SPECIAL_NETLINK)
    {
        Result = TmLinuxNetlinkReadvWritev(File, Iov, (ULONG)IovCount, IsWrite);
        ExFreePoolWithTag(Iov, 'vLmT');
        return Result;
    }
    if (File->SpecialType == TM_SPECIAL_UNIX)
    {
        Result = TmLinuxUnixReadvWritev(File, Iov, (ULONG)IovCount, IsWrite);
        ExFreePoolWithTag(Iov, 'vLmT');
        return Result;
    }

    for (i = 0; i < IovCount; i++)
    {
        if ((LONG64)Iov[i][1] < 0)
        {
            Total = Total ? Total : -22;
            break;
        }
        if (Iov[i][1] == 0)
        {
            continue;
        }

        Result = IsWrite ? TmLinuxWriteFile(File, (PVOID)Iov[i][0], (SIZE_T)Iov[i][1])
                         : TmLinuxReadFile(File, (PVOID)Iov[i][0], (SIZE_T)Iov[i][1]);
        if (Result < 0)
        {
            Total = Total ? Total : Result;
            break;
        }
        Total += Result;
        if ((ULONG64)Result < Iov[i][1])
        {
            break;
        }
    }

    ExFreePoolWithTag(Iov, 'vLmT');
    return Total;
}

LONG_PTR
TmLinuxSysFchdir(
    _In_ LONG Fd)
{
    PTM_LINUX_PROCESS_DATA Data =
        (PTM_LINUX_PROCESS_DATA)PsGetCurrentProcess()->AbiProcessData;
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    PTMFS_DENTRY Old;

    if (File == NULL || File->Dentry == NULL)
    {
        return -9;
    }
    if (File->Dentry->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        return -20;
    }
    if (Data == NULL)
    {
        return -5;
    }

    Old = Data->CurrentWorkingDirectory;
    Data->CurrentWorkingDirectory = TmfsReferenceDentry(File->Dentry);
    TmLinuxClearCwdContext();
    if (Old != NULL)
    {
        TmfsDereferenceDentry(Old);
    }
    return 0;
}

LONG_PTR
TmLinuxSysPrlimit64(
    _In_ LONG Pid,
    _In_ ULONG Resource,
    _In_opt_ PVOID NewLimit,
    _In_opt_ PVOID OldLimit)
{
    NTSTATUS Status;

    if (Pid != 0 && (HANDLE)(LONG_PTR)Pid != PsGetCurrentProcessId())
    {
        return -1;
    }
    if (OldLimit != NULL)
    {
        Status = TmLinuxGetrlimit(Resource, OldLimit);
        if (!NT_SUCCESS(Status))
        {
            return (Status == STATUS_ACCESS_VIOLATION) ? -14 : -22;
        }
    }
    if (NewLimit != NULL)
    {
        Status = TmLinuxSetrlimit(Resource, NewLimit);
        if (!NT_SUCCESS(Status))
        {
            return (Status == STATUS_ACCESS_VIOLATION) ? -14 : (Status == STATUS_ACCESS_DENIED) ? -1 : -22;
        }
    }
    return 0;
}

static
LONG_PTR
TmLinuxSleep100ns(
    _In_ LONG64 Interval)
{
    LARGE_INTEGER Delay;
    NTSTATUS Status;

    Delay.QuadPart = -Interval;
    Status = KeDelayExecutionThread(UserMode, TRUE, &Delay);
    return (Status == STATUS_SUCCESS) ? 0 : -4;
}

static
LONG_PTR
TmLinuxReadTimespec(
    _In_ PVOID UserTs,
    _Out_ PLONG64 Interval)
{
    LONG64 Ts[2];

    __try
    {
        ProbeForRead(UserTs, sizeof(Ts), 8);
        RtlCopyMemory(Ts, UserTs, sizeof(Ts));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -14;
    }
    if (Ts[0] < 0 || Ts[1] < 0 || Ts[1] >= 1000000000LL || Ts[0] > 0x7FFFFFFFLL)
    {
        return -22;
    }
    *Interval = Ts[0] * 10000000LL + (Ts[1] + 99) / 100;
    return 0;
}

LONG_PTR
TmLinuxSysNanosleep(
    _In_ PVOID UserReq,
    _In_opt_ PVOID UserRem)
{
    LONG64 Interval;
    LONG_PTR Result;

    Result = TmLinuxReadTimespec(UserReq, &Interval);
    if (Result != 0)
    {
        return Result;
    }
    Result = TmLinuxSleep100ns(Interval);
    if (Result != 0 && UserRem != NULL)
    {
        __try
        {
            ProbeForWrite(UserRem, 16, 8);
            RtlZeroMemory(UserRem, 16);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -14;
        }
    }
    return Result;
}

LONG_PTR
TmLinuxSysClockNanosleep(
    _In_ ULONG ClockId,
    _In_ ULONG Flags,
    _In_ PVOID UserReq,
    _In_opt_ PVOID UserRem)
{
    if (ClockId != 0 && ClockId != 1 && ClockId != 7)
    {
        return -22;
    }
    if (Flags & 1)
    {
        DPRINT1("TMABI LINUX: clock_nanosleep TIMER_ABSTIME not supported: -EINVAL\n");
        return -22;
    }
    return TmLinuxSysNanosleep(UserReq, UserRem);
}

LONG_PTR
TmLinuxSysPoll(
    _In_ PVOID UserFds,
    _In_ ULONG64 Nfds,
    _In_ LONG64 TimeoutMs)
{
    struct { LONG fd; SHORT events; SHORT revents; } *Fds;
    ULONG64 Start = KeQueryInterruptTime();
    LONG_PTR Ready;
    ULONG64 i;

    if (Nfds > 256)
    {
        return -22;
    }

    Fds = NULL;
    if (Nfds != 0)
    {
        Fds = ExAllocatePoolWithTag(PagedPool, (SIZE_T)Nfds * 8, 'oLmT');
        if (Fds == NULL)
        {
            return -12;
        }
        __try
        {
            ProbeForWrite(UserFds, (SIZE_T)Nfds * 8, 4);
            RtlCopyMemory(Fds, UserFds, (SIZE_T)Nfds * 8);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            ExFreePoolWithTag(Fds, 'oLmT');
            return -14;
        }
    }

    for (;;)
    {
        Ready = 0;
        for (i = 0; i < Nfds; i++)
        {
            PTMFS_FILE File;
            ULONG Events;

            Fds[i].revents = 0;
            if (Fds[i].fd < 0)
            {
                continue;
            }
            File = TmfsGetFileFromFd((ULONG)Fds[i].fd);
            if (File == NULL)
            {
                Fds[i].revents = 0x20;
                Ready++;
                continue;
            }
            Events = TmLinuxFilePollEvents(File);
            if (Events & 0x1)
            {
                Events |= 0x40;
            }
            if (Events & 0x4)
            {
                Events |= 0x100;
            }
            Fds[i].revents = (SHORT)(Events & ((USHORT)Fds[i].events | 0x8 | 0x10));
            if (Fds[i].revents != 0)
            {
                Ready++;
            }
        }

        if (Ready != 0 || TimeoutMs == 0)
        {
            break;
        }
        if (TimeoutMs > 0 &&
            (KeQueryInterruptTime() - Start) / 10000ULL >= (ULONG64)TimeoutMs)
        {
            break;
        }
        if (TmLinuxSignalPendingForCurrent() || TmLinuxSleep100ns(100000) != 0)
        {
            Ready = -4;
            break;
        }
    }

    if (Fds != NULL)
    {
        __try
        {
            RtlCopyMemory(UserFds, Fds, (SIZE_T)Nfds * 8);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            Ready = -14;
        }
        ExFreePoolWithTag(Fds, 'oLmT');
    }
    return Ready;
}

LONG_PTR
TmLinuxSysPpoll(
    _In_ PVOID UserFds,
    _In_ ULONG64 Nfds,
    _In_opt_ PVOID UserTimeout,
    _In_opt_ PVOID UserSigmask,
    _In_ SIZE_T SigsetSize)
{
    LONG64 Interval;
    LONG_PTR Result;

    if (UserSigmask != NULL && SigsetSize != 8)
    {
        return -22;
    }
    Interval = -1;
    if (UserTimeout != NULL)
    {
        Result = TmLinuxReadTimespec(UserTimeout, &Interval);
        if (Result != 0)
        {
            return Result;
        }
    }
    if (UserSigmask != NULL)
    {
        Result = TmLinuxSetTemporaryMask(UserSigmask, SigsetSize);
        if (Result != 0)
        {
            return Result;
        }
    }
    return TmLinuxSysPoll(UserFds, Nfds, (Interval < 0) ? -1 : (Interval + 9999) / 10000);
}

static
ULONG
TmLinuxProtToNt(
    _In_ ULONG Prot)
{
    if (Prot & 0x4)
    {
        return (Prot & 0x2) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    }
    if (Prot & 0x2)
    {
        return PAGE_READWRITE;
    }
    if (Prot & 0x1)
    {
        return PAGE_READONLY;
    }
    return PAGE_NOACCESS;
}

static
LONG_PTR
TmLinuxCheckRange(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length,
    _Out_ PULONG_PTR End)
{
    if (Address & (PAGE_SIZE - 1))
    {
        return -22;
    }
    if (Length == 0)
    {
        return -22;
    }
    *End = (Address + Length + PAGE_SIZE - 1) & ~(ULONG_PTR)(PAGE_SIZE - 1);
    if (*End <= Address || *End > (ULONG_PTR)MmUserProbeAddress)
    {
        return -12;
    }
    return 0;
}

/* For tmabi_linux_mmap.c: the path a mapped file was opened by */
VOID
TmLinuxDentryPathFor(
    _In_ PTMFS_DENTRY Dentry,
    _Out_writes_(Size) PCHAR Path,
    _In_ ULONG Size)
{
    if (Size != 0 && Dentry->Inode != NULL && Dentry->Inode->Memfd)
    {
        _snprintf(Path, Size, "/%s (deleted)", Dentry->Name);
        Path[Size - 1] = '\0';
        return;
    }
    if (Size != 0 && !TmLinuxDentryPath(Dentry, Path, Size))
    {
        Path[0] = '\0';
    }
}

LONG_PTR
TmLinuxSysMemfdCreate(
    _In_ PCSTR UserName,
    _In_ ULONG Flags)
{
    CHAR Name[6 + TM_MFD_NAME_MAX + 1] = "memfd:";
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMFS_INODE Inode;
    PTMFS_DENTRY Dentry;
    PTMFS_FILE File;
    ULONG Length = 0, Fd;
    NTSTATUS Status;

    if (Flags & TM_MFD_HUGETLB)
    {
        DPRINT1("TMABI LINUX: memfd_create(MFD_HUGETLB): no huge pages, -EINVAL\n");
        return -22;
    }
    if (Flags & ~(TM_MFD_CLOEXEC | TM_MFD_ALLOW_SEALING))
    {
        return -22;
    }
    __try
    {
        for (;;)
        {
            CHAR c;

            if ((ULONG_PTR)(UserName + Length) >= (ULONG_PTR)MmUserProbeAddress)
            {
                return -14;
            }
            c = UserName[Length];
            if (c == '\0')
            {
                break;
            }
            if (Length == TM_MFD_NAME_MAX)
            {
                return -22;
            }
            Name[6 + Length++] = c;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -14;
    }
    Name[6 + Length] = '\0';
    if (Superblock == NULL)
    {
        return -12;
    }

    Inode = TmfsCreateInode(Superblock, TMFS_FILE_REGULAR, 0777);
    if (Inode == NULL)
    {
        return -12;
    }
    Inode->Memfd = TRUE;
    Inode->Seals = (Flags & TM_MFD_ALLOW_SEALING) ? 0 : TMFS_SEAL_SEAL;
    Dentry = TmfsCreateDentry(Name, 6 + Length, Inode, NULL);
    TmfsDereferenceInode(Inode);
    if (Dentry == NULL)
    {
        return -12;
    }
    Status = TmfsOpenFile(Dentry, 2, &File);
    TmfsDereferenceDentry(Dentry);
    if (!NT_SUCCESS(Status))
    {
        return -12;
    }
    if (!NT_SUCCESS(TmfsAllocateFd(File, (Flags & TM_MFD_CLOEXEC) ? TM_O_CLOEXEC : 0, &Fd)))
    {
        TmfsCloseFile(File);
        return -24;
    }
    return (LONG_PTR)Fd;
}

static
LONG_PTR
TmLinuxTruncate(
    _In_ PTMFS_FILE File,
    _In_ LONG64 Length)
{
    NTSTATUS Status;

    if (Length < 0)
    {
        return -22;
    }
    if (Length > 0xFFFFF000LL)
    {
        return -27;
    }
    Status = TmfsTruncateFile(File, (ULONG64)Length);
    if (NT_SUCCESS(Status))
    {
        TmLinuxNotifyDentry(File->Dentry, TM_IN_MODIFY);
    }
    return NT_SUCCESS(Status) ? 0 : TmLinuxErrno(Status);
}

LONG_PTR
TmLinuxSysFtruncate(
    _In_ LONG Fd,
    _In_ LONG64 Length)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    if (File == NULL)
    {
        return -9;
    }
    if (Length < 0 || File->SpecialType != 0 || File->IsPipeReadEnd || File->IsPipeWriteEnd ||
        File->Inode == NULL || File->Inode->FileType != TMFS_FILE_REGULAR ||
        (File->Flags & TM_O_ACCMODE) == 0)
    {
        return -22;
    }
    return TmLinuxTruncate(File, Length);
}

LONG_PTR
TmLinuxSysTruncate(
    _In_ PCSTR UserPath,
    _In_ LONG64 Length)
{
    PTMFS_DENTRY Dentry;
    PTMFS_FILE File;
    PCHAR Path;
    LONG_PTR Result;
    NTSTATUS Status;

    Status = TmLinuxCopyUserPath(UserPath, &Path);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_ACCESS_VIOLATION) ? -14 : TmLinuxErrno(Status);
    }
    Status = TmLinuxLookupAt(TM_AT_FDCWD, Path, 0, &Dentry);
    TmLinuxFreeUserPath(Path);
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }
    if (Dentry->Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        Result = -21;
    }
    else if (Dentry->Inode->FileType != TMFS_FILE_REGULAR || Dentry->Inode->DevType != 0)
    {
        Result = -22;
    }
    else if (Length < 0)
    {
        Result = -22;
    }
    else if (!NT_SUCCESS(TmfsOpenFile(Dentry, 1, &File)))
    {
        Result = -12;
    }
    else
    {
        Result = TmLinuxTruncate(File, Length);
        TmfsCloseFile(File);
    }
    TmfsDereferenceDentry(Dentry);
    return Result;
}

/* mprotect and munmap by NT state, for memory the loader made (the program
 * image, the first stack): tmabi_linux_mmap.c handles everything else */
LONG_PTR
TmLinuxLegacyMprotect(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length,
    _In_ ULONG Prot)
{
    ULONG_PTR End, Cur;
    LONG_PTR Result;

    if (Prot & ~0x7UL)
    {
        return -22;
    }
    Result = TmLinuxCheckRange(Address, Length, &End);
    if (Result != 0)
    {
        return Result;
    }

    for (Cur = Address; Cur < End; )
    {
        MEMORY_BASIC_INFORMATION Info;
        PVOID Base = (PVOID)Cur;
        SIZE_T Size;
        ULONG Old;
        NTSTATUS Status;

        Status = ZwQueryVirtualMemory(NtCurrentProcess(), (PVOID)Cur, MemoryBasicInformation,
                                      &Info, sizeof(Info), NULL);
        if (!NT_SUCCESS(Status) || Info.State != MEM_COMMIT)
        {
            return -12;
        }
        Size = min(End - Cur, (ULONG_PTR)Info.BaseAddress + Info.RegionSize - Cur);
        Status = ZwProtectVirtualMemory(NtCurrentProcess(), &Base, &Size,
                                        TmLinuxProtToNt(Prot), &Old);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMABI LINUX: mprotect 0x%p+0x%Ix failed: 0x%lx\n", (PVOID)Cur, Size, Status);
            return -13;
        }
        Cur = (ULONG_PTR)Base + Size;
    }
    return 0;
}

static
ULONG_PTR
TmLinuxAllocationEnd(
    _In_ PVOID AllocationBase)
{
    ULONG_PTR Cur = (ULONG_PTR)AllocationBase;

    for (;;)
    {
        MEMORY_BASIC_INFORMATION Info;

        if (!NT_SUCCESS(ZwQueryVirtualMemory(NtCurrentProcess(), (PVOID)Cur, MemoryBasicInformation,
                                             &Info, sizeof(Info), NULL)) ||
            Info.State == MEM_FREE || Info.AllocationBase != AllocationBase)
        {
            return Cur;
        }
        Cur = (ULONG_PTR)Info.BaseAddress + Info.RegionSize;
    }
}

LONG_PTR
TmLinuxLegacyMunmap(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length)
{
    ULONG_PTR End, Cur;
    LONG_PTR Result;

    Result = TmLinuxCheckRange(Address, Length, &End);
    if (Result != 0)
    {
        return Result;
    }

    for (Cur = Address; Cur < End; )
    {
        MEMORY_BASIC_INFORMATION Info;
        PVOID Base;
        SIZE_T Size;
        ULONG_PTR RegionEnd;
        NTSTATUS Status;

        Status = ZwQueryVirtualMemory(NtCurrentProcess(), (PVOID)Cur, MemoryBasicInformation,
                                      &Info, sizeof(Info), NULL);
        if (!NT_SUCCESS(Status))
        {
            return -22;
        }
        RegionEnd = (ULONG_PTR)Info.BaseAddress + Info.RegionSize;
        if (Info.State == MEM_FREE)
        {
            Cur = RegionEnd;
            continue;
        }

        if (Cur == (ULONG_PTR)Info.AllocationBase &&
            End >= TmLinuxAllocationEnd(Info.AllocationBase))
        {
            ULONG_PTR AllocEnd = TmLinuxAllocationEnd(Info.AllocationBase);

            Base = Info.AllocationBase;
            Size = 0;
            Status = ZwFreeVirtualMemory(NtCurrentProcess(), &Base, &Size, MEM_RELEASE);
            Cur = AllocEnd;
        }
        else
        {
            Base = (PVOID)Cur;
            Size = min(End, RegionEnd) - Cur;
            Status = (Info.State == MEM_COMMIT)
                   ? ZwFreeVirtualMemory(NtCurrentProcess(), &Base, &Size, MEM_DECOMMIT)
                   : STATUS_SUCCESS;
            Cur = min(End, RegionEnd);
        }
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMABI LINUX: munmap at 0x%p failed: 0x%lx\n", Base, Status);
            return -22;
        }
    }
    return 0;
}

static
LONG_PTR
TmLinuxGetOffset(
    _In_opt_ PLONG64 UserOffset,
    _In_ PTMFS_FILE File,
    _Out_ PLONG64 Offset)
{
    if (UserOffset == NULL)
    {
        *Offset = (LONG64)File->Offset;
        return 0;
    }
    if (TmLinuxCopyFromUser(Offset, UserOffset, sizeof(*Offset), 8) != 0)
    {
        return -14;
    }
    return (*Offset < 0) ? -22 : 0;
}

static
LONG_PTR
TmLinuxPutOffset(
    _In_opt_ PLONG64 UserOffset,
    _Inout_ PTMFS_FILE File,
    _In_ LONG64 Offset)
{
    if (UserOffset == NULL)
    {
        File->Offset = (ULONG64)Offset;
        return 0;
    }
    return (TmLinuxCopyToUser(UserOffset, &Offset, sizeof(Offset), 8) != 0) ? -14 : 0;
}

static
LONG_PTR
TmLinuxWriteAt(
    _In_ PTMFS_FILE File,
    _In_ LONG64 Offset,
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG Written)
{
    TMFS_FILE Positional = *File;
    NTSTATUS Status;

    Positional.Offset = (ULONG64)Offset;
    Positional.Flags &= ~(ULONG)TM_O_APPEND;
    Status = TmfsWriteFile(&Positional, Buffer, Length, Written);
    if (NT_SUCCESS(Status) && *Written != 0)
    {
        TmLinuxNotifyDentry(File->Dentry, TM_IN_MODIFY);
    }
    return NT_SUCCESS(Status) ? 0 : TmLinuxErrno(Status);
}

static
BOOLEAN
TmLinuxIsPlainFile(
    _In_ PTMFS_FILE File)
{
    return (BOOLEAN)(File->SpecialType == 0 && !File->IsPipeReadEnd && !File->IsPipeWriteEnd &&
                     File->Inode != NULL && File->Inode->FileType == TMFS_FILE_REGULAR &&
                     File->Inode->DevType == 0);
}

LONG_PTR
TmLinuxSysCopyFileRange(
    _In_ LONG FdIn,
    _Inout_opt_ PLONG64 UserOffIn,
    _In_ LONG FdOut,
    _Inout_opt_ PLONG64 UserOffOut,
    _In_ SIZE_T Length,
    _In_ ULONG Flags)
{
    PTMFS_FILE In = (FdIn >= 0) ? TmfsGetFileFromFd((ULONG)FdIn) : NULL;
    PTMFS_FILE Out = (FdOut >= 0) ? TmfsGetFileFromFd((ULONG)FdOut) : NULL;
    LONG64 InPos, OutPos;
    SIZE_T Done = 0;
    LONG_PTR Result;
    PUCHAR Buffer;

    if (In == NULL || Out == NULL)
    {
        return -9;
    }
    if (Flags != 0)
    {
        return -22;
    }
    if ((In->Flags & TM_O_ACCMODE) == 1 || (Out->Flags & TM_O_ACCMODE) == 0 || (Out->Flags & TM_O_APPEND))
    {
        return -9;
    }
    if ((In->Inode != NULL && In->Inode->FileType == TMFS_FILE_DIRECTORY) ||
        (Out->Inode != NULL && Out->Inode->FileType == TMFS_FILE_DIRECTORY))
    {
        return -21;
    }
    if (!TmLinuxIsPlainFile(In) || !TmLinuxIsPlainFile(Out))
    {
        return -22;
    }
    Result = TmLinuxGetOffset(UserOffIn, In, &InPos);
    if (Result == 0)
    {
        Result = TmLinuxGetOffset(UserOffOut, Out, &OutPos);
    }
    if (Result != 0)
    {
        return Result;
    }
    if (Length > 0x7FFFF000)
    {
        Length = 0x7FFFF000;
    }
    if (In->Inode == Out->Inode && (ULONG64)InPos < (ULONG64)OutPos + Length && (ULONG64)OutPos < (ULONG64)InPos + Length)
    {
        return -22;
    }
    if (Length == 0)
    {
        return 0;
    }
    Buffer = ExAllocatePoolWithTag(PagedPool, 65536, 'cfmT');
    if (Buffer == NULL)
    {
        return -12;
    }
    while (Done < Length)
    {
        ULONG Want = (ULONG)min(Length - Done, (SIZE_T)65536), Got = 0, Put = 0;
        NTSTATUS Status = TmLinuxFileReadAt(In, (ULONG64)InPos + Done, Buffer, Want, &Got);

        if (!NT_SUCCESS(Status) || Got == 0)
        {
            break;
        }
        Result = TmLinuxWriteAt(Out, OutPos + (LONG64)Done, Buffer, Got, &Put);
        if (Result != 0)
        {
            break;
        }
        Done += Put;
        if (Put < Got)
        {
            break;
        }
    }
    ExFreePoolWithTag(Buffer, 'cfmT');
    if (Done == 0 && Result != 0)
    {
        return Result;
    }
    if (TmLinuxPutOffset(UserOffIn, In, InPos + (LONG64)Done) != 0 ||
        TmLinuxPutOffset(UserOffOut, Out, OutPos + (LONG64)Done) != 0)
    {
        return -14;
    }
    return (LONG_PTR)Done;
}

static
LONG_PTR
TmLinuxPipeStatus(
    _In_ NTSTATUS Status)
{
    if (Status == STATUS_PIPE_BROKEN)
    {
        return -32;
    }
    return TmLinuxErrno(Status);
}

LONG_PTR
TmLinuxSysSplice(
    _In_ LONG FdIn,
    _Inout_opt_ PLONG64 UserOffIn,
    _In_ LONG FdOut,
    _Inout_opt_ PLONG64 UserOffOut,
    _In_ SIZE_T Length,
    _In_ ULONG Flags)
{
    PTMFS_FILE In = (FdIn >= 0) ? TmfsGetFileFromFd((ULONG)FdIn) : NULL;
    PTMFS_FILE Out = (FdOut >= 0) ? TmfsGetFileFromFd((ULONG)FdOut) : NULL;
    BOOLEAN InPipe, OutPipe;
    LONG64 InPos = 0, OutPos = 0;
    ULONG Want, Got = 0, Put = 0;
    ULONG Options = (Flags & TM_SPLICE_F_NONBLOCK) ? TMFS_PIPE_NONBLOCK : 0;
    LONG_PTR Result = 0;
    NTSTATUS Status;
    PUCHAR Buffer;

    if (In == NULL || Out == NULL)
    {
        return -9;
    }
    if (Flags & ~0xFUL)
    {
        return -22;
    }
    if (In->IsPipeWriteEnd || Out->IsPipeReadEnd)
    {
        return -9;
    }
    InPipe = In->IsPipeReadEnd;
    OutPipe = Out->IsPipeWriteEnd;
    if (!InPipe && !OutPipe)
    {
        return -22;
    }
    if ((InPipe && UserOffIn != NULL) || (OutPipe && UserOffOut != NULL))
    {
        return -29;
    }
    if (InPipe && OutPipe && In->Inode == Out->Inode)
    {
        return -22;
    }
    if (!InPipe)
    {
        if ((In->Flags & TM_O_ACCMODE) == 1)
        {
            return -9;
        }
        if (!TmLinuxIsPlainFile(In))
        {
            return -22;
        }
        Result = TmLinuxGetOffset(UserOffIn, In, &InPos);
    }
    if (Result == 0 && !OutPipe)
    {
        if ((Out->Flags & TM_O_ACCMODE) == 0)
        {
            return -9;
        }
        if ((Out->Flags & TM_O_APPEND) || !TmLinuxIsPlainFile(Out))
        {
            return -22;
        }
        Result = TmLinuxGetOffset(UserOffOut, Out, &OutPos);
    }
    if (Result != 0)
    {
        return Result;
    }
    if (Length == 0)
    {
        return 0;
    }
    if (InPipe && OutPipe)
    {
        Status = TmfsPipeToPipe(In, Out, (ULONG)min(Length, (SIZE_T)0x7FFFF000), Options, &Put);
        return NT_SUCCESS(Status) ? (LONG_PTR)Put : TmLinuxPipeStatus(Status);
    }
    Want = (ULONG)min(Length, (SIZE_T)65536);
    Buffer = ExAllocatePoolWithTag(PagedPool, Want, 'csmT');
    if (Buffer == NULL)
    {
        return -12;
    }
    if (InPipe)
    {
        /* Peek, then drop only what reached the file: nothing is lost
         * when the write stops short */
        Status = TmfsReadPipeEx(In, Buffer, Want, Options | TMFS_PIPE_PEEK, &Got);
        if (Status == STATUS_PIPE_BROKEN)
        {
            Status = STATUS_SUCCESS;
            Got = 0;
        }
    }
    else
    {
        Status = TmLinuxFileReadAt(In, (ULONG64)InPos, Buffer, Want, &Got);
        if (Status == STATUS_END_OF_FILE)
        {
            Status = STATUS_SUCCESS;
            Got = 0;
        }
    }
    if (!NT_SUCCESS(Status))
    {
        Result = TmLinuxErrno(Status);
    }
    else if (Got != 0)
    {
        if (OutPipe)
        {
            Status = TmfsWritePipeEx(Out, Buffer, Got, Options, &Put);
            Result = NT_SUCCESS(Status) ? 0 : TmLinuxPipeStatus(Status);
        }
        else
        {
            Result = TmLinuxWriteAt(Out, OutPos, Buffer, Got, &Put);
            if (Put != 0)
            {
                TmfsPipeDiscard(In, Put);
            }
        }
    }
    ExFreePoolWithTag(Buffer, 'csmT');
    if (Put == 0 && Result != 0)
    {
        return Result;
    }
    if (!InPipe && TmLinuxPutOffset(UserOffIn, In, InPos + Put) != 0)
    {
        return -14;
    }
    if (!OutPipe && TmLinuxPutOffset(UserOffOut, Out, OutPos + Put) != 0)
    {
        return -14;
    }
    return (LONG_PTR)Put;
}

/* tee(fd_in, fd_out, len, flags): copy between two pipes, leaving the
 * data in the first */
LONG_PTR
TmLinuxSysTee(
    _In_ LONG FdIn,
    _In_ LONG FdOut,
    _In_ SIZE_T Length,
    _In_ ULONG Flags)
{
    PTMFS_FILE In = (FdIn >= 0) ? TmfsGetFileFromFd((ULONG)FdIn) : NULL;
    PTMFS_FILE Out = (FdOut >= 0) ? TmfsGetFileFromFd((ULONG)FdOut) : NULL;
    ULONG Options = TMFS_PIPE_PEEK | ((Flags & TM_SPLICE_F_NONBLOCK) ? TMFS_PIPE_NONBLOCK : 0);
    ULONG Copied = 0;
    NTSTATUS Status;

    if (In == NULL || Out == NULL)
    {
        return -9;
    }
    if (Flags & ~0xFUL)
    {
        return -22;
    }
    if (!In->IsPipeReadEnd || !Out->IsPipeWriteEnd || In->Inode == Out->Inode)
    {
        return -22;
    }
    if (Length == 0)
    {
        return 0;
    }
    Status = TmfsPipeToPipe(In, Out, (ULONG)min(Length, (SIZE_T)0x7FFFF000), Options, &Copied);
    return NT_SUCCESS(Status) ? (LONG_PTR)Copied : TmLinuxPipeStatus(Status);
}

/* vmsplice(fd, iov, nr_segs, flags): user memory into a pipe (write end)
 * or out of it (read end). Pages are copied, not shared. */
LONG_PTR
TmLinuxSysVmsplice(
    _In_ LONG Fd,
    _In_ PVOID UserIov,
    _In_ ULONG64 IovCount,
    _In_ ULONG Flags)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    ULONG Options = (Flags & TM_SPLICE_F_NONBLOCK) ? TMFS_PIPE_NONBLOCK : 0;
    ULONG64 (*Iov)[2];
    ULONG64 Total = 0, Wanted = 0;
    LONG_PTR Result = 0;
    PUCHAR Buffer;
    ULONG BufferSize = 65536;
    ULONG64 i;

    if (File == NULL)
    {
        return -9;
    }
    if (Flags & ~0xFUL)
    {
        return -22;
    }
    if (!File->IsPipeReadEnd && !File->IsPipeWriteEnd)
    {
        return -9;
    }
    if (IovCount > TM_IOV_MAX)
    {
        return -22;
    }
    if (IovCount == 0)
    {
        return 0;
    }
    Iov = ExAllocatePoolWithTag(PagedPool, (SIZE_T)IovCount * 16, 'vLmT');
    if (Iov == NULL)
    {
        return -12;
    }
    if (TmLinuxCopyFromUser(Iov, UserIov, (SIZE_T)IovCount * 16, 1) != 0)
    {
        ExFreePoolWithTag(Iov, 'vLmT');
        return -14;
    }
    for (i = 0; i < IovCount; i++)
    {
        if ((LONG64)Iov[i][1] < 0 || Wanted + Iov[i][1] > 0x7FFFFFFFFFFFFFFFULL)
        {
            ExFreePoolWithTag(Iov, 'vLmT');
            return -22;
        }
        Wanted += Iov[i][1];
    }
    if (File->IsPipeReadEnd)
    {
        ULONG PipeSize = 0;

        TmfsPipeSize(File, 0, &PipeSize);
        BufferSize = (ULONG)min(Wanted, (ULONG64)max(PipeSize, 4096));
    }
    Buffer = (BufferSize != 0) ? ExAllocatePoolWithTag(PagedPool, BufferSize, 'csmT') : NULL;
    if (Buffer == NULL)
    {
        ExFreePoolWithTag(Iov, 'vLmT');
        return (Wanted == 0) ? 0 : -12;
    }

    if (File->IsPipeWriteEnd)
    {
        for (i = 0; i < IovCount && Result == 0; i++)
        {
            ULONG64 Done = 0;

            while (Done < Iov[i][1])
            {
                ULONG Chunk = (ULONG)min(Iov[i][1] - Done, (ULONG64)BufferSize), Put = 0;
                NTSTATUS Status;

                if (TmLinuxCopyFromUser(Buffer, (PUCHAR)Iov[i][0] + Done, Chunk, 1) != 0)
                {
                    Result = -14;
                    break;
                }
                Status = TmfsWritePipeEx(File, Buffer, Chunk, Options, &Put);
                Done += Put;
                Total += Put;
                if (!NT_SUCCESS(Status))
                {
                    Result = TmLinuxPipeStatus(Status);
                    break;
                }
                if (Put < Chunk)
                {
                    Result = 1;
                    break;
                }
            }
        }
    }
    else
    {
        ULONG Got = 0;
        NTSTATUS Status = TmfsReadPipeEx(File, Buffer, BufferSize, Options | TMFS_PIPE_PEEK, &Got);

        if (Status == STATUS_PIPE_BROKEN)
        {
            Status = STATUS_SUCCESS;
            Got = 0;
        }
        if (!NT_SUCCESS(Status))
        {
            Result = TmLinuxErrno(Status);
        }
        for (i = 0; i < IovCount && Total < Got; i++)
        {
            ULONG Chunk = (ULONG)min(Iov[i][1], (ULONG64)(Got - Total));

            if (Chunk != 0 && TmLinuxCopyToUser((PVOID)Iov[i][0], Buffer + Total, Chunk, 1) != 0)
            {
                Result = -14;
                break;
            }
            Total += Chunk;
        }
        TmfsPipeDiscard(File, (ULONG)Total);
    }
    ExFreePoolWithTag(Buffer, 'csmT');
    ExFreePoolWithTag(Iov, 'vLmT');
    if (Total == 0 && Result < 0)
    {
        return Result;
    }
    return (LONG_PTR)Total;
}

/*
 * ioctls of a disk block device (/dev/sdX): sizes and geometry, values from
 * the UAPI linux/fs.h and linux/hdreg.h (docs/THIRD_PARTY.md). Re-reading
 * the partition table (BLKRRPART) is -EBUSY: NT has the disk in use.
 */
LONG_PTR
TmLinuxDiskIoctl(
    _In_ PTMFS_FILE File,
    _In_ ULONG Request,
    _In_ PVOID Argument)
{
    ULONG64 Size = TmfsDiskSize(File->Inode);
    LONG Int;

    switch (Request)
    {
        case 0x80081272:    /* BLKGETSIZE64 */
            return TmLinuxCopyToUser(Argument, &Size, sizeof(Size), 8);
        case 0x1260:        /* BLKGETSIZE: 512-byte sectors */
            Size /= 512;
            return TmLinuxCopyToUser(Argument, &Size, sizeof(Size), 8);
        case 0x1268:        /* BLKSSZGET */
        case 0x127B:        /* BLKPBSZGET */
        case 0x1278:        /* BLKIOMIN */
            Int = (LONG)TmfsDiskSectorSize(File->Inode);
            return TmLinuxCopyToUser(Argument, &Int, sizeof(Int), 4);
        case 0x80081270:    /* BLKBSZGET */
            Int = 4096;
            return TmLinuxCopyToUser(Argument, &Int, sizeof(Int), 4);
        case 0x1279:        /* BLKIOOPT */
        case 0x127A:        /* BLKALIGNOFF */
            Int = 0;
            return TmLinuxCopyToUser(Argument, &Int, sizeof(Int), 4);
        case 0x125E:        /* BLKROGET */
            Int = 1;
            return TmLinuxCopyToUser(Argument, &Int, sizeof(Int), 4);
        case 0x125F:        /* BLKRRPART */
            return -16;
        case 0x0301:        /* HDIO_GETGEO: struct hd_geometry */
        {
            UCHAR Geo[16];
            ULONG Heads, Sectors, Cylinders;
            ULONG64 Start;
            USHORT Cyl;

            if (!TmfsDiskGeometry(File->Inode, &Heads, &Sectors, &Cylinders, &Start))
            {
                return -6;
            }
            /* The cylinders of a disk this size in the given heads/sectors */
            if (Cylinders == 0 && Heads != 0 && Sectors != 0)
            {
                Cylinders = (ULONG)min(Size / 512 / (Heads * Sectors), 0xFFFFULL);
            }
            Cyl = (USHORT)min(Cylinders, 0xFFFFUL);
            RtlZeroMemory(Geo, sizeof(Geo));
            Geo[0] = (UCHAR)Heads;
            Geo[1] = (UCHAR)Sectors;
            RtlCopyMemory(Geo + 2, &Cyl, 2);
            RtlCopyMemory(Geo + 8, &Start, 8);
            return TmLinuxCopyToUser(Argument, Geo, sizeof(Geo), 8);
        }
        default:
            return -25;     /* -ENOTTY */
    }
}
