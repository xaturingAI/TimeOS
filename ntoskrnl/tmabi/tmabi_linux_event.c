/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_event.c
 * PURPOSE:         Linux personality event descriptors and local sockets:
 *                  epoll, timerfd, signalfd (AF_UNIX sockets are in
 *                  tmabi_linux_socket.c), plus
 *                  the small calls a static glibc program makes at startup
 *                  (futex wake, getrandom)
 * PROGRAMMER:      TimeOS contributors
 *
 * Written from the Linux man pages (epoll_ctl(2), epoll_wait(2),
 * timerfd_create(2), signalfd(2), unix(7), futex(2), getrandom(2)) and the
 * UAPI constants listed in docs/THIRD_PARTY.md. No Linux source was used.
 *
 * Waiting is done the same way as poll() in tmabi_linux_fs.c: check, sleep
 * 10 ms alertably, check again. That is correct but coarse; a wait-queue
 * based version belongs with the futex design.
 *
 * All objects here are protected by one lock, TmLinuxEventLock. User memory
 * is never touched while it is held.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

/* errno values (include/uapi/asm-generic/errno-base.h, errno.h) */
#define TM_EPERM            1
#define TM_ENOENT           2
#define TM_EINTR            4
#define TM_EBADF            9
#define TM_EAGAIN           11
#define TM_ENOMEM           12
#define TM_EFAULT           14
#define TM_EEXIST           17
#define TM_ELOOP            40
#define TM_EPOLL_MAX_NESTS  5
#define TM_ENOTDIR          20
#define TM_EINVAL           22
#define TM_EMFILE           24
#define TM_EPIPE            32
#define TM_ENOSYS           38
#define TM_ENOTSOCK         88
#define TM_ESOCKTNOSUPPORT  94
#define TM_EOPNOTSUPP       95
#define TM_EAFNOSUPPORT     97
#define TM_EADDRINUSE       98
#define TM_EISCONN          106
#define TM_ENOTCONN         107
#define TM_ETIMEDOUT        110
#define TM_ECONNREFUSED     111

/* open flags shared by the *_NONBLOCK / *_CLOEXEC creation flags */
#define TM_O_NONBLOCK       0x800
#define TM_O_CLOEXEC        0x80000

/* poll/epoll event bits (include/uapi/asm-generic/poll.h, linux/eventpoll.h) */
#define TM_POLLIN           0x0001
#define TM_POLLPRI          0x0002
#define TM_POLLOUT          0x0004
#define TM_POLLERR          0x0008
#define TM_POLLHUP          0x0010
#define TM_POLLRDHUP        0x2000
#define TM_EPOLL_EVENT_MASK 0x3FFF
#define TM_EPOLLEXCLUSIVE   (1U << 28)
#define TM_EPOLLWAKEUP      (1U << 29)
#define TM_EPOLLONESHOT     (1U << 30)
#define TM_EPOLLET          (1U << 31)

#define TM_EPOLL_CTL_ADD    1
#define TM_EPOLL_CTL_DEL    2
#define TM_EPOLL_CTL_MOD    3
#define TM_EPOLL_MAX_EVENTS 1024

/* timerfd (include/uapi/linux/timerfd.h) */
#define TM_TFD_TIMER_ABSTIME 1
#define TM_CLOCK_REALTIME   0
#define TM_CLOCK_MONOTONIC  1
#define TM_CLOCK_BOOTTIME   7

/* futex (include/uapi/linux/futex.h) */
#define TM_FUTEX_WAIT       0
#define TM_FUTEX_WAKE       1
#define TM_FUTEX_CMD_MASK   0x7F

/* Special file kinds, stored in TMFS_FILE.SpecialType */
#define TM_SPECIAL_EPOLL    1
#define TM_SPECIAL_TIMERFD  2
#define TM_SPECIAL_SIGNALFD 3
/* TM_SPECIAL_TTY (5) is in tmabi_linux_internal.h: tmabi_linux.c needs it */

#define TM_EVENT_TAG        'vEmT'
#define TM_SLEEP_SLICE      100000  /* 10 ms in 100 ns units */

/* struct epoll_event is packed on x86-64: 4 + 8 bytes */
#pragma pack(push, 1)
typedef struct _TM_EPOLL_EVENT
{
    ULONG Events;
    ULONG64 Data;
} TM_EPOLL_EVENT;
#pragma pack(pop)
C_ASSERT(sizeof(TM_EPOLL_EVENT) == 12);

typedef struct _TM_EPOLL_ITEM
{
    LIST_ENTRY Entry;
    LONG Fd;
    PTMFS_FILE File;        /* identity only, never dereferenced unless the fd still maps to it */
    ULONG Events;
    ULONG64 Data;
    ULONG LastReady;        /* for edge-triggered items */
    BOOLEAN Disabled;       /* one-shot item that has fired */
} TM_EPOLL_ITEM, *PTM_EPOLL_ITEM;

typedef struct _TM_EPOLL
{
    LIST_ENTRY Items;
} TM_EPOLL, *PTM_EPOLL;

typedef struct _TM_TIMERFD
{
    ULONG ClockId;
    ULONG64 NextExpiry;     /* interrupt time, 100 ns units; 0 = disarmed */
    ULONG64 Interval;       /* 100 ns units; 0 = one shot */
} TM_TIMERFD, *PTM_TIMERFD;

typedef struct _TM_EVENTFD
{
    ULONG64 Count;
    BOOLEAN Semaphore;
} TM_EVENTFD, *PTM_EVENTFD;

typedef struct _TM_SIGNALFD
{
    ULONG64 Mask;           /* bit (n - 1) set for signal n */
} TM_SIGNALFD, *PTM_SIGNALFD;

static FAST_MUTEX TmLinuxEventLock;

VOID
NTAPI
TmLinuxEventInitialize(VOID)
{
    ExInitializeFastMutex(&TmLinuxEventLock);
    TmLinuxSocketInitialize();
    TmLinuxMountInitialize();
}

/* Helpers ********************************************************************/

static
PTM_LINUX_PROCESS_DATA
TmLinuxCurrentData(VOID)
{
    return (PTM_LINUX_PROCESS_DATA)PsGetCurrentProcess()->AbiProcessData;
}

/* Sleep one slice. Returns FALSE if the sleep was interrupted (signal). */
BOOLEAN
TmLinuxEventSleep(VOID)
{
    LARGE_INTEGER Delay;

    Delay.QuadPart = -(LONG64)TM_SLEEP_SLICE;
    return KeDelayExecutionThread(UserMode, TRUE, &Delay) == STATUS_SUCCESS;
}

LONG_PTR
TmLinuxCopyFromUser(
    _Out_writes_bytes_(Length) PVOID Kernel,
    _In_ PVOID User,
    _In_ SIZE_T Length,
    _In_ ULONG Alignment)
{
    __try
    {
        ProbeForRead(User, Length, Alignment);
        RtlCopyMemory(Kernel, User, Length);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }
    return 0;
}

LONG_PTR
TmLinuxCopyToUser(
    _In_ PVOID User,
    _In_reads_bytes_(Length) PVOID Kernel,
    _In_ SIZE_T Length,
    _In_ ULONG Alignment)
{
    __try
    {
        ProbeForWrite(User, Length, Alignment);
        RtlCopyMemory(User, Kernel, Length);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }
    return 0;
}

static VOID TmLinuxSpecialClose(_In_ PTMFS_FILE File);

/*
 * Create an open file that is not backed by a path. Takes ownership of
 * Context on success.
 */
PTMFS_FILE
TmLinuxCreateSpecialFile(
    _In_ ULONG Type,
    _In_ PVOID Context,
    _In_ ULONG Flags,
    _In_ TMFS_FILE_TYPE InodeType)
{
    PTMFS_INODE Inode;
    PTMFS_FILE File;

    Inode = TmfsCreateInode(TmfsGlobalSuperblock, InodeType, 0600);
    if (Inode == NULL)
    {
        return NULL;
    }

    File = ExAllocatePoolWithTag(NonPagedPool, sizeof(TMFS_FILE), 'FfmT');
    if (File == NULL)
    {
        TmfsDereferenceInode(Inode);
        return NULL;
    }

    RtlZeroMemory(File, sizeof(TMFS_FILE));
    File->Inode = Inode;    /* the creation reference becomes the file's */
    File->Flags = 2 /* O_RDWR */ | (Flags & TM_O_NONBLOCK);
    File->RefCount = 1;
    File->SpecialType = Type;
    File->SpecialContext = Context;
    File->SpecialClose = TmLinuxSpecialClose;
    return File;
}

/* An open file on a terminal (tmabi_linux_tty.c). Takes over the caller's
 * reference on the terminal on success. */
PTMFS_FILE
TmLinuxCreateTtyFile(
    _In_ PVOID Terminal,
    _In_opt_ PTMFS_INODE NodeInode,
    _In_ ULONG Flags)
{
    PTMFS_FILE File = TmLinuxCreateSpecialFile(TM_SPECIAL_TTY, Terminal, Flags, TMFS_FILE_CHARDEV);

    if (File == NULL)
    {
        return NULL;
    }
    TmLinuxTtySlaveOpened(Terminal);
    if (NodeInode != NULL)
    {
        /* fstat() of the descriptor and stat("/dev/pts/N") give the same
         * inode, which is how ttyname() finds the name */
        TmfsDereferenceInode(File->Inode);
        File->Inode = TmfsReferenceInode(NodeInode);
    }
    else
    {
        File->Inode->DevType = TMFS_DEV_PTS;
        File->Inode->Mode = 0620;
    }
    return File;
}

/* Give a new special file a descriptor. Closes the file on failure. */
LONG_PTR
TmLinuxInstallSpecialFile(
    _In_ PTMFS_FILE File,
    _In_ ULONG Flags)
{
    ULONG Fd;

    if (!NT_SUCCESS(TmfsAllocateFd(File, Flags & TM_O_CLOEXEC, &Fd)))
    {
        TmfsCloseFile(File);
        return -TM_EMFILE;
    }
    return (LONG_PTR)Fd;
}

static
PTMFS_FILE
TmLinuxSpecialFromFd(
    _In_ LONG Fd,
    _In_ ULONG Type)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    if (File == NULL || File->SpecialType != Type)
    {
        return NULL;
    }
    return File;
}

/* Clocks *********************************************************************/

ULONG64
TmLinuxUnixTime100ns(VOID)
{
    LARGE_INTEGER Now;

    KeQuerySystemTime(&Now);
    return (ULONG64)Now.QuadPart - 116444736000000000ULL;
}

#define TM_CPUCLOCK_PERTHREAD   4
#define TM_CPUCLOCK_CLOCK_MASK  3
#define TM_CPUCLOCK_VIRT        1

