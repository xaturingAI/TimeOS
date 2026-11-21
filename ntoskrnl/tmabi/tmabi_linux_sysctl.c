/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_sysctl.c
 * PURPOSE:         Linux personality: /proc/sys (what sysctl reads and
 *                  writes), the host and domain names (sethostname,
 *                  setdomainname, uname) and the rule that read-only /proc
 *                  and /sys files cannot be opened for writing
 * PROGRAMMER:      TimeOS contributors
 *
 * Written from the proc(5) and sysctl documentation; checked by
 * tests/linux-abi/l24_sysctl.c, which passes on Linux 7.3.
 *
 * Only values TimeOS really has are listed: the names, what uname reports,
 * limits that match the code (pid numbers, inotify, open files, pipes), and
 * the random interface. kernel/hostname and kernel/domainname are writable
 * (mode 0644, applied when the writer closes the file); every other file is
 * 0444 and opening it for writing gives -EACCES, as on Linux even for root.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EPERM        1
#define TM_EFAULT       14
#define TM_EINVAL       22
#define TM_SYSCTL_TAG   'cSyT'
#define TM_UTS_LENGTH   64

static FAST_MUTEX TmUtsLock;
static CHAR TmUtsHostname[TM_UTS_LENGTH + 1] = "timeos";
static CHAR TmUtsDomainname[TM_UTS_LENGTH + 1] = "(none)";

VOID
NTAPI
TmLinuxSysctlInitialize(VOID)
{
    ExInitializeFastMutex(&TmUtsLock);
    /* fs/nr_open and RLIMIT_NOFILE: TMFS asks the soft limit when it hands
     * out a descriptor */
    TmfsFdLimitHook = TmLinuxNofileLimit;
}

/* The names for uname: 65 bytes each, NUL-terminated */
VOID
TmLinuxUtsNames(
    _Out_writes_(TM_UTS_LENGTH + 1) PCHAR Hostname,
    _Out_writes_(TM_UTS_LENGTH + 1) PCHAR Domainname)
{
    ExAcquireFastMutex(&TmUtsLock);
    RtlCopyMemory(Hostname, TmUtsHostname, TM_UTS_LENGTH + 1);
    RtlCopyMemory(Domainname, TmUtsDomainname, TM_UTS_LENGTH + 1);
    ExReleaseFastMutex(&TmUtsLock);
}

static
VOID
TmUtsSet(
    _In_ BOOLEAN Domain,
    _In_reads_(Length) const CHAR *Name,
    _In_ ULONG Length)
{
    PCHAR Target = Domain ? TmUtsDomainname : TmUtsHostname;

    ExAcquireFastMutex(&TmUtsLock);
    RtlZeroMemory(Target, TM_UTS_LENGTH + 1);
    RtlCopyMemory(Target, Name, min(Length, (ULONG)TM_UTS_LENGTH));
    ExReleaseFastMutex(&TmUtsLock);
}

/* sethostname(2), setdomainname(2): every process is root (CAP_SYS_ADMIN) */
LONG_PTR
TmLinuxSysSetUtsName(
    _In_ BOOLEAN Domain,
    _In_opt_ PCSTR UserName,
    _In_ LONG Length)
{
    CHAR Name[TM_UTS_LENGTH];

    if (Length < 0 || Length > TM_UTS_LENGTH)
    {
        return -TM_EINVAL;
    }
    __try
    {
        ProbeForRead((PVOID)UserName, (SIZE_T)Length, 1);
        RtlCopyMemory(Name, UserName, (SIZE_T)Length);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }
    TmUtsSet(Domain, Name, (ULONG)Length);
    return 0;
}

#define TM_PROC_PARTITIONS_MAX 8192

/* ---------------------------------------------------------- /proc/sys */

static
ULONG
TmSysctlUuid(
    _Out_writes_(40) PCHAR Text)
{
    UCHAR B[16];

    /* A random (version 4, variant 1) UUID, as kernel/random/uuid gives */
    TmRandomBytes(B, sizeof(B));
    B[6] = (UCHAR)((B[6] & 0x0F) | 0x40);
    B[8] = (UCHAR)((B[8] & 0x3F) | 0x80);
    return (ULONG)_snprintf(Text, 40,
                            "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x\n",
                            B[0], B[1], B[2], B[3], B[4], B[5], B[6], B[7], B[8], B[9], B[10], B[11], B[12],
                            B[13], B[14], B[15]);
}

static
ULONG
TmSysctlFormat(
    _In_ TMFS_DEV_TYPE Kind,
    _Out_writes_(128) PCHAR Text)
{
    CHAR Host[TM_UTS_LENGTH + 1], Domain[TM_UTS_LENGTH + 1];

    switch ((ULONG)Kind)
    {
        case TM_PROC_FILE_HOSTNAME:
        case TM_PROC_FILE_DOMAINNAME:
            TmLinuxUtsNames(Host, Domain);
            return (ULONG)_snprintf(Text, 128, "%s\n", (Kind == TM_PROC_FILE_HOSTNAME) ? Host : Domain);
        case TM_PROC_FILE_UUID:
            return TmSysctlUuid(Text);
        default:
            return 0;
    }
}

