/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_proc.c
 * PURPOSE:         Linux personality: /proc/<pid> for Linux processes
 * PROGRAMMER:      TimeOS contributors
 *
 * Every Linux process has a directory /proc/<pid> in the in-memory root for
 * as long as it runs, with
 *
 *   stat      one line, 52 fields (man 5 proc); rewritten each time it is opened
 *   status    "Name:", "State:", "Pid:", "PPid:", ...; rewritten on open
 *   cmdline   the arguments, each followed by a NUL
 *   comm      the program name (15 characters at most) and a newline
 *   exe       symbolic link to the program file
 *   task/<tid>/stat, task/<tid>/status   the same for each thread
 *
 * "/proc/self" is not an entry: the lookup helpers in tmabi_linux_fs.c
 * replace that prefix with "/proc/<pid of the caller>".
 *
 * This is what busybox ps, pidof, killall and top read. Fields with no
 * source yet are 0: page faults, child times, signal masks, addresses.
 * Only Linux processes are listed; NT processes are not.
 *
 * File formats were written from the proc(5) manual page, not from Linux
 * source (docs/THIRD_PARTY.md).
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_PROC_TEXT_MAX    1024    /* stat and status always fit */
#define TM_PROC_CMDLINE_MAX 4096

/* TMFS_INODE.DevType of the two generated files (regular files otherwise
 * leave the field 0) */
#define TM_PROC_FILE_STAT   ((TMFS_DEV_TYPE)0x70)
#define TM_PROC_FILE_STATUS ((TMFS_DEV_TYPE)0x71)
#define TM_PROC_FILE_MAPS   ((TMFS_DEV_TYPE)0x72)
#define TM_PROC_FILE_COMM   ((TMFS_DEV_TYPE)0x73)
#define TM_PROC_FILE_CMDLINE ((TMFS_DEV_TYPE)0x74)
#define TM_PROC_FILE_MOUNTS ((TMFS_DEV_TYPE)0x75)
#define TM_PROC_FILE_MOUNTINFO ((TMFS_DEV_TYPE)0x76)
#define TM_PROC_MAPS_MAX    16384

/* Serialises changes to the /proc/<pid> directories */
static FAST_MUTEX TmLinuxProcLock;

typedef struct _TM_PROC_SNAPSHOT
{
    ULONG Pid, ParentPid, Group, Session, Tid, Threads, TtyNr;
    LONG Tpgid;
    CHAR Comm[16];
    CHAR State;
    ULONG64 UserTicks, KernelTicks, StartTicks, VirtualSize, ResidentPages;
    CHAR Creds[256];    /* the Uid, Gid and Groups lines of status */
} TM_PROC_SNAPSHOT;

static
VOID
TmLinuxProcComm(
    _In_ PCSTR ExePath,
    _Out_writes_(16) PCHAR Comm)
{
    PCSTR Name = ExePath, p;
    ULONG i;

    for (p = ExePath; *p != '\0'; p++)
    {
        if (*p == '/' || *p == '\\')
        {
            Name = p + 1;
        }
    }
    for (i = 0; i < 15 && Name[i] != '\0'; i++)
    {
        Comm[i] = Name[i];
    }
    Comm[i] = '\0';
    if (i == 0)
    {
        Comm[0] = '?';
        Comm[1] = '\0';
    }
}

/* Collect what stat and status report. FALSE if it is not a Linux process
 * (any more). */
static
BOOLEAN
TmLinuxProcSnapshot(
    _In_ PEPROCESS Process,
    _Out_ TM_PROC_SNAPSHOT *Snapshot)
{
    PTM_LINUX_PROCESS_DATA Data;
    LARGE_INTEGER Now;
    ULONG64 BootTime;
    BOOLEAN Stopped;

    RtlZeroMemory(Snapshot, sizeof(*Snapshot));
    Snapshot->Pid = (ULONG)(ULONG_PTR)Process->UniqueProcessId;
    Snapshot->Tid = Snapshot->Pid;
    Snapshot->Threads = (Process->ActiveThreads != 0) ? Process->ActiveThreads : 1;

    TmLinuxSignalLockProcessData();
    Data = Process->AbiProcessData;
    if (Data == NULL)
    {
        TmLinuxSignalUnlockProcessData();
        return FALSE;
    }
    Snapshot->ParentPid = (ULONG)(ULONG_PTR)Data->ParentProcessId;
    Snapshot->Group = (ULONG)(ULONG_PTR)Data->ProcessGroupId;
    Snapshot->Session = (ULONG)(ULONG_PTR)Data->SessionId;
    TmLinuxCredsStatus(Data, Snapshot->Creds, sizeof(Snapshot->Creds));
    if (Data->Comm[0] != '\0')
    {
        RtlCopyMemory(Snapshot->Comm, Data->Comm, sizeof(Snapshot->Comm));
        Snapshot->Comm[15] = '\0';
    }
    else
    {
        TmLinuxProcComm(Data->ExePath, Snapshot->Comm);
    }    Stopped = Data->JobStopped;
    TmLinuxSignalUnlockProcessData();

    /* A process that never joined a group or session leads its own */
    if (Snapshot->Group == 0) Snapshot->Group = Snapshot->Pid;
    if (Snapshot->Session == 0) Snapshot->Session = Snapshot->Pid;
    Snapshot->TtyNr = TmLinuxTtyOfSession(Snapshot->Session, &Snapshot->Tpgid);

    Snapshot->State = (Process == PsGetCurrentProcess()) ? 'R' : 'S';
    if (Stopped)
    {
        Snapshot->State = 'T';
    }

    /* Times in clock ticks of 1/100 s (USER_HZ) */
    {
        ULONG User, Kernel = KeQueryRuntimeProcess(&Process->Pcb, &User);

        Snapshot->UserTicks = (ULONG64)User * KeMaximumIncrement / 100000;
        Snapshot->KernelTicks = (ULONG64)Kernel * KeMaximumIncrement / 100000;
    }
    KeQuerySystemTime(&Now);
    BootTime = (ULONG64)Now.QuadPart - KeQueryInterruptTime();
    if ((ULONG64)Process->CreateTime.QuadPart > BootTime)
    {
        Snapshot->StartTicks = ((ULONG64)Process->CreateTime.QuadPart - BootTime) / 100000;
    }
    Snapshot->VirtualSize = Process->VirtualSize;
    Snapshot->ResidentPages = Process->Vm.Instance.WorkingSetSize;
    return TRUE;
}