static
BOOLEAN
TmLinuxCpuClock(
    _In_ LONG ClockId,
    _Out_ PULONG64 Now)
{
    LONG Id = ~(ClockId >> 3);
    ULONG Type = (ULONG)ClockId & TM_CPUCLOCK_CLOCK_MASK;
    PEPROCESS Self = PsGetCurrentProcess();
    ULONG64 Ticks;

    if (Type == 3)
    {
        return FALSE;
    }
    if (ClockId & TM_CPUCLOCK_PERTHREAD)
    {
        PETHREAD Thread = NULL;

        if (Id == 0)
        {
            Thread = PsGetCurrentThread();
            ObReferenceObject(Thread);
        }
        else if (!NT_SUCCESS(PsLookupThreadByThreadId(UlongToHandle((ULONG)Id), &Thread)))
        {
            return FALSE;
        }
        if (PsGetThreadProcess(Thread)->AbiPersonality != Self->AbiPersonality)
        {
            ObDereferenceObject(Thread);
            return FALSE;
        }
        Ticks = (ULONG64)Thread->Tcb.UserTime + ((Type == TM_CPUCLOCK_VIRT) ? 0 : Thread->Tcb.KernelTime);
        ObDereferenceObject(Thread);
    }
    else
    {
        PEPROCESS Process = NULL;

        if (Id == 0)
        {
            Process = Self;
            ObReferenceObject(Process);
        }
        else if (!NT_SUCCESS(PsLookupProcessByProcessId(UlongToHandle((ULONG)Id), &Process)))
        {
            return FALSE;
        }
        if (Process->AbiPersonality != Self->AbiPersonality)
        {
            ObDereferenceObject(Process);
            return FALSE;
        }
        {
            ULONG User, Kernel = KeQueryRuntimeProcess(&Process->Pcb, &User);

            Ticks = (ULONG64)User + ((Type == TM_CPUCLOCK_VIRT) ? 0 : Kernel);
        }
        ObDereferenceObject(Process);
    }
    *Now = Ticks * KeMaximumIncrement;
    return TRUE;
}

static
BOOLEAN
TmLinuxClockNow(
    _In_ LONG ClockId,
    _Out_opt_ PULONG64 Now,
    _Out_opt_ PULONG64 Resolution)
{
    LARGE_INTEGER System;
    ULONG64 Value = 0, Res = 1;

    switch (ClockId)
    {
        case 0:     /* CLOCK_REALTIME */
        case 8:     /* CLOCK_REALTIME_ALARM */
        case 11:    /* CLOCK_TAI */
            if (Now != NULL)
            {
                KeQuerySystemTimePrecise(&System);
                Value = (ULONG64)System.QuadPart - 116444736000000000ULL;
            }
            break;
        case 5:     /* CLOCK_REALTIME_COARSE */
            Value = (Now != NULL) ? TmLinuxUnixTime100ns() : 0;
            Res = KeMaximumIncrement;
            break;
        case 1:     /* CLOCK_MONOTONIC */
        case 4:     /* CLOCK_MONOTONIC_RAW */
            Value = (Now != NULL) ? KiQueryInterruptTimePrecise(NULL, TRUE) : 0;
            break;
        case 6:     /* CLOCK_MONOTONIC_COARSE */
            Value = (Now != NULL) ? KeQueryInterruptTime() - SharedUserData->InterruptTimeBias : 0;
            Res = KeMaximumIncrement;
            break;
        case 7:     /* CLOCK_BOOTTIME */
        case 9:     /* CLOCK_BOOTTIME_ALARM */
            Value = (Now != NULL) ? KiQueryInterruptTimePrecise(NULL, FALSE) : 0;
            break;
        case 2:     /* CLOCK_PROCESS_CPUTIME_ID */
        case 3:     /* CLOCK_THREAD_CPUTIME_ID */
            if (!TmLinuxCpuClock((LONG)((~0U << 3) | ((ClockId == 2) ? 2U : 6U)), &Value))
            {
                return FALSE;
            }
            Res = KeMaximumIncrement;
            break;
        default:
            if (ClockId >= 0 || !TmLinuxCpuClock(ClockId, &Value))
            {
                return FALSE;
            }
            Res = KeMaximumIncrement;
            break;
    }
    if (Now != NULL)
    {
        *Now = Value;
    }
    if (Resolution != NULL)
    {
        *Resolution = Res;
    }
    return TRUE;
}

LONG_PTR
TmLinuxSysClockGettime(
    _In_ LONG ClockId,
    _In_ PVOID UserTimespec)
{
    LONG64 Ts[2];
    ULONG64 Now;

    if (!TmLinuxClockNow(ClockId, &Now, NULL))
    {
        return -TM_EINVAL;
    }
    Ts[0] = (LONG64)(Now / 10000000ULL);
    Ts[1] = (LONG64)(Now % 10000000ULL) * 100;
    return TmLinuxCopyToUser(UserTimespec, Ts, sizeof(Ts), 8);
}

LONG_PTR
TmLinuxSysClockGetres(
    _In_ LONG ClockId,
    _In_opt_ PVOID UserTimespec)
{
    LONG64 Ts[2];
    ULONG64 Res;

    if (!TmLinuxClockNow(ClockId, NULL, &Res))
    {
        return -TM_EINVAL;
    }
    if (UserTimespec == NULL)
    {
        return 0;
    }
    Ts[0] = (LONG64)(Res / 10000000ULL);
    Ts[1] = (LONG64)(Res % 10000000ULL) * 100;
    return TmLinuxCopyToUser(UserTimespec, Ts, sizeof(Ts), 8);
}

LONG_PTR
TmLinuxSysGettimeofday(
    _In_opt_ PVOID UserTimeval,
    _In_opt_ PVOID UserTimezone)
{
    LARGE_INTEGER System;
    ULONG64 Now;
    LONG64 Tv[2];
    LONG Tz[2] = { 0, 0 };

    if (UserTimeval != NULL)
    {
        KeQuerySystemTimePrecise(&System);
        Now = (ULONG64)System.QuadPart - 116444736000000000ULL;
        Tv[0] = (LONG64)(Now / 10000000ULL);
        Tv[1] = (LONG64)(Now % 10000000ULL) / 10;
        if (TmLinuxCopyToUser(UserTimeval, Tv, sizeof(Tv), 8) != 0)
        {
            return -TM_EFAULT;
        }
    }
    if (UserTimezone != NULL && TmLinuxCopyToUser(UserTimezone, Tz, sizeof(Tz), 4) != 0)
    {
        return -TM_EFAULT;
    }
    return 0;
}

LONG_PTR
TmLinuxSysTime(
    _In_opt_ PVOID UserTime)
{
    LONG64 Seconds = (LONG64)(TmLinuxUnixTime100ns() / 10000000ULL);

    if (UserTime != NULL && TmLinuxCopyToUser(UserTime, &Seconds, sizeof(Seconds), 8) != 0)
    {
        return -TM_EFAULT;
    }
    return (LONG_PTR)Seconds;
}

/* Convert a struct timespec to 100 ns units, rounding up. */
static
BOOLEAN
TmLinuxTimespecTo100ns(
    _In_reads_(2) const LONG64 *Ts,
    _Out_ PULONG64 Value)
{
    if (Ts[0] < 0 || Ts[1] < 0 || Ts[1] >= 1000000000LL || Ts[0] > 0x7FFFFFFFFLL)
    {
        return FALSE;
    }
    *Value = (ULONG64)Ts[0] * 10000000ULL + ((ULONG64)Ts[1] + 99) / 100;
    return TRUE;
}

static
VOID
TmLinux100nsToTimespec(
    _In_ ULONG64 Value,
    _Out_writes_(2) LONG64 *Ts)
{
    Ts[0] = (LONG64)(Value / 10000000ULL);
    Ts[1] = (LONG64)(Value % 10000000ULL) * 100;
}

/* timerfd ********************************************************************/

/* Lock held. Number of expirations not yet read. */
static
ULONG64
TmLinuxTimerfdExpirations(
    _In_ PTM_TIMERFD Timer,
    _In_ ULONG64 Now)
{
    if (Timer->NextExpiry == 0 || Now < Timer->NextExpiry)
    {
        return 0;
    }
    if (Timer->Interval == 0)
    {
        return 1;
    }
    return 1 + (Now - Timer->NextExpiry) / Timer->Interval;
}

LONG_PTR
TmLinuxSysTimerfdCreate(
    _In_ LONG ClockId,
    _In_ ULONG Flags)
{
    PTM_TIMERFD Timer;
    PTMFS_FILE File;

    if (Flags & ~(TM_O_NONBLOCK | TM_O_CLOEXEC))
    {
        return -TM_EINVAL;
    }
    if (ClockId != TM_CLOCK_REALTIME && ClockId != TM_CLOCK_MONOTONIC &&
        ClockId != TM_CLOCK_BOOTTIME)
    {
        DPRINT1("TMABI LINUX: timerfd_create(clock %ld) not supported: -EINVAL\n", ClockId);
        return -TM_EINVAL;
    }

    Timer = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Timer), TM_EVENT_TAG);
    if (Timer == NULL)
    {
        return -TM_ENOMEM;
    }
    RtlZeroMemory(Timer, sizeof(*Timer));
    Timer->ClockId = (ULONG)ClockId;

    File = TmLinuxCreateSpecialFile(TM_SPECIAL_TIMERFD, Timer, Flags, TMFS_FILE_REGULAR);
    if (File == NULL)
    {
        ExFreePoolWithTag(Timer, TM_EVENT_TAG);
        return -TM_ENOMEM;
    }
    return TmLinuxInstallSpecialFile(File, Flags);
}

/* Lock held. Fill a struct itimerspec with the timer's current setting. */
static
VOID
TmLinuxTimerfdQuery(
    _In_ PTM_TIMERFD Timer,
    _In_ ULONG64 Now,
    _Out_writes_(4) LONG64 *Its)
{
    ULONG64 Remaining = 0;

    if (Timer->NextExpiry != 0)
    {
        if (Now < Timer->NextExpiry)
        {
            Remaining = Timer->NextExpiry - Now;
        }
        else if (Timer->Interval != 0)
        {
            Remaining = Timer->Interval - ((Now - Timer->NextExpiry) % Timer->Interval);
        }
    }
    TmLinux100nsToTimespec(Timer->Interval, &Its[0]);
    TmLinux100nsToTimespec(Remaining, &Its[2]);
}