/* Refresh hook part (tmabi_linux_proc.c): TRUE if the file is one of ours */
BOOLEAN
TmLinuxSysctlRefresh(
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_INODE Inode = Dentry->Inode;
    CHAR Text[128];
    ULONG Length;

    if (Inode != NULL && Inode->DevType == TM_PROC_FILE_PARTITIONS)
    {
        PCHAR Big = ExAllocatePoolWithTag(PagedPool, TM_PROC_PARTITIONS_MAX, 'pPmT');

        if (Big != NULL)
        {
            Length = TmfsDiskPartitionsText(Big, TM_PROC_PARTITIONS_MAX);
            ExAcquireFastMutex(&Inode->Lock);
            if (Inode->Data != NULL && Inode->DataCapacity >= Length)
            {
                RtlCopyMemory(Inode->Data, Big, Length);
                Inode->Size = Length;
                Inode->DataSize = Length;
            }
            ExReleaseFastMutex(&Inode->Lock);
            ExFreePoolWithTag(Big, 'pPmT');
        }
        return TRUE;
    }

    if (Inode == NULL || (Inode->DevType != TM_PROC_FILE_HOSTNAME && Inode->DevType != TM_PROC_FILE_DOMAINNAME &&
                          Inode->DevType != TM_PROC_FILE_UUID))
    {
        return FALSE;
    }
    Length = TmSysctlFormat(Inode->DevType, Text);
    ExAcquireFastMutex(&Inode->Lock);
    if (Inode->Data != NULL && Inode->DataCapacity >= Length)
    {
        RtlCopyMemory(Inode->Data, Text, Length);
        Inode->Size = Length;
        Inode->DataSize = Length;
    }
    ExReleaseFastMutex(&Inode->Lock);
    return TRUE;
}

/*
 * A writer of kernel/hostname or kernel/domainname closed the file: the new
 * name is what it wrote from the start (File->Offset bytes), up to the first
 * newline, at most 64 bytes, as proc_dostring does.
 */
static
VOID
NTAPI
TmSysctlWrittenClose(
    _In_ PTMFS_FILE File)
{
    PTMFS_INODE Inode = File->Inode;
    CHAR Name[TM_UTS_LENGTH];
    ULONG Length = 0, Written;

    if (Inode == NULL || (Inode->DevType != TM_PROC_FILE_HOSTNAME && Inode->DevType != TM_PROC_FILE_DOMAINNAME))
    {
        return;
    }
    Written = (ULONG)min(File->Offset, (ULONG64)TM_UTS_LENGTH);
    if (Written == 0)
    {
        return;
    }
    ExAcquireFastMutex(&Inode->Lock);
    if (Inode->Data != NULL)
    {
        for (Length = 0; Length < Written && Length < Inode->Size; Length++)
        {
            CHAR c = ((PCHAR)Inode->Data)[Length];

            if (c == '\n' || c == '\0')
            {
                break;
            }
            Name[Length] = c;
        }
    }
    ExReleaseFastMutex(&Inode->Lock);
    TmUtsSet(Inode->DevType == TM_PROC_FILE_DOMAINNAME, Name, Length);
}

/*
 * Opening a read-only file of /proc or /sys for writing: -EACCES, as on
 * Linux, where even root cannot write a sysctl or proc file without write
 * permission. (Writes used to change the in-memory text and "succeed".)
 */
BOOLEAN
TmLinuxKernelFileReadOnly(
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_DENTRY Top = Dentry;

    if (Dentry->Inode == NULL || Dentry->Inode->FileType != TMFS_FILE_REGULAR || (Dentry->Inode->Mode & 0222) != 0)
    {
        return FALSE;
    }
    while (Top->Parent != NULL && Top->Parent->Parent != NULL)
    {
        Top = Top->Parent;
    }
    return (BOOLEAN)(Top->Parent != NULL && Top->Name != NULL &&
                     (strcmp(Top->Name, "proc") == 0 || strcmp(Top->Name, "sys") == 0));
}

static
PTMFS_DENTRY
TmSysctlDirectory(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCSTR Name)
{
    PTMFS_DENTRY Dentry = TmfsLookupDentry(Parent, (PCHAR)Name, (ULONG)strlen(Name));

    if (Dentry == NULL && !NT_SUCCESS(TmfsCreateDirectory(Parent, (PCHAR)Name, (ULONG)strlen(Name), 0555, &Dentry)))
    {
        return NULL;
    }
    return Dentry;
}

static
VOID
TmSysctlValue(
    _In_ PTMFS_DENTRY Directory,
    _In_ PCSTR Name,
    _In_ PCSTR Format,
    _In_ ULONG64 Value)
{
    CHAR Text[64];
    ULONG Length = (ULONG)_snprintf(Text, sizeof(Text), Format, Value);

    TmLinuxProcCreateFile(Directory, Name, Text, Length, 0);
}