static
ULONG
TmLinuxProcFormat(
    _In_ TMFS_DEV_TYPE Kind,
    _In_ const TM_PROC_SNAPSHOT *s,
    _Out_writes_(TM_PROC_TEXT_MAX) PCHAR Text)
{
    int Length;

    if (Kind == TM_PROC_FILE_COMM)
    {
        return (ULONG)_snprintf(Text, TM_PROC_TEXT_MAX, "%s\n", s->Comm);
    }
    if (Kind == TM_PROC_FILE_STAT)
    {
        /* pid (comm) state ppid pgrp session tty_nr tpgid flags minflt
         * cminflt majflt cmajflt utime stime cutime cstime priority nice
         * num_threads itrealvalue starttime vsize rss rsslim, then fields
         * 26 to 52 */
        Length = _snprintf(Text, TM_PROC_TEXT_MAX,
                           "%lu (%s) %c %lu %lu %lu %lu %ld 0 0 0 0 0 %I64u %I64u 0 0 20 0 %lu 0 "
                           "%I64u %I64u %I64u 18446744073709551615 "
                           "0 0 0 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n",
                           s->Tid, s->Comm, s->State, s->ParentPid, s->Group, s->Session,
                           s->TtyNr, s->Tpgid, s->UserTicks, s->KernelTicks, s->Threads,
                           s->StartTicks, s->VirtualSize, s->ResidentPages);
    }
    else
    {
        Length = _snprintf(Text, TM_PROC_TEXT_MAX,
                           "Name:\t%s\n"
                           "State:\t%c (%s)\n"
                           "Tgid:\t%lu\n"
                           "Pid:\t%lu\n"
                           "PPid:\t%lu\n"
                           "%s"
                           "VmSize:\t%I64u kB\n"
                           "VmRSS:\t%I64u kB\n"
                           "Threads:\t%lu\n",
                           s->Comm, s->State,
                           s->State == 'R' ? "running" : s->State == 'T' ? "stopped" : "sleeping",
                           s->Pid, s->Tid, s->ParentPid, s->Creds,
                           s->VirtualSize / 1024, s->ResidentPages * (PAGE_SIZE / 1024),
                           s->Threads);
    }
    if (Length < 0 || Length >= TM_PROC_TEXT_MAX)
    {
        Length = TM_PROC_TEXT_MAX - 1;
    }
    return (ULONG)Length;
}

/* A directory name that is a number (a pid or tid) */
static
BOOLEAN
TmLinuxProcParseNumber(
    _In_ PTMFS_DENTRY Directory,
    _Out_ PULONG Number)
{
    ULONG i, Value = 0;

    if (Directory->Name == NULL || Directory->NameLength == 0)
    {
        return FALSE;
    }
    for (i = 0; i < Directory->NameLength; i++)
    {
        if (Directory->Name[i] < '0' || Directory->Name[i] > '9')
        {
            return FALSE;
        }
        Value = Value * 10 + (ULONG)(Directory->Name[i] - '0');
    }
    *Number = Value;
    return TRUE;
}