LONG_PTR
TmLinuxSysTimerfdSettime(
    _In_ LONG Fd,
    _In_ ULONG Flags,
    _In_ PVOID UserNew,
    _In_opt_ PVOID UserOld)
{
    PTMFS_FILE File = TmLinuxSpecialFromFd(Fd, TM_SPECIAL_TIMERFD);
    PTM_TIMERFD Timer;
    LONG64 New[4], Old[4];
    ULONG64 Interval, Value, Now, Expiry;
    LONG_PTR Result;

    if (File == NULL)
    {
        return (Fd >= 0 && TmfsGetFileFromFd((ULONG)Fd) != NULL) ? -TM_EINVAL : -TM_EBADF;
    }
    if (Flags & ~TM_TFD_TIMER_ABSTIME)
    {
        DPRINT1("TMABI LINUX: timerfd_settime flags 0x%lx not supported: -EINVAL\n", Flags);
        return -TM_EINVAL;
    }
    Result = TmLinuxCopyFromUser(New, UserNew, sizeof(New), 8);
    if (Result != 0)
    {
        return Result;
    }
    if (!TmLinuxTimespecTo100ns(&New[0], &Interval) || !TmLinuxTimespecTo100ns(&New[2], &Value))
    {
        return -TM_EINVAL;
    }

    Timer = File->SpecialContext;
    Now = KeQueryInterruptTime();

    if (Value == 0)
    {
        Expiry = 0;
    }
    else if (!(Flags & TM_TFD_TIMER_ABSTIME))
    {
        Expiry = Now + Value;
    }
    else if (Timer->ClockId == TM_CLOCK_REALTIME)
    {
        ULONG64 Wall = TmLinuxUnixTime100ns();

        Expiry = (Value > Wall) ? Now + (Value - Wall) : Now;
    }
    else
    {
        /* Monotonic absolute times are interrupt times already */
        Expiry = Value;
    }
    if (Value != 0 && Expiry == 0)
    {
        Expiry = 1;
    }

    ExAcquireFastMutex(&TmLinuxEventLock);
    TmLinuxTimerfdQuery(Timer, Now, Old);
    Timer->NextExpiry = Expiry;
    Timer->Interval = Interval;
    ExReleaseFastMutex(&TmLinuxEventLock);

    if (UserOld != NULL)
    {
        return TmLinuxCopyToUser(UserOld, Old, sizeof(Old), 8);
    }
    return 0;
}

LONG_PTR
TmLinuxSysTimerfdGettime(
    _In_ LONG Fd,
    _In_ PVOID UserCurrent)
{
    PTMFS_FILE File = TmLinuxSpecialFromFd(Fd, TM_SPECIAL_TIMERFD);
    LONG64 Its[4];

    if (File == NULL)
    {
        return (Fd >= 0 && TmfsGetFileFromFd((ULONG)Fd) != NULL) ? -TM_EINVAL : -TM_EBADF;
    }
    ExAcquireFastMutex(&TmLinuxEventLock);
    TmLinuxTimerfdQuery(File->SpecialContext, KeQueryInterruptTime(), Its);
    ExReleaseFastMutex(&TmLinuxEventLock);
    return TmLinuxCopyToUser(UserCurrent, Its, sizeof(Its), 8);
}

static
LONG_PTR
TmLinuxTimerfdRead(
    _In_ PTMFS_FILE File,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTM_TIMERFD Timer = File->SpecialContext;
    ULONG64 Count;

    if (Length < sizeof(ULONG64))
    {
        return -TM_EINVAL;
    }

    for (;;)
    {
        ULONG64 Now = KeQueryInterruptTime();

        ExAcquireFastMutex(&TmLinuxEventLock);
        Count = TmLinuxTimerfdExpirations(Timer, Now);
        if (Count != 0)
        {
            if (Timer->Interval != 0)
            {
                Timer->NextExpiry += Count * Timer->Interval;
            }
            else
            {
                Timer->NextExpiry = 0;
            }
        }
        ExReleaseFastMutex(&TmLinuxEventLock);

        if (Count != 0)
        {
            break;
        }
        if (File->Flags & TM_O_NONBLOCK)
        {
            return -TM_EAGAIN;
        }
        if (!TmLinuxEventSleep())
        {
            return -TM_EINTR;
        }
    }

    if (TmLinuxCopyToUser(UserBuffer, &Count, sizeof(Count), 1) != 0)
    {
        return -TM_EFAULT;
    }
    return sizeof(Count);
}

/* signalfd *******************************************************************/

LONG_PTR
TmLinuxSysSignalfd4(
    _In_ LONG Fd,
    _In_ PVOID UserMask,
    _In_ SIZE_T MaskSize,
    _In_ ULONG Flags)
{
    PTM_SIGNALFD Signalfd;
    PTMFS_FILE File;
    ULONG64 Mask;
    LONG_PTR Result;

    if (Flags & ~(TM_O_NONBLOCK | TM_O_CLOEXEC))
    {
        return -TM_EINVAL;
    }
    if (MaskSize != sizeof(ULONG64))
    {
        return -TM_EINVAL;
    }
    Result = TmLinuxCopyFromUser(&Mask, UserMask, sizeof(Mask), 1);
    if (Result != 0)
    {
        return Result;
    }
    /* SIGKILL (9) and SIGSTOP (19) cannot be received this way */
    Mask &= ~((1ULL << 8) | (1ULL << 18));

    if (Fd != -1)
    {
        /* Change the mask of an existing signalfd */
        File = TmLinuxSpecialFromFd(Fd, TM_SPECIAL_SIGNALFD);
        if (File == NULL)
        {
            return (Fd >= 0 && TmfsGetFileFromFd((ULONG)Fd) != NULL) ? -TM_EINVAL : -TM_EBADF;
        }
        ExAcquireFastMutex(&TmLinuxEventLock);
        ((PTM_SIGNALFD)File->SpecialContext)->Mask = Mask;
        ExReleaseFastMutex(&TmLinuxEventLock);
        return Fd;
    }

    Signalfd = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Signalfd), TM_EVENT_TAG);
    if (Signalfd == NULL)
    {
        return -TM_ENOMEM;
    }
    Signalfd->Mask = Mask;

    File = TmLinuxCreateSpecialFile(TM_SPECIAL_SIGNALFD, Signalfd, Flags, TMFS_FILE_REGULAR);
    if (File == NULL)
    {
        ExFreePoolWithTag(Signalfd, TM_EVENT_TAG);
        return -TM_ENOMEM;
    }
    return TmLinuxInstallSpecialFile(File, Flags);
}

/*
 * read() on a signalfd: take pending signals that are in the mask, lowest
 * number first, one struct signalfd_siginfo (128 bytes) each. Only ssi_signo
 * is filled in; the kernel does not record sender or code for pending
 * signals yet, so the other fields are zero.
 */
static
LONG_PTR
TmLinuxSignalfdRead(
    _In_ PTMFS_FILE File,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTM_SIGNALFD Signalfd = File->SpecialContext;
    PTM_LINUX_PROCESS_DATA LinuxData = TmLinuxCurrentData();
    UCHAR Info[128];
    SIZE_T Done = 0;

    if (Length < sizeof(Info))
    {
        return -TM_EINVAL;
    }
    if (LinuxData == NULL)
    {
        return -TM_EINVAL;
    }

    for (;;)
    {
        while (Length - Done >= sizeof(Info))
        {
            ULONG64 Ready;
            ULONG Signal = 0;
            TM_LINUX_SIGINFO Sent;

            ExAcquireFastMutex(&TmLinuxEventLock);
            Ready = (LinuxData->PendingSignals | TmLinuxThreadPending()) & Signalfd->Mask;
            if (Ready != 0)
            {
                while (!(Ready & (1ULL << Signal)))
                {
                    Signal++;
                }
                Signal++;
                if (!TmLinuxTakePendingSignal(LinuxData, PsGetCurrentThread()->AbiThreadData, Signal,
                                              &Sent))
                {
                    Signal = 0;     /* another thread took it; look again */
                    ExReleaseFastMutex(&TmLinuxEventLock);
                    continue;
                }
            }
            ExReleaseFastMutex(&TmLinuxEventLock);

            if (Signal == 0)
            {
                break;
            }
            /* struct signalfd_siginfo: ssi_signo 0, ssi_errno 4, ssi_code 8,
             * ssi_pid 12, ssi_uid 16, ..., ssi_status 40 */
            RtlZeroMemory(Info, sizeof(Info));
            *(PULONG)Info = Signal;
            *(PLONG)((PUCHAR)Info + 8) = Sent.Code;
            *(PULONG)((PUCHAR)Info + 12) = Sent.Pid;
            *(PULONG)((PUCHAR)Info + 16) = Sent.Uid;
            if (Signal == 17)
            {
                *(PLONG)((PUCHAR)Info + 40) = Sent.Status;
            }
            if (Sent.Code == -2)
            {
                *(PULONG)((PUCHAR)Info + 12) = 0;
                *(PULONG)((PUCHAR)Info + 16) = 0;
                *(PULONG)((PUCHAR)Info + 24) = Sent.Pid;
                *(PULONG)((PUCHAR)Info + 32) = Sent.Uid;
                *(PLONG)((PUCHAR)Info + 44) = (LONG)Sent.Value;
                *(PULONG64)((PUCHAR)Info + 48) = Sent.Value;
            }
            else if (Sent.Code < 0)
            {
                *(PLONG)((PUCHAR)Info + 44) = (LONG)Sent.Value;
                *(PULONG64)((PUCHAR)Info + 48) = Sent.Value;
            }
            if (TmLinuxCopyToUser((PUCHAR)UserBuffer + Done, Info, sizeof(Info), 1) != 0)
            {
                return -TM_EFAULT;
            }
            Done += sizeof(Info);
        }

        if (Done != 0)
        {
            return (LONG_PTR)Done;
        }
        if (File->Flags & TM_O_NONBLOCK)
        {
            return -TM_EAGAIN;
        }
        if (!TmLinuxEventSleep())
        {
            return -TM_EINTR;
        }
    }
}

LONG_PTR
TmLinuxSysEventfd2(
    _In_ ULONG InitialValue,
    _In_ ULONG Flags)
{
    PTM_EVENTFD Eventfd;
    PTMFS_FILE File;

    if (Flags & ~(1 | TM_O_NONBLOCK | TM_O_CLOEXEC))
    {
        return -TM_EINVAL;
    }
    Eventfd = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Eventfd), TM_EVENT_TAG);
    if (Eventfd == NULL)
    {
        return -TM_ENOMEM;
    }
    Eventfd->Count = InitialValue;
    Eventfd->Semaphore = (Flags & 1) != 0;
    File = TmLinuxCreateSpecialFile(TM_SPECIAL_EVENTFD, Eventfd, Flags, TMFS_FILE_REGULAR);
    if (File == NULL)
    {
        ExFreePoolWithTag(Eventfd, TM_EVENT_TAG);
        return -TM_ENOMEM;
    }
    return TmLinuxInstallSpecialFile(File, Flags);
}

static
LONG_PTR
TmLinuxEventfdTransfer(
    _In_ PTMFS_FILE File,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ BOOLEAN Write)
{
    PTM_EVENTFD Eventfd = File->SpecialContext;
    ULONG64 Value = 0;
    BOOLEAN Done;

    if (Length < sizeof(ULONG64))
    {
        return -TM_EINVAL;
    }
    if (Write)
    {
        if (TmLinuxCopyFromUser(&Value, UserBuffer, sizeof(Value), 1) != 0)
        {
            return -TM_EFAULT;
        }
        if (Value == MAXULONG64)
        {
            return -TM_EINVAL;
        }
    }
    for (;;)
    {
        ExAcquireFastMutex(&TmLinuxEventLock);
        if (Write)
        {
            Done = (Value <= MAXULONG64 - 1 - Eventfd->Count);
            if (Done)
            {
                Eventfd->Count += Value;
            }
        }
        else
        {
            Done = (Eventfd->Count != 0);
            if (Done)
            {
                Value = Eventfd->Semaphore ? 1 : Eventfd->Count;
                Eventfd->Count -= Value;
            }
        }
        ExReleaseFastMutex(&TmLinuxEventLock);

        if (Done)
        {
            break;
        }
        if (File->Flags & TM_O_NONBLOCK)
        {
            return -TM_EAGAIN;
        }
        if (!TmLinuxEventSleep() && TmLinuxSignalPendingForCurrent())
        {
            return -TM_ERESTARTSYS;
        }
    }
    if (!Write && TmLinuxCopyToUser(UserBuffer, &Value, sizeof(Value), 1) != 0)
    {
        ExAcquireFastMutex(&TmLinuxEventLock);
        Eventfd->Count += Value;
        ExReleaseFastMutex(&TmLinuxEventLock);
        return -TM_EFAULT;
    }
    return sizeof(ULONG64);
}

