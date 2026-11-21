/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_klog.c
 * PURPOSE:         Linux personality: the kernel log that dmesg reads
 *                  (syslog(2), "klogctl")
 * PROGRAMMER:      TimeOS contributors
 *
 * TimeOS's debug output (DbgPrint) is far too verbose to be the kernel log,
 * so the Linux side has its own: a ring of messages meant for a Linux
 * administrator (the boot banner, system calls TimeOS does not have yet,
 * processes ended by seccomp, ...), written with TmLinuxKlog. syslog(2)
 * reads it in Linux's record format "<level>[seconds.micros] text\n".
 * Written from the syslog(2) manual page; checked by
 * tests/linux-abi/l27_syslog.c on Linux 7.3 (as root there: sudo) and on
 * TimeOS.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#include <stdarg.h>
#define NDEBUG
#include <debug.h>

#define TM_EINVAL           22
#define TM_EFAULT           14
#define TM_KLOG_SIZE        (128 * 1024)    /* bytes of formatted records */

/* syslog(2) actions */
#define TM_SYSLOG_CLOSE         0
#define TM_SYSLOG_OPEN          1
#define TM_SYSLOG_READ          2
#define TM_SYSLOG_READ_ALL      3
#define TM_SYSLOG_READ_CLEAR    4
#define TM_SYSLOG_CLEAR         5
#define TM_SYSLOG_CONSOLE_OFF   6
#define TM_SYSLOG_CONSOLE_ON    7
#define TM_SYSLOG_CONSOLE_LEVEL 8
#define TM_SYSLOG_SIZE_UNREAD   9
#define TM_SYSLOG_SIZE_BUFFER   10

static FAST_MUTEX TmKlogLock;
static KEVENT TmKlogNew;            /* notification: pulsed on every message */
static CHAR TmKlog[TM_KLOG_SIZE];
static ULONG64 TmKlogHead;          /* offset of the oldest byte kept */
static ULONG64 TmKlogTail;          /* offset after the newest byte */
static ULONG64 TmKlogCleared;       /* READ_ALL starts here (CLEAR moves it) */
static ULONG64 TmKlogRead;          /* READ takes from here (destructive read) */
static BOOLEAN TmKlogReady;

VOID
NTAPI
TmLinuxKlogInitialize(VOID)
{
    ExInitializeFastMutex(&TmKlogLock);
    KeInitializeEvent(&TmKlogNew, NotificationEvent, FALSE);
    TmKlogReady = TRUE;
    TmLinuxKlog(5, "Linux version %s (TimeOS Linux personality) %s", TM_LINUX_UNAME_RELEASE,
                TM_LINUX_UNAME_VERSION);
}

/* A message for the Linux kernel log. Level: 0 (emerg) to 7 (debug). */
VOID
TmLinuxKlog(
    _In_ ULONG Level,
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...)
{
    CHAR Text[320];
    ULONG64 Time = KeQueryInterruptTime();
    va_list Args;
    LONG Length, Prefix, i;

    if (!TmKlogReady)
    {
        return;
    }
    Prefix = _snprintf(Text, sizeof(Text), "<%lu>[%5I64u.%06I64u] ", Level & 7, Time / 10000000ULL,
                       (Time % 10000000ULL) / 10);
    va_start(Args, Format);
    Length = _vsnprintf(Text + Prefix, sizeof(Text) - Prefix - 1, Format, Args);
    va_end(Args);
    if (Length < 0)
    {
        Length = (LONG)(sizeof(Text) - Prefix - 2);
    }
    Length += Prefix;
    Text[Length++] = '\n';

    ExAcquireFastMutex(&TmKlogLock);
    for (i = 0; i < Length; i++)
    {
        TmKlog[TmKlogTail % TM_KLOG_SIZE] = Text[i];
        TmKlogTail++;
    }
    /* Whole records only: the oldest ones that were overwritten go */
    while (TmKlogTail - TmKlogHead > TM_KLOG_SIZE)
    {
        while (TmKlogHead < TmKlogTail && TmKlog[TmKlogHead % TM_KLOG_SIZE] != '\n')
        {
            TmKlogHead++;
        }
        TmKlogHead++;
    }
    TmKlogCleared = max(TmKlogCleared, TmKlogHead);
    TmKlogRead = max(TmKlogRead, TmKlogHead);
    ExReleaseFastMutex(&TmKlogLock);
    KePulseEvent(&TmKlogNew, IO_NO_INCREMENT, FALSE);
}