static
VOID
TmLinuxProcRefreshMaps(
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_INODE Inode = Dentry->Inode;
    PTMFS_DENTRY Directory = Dentry->Parent;
    PEPROCESS Process;
    PCHAR Text;
    ULONG Pid = 0, Length;

    if (Directory == NULL || Inode->Data == NULL || Inode->DataCapacity == 0 ||
        !TmLinuxProcParseNumber(Directory, &Pid))
    {
        return;
    }
    Text = ExAllocatePoolWithTag(PagedPool, TM_PROC_MAPS_MAX, 'pmTL');
    if (Text == NULL)
    {
        return;
    }
    if (NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)Pid, &Process)))
    {
        Length = TmLinuxMmFormatMaps(Process, Text, (ULONG)min((SIZE_T)TM_PROC_MAPS_MAX, Inode->DataCapacity));
        ExAcquireFastMutex(&Inode->Lock);
        RtlCopyMemory(Inode->Data, Text, Length);
        Inode->Size = Length;
        Inode->DataSize = Length;
        ExReleaseFastMutex(&Inode->Lock);
        ObDereferenceObject(Process);
    }
    ExFreePoolWithTag(Text, 'pmTL');
}

/*
 * Called by TMFS when a file is opened. For stat and status the content is
 * rewritten in place: the buffer was made large enough when the file was
 * created and is never reallocated, so a reader in another process sees old
 * or new text, never freed memory.
 */
static
VOID
TmLinuxProcRefreshCmdline(
    _In_ PEPROCESS Process,
    _Inout_ PTMFS_INODE Inode)
{
    PTM_LINUX_PROCESS_DATA Data;
    ULONG64 Start = 0, End = 0;
    PUCHAR Buffer;
    KAPC_STATE ApcState;
    SIZE_T Length;
    BOOLEAN Ok = TRUE;

    TmLinuxSignalLockProcessData();
    Data = Process->AbiProcessData;
    if (Data != NULL)
    {
        Start = Data->MmArgStart;
        End = Data->MmArgEnd;
    }
    TmLinuxSignalUnlockProcessData();
    if (End <= Start || End - Start > TM_PROC_CMDLINE_MAX || Inode->Data == NULL)
    {
        return;
    }
    Length = (SIZE_T)(End - Start);
    Buffer = ExAllocatePoolWithTag(NonPagedPool, Length, 'cPmT');
    if (Buffer == NULL)
    {
        return;
    }
    KeStackAttachProcess(&Process->Pcb, &ApcState);
    __try
    {
        ProbeForRead((PVOID)(ULONG_PTR)Start, Length, 1);
        RtlCopyMemory(Buffer, (PVOID)(ULONG_PTR)Start, Length);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        Ok = FALSE;
    }
    KeUnstackDetachProcess(&ApcState);
    if (Ok)
    {
        ExAcquireFastMutex(&Inode->Lock);
        if (Length <= Inode->DataCapacity)
        {
            RtlCopyMemory(Inode->Data, Buffer, Length);
            Inode->Size = (ULONG)Length;
            Inode->DataSize = (ULONG)Length;
        }
        ExReleaseFastMutex(&Inode->Lock);
    }
    ExFreePoolWithTag(Buffer, 'cPmT');
}

static
VOID
NTAPI
TmLinuxProcRefresh(
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_INODE Inode = Dentry->Inode;
    PTMFS_DENTRY Directory = Dentry->Parent;
    TM_PROC_SNAPSHOT Snapshot;
    PEPROCESS Process;
    CHAR Text[TM_PROC_TEXT_MAX];
    ULONG Pid = 0, Tid = 0, Length;

    if (Inode != NULL && (Inode->DevType & TMFS_DEV_GENERATED))
    {
        TmLinuxInetRefreshEtc(Dentry);
        return;
    }
    if (TmLinuxUeventRefresh(Dentry) || TmLinuxProcSysRefresh(Dentry) || TmLinuxSysctlRefresh(Dentry))
    {
        return;
    }
    if (Inode != NULL && Inode->DevType == TM_PROC_FILE_MAPS)
    {
        TmLinuxProcRefreshMaps(Dentry);
        return;
    }
    if (Inode != NULL && (Inode->DevType == TM_PROC_FILE_MOUNTS || Inode->DevType == TM_PROC_FILE_MOUNTINFO))
    {
        PCHAR Mounts;

        if (Inode->Data == NULL || Inode->DataCapacity == 0)
        {
            return;
        }
        if (Directory != NULL && TmLinuxProcParseNumber(Directory, &Pid))
        {
            if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)Pid, &Process)))
            {
                return;
            }
        }
        else
        {
            Process = PsGetCurrentProcess();
            ObReferenceObject(Process);
        }
        Mounts = ExAllocatePoolWithTag(PagedPool, Inode->DataCapacity, 'mmTL');
        if (Mounts != NULL)
        {
            Length = TmLinuxFormatMounts(Process, Inode->DevType == TM_PROC_FILE_MOUNTINFO, Mounts,
                                         Inode->DataCapacity);
            ExAcquireFastMutex(&Inode->Lock);
            RtlCopyMemory(Inode->Data, Mounts, Length);
            Inode->Size = Length;
            Inode->DataSize = Length;
            ExReleaseFastMutex(&Inode->Lock);
            ExFreePoolWithTag(Mounts, 'mmTL');
        }
        ObDereferenceObject(Process);
        return;
    }
    if (Inode == NULL || Directory == NULL || Directory->Name == NULL ||
        (Inode->DevType != TM_PROC_FILE_STAT && Inode->DevType != TM_PROC_FILE_STATUS &&
         Inode->DevType != TM_PROC_FILE_COMM && Inode->DevType != TM_PROC_FILE_CMDLINE) ||
        Inode->Data == NULL || Inode->DataCapacity < TM_PROC_TEXT_MAX)
    {
        return;
    }
    if (!TmLinuxProcParseNumber(Directory, &Pid))
    {
        return;
    }
    /* /proc/<pid>/task/<tid>/: the process is two levels up */
    if (Directory->Parent != NULL && Directory->Parent->NameLength == 4 &&
        RtlEqualMemory(Directory->Parent->Name, "task", 4))
    {
        Tid = Pid;
        if (Directory->Parent->Parent == NULL ||
            !TmLinuxProcParseNumber(Directory->Parent->Parent, &Pid))
        {
            return;
        }
    }
    if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)Pid, &Process)))
    {
        return;
    }
    if (Inode->DevType == TM_PROC_FILE_CMDLINE)
    {
        TmLinuxProcRefreshCmdline(Process, Inode);
        ObDereferenceObject(Process);
        return;
    }
    if (TmLinuxProcSnapshot(Process, &Snapshot))
    {
        if (Tid != 0)
        {
            PETHREAD Thread;

            Snapshot.Tid = Tid;
            if (NT_SUCCESS(PsLookupThreadByThreadId((HANDLE)(ULONG_PTR)Tid, &Thread)))
            {
                PTM_LINUX_THREAD_DATA ThreadData = Thread->AbiThreadData;

                if (ThreadData != NULL && ThreadData->Comm[0] != '\0')
                {
                    RtlCopyMemory(Snapshot.Comm, ThreadData->Comm, sizeof(Snapshot.Comm));
                    Snapshot.Comm[15] = '\0';
                }
                ObDereferenceObject(Thread);
            }
        }
        Length = TmLinuxProcFormat(Inode->DevType, &Snapshot, Text);
        ExAcquireFastMutex(&Inode->Lock);
        RtlCopyMemory(Inode->Data, Text, Length);
        Inode->Size = Length;
        Inode->DataSize = Length;
        ExReleaseFastMutex(&Inode->Lock);
    }
    ObDereferenceObject(Process);
}