/* Common dispatch ************************************************************/

static ULONG TmLinuxFilePollEventsDepth(_In_ PTMFS_FILE File, _In_ ULONG Depth);

/*
 * An epoll descriptor inside another poll set (or epoll) is readable while
 * one of its items has an event to report: level-triggered items while they
 * are ready, edge-triggered ones while they hold an edge epoll_wait has not
 * reported yet. Nesting stops at TM_EPOLL_MAX_NESTS, as epoll_ctl allows.
 */
static
ULONG
TmLinuxEpollPollEvents(
    _In_ PTM_EPOLL Epoll,
    _In_ ULONG Depth)
{
    PLIST_ENTRY Entry;

    if (Depth > TM_EPOLL_MAX_NESTS)
    {
        return 0;
    }
    for (Entry = Epoll->Items.Flink; Entry != &Epoll->Items; Entry = Entry->Flink)
    {
        PTM_EPOLL_ITEM Item = CONTAINING_RECORD(Entry, TM_EPOLL_ITEM, Entry);
        ULONG Ready;

        if (Item->Disabled || TmfsGetFileFromFd((ULONG)Item->Fd) != Item->File)
        {
            continue;
        }
        Ready = TmLinuxFilePollEventsDepth(Item->File, Depth + 1) &
                ((Item->Events & TM_EPOLL_EVENT_MASK) | TM_POLLERR | TM_POLLHUP);
        if (Item->Events & TM_EPOLLET)
        {
            Ready &= ~Item->LastReady;
        }
        if (Ready != 0)
        {
            return TM_POLLIN;
        }
    }
    return 0;
}

/*
 * Would watching the epoll file Target from Epoll make a loop, or nest
 * deeper than TM_EPOLL_MAX_NESTS? (epoll_ctl(2): ELOOP)
 */
static
BOOLEAN
TmLinuxEpollLoops(
    _In_ PTMFS_FILE EpollFile,
    _In_ PTMFS_FILE Target,
    _In_ ULONG Depth)
{
    PLIST_ENTRY Entry;
    PTM_EPOLL Inner = Target->SpecialContext;

    if (Target == EpollFile || Depth >= TM_EPOLL_MAX_NESTS)
    {
        return TRUE;
    }
    for (Entry = Inner->Items.Flink; Entry != &Inner->Items; Entry = Entry->Flink)
    {
        PTM_EPOLL_ITEM Item = CONTAINING_RECORD(Entry, TM_EPOLL_ITEM, Entry);

        if (TmfsGetFileFromFd((ULONG)Item->Fd) == Item->File && Item->File->SpecialType == TM_SPECIAL_EPOLL &&
            TmLinuxEpollLoops(EpollFile, Item->File, Depth + 1))
        {
            return TRUE;
        }
    }
    return FALSE;
}

/*
 * Readiness of any open file, as poll() bits. Used by poll, ppoll and epoll.
 */
ULONG
TmLinuxFilePollEvents(
    _In_ PTMFS_FILE File)
{
    return TmLinuxFilePollEventsDepth(File, 1);
}

static
ULONG
TmLinuxFilePollEventsDepth(
    _In_ PTMFS_FILE File,
    _In_ ULONG Depth)
{
    ULONG Events = 0;

    if (File->IsPipeReadEnd || File->IsPipeWriteEnd)
    {
        return TmfsPipePollEvents(File);
    }

    switch (File->SpecialType)
    {
        case 0:
            /* Regular files, directories and devices never block here */
            return TM_POLLIN | TM_POLLOUT;

        case TM_SPECIAL_TIMERFD:
            ExAcquireFastMutex(&TmLinuxEventLock);
            if (TmLinuxTimerfdExpirations(File->SpecialContext, KeQueryInterruptTime()) != 0)
            {
                Events = TM_POLLIN;
            }
            ExReleaseFastMutex(&TmLinuxEventLock);
            return Events;

        case TM_SPECIAL_SIGNALFD:
        {
            PTM_LINUX_PROCESS_DATA LinuxData = TmLinuxCurrentData();

            ExAcquireFastMutex(&TmLinuxEventLock);
            if (LinuxData != NULL &&
                ((LinuxData->PendingSignals | TmLinuxThreadPending()) &
                 ((PTM_SIGNALFD)File->SpecialContext)->Mask))
            {
                Events = TM_POLLIN;
            }
            ExReleaseFastMutex(&TmLinuxEventLock);
            return Events;
        }

        case TM_SPECIAL_UNIX:
            return TmLinuxUnixPollEvents(File);

        case TM_SPECIAL_INET:
            return TmLinuxInetPollEvents(File);

        case TM_SPECIAL_NETLINK:
            return TmLinuxNetlinkPollEvents(File);

        case TM_SPECIAL_EVENTFD:
            ExAcquireFastMutex(&TmLinuxEventLock);
            if (((PTM_EVENTFD)File->SpecialContext)->Count != 0)
            {
                Events |= TM_POLLIN;
            }
            if (((PTM_EVENTFD)File->SpecialContext)->Count < MAXULONG64 - 1)
            {
                Events |= TM_POLLOUT;
            }
            ExReleaseFastMutex(&TmLinuxEventLock);
            return Events;

        case TM_SPECIAL_TTY:
            return TmLinuxTtyPollEvents(File->SpecialContext);

        case TM_SPECIAL_PTMX:
            return TmLinuxPtmxPollEvents(File);

        case TM_SPECIAL_PIDFD:
            return TmLinuxPidfdPoll(File);

        case TM_SPECIAL_INOTIFY:
            return TmLinuxInotifyPoll(File);

#ifdef ENABLE_TM_LINUX_INPUT
        case TM_SPECIAL_EVDEV:
            return TmLinuxEvdevPoll(File);
#endif
#ifdef ENABLE_TM_LINUX_DRM
        case TM_SPECIAL_DRM:
            return TmLinuxDrmPoll(File);

        case TM_SPECIAL_DMABUF:
            return TM_POLLIN | TM_POLLOUT;
#endif

#ifdef ENABLE_TM_LINUX_PE_EXEC
        case TM_SPECIAL_NTFILE:
            return TmLinuxNtFilePoll(File);
#endif

        case TM_SPECIAL_EPOLL:
            return TmLinuxEpollPollEvents(File->SpecialContext, Depth);

        default:
            return 0;
    }
}

/* read() on a special file. Called by TmLinuxReadFile. */
LONG_PTR
TmLinuxSpecialRead(
    _In_ PTMFS_FILE File,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    switch (File->SpecialType)
    {
        case TM_SPECIAL_TIMERFD:
            return TmLinuxTimerfdRead(File, UserBuffer, Length);
        case TM_SPECIAL_SIGNALFD:
            return TmLinuxSignalfdRead(File, UserBuffer, Length);
        case TM_SPECIAL_UNIX:
            return TmLinuxUnixReadWrite(File, UserBuffer, Length, FALSE);
        case TM_SPECIAL_INET:
            return TmLinuxInetReadWrite(File, UserBuffer, Length, FALSE);
        case TM_SPECIAL_NETLINK:
            return TmLinuxNetlinkReadWrite(File, UserBuffer, Length, FALSE);
        case TM_SPECIAL_EVENTFD:
            return TmLinuxEventfdTransfer(File, UserBuffer, Length, FALSE);
        case TM_SPECIAL_TTY:
            return TmLinuxTtyRead(File, UserBuffer, Length);
        case TM_SPECIAL_PTMX:
            return TmLinuxPtmxRead(File, UserBuffer, Length);
        case TM_SPECIAL_INOTIFY:
            return TmLinuxInotifyRead(File, UserBuffer, Length);
#ifdef ENABLE_TM_LINUX_INPUT
        case TM_SPECIAL_EVDEV:
            return TmLinuxEvdevRead(File, UserBuffer, Length);
#endif
#ifdef ENABLE_TM_LINUX_DRM
        case TM_SPECIAL_DRM:
            return TmLinuxDrmRead(File, UserBuffer, Length);
#endif
#ifdef ENABLE_TM_LINUX_PE_EXEC
        case TM_SPECIAL_NTFILE:
            return TmLinuxNtFileRead(File, UserBuffer, Length);
#endif
        default:
            return -TM_EINVAL;
    }
}

/* write() on a special file. Called by TmLinuxWriteFile. */
LONG_PTR
TmLinuxSpecialWrite(
    _In_ PTMFS_FILE File,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    if (File->SpecialType == TM_SPECIAL_UNIX)
    {
        return TmLinuxUnixReadWrite(File, UserBuffer, Length, TRUE);
    }
    if (File->SpecialType == TM_SPECIAL_EVENTFD)
    {
        return TmLinuxEventfdTransfer(File, UserBuffer, Length, TRUE);
    }
    if (File->SpecialType == TM_SPECIAL_INET)
    {
        return TmLinuxInetReadWrite(File, UserBuffer, Length, TRUE);
    }
    if (File->SpecialType == TM_SPECIAL_NETLINK)
    {
        return TmLinuxNetlinkReadWrite(File, UserBuffer, Length, TRUE);
    }
    if (File->SpecialType == TM_SPECIAL_TTY)
    {
        return TmLinuxTtyWrite(File, UserBuffer, Length);
    }
    if (File->SpecialType == TM_SPECIAL_PTMX)
    {
        return TmLinuxPtmxWrite(File, UserBuffer, Length);
    }
#ifdef ENABLE_TM_LINUX_INPUT
    if (File->SpecialType == TM_SPECIAL_EVDEV)
    {
        return TmLinuxEvdevWrite(File, UserBuffer, Length);
    }
#endif
#ifdef ENABLE_TM_LINUX_PE_EXEC
    if (File->SpecialType == TM_SPECIAL_NTFILE)
    {
        return TmLinuxNtFileWrite(File, UserBuffer, Length);
    }
#endif
    return -TM_EINVAL;
}

