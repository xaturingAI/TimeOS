/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_pidfd.c
 * PURPOSE:         Linux personality: process file descriptors (pidfd_open,
 *                  pidfd_send_signal, pidfd_getfd, waitid P_PIDFD)
 * PROGRAMMER:      TimeOS contributors
 *
 * A pidfd holds a reference on the process object, so it names that
 * process and no other even after its number is used again; it polls
 * readable once the process has ended. Written from the pidfd_open(2),
 * pidfd_send_signal(2), pidfd_getfd(2) and waitid(2) manual pages; checked
 * by tests/linux-abi/l30_pidfd.c on Linux 7.3 and TimeOS.
 *
 * Not here: PIDFD_THREAD (-EINVAL), a caller-supplied siginfo and the
 * PIDFD_SIGNAL_THREAD / PIDFD_SIGNAL_PROCESS_GROUP targets for
 * pidfd_send_signal (-EINVAL), clone(CLONE_PIDFD).
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EBADF        9
#define TM_ESRCH        3
#define TM_EINVAL       22
#define TM_EMFILE       24
#define TM_ENOMEM       12
#define TM_O_NONBLOCK   04000
#define TM_O_CLOEXEC    02000000
#define TM_POLLIN       0x1

/* The process of a pidfd, referenced; NULL if Fd is not one */
static
PEPROCESS
TmPidfdProcess(
    _In_ LONG Fd)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    if (File == NULL || File->SpecialType != TM_SPECIAL_PIDFD || File->SpecialContext == NULL)
    {
        return NULL;
    }
    ObReferenceObject(File->SpecialContext);
    return File->SpecialContext;
}

/* Reaped (gone for good): -ESRCH from here on. A zombie is still there. */
static
BOOLEAN
TmPidfdReaped(
    _In_ PEPROCESS Process)
{
    PTM_LINUX_PROCESS_DATA Data;
    BOOLEAN Reaped;

    TmLinuxSignalLockProcessData();
    Data = Process->AbiProcessData;
    Reaped = (Data == NULL || Data->Reaped);
    TmLinuxSignalUnlockProcessData();
    if (Reaped && Data == NULL && TmLinuxIsZombie(Process))
    {
        Reaped = FALSE;     /* its data is gone, but its parent has not waited */
    }
    return Reaped;
}

/* Has it ended (a zombie, or gone)? */
static
BOOLEAN
TmPidfdEnded(
    _In_ PEPROCESS Process)
{
    PTM_LINUX_PROCESS_DATA Data;
    BOOLEAN Ended;

    if (Process->Pcb.Header.SignalState != 0)
    {
        return TRUE;
    }
    TmLinuxSignalLockProcessData();
    Data = Process->AbiProcessData;
    Ended = (Data == NULL || Data->Exiting);
    TmLinuxSignalUnlockProcessData();
    return Ended;
}

LONG_PTR
TmLinuxSysPidfdOpen(
    _In_ LONG Pid,
    _In_ ULONG Flags)
{
    PEPROCESS Process;
    PTMFS_FILE File;
    ULONG Fd;

    if (Flags & ~(ULONG)TM_O_NONBLOCK)
    {
        return -TM_EINVAL;      /* PIDFD_THREAD is not supported */
    }
    if (Pid <= 0)
    {
        return -TM_EINVAL;
    }
    if (!NT_SUCCESS(PsLookupProcessByProcessId((HANDLE)(LONG_PTR)Pid, &Process)))
    {
        return -TM_ESRCH;
    }
    if (Process->AbiPersonality != PsGetCurrentProcess()->AbiPersonality || TmPidfdReaped(Process))
    {
        ObDereferenceObject(Process);
        return -TM_ESRCH;
    }
    File = TmLinuxCreateSpecialFile(TM_SPECIAL_PIDFD, Process, Flags, TMFS_FILE_REGULAR);
    if (File == NULL)
    {
        ObDereferenceObject(Process);
        return -TM_ENOMEM;
    }
    /* A pidfd is always close-on-exec */
    if (!NT_SUCCESS(TmfsAllocateFd(File, TM_O_CLOEXEC, &Fd)))
    {
        TmfsCloseFile(File);
        return -TM_EMFILE;
    }
    return (LONG_PTR)Fd;
}

ULONG
TmLinuxPidfdPoll(
    _In_ PTMFS_FILE File)
{
    return TmPidfdEnded(File->SpecialContext) ? TM_POLLIN : 0;
}

VOID
TmLinuxPidfdClosed(
    _In_ PVOID Process)
{
    ObDereferenceObject(Process);
}

LONG_PTR
TmLinuxSysPidfdSendSignal(
    _In_ LONG Fd,
    _In_ LONG Signal,
    _In_opt_ PVOID UserInfo,
    _In_ ULONG Flags)
{
    PEPROCESS Process;
    TM_LINUX_SIGINFO Info;
    LONG_PTR Result;

    /* PIDFD_SIGNAL_THREAD_GROUP (2) is the process, as no flag; the
     * thread (1) and process group (4) targets are not supported (-EINVAL,
     * as before Linux 6.9) */
    if ((Flags & ~2UL) != 0 || UserInfo != NULL || Signal < 0 || Signal > 64)
    {
        return -TM_EINVAL;
    }
    Process = TmPidfdProcess(Fd);
    if (Process == NULL)
    {
        return -TM_EBADF;
    }
    if (TmPidfdReaped(Process))
    {
        ObDereferenceObject(Process);
        return -TM_ESRCH;
    }
    if (Signal == 0)
    {
        ObDereferenceObject(Process);
        return 0;
    }
    Info.Code = 0;      /* SI_USER */
    Info.Pid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
    Info.Uid = TmLinuxCurrentUid();
    Info.Status = 0;
    Info.Value = 0;
    Result = TmLinuxSendSignalInfo(Process, NULL, (ULONG)Signal, &Info);
    ObDereferenceObject(Process);
    return Result;
}

LONG_PTR
TmLinuxSysPidfdGetfd(
    _In_ LONG Pidfd,
    _In_ LONG TargetFd,
    _In_ ULONG Flags)
{
    PEPROCESS Process;
    PTM_LINUX_PROCESS_DATA Data;
    PTMFS_FILE File = NULL;
    ULONG Fd;

    if (Flags != 0)
    {
        return -TM_EINVAL;
    }
    Process = TmPidfdProcess(Pidfd);
    if (Process == NULL)
    {
        return -TM_EBADF;
    }
    TmLinuxSignalLockProcessData();
    Data = Process->AbiProcessData;
    if (Data != NULL && TargetFd >= 0)
    {
        File = TmfsFdTableGetFile(Data->FdTable, (ULONG)TargetFd);
    }
    TmLinuxSignalUnlockProcessData();
    ObDereferenceObject(Process);
    if (File == NULL)
    {
        return (Data == NULL) ? -TM_ESRCH : -TM_EBADF;
    }
    /* The new descriptor is close-on-exec, as Linux makes it */
    if (!NT_SUCCESS(TmfsAllocateFd(File, TM_O_CLOEXEC, &Fd)))
    {
        TmfsCloseFile(File);
        return -TM_EMFILE;
    }
    return (LONG_PTR)Fd;
}

/* waitid(P_PIDFD, fd): the process id it names, or -EBADF */
LONG
TmLinuxPidfdPid(
    _In_ LONG Fd)
{
    PEPROCESS Process = TmPidfdProcess(Fd);
    LONG Pid;

    if (Process == NULL)
    {
        return -TM_EBADF;
    }
    Pid = (LONG)(ULONG_PTR)Process->UniqueProcessId;
    ObDereferenceObject(Process);
    return Pid;
}