static const char TmLinuxProcMounts[] =
    "rootfs / tmpfs rw,noatime 0 0\n"
    "proc /proc proc rw,nosuid,nodev,noexec,noatime 0 0\n"
    "sysfs /sys sysfs rw,nosuid,nodev,noexec,noatime 0 0\n"
    "devtmpfs /dev devtmpfs rw,nosuid,noatime,mode=755 0 0\n"
    "devpts /dev/pts devpts rw,nosuid,noexec,noatime,mode=620,ptmxmode=666 0 0\n"
    "tmpfs /dev/shm tmpfs rw,nosuid,nodev,noatime 0 0\n";

static const char TmLinuxProcMountinfo[] =
    "1 1 0:1 / / rw,noatime shared:1 - tmpfs rootfs rw\n"
    "2 1 0:1 / /proc rw,nosuid,nodev,noexec,noatime shared:2 - proc proc rw\n"
    "3 1 0:1 / /sys rw,nosuid,nodev,noexec,noatime shared:3 - sysfs sysfs rw\n"
    "4 1 0:1 / /dev rw,nosuid,noatime shared:4 - devtmpfs devtmpfs rw,mode=755\n"
    "5 4 0:1 / /dev/pts rw,nosuid,noexec,noatime shared:5 - devpts devpts rw,mode=620,ptmxmode=666\n"
    "6 4 0:1 / /dev/shm rw,nosuid,nodev,noatime shared:6 - tmpfs tmpfs rw\n";

static
BOOLEAN
NTAPI
TmLinuxProcDynamicLink(
    _In_ PTMFS_DENTRY Link,
    _Out_writes_(Size) PCHAR Target,
    _In_ ULONG Size)
{
    ULONG Pid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
    LONG Length;

    if (Link->NameLength == 4 && RtlEqualMemory(Link->Name, "self", 4))
    {
        Length = _snprintf(Target, Size, "%lu", Pid);
    }
    else if (Link->NameLength == 11 && RtlEqualMemory(Link->Name, "thread-self", 11))
    {
        Length = _snprintf(Target, Size, "%lu/task/%lu", Pid, (ULONG)(ULONG_PTR)PsGetCurrentThreadId());
    }
    else
    {
        return FALSE;
    }
    return Length > 0 && (ULONG)Length < Size;
}