/* Last reference to a special file is gone. Called by TmfsCloseFile. */
static
VOID
TmLinuxSpecialClose(
    _In_ PTMFS_FILE File)
{
    PVOID Context = File->SpecialContext;

    File->SpecialContext = NULL;
    if (Context == NULL)
    {
        return;
    }

    switch (File->SpecialType)
    {
        case TM_SPECIAL_EPOLL:
        {
            PTM_EPOLL Epoll = Context;

            while (!IsListEmpty(&Epoll->Items))
            {
                PLIST_ENTRY Entry = RemoveHeadList(&Epoll->Items);

                ExFreePoolWithTag(CONTAINING_RECORD(Entry, TM_EPOLL_ITEM, Entry), TM_EVENT_TAG);
            }
            ExFreePoolWithTag(Epoll, TM_EVENT_TAG);
            break;
        }

        case TM_SPECIAL_UNIX:
            TmLinuxUnixFileClosed(Context);
            break;

        case TM_SPECIAL_INET:
            TmLinuxInetFileClosed(Context);
            break;

        case TM_SPECIAL_NETLINK:
            TmLinuxNetlinkFileClosed(Context);
            break;

        case TM_SPECIAL_TTY:
            TmLinuxTtyFileClosed(Context);
            break;

        case TM_SPECIAL_PTMX:
            TmLinuxPtmxClosed(Context);
            break;

        case TM_SPECIAL_PIDFD:
            TmLinuxPidfdClosed(Context);
            break;

        case TM_SPECIAL_INOTIFY:
            TmLinuxInotifyClose(Context);
            break;

#ifdef ENABLE_TM_LINUX_INPUT
        case TM_SPECIAL_EVDEV:
            TmLinuxEvdevClosed(Context);
            break;
#endif
#ifdef ENABLE_TM_LINUX_DRM
        case TM_SPECIAL_DRM:
            TmLinuxDrmClosed(Context);
            break;

        case TM_SPECIAL_DMABUF:
            TmLinuxDmaBufClosed(Context);
            break;
#endif
#ifdef ENABLE_TM_LINUX_PE_EXEC
        case TM_SPECIAL_NTFILE:
            TmLinuxNtFileClosed(Context);
            break;
#endif

        default:
            ExFreePoolWithTag(Context, TM_EVENT_TAG);
            break;
    }
}

/* epoll **********************************************************************/

LONG_PTR
TmLinuxSysEpollCreate1(
    _In_ ULONG Flags)
{
    PTM_EPOLL Epoll;
    PTMFS_FILE File;

    if (Flags & ~TM_O_CLOEXEC)
    {
        return -TM_EINVAL;
    }
    Epoll = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Epoll), TM_EVENT_TAG);
    if (Epoll == NULL)
    {
        return -TM_ENOMEM;
    }
    InitializeListHead(&Epoll->Items);

    File = TmLinuxCreateSpecialFile(TM_SPECIAL_EPOLL, Epoll, 0, TMFS_FILE_REGULAR);
    if (File == NULL)
    {
        ExFreePoolWithTag(Epoll, TM_EVENT_TAG);
        return -TM_ENOMEM;
    }
    return TmLinuxInstallSpecialFile(File, Flags);
}

/* Lock held. */
static
PTM_EPOLL_ITEM
TmLinuxEpollFind(
    _In_ PTM_EPOLL Epoll,
    _In_ LONG Fd)
{
    PLIST_ENTRY Entry;

    for (Entry = Epoll->Items.Flink; Entry != &Epoll->Items; Entry = Entry->Flink)
    {
        PTM_EPOLL_ITEM Item = CONTAINING_RECORD(Entry, TM_EPOLL_ITEM, Entry);

        if (Item->Fd == Fd)
        {
            return Item;
        }
    }
    return NULL;
}

LONG_PTR
TmLinuxSysEpollCtl(
    _In_ LONG EpollFd,
    _In_ LONG Operation,
    _In_ LONG Fd,
    _In_opt_ PVOID UserEvent)
{
    PTMFS_FILE EpollFile = (EpollFd >= 0) ? TmfsGetFileFromFd((ULONG)EpollFd) : NULL;
    PTMFS_FILE Target = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    PTM_EPOLL Epoll;
    PTM_EPOLL_ITEM Item, NewItem = NULL;
    TM_EPOLL_EVENT Event = { 0, 0 };
    LONG_PTR Result;

    if (EpollFile == NULL || Target == NULL)
    {
        return -TM_EBADF;
    }
    if (EpollFile->SpecialType != TM_SPECIAL_EPOLL || Target == EpollFile)
    {
        return -TM_EINVAL;
    }
    if (Operation != TM_EPOLL_CTL_ADD && Operation != TM_EPOLL_CTL_MOD &&
        Operation != TM_EPOLL_CTL_DEL)
    {
        return -TM_EINVAL;
    }

    if (Operation != TM_EPOLL_CTL_DEL)
    {
        Result = TmLinuxCopyFromUser(&Event, UserEvent, sizeof(Event), 1);
        if (Result != 0)
        {
            return Result;
        }
        if (Event.Events & (TM_EPOLLEXCLUSIVE | TM_EPOLLWAKEUP))
        {
            /* Meaningful only with several waiters or suspend; neither exists */
            Event.Events &= ~(TM_EPOLLEXCLUSIVE | TM_EPOLLWAKEUP);
        }

        /* Regular files and directories cannot be watched (epoll_ctl(2): EPERM) */
        if (Target->SpecialType == 0 && !Target->IsPipeReadEnd && !Target->IsPipeWriteEnd &&
            (Target->Inode == NULL || Target->Inode->FileType != TMFS_FILE_CHARDEV))
        {
            return -TM_EPERM;
        }
        if (Target->SpecialType == TM_SPECIAL_EPOLL && Operation == TM_EPOLL_CTL_ADD &&
            TmLinuxEpollLoops(EpollFile, Target, 1))
        {
            return -TM_ELOOP;
        }
    }

    Epoll = EpollFile->SpecialContext;
    if (Operation == TM_EPOLL_CTL_ADD)
    {
        NewItem = ExAllocatePoolWithTag(NonPagedPool, sizeof(*NewItem), TM_EVENT_TAG);
        if (NewItem == NULL)
        {
            return -TM_ENOMEM;
        }
        RtlZeroMemory(NewItem, sizeof(*NewItem));
    }

    ExAcquireFastMutex(&TmLinuxEventLock);
    Item = TmLinuxEpollFind(Epoll, Fd);
    if (Item != NULL && Item->File != Target)
    {
        /* The descriptor was closed and reused: the old entry is gone */
        RemoveEntryList(&Item->Entry);
        ExFreePoolWithTag(Item, TM_EVENT_TAG);
        Item = NULL;
    }

    Result = 0;
    switch (Operation)
    {
        case TM_EPOLL_CTL_ADD:
            if (Item != NULL)
            {
                Result = -TM_EEXIST;
                break;
            }
            NewItem->Fd = Fd;
            NewItem->File = Target;
            NewItem->Events = Event.Events;
            NewItem->Data = Event.Data;
            InsertTailList(&Epoll->Items, &NewItem->Entry);
            NewItem = NULL;
            break;

        case TM_EPOLL_CTL_MOD:
            if (Item == NULL)
            {
                Result = -TM_ENOENT;
                break;
            }
            Item->Events = Event.Events;
            Item->Data = Event.Data;
            Item->LastReady = 0;
            Item->Disabled = FALSE;
            break;

        case TM_EPOLL_CTL_DEL:
            if (Item == NULL)
            {
                Result = -TM_ENOENT;
                break;
            }
            RemoveEntryList(&Item->Entry);
            ExFreePoolWithTag(Item, TM_EVENT_TAG);
            break;
    }
    ExReleaseFastMutex(&TmLinuxEventLock);

    if (NewItem != NULL)
    {
        ExFreePoolWithTag(NewItem, TM_EVENT_TAG);
    }
    return Result;
}

/*
 * epoll_wait() and epoll_pwait(). The signal mask argument of epoll_pwait is
 * accepted only when it is NULL.
 *
 * Edge-triggered items report a bit when it goes from not ready to ready
 * between two scans. Data that arrives while the bit is still set does not
 * produce a second event, which Linux would give. Callers that read until
 * EAGAIN, as the man page tells them to, are not affected.
 */
LONG_PTR
TmLinuxSysEpollWait(
    _In_ LONG EpollFd,
    _In_ PVOID UserEvents,
    _In_ LONG MaxEvents,
    _In_ LONG TimeoutMs)
{
    PTMFS_FILE EpollFile = (EpollFd >= 0) ? TmfsGetFileFromFd((ULONG)EpollFd) : NULL;
    PTM_EPOLL Epoll;
    TM_EPOLL_EVENT *Out;
    ULONG64 Start = KeQueryInterruptTime();
    LONG Count = 0;
    LONG_PTR Result;

    if (EpollFile == NULL)
    {
        return -TM_EBADF;
    }
    if (EpollFile->SpecialType != TM_SPECIAL_EPOLL || MaxEvents <= 0)
    {
        return -TM_EINVAL;
    }
    if (MaxEvents > TM_EPOLL_MAX_EVENTS)
    {
        MaxEvents = TM_EPOLL_MAX_EVENTS;
    }
    Epoll = EpollFile->SpecialContext;

    Out = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)MaxEvents * sizeof(*Out), TM_EVENT_TAG);
    if (Out == NULL)
    {
        return -TM_ENOMEM;
    }

    for (;;)
    {
        PLIST_ENTRY Entry, Next;

        /*
         * The readiness checks take the event lock themselves, so the item
         * list is walked without it. That is safe while a process has one
         * thread; revisit when clone() exists.
         */
        for (Entry = Epoll->Items.Flink; Entry != &Epoll->Items && Count < MaxEvents; Entry = Next)
        {
            PTM_EPOLL_ITEM Item = CONTAINING_RECORD(Entry, TM_EPOLL_ITEM, Entry);
            ULONG Ready, Report;

            Next = Entry->Flink;

            /* A closed descriptor leaves the set, as on Linux */
            if (TmfsGetFileFromFd((ULONG)Item->Fd) != Item->File)
            {
                ExAcquireFastMutex(&TmLinuxEventLock);
                RemoveEntryList(&Item->Entry);
                ExReleaseFastMutex(&TmLinuxEventLock);
                ExFreePoolWithTag(Item, TM_EVENT_TAG);
                continue;
            }
            if (Item->Disabled)
            {
                continue;
            }

            Ready = TmLinuxFilePollEvents(Item->File) &
                    ((Item->Events & TM_EPOLL_EVENT_MASK) | TM_POLLERR | TM_POLLHUP);
            Report = Ready;
            if (Item->Events & TM_EPOLLET)
            {
                Report = Ready & ~Item->LastReady;
            }
            Item->LastReady = Ready;

            if (Report != 0)
            {
                Out[Count].Events = Report;
                Out[Count].Data = Item->Data;
                Count++;
                if (Item->Events & TM_EPOLLONESHOT)
                {
                    Item->Disabled = TRUE;
                }
            }
        }

        if (Count != 0 || TimeoutMs == 0)
        {
            break;
        }
        if (TimeoutMs > 0 &&
            (KeQueryInterruptTime() - Start) / 10000ULL >= (ULONG64)TimeoutMs)
        {
            break;
        }
        if (!TmLinuxEventSleep())
        {
            ExFreePoolWithTag(Out, TM_EVENT_TAG);
            return -TM_EINTR;
        }
    }

    Result = Count;
    if (Count != 0 &&
        TmLinuxCopyToUser(UserEvents, Out, (SIZE_T)Count * sizeof(*Out), 1) != 0)
    {
        Result = -TM_EFAULT;
    }
    ExFreePoolWithTag(Out, TM_EVENT_TAG);
    return Result;
}