static
VOID
TmSysctlGenerated(
    _In_ PTMFS_DENTRY Directory,
    _In_ PCSTR Name,
    _In_ TMFS_DEV_TYPE Kind,
    _In_ ULONG Mode)
{
    CHAR Zero[128];
    PTMFS_DENTRY Dentry;

    /* Sized for the longest value; the content is made on every open */
    RtlZeroMemory(Zero, sizeof(Zero));
    TmLinuxProcCreateFile(Directory, Name, Zero, sizeof(Zero), Kind);
    Dentry = TmfsLookupDentry(Directory, (PCHAR)Name, (ULONG)strlen(Name));
    if (Dentry != NULL)
    {
        Dentry->Inode->Mode = Mode;
        TmLinuxSysctlRefresh(Dentry);
        TmfsDereferenceDentry(Dentry);
    }
}

/* Called once with the /proc lock held (TmLinuxProcSysAddLocked) */
VOID
TmLinuxSysctlAddLocked(
    _In_ PTMFS_DENTRY ProcDirectory)
{
    PTMFS_DENTRY Sys, Kernel = NULL, Random = NULL, Fs = NULL, Inotify = NULL;
    CHAR Text[64];
    ULONG Length;

    TmfsGeneratedWriteHook = TmSysctlWrittenClose;
    {
        /* /proc/partitions: made on every open from the disks found at boot */
        PCHAR Zero = ExAllocatePoolWithTag(PagedPool, TM_PROC_PARTITIONS_MAX, 'pPmT');

        if (Zero != NULL)
        {
            RtlZeroMemory(Zero, TM_PROC_PARTITIONS_MAX);
            TmLinuxProcCreateFile(ProcDirectory, "partitions", Zero, TM_PROC_PARTITIONS_MAX, TM_PROC_FILE_PARTITIONS);
            ExFreePoolWithTag(Zero, 'pPmT');
        }
    }
    if ((Sys = TmSysctlDirectory(ProcDirectory, "sys")) == NULL)
    {
        return;
    }
    if ((Kernel = TmSysctlDirectory(Sys, "kernel")) != NULL)
    {
        TmSysctlGenerated(Kernel, "hostname", TM_PROC_FILE_HOSTNAME, 0644);
        TmSysctlGenerated(Kernel, "domainname", TM_PROC_FILE_DOMAINNAME, 0644);
        TmLinuxProcCreateFile(Kernel, "ostype", "Linux\n", 6, 0);
        Length = (ULONG)_snprintf(Text, sizeof(Text), "%s\n", TM_LINUX_UNAME_RELEASE);
        TmLinuxProcCreateFile(Kernel, "osrelease", Text, Length, 0);
        Length = (ULONG)_snprintf(Text, sizeof(Text), "%s\n", TM_LINUX_UNAME_VERSION);
        TmLinuxProcCreateFile(Kernel, "version", Text, Length, 0);
        /* Process ids are NT client ids, which stay below this */
        TmSysctlValue(Kernel, "pid_max", "%I64u\n", 4194304);
        TmSysctlValue(Kernel, "ngroups_max", "%I64u\n", 65536);
        TmSysctlValue(Kernel, "cap_last_cap", "%I64u\n", 40);
        TmSysctlValue(Kernel, "overflowuid", "%I64u\n", 65534);
        TmSysctlValue(Kernel, "overflowgid", "%I64u\n", 65534);
        if ((Random = TmSysctlDirectory(Kernel, "random")) != NULL)
        {
            /* boot_id: one UUID per boot */
            Length = TmSysctlUuid(Text);
            TmLinuxProcCreateFile(Random, "boot_id", Text, Length, 0);
            TmSysctlGenerated(Random, "uuid", TM_PROC_FILE_UUID, 0444);
            /* The pool is seeded and never blocks (Linux 5.18 and later) */
            TmSysctlValue(Random, "entropy_avail", "%I64u\n", 256);
            TmSysctlValue(Random, "poolsize", "%I64u\n", 256);
        }
    }
    if ((Fs = TmSysctlDirectory(Sys, "fs")) != NULL)
    {
        /* The descriptor table's size (tmfs_fd.c) */
        TmSysctlValue(Fs, "nr_open", "%I64u\n", TM_LINUX_NR_OPEN);
        TmSysctlValue(Fs, "pipe-max-size", "%I64u\n", 1048576);
        if ((Inotify = TmSysctlDirectory(Fs, "inotify")) != NULL)
        {
            TmSysctlValue(Inotify, "max_user_watches", "%I64u\n", 65536);
            TmSysctlValue(Inotify, "max_queued_events", "%I64u\n", 16384);
        }
    }
    if (Inotify != NULL) TmfsDereferenceDentry(Inotify);
    if (Fs != NULL) TmfsDereferenceDentry(Fs);
    if (Random != NULL) TmfsDereferenceDentry(Random);
    if (Kernel != NULL) TmfsDereferenceDentry(Kernel);
    TmfsDereferenceDentry(Sys);
}