LONG_PTR
TmLinuxSysSyslog(
    _In_ LONG Type,
    _In_opt_ PVOID UserBuffer,
    _In_ LONG Length)
{
    LONG_PTR Result = 0;
    PCHAR Snapshot;
    ULONG64 From, To;
    ULONG Count, i;

    /* Every process is root (CAP_SYSLOG) until users exist */
    switch (Type)
    {
        case TM_SYSLOG_CLOSE:
        case TM_SYSLOG_OPEN:
            return 0;

        case TM_SYSLOG_READ:
        case TM_SYSLOG_READ_ALL:
        case TM_SYSLOG_READ_CLEAR:
            if (Length < 0 || (Length != 0 && UserBuffer == NULL))
            {
                return -TM_EINVAL;
            }
            if (Length == 0)
            {
                return 0;
            }
            if (Type == TM_SYSLOG_READ)
            {
                /* Waits until there is something new */
                for (;;)
                {
                    LARGE_INTEGER Timeout;

                    ExAcquireFastMutex(&TmKlogLock);
                    if (TmKlogRead < TmKlogTail)
                    {
                        ExReleaseFastMutex(&TmKlogLock);
                        break;
                    }
                    ExReleaseFastMutex(&TmKlogLock);
                    if (TmLinuxSignalPendingForCurrent())
                    {
                        return -TM_ERESTARTSYS;
                    }
                    Timeout.QuadPart = -1000000LL;
                    KeWaitForSingleObject(&TmKlogNew, UserRequest, UserMode, TRUE, &Timeout);
                }
            }
            /* Take a copy of the part to give out (no user copy under the lock) */
            Snapshot = ExAllocatePoolWithTag(PagedPool, TM_KLOG_SIZE, 'gKmT');
            if (Snapshot == NULL)
            {
                return -12;
            }
            ExAcquireFastMutex(&TmKlogLock);
            From = (Type == TM_SYSLOG_READ) ? TmKlogRead : TmKlogCleared;
            To = TmKlogTail;
            if (Type == TM_SYSLOG_READ && To - From > (ULONG)Length)
            {
                /* The oldest unread records that fit */
                ULONG64 Stop = From + (ULONG)Length;

                while (Stop > From && TmKlog[(Stop - 1) % TM_KLOG_SIZE] != '\n')
                {
                    Stop--;
                }
                To = (Stop > From) ? Stop : From + (ULONG)Length;
            }
            else if (To - From > (ULONG)Length)
            {
                /* READ_ALL: the newest records that fit */
                ULONG64 Start = To - (ULONG)Length;

                while (Start < To && TmKlog[(Start - 1) % TM_KLOG_SIZE] != '\n')
                {
                    Start++;
                }
                From = Start;
            }
            Count = (ULONG)(To - From);
            for (i = 0; i < Count; i++)
            {
                Snapshot[i] = TmKlog[(From + i) % TM_KLOG_SIZE];
            }
            if (Type == TM_SYSLOG_READ)
            {
                TmKlogRead = To;
            }
            else if (Type == TM_SYSLOG_READ_CLEAR)
            {
                TmKlogCleared = To;
            }
            ExReleaseFastMutex(&TmKlogLock);
            Result = (Count == 0) ? 0 : TmLinuxCopyToUser(UserBuffer, Snapshot, Count, 1);
            ExFreePoolWithTag(Snapshot, 'gKmT');
            return (Result == 0) ? (LONG_PTR)Count : Result;

        case TM_SYSLOG_CLEAR:
            ExAcquireFastMutex(&TmKlogLock);
            TmKlogCleared = TmKlogTail;
            ExReleaseFastMutex(&TmKlogLock);
            return 0;

        case TM_SYSLOG_CONSOLE_OFF:
        case TM_SYSLOG_CONSOLE_ON:
            /* The messages go to no console here; the level is kept */
            return 0;

        case TM_SYSLOG_CONSOLE_LEVEL:
            /* There is no console for these messages: only the check */
            return (Length < 1 || Length > 8) ? -TM_EINVAL : 0;

        case TM_SYSLOG_SIZE_UNREAD:
            ExAcquireFastMutex(&TmKlogLock);
            Result = (LONG_PTR)(TmKlogTail - TmKlogRead);
            ExReleaseFastMutex(&TmKlogLock);
            return Result;

        case TM_SYSLOG_SIZE_BUFFER:
            return TM_KLOG_SIZE;

        default:
            return -TM_EINVAL;
    }
}