/* getrandom ******************************************************************/

LONG_PTR
TmLinuxSysGetrandom(
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ ULONG Flags)
{
    UCHAR Chunk[256];
    SIZE_T Done = 0;

    if ((Flags & ~0x7U) || ((Flags & 0x4) && (Flags & 0x2)))
    {
        return -TM_EINVAL;
    }
    if (Length > 0x7FFFF000)
    {
        Length = 0x7FFFF000;
    }
    while (Done < Length)
    {
        SIZE_T Part = min(Length - Done, sizeof(Chunk));

        if (Done != 0 && (Done % PAGE_SIZE) == 0 && TmLinuxSignalPendingForCurrent())
        {
            break;
        }

        TmRandomBytes(Chunk, Part);
        if (TmLinuxCopyToUser((PUCHAR)UserBuffer + Done, Chunk, Part, 1) != 0)
        {
            RtlSecureZeroMemory(Chunk, sizeof(Chunk));
            return (Done != 0) ? (LONG_PTR)Done : -TM_EFAULT;
        }
        Done += Part;
    }
    RtlSecureZeroMemory(Chunk, sizeof(Chunk));
    return (LONG_PTR)Done;
}

/* Interval timers and POSIX timers *********************************************/

#define TM_ITIMER_TAG       'tImT'
#define TM_SIGALRM          14
#define TM_SIGVTALRM        26
#define TM_SIGPROF          27
#define TM_ITIMER_REAL      0
#define TM_ITIMER_VIRTUAL   1
#define TM_ITIMER_PROF      2
#define TM_TIMER_POSIX      3
#define TM_CPU_POLL         100000ULL
#define TM_SIGEV_SIGNAL     0
#define TM_SIGEV_NONE       1
#define TM_SIGEV_THREAD_ID  4
#define TM_TIMER_ABSTIME    1
#define TM_MAX_POSIX_TIMERS 1024

typedef struct _TM_ITIMER
{
    KTIMER Timer;
    KDPC Dpc;
    WORK_QUEUE_ITEM Work;
    PEPROCESS Process;
    KSPIN_LOCK Lock;
    ULONG Kind;
    LONG Clock;
    ULONG64 Due;
    ULONG64 Interval;
    LONG WorkQueued;
    LONG Fires;
    LONG LastOverrun;
    LONG Accum;
    LONG SignalQueued;
    PVOID CpuObject;
    BOOLEAN CpuThread;
    BOOLEAN CpuUserOnly;
    LONG Id;
    LONG Signal;
    LONG Notify;
    ULONG Tid;
    ULONG64 Value;
    LIST_ENTRY Link;
} TM_ITIMER, *PTM_ITIMER;

typedef struct _TM_POSIX_TIMERS
{
    FAST_MUTEX Lock;
    LIST_ENTRY Timers;
    LONG Count;
} TM_POSIX_TIMERS, *PTM_POSIX_TIMERS;

static
ULONG64
TmLinuxCpuTime(
    _In_ PEPROCESS Process,
    _In_ ULONG Kind)
{
    ULONG User, Kernel = KeQueryRuntimeProcess(&Process->Pcb, &User);

    return ((ULONG64)User + ((Kind == TM_ITIMER_PROF) ? Kernel : 0)) * KeMaximumIncrement;
}

static
BOOLEAN
TmLinuxItimerOnCpu(
    _In_ PTM_ITIMER Itimer)
{
    return (BOOLEAN)(Itimer->Kind == TM_ITIMER_VIRTUAL || Itimer->Kind == TM_ITIMER_PROF ||
                     Itimer->CpuObject != NULL);
}

static
ULONG64
TmLinuxItimerNow(
    _In_ PTM_ITIMER Itimer)
{
    if (Itimer->CpuObject != NULL)
    {
        ULONG64 User, Kernel;

        if (Itimer->CpuThread)
        {
            PETHREAD Thread = Itimer->CpuObject;

            User = Thread->Tcb.UserTime;
            Kernel = Thread->Tcb.KernelTime;
        }
        else
        {
            ULONG UserTicks, KernelTicks;

            KernelTicks = KeQueryRuntimeProcess(&((PEPROCESS)Itimer->CpuObject)->Pcb, &UserTicks);
            User = UserTicks;
            Kernel = KernelTicks;
        }
        return (User + (Itimer->CpuUserOnly ? 0 : Kernel)) * KeMaximumIncrement;
    }
    if (Itimer->Kind == TM_ITIMER_VIRTUAL || Itimer->Kind == TM_ITIMER_PROF)
    {
        return TmLinuxCpuTime(Itimer->Process, Itimer->Kind);
    }
    return KiQueryInterruptTimePrecise(NULL, FALSE);
}

/* Expirations up to Now; moves Due past Now (0 when the timer is done).
 * Called with the timer's lock held. */
static
LONG
TmLinuxItimerAdvance(
    _Inout_ PTM_ITIMER Itimer,
    _In_ ULONG64 Now)
{
    ULONG64 Count;

    if (Itimer->Due == 0 || Now < Itimer->Due)
    {
        return 0;
    }
    if (Itimer->Interval == 0)
    {
        Itimer->Due = 0;
        return 1;
    }
    Count = (Now - Itimer->Due) / Itimer->Interval + 1;
    Itimer->Due += Count * Itimer->Interval;
    return (LONG)min(Count, 0x7FFFFFFFULL);
}

static
VOID
TmLinuxItimerAddFires(
    _Inout_ PTM_ITIMER Itimer,
    _In_ LONG Count)
{
    LONG Old, New;

    do
    {
        Old = Itimer->Fires;
        New = (Old > 0x7FFFFFFF - Count) ? 0x7FFFFFFF : Old + Count;
    } while (InterlockedCompareExchange(&Itimer->Fires, New, Old) != Old);
}

static
VOID
TmLinuxItimerArm(
    _Inout_ PTM_ITIMER Itimer,
    _In_ ULONG64 Delay)
{
    LARGE_INTEGER DueTime;
    LONG Period = 0;

    if (TmLinuxItimerOnCpu(Itimer))
    {
        DueTime.QuadPart = -(LONG64)TM_CPU_POLL;
        Period = (LONG)(TM_CPU_POLL / 10000);
    }
    else
    {
        DueTime.QuadPart = -(LONG64)max(Delay, 1);
    }
    KeSetTimerEx(&Itimer->Timer, DueTime, Period, &Itimer->Dpc);
}

static
VOID
NTAPI
TmLinuxItimerWork(
    _In_ PVOID Context)
{
    PTM_ITIMER Itimer = Context;
    TM_LINUX_SIGINFO Info = { 0x80, 0, 0, 0, 0 };
    LONG Signal = TM_SIGALRM, Fires;
    PETHREAD Thread = NULL;
    BOOLEAN Send = TRUE;

    if (Itimer->Kind == TM_TIMER_POSIX && Itimer->CpuObject != NULL)
    {
        ULONG64 Cpu = TmLinuxItimerNow(Itimer);
        KIRQL OldIrql;
        LONG Count;

        KeAcquireSpinLock(&Itimer->Lock, &OldIrql);
        Count = TmLinuxItimerAdvance(Itimer, Cpu);
        if (Count != 0 && Itimer->Due == 0)
        {
            KeCancelTimer(&Itimer->Timer);
        }
        KeReleaseSpinLock(&Itimer->Lock, OldIrql);
        if (Count != 0)
        {
            TmLinuxItimerAddFires(Itimer, Count);
        }
    }
    Fires = InterlockedExchange(&Itimer->Fires, 0);

    if (Itimer->Kind == TM_ITIMER_VIRTUAL || Itimer->Kind == TM_ITIMER_PROF)
    {
        ULONG64 Cpu = TmLinuxCpuTime(Itimer->Process, Itimer->Kind);
        KIRQL OldIrql;

        Signal = (Itimer->Kind == TM_ITIMER_VIRTUAL) ? TM_SIGVTALRM : TM_SIGPROF;
        KeAcquireSpinLock(&Itimer->Lock, &OldIrql);
        Send = (BOOLEAN)(Itimer->Due != 0 && Cpu >= Itimer->Due);
        if (Send)
        {
            Itimer->Due = (Itimer->Interval != 0) ? max(Itimer->Due + Itimer->Interval, Cpu + 1) : 0;
        }
        KeReleaseSpinLock(&Itimer->Lock, OldIrql);
        if (Send && Itimer->Due == 0)
        {
            KeCancelTimer(&Itimer->Timer);
        }
    }
    else if (Itimer->Kind == TM_TIMER_POSIX)
    {
        Signal = Itimer->Signal;
        Send = (BOOLEAN)(Itimer->Notify != TM_SIGEV_NONE && Fires > 0);
        Info.Code = TM_SI_TIMER;
        Info.Pid = (ULONG)Itimer->Id;
        Info.Value = Itimer->Value;
        if (Send && Itimer->Notify == TM_SIGEV_THREAD_ID &&
            !NT_SUCCESS(PsLookupThreadByThreadId(UlongToHandle(Itimer->Tid), &Thread)))
        {
            Send = FALSE;
        }
        if (Send && InterlockedExchange(&Itimer->SignalQueued, 1) != 0 &&
            TmLinuxSignalQueued(Itimer->Process, Thread, (ULONG)Signal))
        {
            /* The last signal is still pending: count an overrun, as Linux
             * does, until it is delivered */
            LONG Old, New;

            do
            {
                Old = Itimer->Accum;
                New = (Old > 0x7FFFFFFF - Fires) ? 0x7FFFFFFF : Old + Fires;
            } while (InterlockedCompareExchange(&Itimer->Accum, New, Old) != Old);
            Send = FALSE;
        }
        else if (Send)
        {
            InterlockedExchange(&Itimer->Accum, Fires - 1);
            Info.Uid = (ULONG)(Fires - 1);
        }
    }
    if (Send)
    {
        TmLinuxSendSignalInfo(Itimer->Process, Thread, (ULONG)Signal, &Info);
    }
    if (Thread != NULL)
    {
        ObDereferenceObject(Thread);
    }
    InterlockedExchange(&Itimer->WorkQueued, 0);
}

static
VOID
NTAPI
TmLinuxItimerDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Argument1,
    _In_opt_ PVOID Argument2)
{
    PTM_ITIMER Itimer = Context;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Argument1);
    UNREFERENCED_PARAMETER(Argument2);
    if (!TmLinuxItimerOnCpu(Itimer))
    {
        ULONG64 Now = TmLinuxItimerNow(Itimer);
        LONG Count;

        KeAcquireSpinLockAtDpcLevel(&Itimer->Lock);
        Count = TmLinuxItimerAdvance(Itimer, Now);
        if (Itimer->Due != 0)
        {
            LARGE_INTEGER DueTime;

            DueTime.QuadPart = -(LONG64)max(Itimer->Due - Now, 1);
            KeSetTimer(&Itimer->Timer, DueTime, &Itimer->Dpc);
        }
        KeReleaseSpinLockFromDpcLevel(&Itimer->Lock);
        if (Count == 0)
        {
            return;
        }
        TmLinuxItimerAddFires(Itimer, Count);
    }
    if (InterlockedCompareExchange(&Itimer->WorkQueued, 1, 0) == 0)
    {
        ExQueueWorkItem(&Itimer->Work, DelayedWorkQueue);
    }
}