static
VOID
TmLinuxProcAddDynamicLink(
    _In_ PTMFS_DENTRY Directory,
    _In_ PCSTR Name)
{
    ULONG Length = (ULONG)strlen(Name);
    PTMFS_DENTRY Existing = TmfsLookupDentry(Directory, (PCHAR)Name, Length);
    PTMFS_INODE Inode;
    PTMFS_DENTRY Dentry;

    if (Existing != NULL)
    {
        TmfsDereferenceDentry(Existing);
        return;
    }
    Inode = TmfsCreateInode(TmfsGetSuperblock(), TMFS_FILE_SYMLINK, 0777);
    if (Inode == NULL)
    {
        return;
    }
    Inode->Data = ExAllocatePoolWithTag(NonPagedPool, Length + 1, 'DfmT');
    if (Inode->Data == NULL)
    {
        TmfsDestroyInode(Inode);
        return;
    }
    RtlCopyMemory(Inode->Data, Name, Length + 1);
    Inode->Size = Length;
    Inode->DevType = TMFS_DEV_DYNLINK;
    Dentry = TmfsCreateDentry((PCHAR)Name, Length, Inode, Directory);
    TmfsDereferenceInode(Inode);
    if (Dentry == NULL)
    {
        return;
    }
    if (!NT_SUCCESS(TmfsAddDentry(Directory, Dentry)))
    {
        TmfsDestroyDentry(Dentry);
        return;
    }
    TmfsDereferenceDentry(Dentry);
}

VOID
NTAPI
TmLinuxProcInitialize(VOID)
{
    ExInitializeFastMutex(&TmLinuxProcLock);
    TmfsOpenRefreshHook = TmLinuxProcRefresh;
    TmfsDynamicLinkHook = TmLinuxProcDynamicLink;
}

static
NTSTATUS
TmLinuxProcOpenDirectory(
    _Out_ PTMFS_DENTRY *ProcDirectory)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();

    if (Superblock == NULL || Superblock->Root == NULL)
    {
        return STATUS_DEVICE_NOT_READY;
    }
    return TmfsLookupPathAnsi(Superblock->Root, "/proc", 0, ProcDirectory);
}

static
VOID
TmLinuxProcPidName(
    _In_ PEPROCESS Process,
    _Out_writes_(16) PCHAR Name)
{
    _snprintf(Name, 16, "%lu", (ULONG)(ULONG_PTR)Process->UniqueProcessId);
    Name[15] = '\0';
}

/* Create a regular file with the given bytes. Kind marks stat and status. */
static
VOID
TmLinuxProcAddFile(
    _In_ PTMFS_DENTRY Directory,
    _In_ PCSTR Name,
    _In_reads_bytes_(Length) const VOID *Bytes,
    _In_ ULONG Length,
    _In_ TMFS_DEV_TYPE Kind)
{
    PTMFS_DENTRY Dentry;
    PTMFS_FILE File;
    ULONG Written;

    if (!NT_SUCCESS(TmfsCreateFile(Directory, (PCHAR)Name, (ULONG)strlen(Name), 0444, &Dentry)))
    {
        return;
    }
    /* Opened before the file is marked, so the refresh hook leaves it alone;
     * TMFS rounds the buffer up to a page, enough for any later rewrite */
    if (NT_SUCCESS(TmfsOpenFile(Dentry, 1 /* O_WRONLY */, &File)))
    {
        if (Length != 0)
        {
            TmfsWriteFile(File, (PVOID)Bytes, Length, &Written);
        }
        TmfsCloseFile(File);
    }
    Dentry->Inode->DevType = Kind;
    TmfsDereferenceDentry(Dentry);
}

VOID
TmLinuxProcCreateFile(
    _In_ PTMFS_DENTRY Directory,
    _In_ PCSTR Name,
    _In_reads_bytes_(Length) const VOID *Bytes,
    _In_ ULONG Length,
    _In_ TMFS_DEV_TYPE Kind)
{
    TmLinuxProcAddFile(Directory, Name, Bytes, Length, Kind);
}

static
VOID
TmLinuxProcAddMaps(
    _In_ PTMFS_DENTRY Directory)
{
    PCHAR Zero;

    Zero = ExAllocatePoolWithTag(PagedPool, TM_PROC_MAPS_MAX, 'pmTL');
    if (Zero == NULL)
    {
        return;
    }
    RtlZeroMemory(Zero, TM_PROC_MAPS_MAX);
    TmLinuxProcAddFile(Directory, "maps", Zero, TM_PROC_MAPS_MAX, TM_PROC_FILE_MAPS);
    ExFreePoolWithTag(Zero, 'pmTL');
}

static
VOID
TmLinuxProcAddLink(
    _In_ PTMFS_DENTRY Directory,
    _In_ PCSTR Name,
    _In_ PCSTR Target)
{
    PTMFS_INODE Inode;
    PTMFS_DENTRY Dentry;
    SIZE_T Length = strlen(Target);

    Inode = TmfsCreateInode(TmfsGetSuperblock(), TMFS_FILE_SYMLINK, 0777);
    if (Inode == NULL)
    {
        return;
    }
    /* Freed by TmfsDestroyInode with this tag */
    Inode->Data = ExAllocatePoolWithTag(NonPagedPool, Length + 1, 'DfmT');
    if (Inode->Data == NULL)
    {
        TmfsDestroyInode(Inode);
        return;
    }
    RtlCopyMemory(Inode->Data, Target, Length + 1);
    Inode->Size = (ULONG)Length;

    Dentry = TmfsCreateDentry((PCHAR)Name, (ULONG)strlen(Name), Inode, Directory);
    if (Dentry == NULL)
    {
        TmfsDestroyInode(Inode);
        return;
    }
    if (!NT_SUCCESS(TmfsAddDentry(Directory, Dentry)))
    {
        TmfsDestroyDentry(Dentry);
        return;
    }
    TmfsDereferenceDentry(Dentry);
    TmfsDereferenceInode(Inode);
}