static
PTM_ITIMER
TmLinuxItimerCreate(
    _In_ ULONG Kind)
{
    PTM_ITIMER Itimer = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_ITIMER), TM_ITIMER_TAG);

    if (Itimer != NULL)
    {
        RtlZeroMemory(Itimer, sizeof(*Itimer));
        KeInitializeTimerEx(&Itimer->Timer, NotificationTimer);
        KeInitializeDpc(&Itimer->Dpc, TmLinuxItimerDpc, Itimer);
        ExInitializeWorkItem(&Itimer->Work, TmLinuxItimerWork, Itimer);
        KeInitializeSpinLock(&Itimer->Lock);
        Itimer->Process = PsGetCurrentProcess();
        Itimer->Kind = Kind;
    }
    return Itimer;
}

static
VOID
TmLinuxItimerFree(
    _In_opt_ PTM_ITIMER Itimer)
{
    KIRQL OldIrql;

    if (Itimer == NULL)
    {
        return;
    }
    KeAcquireSpinLock(&Itimer->Lock, &OldIrql);
    Itimer->Due = 0;
    KeCancelTimer(&Itimer->Timer);
    KeReleaseSpinLock(&Itimer->Lock, OldIrql);
    KeFlushQueuedDpcs();
    while (Itimer->WorkQueued != 0)
    {
        LARGE_INTEGER Pause;

        Pause.QuadPart = -10000;
        KeDelayExecutionThread(KernelMode, FALSE, &Pause);
    }
    if (Itimer->CpuObject != NULL)
    {
        ObDereferenceObject(Itimer->CpuObject);
    }
    ExFreePoolWithTag(Itimer, TM_ITIMER_TAG);
}

VOID
TmLinuxItimerRelease(
    _Inout_ PTM_LINUX_PROCESS_DATA Data)
{
    PTM_ITIMER Real = Data->RealTimer, Virt = Data->VirtTimer, Prof = Data->ProfTimer;

    Data->RealTimer = Data->VirtTimer = Data->ProfTimer = NULL;
    TmLinuxItimerFree(Real);
    TmLinuxItimerFree(Virt);
    TmLinuxItimerFree(Prof);
}

static
VOID
TmLinuxItimerRead(
    _In_opt_ PTM_ITIMER Itimer,
    _Out_ PULONG64 Remaining,
    _Out_ PULONG64 Interval)
{
    KIRQL OldIrql;
    ULONG64 Now;

    *Remaining = 0;
    *Interval = 0;
    if (Itimer == NULL)
    {
        return;
    }
    Now = TmLinuxItimerNow(Itimer);
    KeAcquireSpinLock(&Itimer->Lock, &OldIrql);
    if (Itimer->Due != 0)
    {
        *Remaining = (Itimer->Due > Now) ? Itimer->Due - Now : 1;
    }
    *Interval = Itimer->Interval;
    KeReleaseSpinLock(&Itimer->Lock, OldIrql);
}

static
VOID
TmLinuxItimerProgram(
    _Inout_ PTM_ITIMER Itimer,
    _In_ ULONG64 Value,
    _In_ ULONG64 Interval)
{
    KIRQL OldIrql;
    ULONG64 Now;

    Now = TmLinuxItimerNow(Itimer);
    KeAcquireSpinLock(&Itimer->Lock, &OldIrql);
    KeCancelTimer(&Itimer->Timer);
    Itimer->Interval = (Value != 0) ? Interval : 0;
    Itimer->Due = (Value != 0) ? Now + Value : 0;
    InterlockedExchange(&Itimer->Fires, 0);
    InterlockedExchange(&Itimer->Accum, 0);
    if (Value != 0)
    {
        TmLinuxItimerArm(Itimer, Value);
    }
    KeReleaseSpinLock(&Itimer->Lock, OldIrql);
}

static
PVOID *
TmLinuxItimerSlot(
    _In_ PTM_LINUX_PROCESS_DATA Data,
    _In_ LONG Which)
{
    return (Which == TM_ITIMER_REAL) ? &Data->RealTimer :
           (Which == TM_ITIMER_VIRTUAL) ? &Data->VirtTimer : &Data->ProfTimer;
}

static
LONG_PTR
TmLinuxItimerSet(
    _In_ LONG Which,
    _In_ ULONG64 Value,
    _In_ ULONG64 Interval,
    _Out_ PULONG64 OldRemaining,
    _Out_ PULONG64 OldInterval)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PVOID *Slot;
    PTM_ITIMER Itimer;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    Slot = TmLinuxItimerSlot(Data, Which);
    Itimer = *Slot;
    TmLinuxItimerRead(Itimer, OldRemaining, OldInterval);
    if (Itimer == NULL)
    {
        if (Value == 0)
        {
            return 0;
        }
        Itimer = TmLinuxItimerCreate((ULONG)Which);
        if (Itimer == NULL)
        {
            return -TM_ENOMEM;
        }
        *Slot = Itimer;
    }
    TmLinuxItimerProgram(Itimer, Value, Interval);
    return 0;
}

static
BOOLEAN
TmLinuxTimevalTo100ns(
    _In_reads_(2) const LONG64 *Tv,
    _Out_ PULONG64 Value)
{
    if (Tv[0] < 0 || Tv[1] < 0 || Tv[1] >= 1000000 || Tv[0] > 0x7FFFFFFFFLL)
    {
        return FALSE;
    }
    *Value = (ULONG64)Tv[0] * 10000000ULL + (ULONG64)Tv[1] * 10;
    return TRUE;
}

static
VOID
TmLinux100nsToTimeval(
    _In_ ULONG64 Value,
    _Out_writes_(2) LONG64 *Tv)
{
    Value = (Value + 9) / 10;
    Tv[0] = (LONG64)(Value / 1000000ULL);
    Tv[1] = (LONG64)(Value % 1000000ULL);
}

LONG_PTR
TmLinuxSysSetitimer(
    _In_ LONG Which,
    _In_opt_ PVOID UserNew,
    _Out_opt_ PVOID UserOld)
{
    LONG64 New[4] = { 0, 0, 0, 0 }, Old[4];
    ULONG64 Value = 0, Interval = 0, OldRemaining, OldInterval;
    LONG_PTR Result;

    if (Which < TM_ITIMER_REAL || Which > TM_ITIMER_PROF)
    {
        return -TM_EINVAL;
    }
    if (UserNew != NULL && TmLinuxCopyFromUser(New, UserNew, sizeof(New), 8) != 0)
    {
        return -TM_EFAULT;
    }
    if (!TmLinuxTimevalTo100ns(New, &Interval) || !TmLinuxTimevalTo100ns(New + 2, &Value))
    {
        return -TM_EINVAL;
    }
    Result = TmLinuxItimerSet(Which, Value, Interval, &OldRemaining, &OldInterval);
    if (Result == 0 && UserOld != NULL)
    {
        TmLinux100nsToTimeval(OldInterval, Old);
        TmLinux100nsToTimeval(OldRemaining, Old + 2);
        Result = TmLinuxCopyToUser(UserOld, Old, sizeof(Old), 8);
    }
    return Result;
}

LONG_PTR
TmLinuxSysGetitimer(
    _In_ LONG Which,
    _Out_ PVOID UserCurrent)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    LONG64 Current[4];
    ULONG64 Remaining, Interval;

    if (Which < TM_ITIMER_REAL || Which > TM_ITIMER_PROF)
    {
        return -TM_EINVAL;
    }
    TmLinuxItimerRead((Data != NULL) ? *TmLinuxItimerSlot(Data, Which) : NULL, &Remaining, &Interval);
    TmLinux100nsToTimeval(Interval, Current);
    TmLinux100nsToTimeval(Remaining, Current + 2);
    return TmLinuxCopyToUser(UserCurrent, Current, sizeof(Current), 8);
}

LONG_PTR
TmLinuxSysAlarm(
    _In_ ULONG Seconds)
{
    ULONG64 OldRemaining, OldInterval, Left;
    LONG_PTR Result = TmLinuxItimerSet(TM_ITIMER_REAL, (ULONG64)Seconds * 10000000ULL, 0, &OldRemaining, &OldInterval);

    if (Result != 0)
    {
        return Result;
    }
    if (OldRemaining == 0)
    {
        return 0;
    }
    Left = (OldRemaining + 5000000ULL) / 10000000ULL;
    return (LONG_PTR)((Left == 0) ? 1 : Left);
}

static
PTM_POSIX_TIMERS
TmLinuxPosixSet(
    _In_ PTM_LINUX_PROCESS_DATA Data,
    _In_ BOOLEAN Create)
{
    PTM_POSIX_TIMERS Set = Data->PosixTimers;

    if (Set == NULL && Create)
    {
        Set = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Set), TM_ITIMER_TAG);
        if (Set != NULL)
        {
            ExInitializeFastMutex(&Set->Lock);
            InitializeListHead(&Set->Timers);
            Set->Count = 0;
            if (InterlockedCompareExchangePointer(&Data->PosixTimers, Set, NULL) != NULL)
            {
                ExFreePoolWithTag(Set, TM_ITIMER_TAG);
                Set = Data->PosixTimers;
            }
        }
    }
    return Set;
}

VOID
TmLinuxPosixTimersRelease(
    _Inout_ PTM_LINUX_PROCESS_DATA Data)
{
    PTM_POSIX_TIMERS Set = Data->PosixTimers;

    if (Set == NULL)
    {
        return;
    }
    Data->PosixTimers = NULL;
    while (!IsListEmpty(&Set->Timers))
    {
        TmLinuxItimerFree(CONTAINING_RECORD(RemoveHeadList(&Set->Timers), TM_ITIMER, Link));
    }
    ExFreePoolWithTag(Set, TM_ITIMER_TAG);
}

static
PTM_ITIMER
TmLinuxPosixFind(
    _In_ PTM_POSIX_TIMERS Set,
    _In_ LONG Id)
{
    PLIST_ENTRY Entry;

    for (Entry = Set->Timers.Flink; Entry != &Set->Timers; Entry = Entry->Flink)
    {
        PTM_ITIMER Itimer = CONTAINING_RECORD(Entry, TM_ITIMER, Link);

        if (Itimer->Id == Id)
        {
            return Itimer;
        }
    }
    return NULL;
}

LONG_PTR
TmLinuxSysTimerCreate(
    _In_ LONG ClockId,
    _In_opt_ PVOID UserEvent,
    _Out_ PLONG UserTimerId)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PTM_POSIX_TIMERS Set;
    PTM_ITIMER Itimer;
    UCHAR Event[64];
    LONG Signal = TM_SIGALRM, Notify = TM_SIGEV_SIGNAL, Id;
    ULONG Tid = 0;
    ULONG64 Value = 0;
    PVOID CpuObject = NULL;
    BOOLEAN CpuThread = FALSE, CpuUserOnly = FALSE;
    LONG_PTR Result;
    static LONG Logged;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    if (ClockId == 2 || ClockId == 3 || ClockId < 0)
    {
        LONG Cpu = (ClockId == 2) ? (LONG)((~0U << 3) | 2U)
                 : (ClockId == 3) ? (LONG)((~0U << 3) | 6U) : ClockId;
        LONG Owner = ~(Cpu >> 3);
        ULONG Type = (ULONG)Cpu & TM_CPUCLOCK_CLOCK_MASK;

        if (Type == 3 || !TmLinuxCpuClock(Cpu, &Value))
        {
            return -TM_EINVAL;
        }
        CpuThread = (BOOLEAN)((Cpu & TM_CPUCLOCK_PERTHREAD) != 0);
        CpuUserOnly = (BOOLEAN)(Type == TM_CPUCLOCK_VIRT);
        if (CpuThread)
        {
            PETHREAD Thread = PsGetCurrentThread();

            if (Owner == 0)
            {
                ObReferenceObject(Thread);
            }
            else if (!NT_SUCCESS(PsLookupThreadByThreadId(UlongToHandle((ULONG)Owner), &Thread)))
            {
                return -TM_EINVAL;
            }
            CpuObject = Thread;
        }
        else
        {
            PEPROCESS Process = PsGetCurrentProcess();

            if (Owner == 0)
            {
                ObReferenceObject(Process);
            }
            else if (!NT_SUCCESS(PsLookupProcessByProcessId(UlongToHandle((ULONG)Owner), &Process)))
            {
                return -TM_EINVAL;
            }
            CpuObject = Process;
        }
        Value = 0;
    }
    else if (ClockId != 0 && ClockId != 1 && ClockId != 7 && ClockId != 8 && ClockId != 9)
    {
        if (InterlockedExchange(&Logged, 1) == 0)
        {
            DPRINT1("TMABI LINUX: timer_create on clock %ld not supported yet: -EINVAL (logged once)\n", ClockId);
        }
        return -TM_EINVAL;
    }
    if (UserEvent != NULL)
    {
        if (TmLinuxCopyFromUser(Event, UserEvent, sizeof(Event), 8) != 0)
        {
            Result = -TM_EFAULT;
            goto Fail;
        }
        Value = *(PULONG64)Event;
        Signal = *(PLONG)(Event + 8);
        Notify = *(PLONG)(Event + 12);
        Tid = *(PULONG)(Event + 16);
        if (Notify != TM_SIGEV_SIGNAL && Notify != TM_SIGEV_NONE && Notify != TM_SIGEV_THREAD_ID)
        {
            Result = -TM_EINVAL;
            goto Fail;
        }
        if (Notify != TM_SIGEV_NONE && (Signal < 1 || Signal > 64))
        {
            Result = -TM_EINVAL;
            goto Fail;
        }
        if (Notify == TM_SIGEV_THREAD_ID)
        {
            PETHREAD Thread;

            if (!NT_SUCCESS(PsLookupThreadByThreadId(UlongToHandle(Tid), &Thread)))
            {
                Result = -TM_EINVAL;
                goto Fail;
            }
            Id = (PsGetThreadProcess(Thread) == PsGetCurrentProcess()) ? 0 : -1;
            ObDereferenceObject(Thread);
            if (Id != 0)
            {
                Result = -TM_EINVAL;
                goto Fail;
            }
        }
    }
    Set = TmLinuxPosixSet(Data, TRUE);
    if (Set == NULL)
    {
        Result = -TM_ENOMEM;
        goto Fail;
    }
    Itimer = TmLinuxItimerCreate(TM_TIMER_POSIX);
    if (Itimer == NULL)
    {
        Result = -TM_ENOMEM;
        goto Fail;
    }
    Itimer->Clock = ClockId;
    Itimer->Signal = Signal;
    Itimer->Notify = Notify;
    Itimer->Tid = Tid;
    ExAcquireFastMutex(&Set->Lock);
    if (Set->Count >= TM_MAX_POSIX_TIMERS)
    {
        ExReleaseFastMutex(&Set->Lock);
        ExFreePoolWithTag(Itimer, TM_ITIMER_TAG);
        Result = -11;
        goto Fail;
    }
    for (Id = 0; TmLinuxPosixFind(Set, Id) != NULL; Id++)
    {
    }
    Itimer->Id = Id;
    Itimer->Value = (UserEvent != NULL) ? Value : (ULONG64)Id;
    if (TmLinuxCopyToUser(UserTimerId, &Id, sizeof(Id), 4) != 0)
    {
        ExReleaseFastMutex(&Set->Lock);
        ExFreePoolWithTag(Itimer, TM_ITIMER_TAG);
        Result = -TM_EFAULT;
        goto Fail;
    }
    Itimer->CpuObject = CpuObject;
    Itimer->CpuThread = CpuThread;
    Itimer->CpuUserOnly = CpuUserOnly;
    InsertTailList(&Set->Timers, &Itimer->Link);
    Set->Count++;
    ExReleaseFastMutex(&Set->Lock);
    return 0;

Fail:
    if (CpuObject != NULL)
    {
        ObDereferenceObject(CpuObject);
    }
    return Result;
}

static
PTM_ITIMER
TmLinuxPosixLock(
    _In_ LONG Id,
    _Out_ PTM_POSIX_TIMERS *SetOut)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PTM_POSIX_TIMERS Set = (Data != NULL) ? TmLinuxPosixSet(Data, FALSE) : NULL;
    PTM_ITIMER Itimer;

    *SetOut = Set;
    if (Set == NULL)
    {
        return NULL;
    }
    ExAcquireFastMutex(&Set->Lock);
    Itimer = TmLinuxPosixFind(Set, Id);
    if (Itimer == NULL)
    {
        ExReleaseFastMutex(&Set->Lock);
    }
    return Itimer;
}

/* A timer signal is being delivered: its overrun count is final now */
VOID
TmLinuxPosixTimerDelivered(
    _In_ PTM_LINUX_PROCESS_DATA Data,
    _Inout_ PTM_LINUX_SIGINFO Info)
{
    PTM_POSIX_TIMERS Set = TmLinuxPosixSet(Data, FALSE);
    PTM_ITIMER Itimer;

    if (Set == NULL)
    {
        return;
    }
    ExAcquireFastMutex(&Set->Lock);
    Itimer = TmLinuxPosixFind(Set, (LONG)Info->Pid);
    if (Itimer != NULL && Itimer->Value == Info->Value)
    {
        LONG Overrun = InterlockedExchange(&Itimer->Accum, 0);

        Itimer->LastOverrun = max(Overrun, 0);
        Info->Uid = (ULONG)Itimer->LastOverrun;
        InterlockedExchange(&Itimer->SignalQueued, 0);
    }
    ExReleaseFastMutex(&Set->Lock);
}

LONG_PTR
TmLinuxSysTimerSettime(
    _In_ LONG Id,
    _In_ ULONG Flags,
    _In_ PVOID UserNew,
    _Out_opt_ PVOID UserOld)
{
    PTM_POSIX_TIMERS Set;
    PTM_ITIMER Itimer;
    LONG64 New[4], Old[4];
    ULONG64 Interval, Value, Remaining, OldInterval, Now;
    LONG_PTR Result = 0;

    if (Flags & ~(ULONG)TM_TIMER_ABSTIME)
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(New, UserNew, sizeof(New), 8) != 0)
    {
        return -TM_EFAULT;
    }
    if (!TmLinuxTimespecTo100ns(New, &Interval) || !TmLinuxTimespecTo100ns(New + 2, &Value))
    {
        return -TM_EINVAL;
    }
    Itimer = TmLinuxPosixLock(Id, &Set);
    if (Itimer == NULL)
    {
        return -TM_EINVAL;
    }
    TmLinuxItimerRead(Itimer, &Remaining, &OldInterval);
    if (Value != 0 && (Flags & TM_TIMER_ABSTIME))
    {
        TmLinuxClockNow(Itimer->Clock, &Now, NULL);
        Value = (Value > Now) ? Value - Now : 1;
    }
    TmLinuxItimerProgram(Itimer, Value, Interval);
    if (Itimer->Notify != TM_SIGEV_NONE)
    {
        TmLinuxCancelTimerSignal(Itimer->Process, (Itimer->Notify == TM_SIGEV_THREAD_ID) ? Itimer->Tid : 0,
                                 (ULONG)Itimer->Signal, Itimer->Id);
        InterlockedExchange(&Itimer->SignalQueued, 0);
    }
    ExReleaseFastMutex(&Set->Lock);
    if (UserOld != NULL)
    {
        TmLinux100nsToTimespec(OldInterval, Old);
        TmLinux100nsToTimespec(Remaining, Old + 2);
        Result = TmLinuxCopyToUser(UserOld, Old, sizeof(Old), 8);
    }
    return Result;
}

LONG_PTR
TmLinuxSysTimerGettime(
    _In_ LONG Id,
    _Out_ PVOID UserCurrent)
{
    PTM_POSIX_TIMERS Set;
    PTM_ITIMER Itimer = TmLinuxPosixLock(Id, &Set);
    LONG64 Current[4];
    ULONG64 Remaining, Interval;

    if (Itimer == NULL)
    {
        return -TM_EINVAL;
    }
    TmLinuxItimerRead(Itimer, &Remaining, &Interval);
    ExReleaseFastMutex(&Set->Lock);
    TmLinux100nsToTimespec(Interval, Current);
    TmLinux100nsToTimespec(Remaining, Current + 2);
    return TmLinuxCopyToUser(UserCurrent, Current, sizeof(Current), 8);
}

LONG_PTR
TmLinuxSysTimerGetoverrun(
    _In_ LONG Id)
{
    PTM_POSIX_TIMERS Set;
    PTM_ITIMER Itimer = TmLinuxPosixLock(Id, &Set);
    LONG Overrun;

    if (Itimer == NULL)
    {
        return -TM_EINVAL;
    }
    Overrun = Itimer->LastOverrun;
    ExReleaseFastMutex(&Set->Lock);
    return Overrun;
}

LONG_PTR
TmLinuxSysTimerDelete(
    _In_ LONG Id)
{
    PTM_POSIX_TIMERS Set;
    PTM_ITIMER Itimer = TmLinuxPosixLock(Id, &Set);
    LONG Notify;
    ULONG Tid, Signal;

    if (Itimer == NULL)
    {
        return -TM_EINVAL;
    }
    RemoveEntryList(&Itimer->Link);
    Set->Count--;
    ExReleaseFastMutex(&Set->Lock);
    Notify = Itimer->Notify;
    Tid = (Notify == TM_SIGEV_THREAD_ID) ? Itimer->Tid : 0;
    Signal = (ULONG)Itimer->Signal;
    TmLinuxItimerFree(Itimer);
    if (Notify != TM_SIGEV_NONE)
    {
        TmLinuxCancelTimerSignal(PsGetCurrentProcess(), Tid, Signal, Id);
    }
    return 0;
}