/* Remove Directory (a child of Parent) and everything below it */
static
VOID
TmLinuxProcRemoveTree(
    _In_ PTMFS_DENTRY Parent,
    _In_ PTMFS_DENTRY Directory,
    _In_ ULONG Depth)
{
    for (;;)
    {
        PTMFS_DENTRY Child = NULL;
        NTSTATUS Status;

        ExAcquireFastMutex(&Directory->Lock);
        if (!IsListEmpty(&Directory->Children))
        {
            Child = CONTAINING_RECORD(Directory->Children.Flink, TMFS_DENTRY, Sibling);
            TmfsReferenceDentry(Child);
        }
        ExReleaseFastMutex(&Directory->Lock);
        if (Child == NULL)
        {
            break;
        }
        if (Child->Inode != NULL && Child->Inode->FileType == TMFS_FILE_DIRECTORY && Depth < 4)
        {
            TmLinuxProcRemoveTree(Directory, Child, Depth + 1);
            Status = STATUS_SUCCESS;
        }
        else
        {
            Status = TmfsUnlinkFile(Directory, Child);
        }
        TmfsDereferenceDentry(Child);
        if (!NT_SUCCESS(Status))
        {
            break;
        }
    }
    TmfsRemoveDirectory(Parent, Directory);
}

/* Remove /proc/<Name> and what is in it. The lock is held. */
static
VOID
TmLinuxProcRemoveLocked(
    _In_ PTMFS_DENTRY ProcDirectory,
    _In_ PCSTR Name)
{
    PTMFS_DENTRY Directory = TmfsLookupDentry(ProcDirectory, (PCHAR)Name, (ULONG)strlen(Name));

    if (Directory == NULL)
    {
        return;
    }
    TmLinuxProcRemoveTree(ProcDirectory, Directory, 0);
    TmfsDereferenceDentry(Directory);
}

/* Create task/<Tid>/ with stat and status in a /proc/<pid> directory. The
 * lock is held. */
static
VOID
TmLinuxProcAddTaskLocked(
    _In_ PTMFS_DENTRY ProcessDirectory,
    _In_ PEPROCESS Process,
    _In_ ULONG Tid)
{
    PTMFS_DENTRY Task, Directory;
    TM_PROC_SNAPSHOT Snapshot;
    CHAR Name[16], Text[TM_PROC_TEXT_MAX];
    ULONG Length;

    Task = TmfsLookupDentry(ProcessDirectory, "task", 4);
    if (Task == NULL &&
        !NT_SUCCESS(TmfsCreateDirectory(ProcessDirectory, "task", 4, 0555, &Task)))
    {
        return;
    }
    _snprintf(Name, sizeof(Name), "%lu", Tid);
    Name[sizeof(Name) - 1] = '\0';
    if (NT_SUCCESS(TmfsCreateDirectory(Task, Name, (ULONG)strlen(Name), 0555, &Directory)))
    {
        if (TmLinuxProcSnapshot(Process, &Snapshot))
        {
            Snapshot.Tid = Tid;
            Length = TmLinuxProcFormat(TM_PROC_FILE_STAT, &Snapshot, Text);
            TmLinuxProcAddFile(Directory, "stat", Text, Length, TM_PROC_FILE_STAT);
            Length = TmLinuxProcFormat(TM_PROC_FILE_STATUS, &Snapshot, Text);
            TmLinuxProcAddFile(Directory, "status", Text, Length, TM_PROC_FILE_STATUS);
            Length = TmLinuxProcFormat(TM_PROC_FILE_COMM, &Snapshot, Text);
            TmLinuxProcAddFile(Directory, "comm", Text, Length, TM_PROC_FILE_COMM);
        }
        TmfsDereferenceDentry(Directory);
    }
    TmfsDereferenceDentry(Task);
}

/* A thread was created (Tid) or ended (Add FALSE) in Process */
VOID
TmLinuxProcThread(
    _In_ PEPROCESS Process,
    _In_ ULONG Tid,
    _In_ BOOLEAN Add)
{
    PTMFS_DENTRY ProcDirectory, ProcessDirectory, Task, Directory;
    CHAR Name[16];

    if (!NT_SUCCESS(TmLinuxProcOpenDirectory(&ProcDirectory)))
    {
        return;
    }
    TmLinuxProcPidName(Process, Name);
    ExAcquireFastMutex(&TmLinuxProcLock);
    ProcessDirectory = TmfsLookupDentry(ProcDirectory, Name, (ULONG)strlen(Name));
    if (ProcessDirectory != NULL)
    {
        if (Add)
        {
            TmLinuxProcSysNoteTask(Tid);
            TmLinuxProcAddTaskLocked(ProcessDirectory, Process, Tid);
        }
        else if ((Task = TmfsLookupDentry(ProcessDirectory, "task", 4)) != NULL)
        {
            _snprintf(Name, sizeof(Name), "%lu", Tid);
            Name[sizeof(Name) - 1] = '\0';
            Directory = TmfsLookupDentry(Task, Name, (ULONG)strlen(Name));
            if (Directory != NULL)
            {
                TmLinuxProcRemoveTree(Task, Directory, 2);
                TmfsDereferenceDentry(Directory);
            }
            TmfsDereferenceDentry(Task);
        }
        TmfsDereferenceDentry(ProcessDirectory);
    }
    ExReleaseFastMutex(&TmLinuxProcLock);
    TmfsDereferenceDentry(ProcDirectory);
}

/*
 * Create or replace /proc/<pid> for a process that has just been given a
 * program: started from NT, or by execve. Cmdline is the argument strings
 * one after the other, each with its NUL.
 */
VOID
TmLinuxProcSetProcess(
    _In_ PEPROCESS Process,
    _In_reads_bytes_opt_(CmdlineLength) PCCH Cmdline,
    _In_ ULONG CmdlineLength)
{
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    PTMFS_DENTRY ProcDirectory, Directory;
    TM_PROC_SNAPSHOT Snapshot;
    CHAR Name[16], Text[TM_PROC_TEXT_MAX];
    CHAR ExePath[sizeof(Data->ExePath)];
    ULONG Length;

    if (Data == NULL || !NT_SUCCESS(TmLinuxProcOpenDirectory(&ProcDirectory)))
    {
        return;
    }
    RtlCopyMemory(ExePath, Data->ExePath, sizeof(ExePath));
    ExePath[sizeof(ExePath) - 1] = '\0';
    TmLinuxProcPidName(Process, Name);
    if (Cmdline == NULL || CmdlineLength == 0)
    {
        Cmdline = ExePath;
        CmdlineLength = (ULONG)strlen(ExePath) + 1;
    }
    if (CmdlineLength > TM_PROC_CMDLINE_MAX)
    {
        CmdlineLength = TM_PROC_CMDLINE_MAX;
    }

    ExAcquireFastMutex(&TmLinuxProcLock);
    {
        PTMFS_DENTRY Mounts = TmfsLookupDentry(ProcDirectory, "mounts", 6);

        if (Mounts != NULL)
        {
            TmfsDereferenceDentry(Mounts);
        }
        else
        {
            TmLinuxProcAddFile(ProcDirectory, "mounts", TmLinuxProcMounts, sizeof(TmLinuxProcMounts) - 1,
                               TM_PROC_FILE_MOUNTS);
        }
        TmLinuxProcAddDynamicLink(ProcDirectory, "self");
        TmLinuxProcAddDynamicLink(ProcDirectory, "thread-self");
        TmLinuxProcSysAddLocked(ProcDirectory);
    }
    TmLinuxProcRemoveLocked(ProcDirectory, Name);
    if (NT_SUCCESS(TmfsCreateDirectory(ProcDirectory, Name, (ULONG)strlen(Name), 0555, &Directory)))
    {
        if (TmLinuxProcSnapshot(Process, &Snapshot))
        {
            Length = TmLinuxProcFormat(TM_PROC_FILE_STAT, &Snapshot, Text);
            TmLinuxProcAddFile(Directory, "stat", Text, Length, TM_PROC_FILE_STAT);
            Length = TmLinuxProcFormat(TM_PROC_FILE_STATUS, &Snapshot, Text);
            TmLinuxProcAddFile(Directory, "status", Text, Length, TM_PROC_FILE_STATUS);
            Length = (ULONG)_snprintf(Text, sizeof(Text), "%s\n", Snapshot.Comm);
            TmLinuxProcAddFile(Directory, "comm", Text, Length, TM_PROC_FILE_COMM);
        }
        TmLinuxProcAddMaps(Directory);
        {
            PTMFS_DENTRY FdDirectory;

            if (NT_SUCCESS(TmfsCreateDirectory(Directory, "fd", 2, 0500, &FdDirectory)))
            {
                TmfsDereferenceDentry(FdDirectory);
            }
        }
        TmLinuxProcAddFile(Directory, "cmdline", Cmdline, CmdlineLength, TM_PROC_FILE_CMDLINE);
        TmLinuxProcAddFile(Directory, "mounts", TmLinuxProcMounts, sizeof(TmLinuxProcMounts) - 1,
                           TM_PROC_FILE_MOUNTS);
        TmLinuxProcAddFile(Directory, "mountinfo", TmLinuxProcMountinfo, sizeof(TmLinuxProcMountinfo) - 1,
                           TM_PROC_FILE_MOUNTINFO);
        if (ExePath[0] == '/')
        {
            TmLinuxProcAddLink(Directory, "exe", ExePath);
        }
        /* The thread that runs the program (its id is the process id) */
        TmLinuxProcAddTaskLocked(Directory, Process, (ULONG)(ULONG_PTR)Process->UniqueProcessId);
        TmfsDereferenceDentry(Directory);
    }
    ExReleaseFastMutex(&TmLinuxProcLock);
    TmfsDereferenceDentry(ProcDirectory);
}

/* A forked child runs the same program with the same arguments. */
VOID
TmLinuxProcForkProcess(
    _In_ PEPROCESS Parent,
    _In_ PEPROCESS Child)
{
    PTMFS_DENTRY ProcDirectory, ParentDirectory, CmdlineDentry;
    PCHAR Cmdline = NULL;
    ULONG CmdlineLength = 0;
    CHAR Name[16];

    TmLinuxProcSysNoteTask((ULONG)(ULONG_PTR)Child->UniqueProcessId);
    if (!NT_SUCCESS(TmLinuxProcOpenDirectory(&ProcDirectory)))
    {
        return;
    }
    TmLinuxProcPidName(Parent, Name);

    ExAcquireFastMutex(&TmLinuxProcLock);
    ParentDirectory = TmfsLookupDentry(ProcDirectory, Name, (ULONG)strlen(Name));
    if (ParentDirectory != NULL)
    {
        CmdlineDentry = TmfsLookupDentry(ParentDirectory, "cmdline", 7);
        if (CmdlineDentry != NULL)
        {
            PTMFS_INODE Inode = CmdlineDentry->Inode;

            if (Inode->Data != NULL && Inode->Size != 0 && Inode->Size <= TM_PROC_CMDLINE_MAX)
            {
                Cmdline = ExAllocatePoolWithTag(PagedPool, Inode->Size, 'cPmT');
                if (Cmdline != NULL)
                {
                    CmdlineLength = Inode->Size;
                    RtlCopyMemory(Cmdline, Inode->Data, CmdlineLength);
                }
            }
            TmfsDereferenceDentry(CmdlineDentry);
        }
        TmfsDereferenceDentry(ParentDirectory);
    }
    ExReleaseFastMutex(&TmLinuxProcLock);
    TmfsDereferenceDentry(ProcDirectory);

    TmLinuxProcSetProcess(Child, Cmdline, CmdlineLength);
    if (Cmdline != NULL)
    {
        ExFreePoolWithTag(Cmdline, 'cPmT');
    }
}

/* The process has ended. */
VOID
TmLinuxProcRemoveProcess(
    _In_ PEPROCESS Process)
{
    PTMFS_DENTRY ProcDirectory;
    CHAR Name[16];

    if (!NT_SUCCESS(TmLinuxProcOpenDirectory(&ProcDirectory)))
    {
        return;
    }
    TmLinuxProcPidName(Process, Name);
    ExAcquireFastMutex(&TmLinuxProcLock);
    TmLinuxProcRemoveLocked(ProcDirectory, Name);
    ExReleaseFastMutex(&TmLinuxProcLock);
    TmfsDereferenceDentry(ProcDirectory);
}

VOID
NTAPI
TmLinuxProcRefreshFds(
    _In_ HANDLE ProcessId)
{
    PTMFS_DENTRY ProcDirectory, Directory, FdDirectory;
    CHAR Name[16], Target[128];
    ULONG Fd, Capacity;

    if (!NT_SUCCESS(TmLinuxProcOpenDirectory(&ProcDirectory)))
    {
        return;
    }
    _snprintf(Name, sizeof(Name), "%lu", HandleToUlong(ProcessId));
    Name[sizeof(Name) - 1] = '\0';
    ExAcquireFastMutex(&TmLinuxProcLock);
    Directory = TmfsLookupDentry(ProcDirectory, Name, (ULONG)strlen(Name));
    FdDirectory = (Directory != NULL) ? TmfsLookupDentry(Directory, "fd", 2) : NULL;
    if (FdDirectory != NULL)
    {
        for (;;)
        {
            PTMFS_DENTRY Child = NULL;

            ExAcquireFastMutex(&FdDirectory->Lock);
            if (!IsListEmpty(&FdDirectory->Children))
            {
                Child = CONTAINING_RECORD(FdDirectory->Children.Flink, TMFS_DENTRY, Sibling);
                TmfsReferenceDentry(Child);
            }
            ExReleaseFastMutex(&FdDirectory->Lock);
            if (Child == NULL)
            {
                break;
            }
            TmfsUnlinkFile(FdDirectory, Child);
            TmfsDereferenceDentry(Child);
        }
        Capacity = TmLinuxProcessFdCapacity(ProcessId);
        for (Fd = 0; Fd < Capacity; Fd++)
        {
            if (TmLinuxProcessFdTarget(ProcessId, Fd, Target, sizeof(Target)))
            {
                _snprintf(Name, sizeof(Name), "%lu", Fd);
                Name[sizeof(Name) - 1] = '\0';
                TmLinuxProcAddLink(FdDirectory, Name, Target);
            }
        }
        TmfsDereferenceDentry(FdDirectory);
    }
    if (Directory != NULL)
    {
        TmfsDereferenceDentry(Directory);
    }
    ExReleaseFastMutex(&TmLinuxProcLock);
    TmfsDereferenceDentry(ProcDirectory);
}
