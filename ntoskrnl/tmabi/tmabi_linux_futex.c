/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_futex.c
 * PURPOSE:         Linux personality: futex
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/linux-threads.md section 2.3 and 6. Written from
 * futex(2). Operation and flag values: Linux UAPI include/uapi/linux/futex.h
 * (values only, logged in docs/THIRD_PARTY.md).
 *
 * Waiters are kept in a hash of wait queues. A waiter reads the futex word
 * under its queue's lock, so a waker that changes the word and then wakes
 * cannot miss it.
 *
 * The key of a futex (docs/design/linux-mmap.md section 3.5):
 *   - with FUTEX_PRIVATE_FLAG, or at an address that is not in a shared
 *     mapping: (process, address);
 *   - otherwise: (shared mapping, offset in it), from the memory manager
 *     (MmTmQueryMappingKey), so two processes that map the same memory at
 *     different addresses meet on the same queue.
 * Priority-inheritance operations are -ENOSYS.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EAGAIN           11
#define TM_EINTR            4
#define TM_EFAULT           14
#define TM_EPERM            1
#define TM_EINVAL           22
#define TM_ENOMEM           12
#define TM_ENOSYS           38
#define TM_ETIMEDOUT        110

#define TM_FUTEX_WAIT           0
#define TM_FUTEX_WAKE           1
#define TM_FUTEX_FD             2
#define TM_FUTEX_REQUEUE        3
#define TM_FUTEX_CMP_REQUEUE    4
#define TM_FUTEX_WAKE_OP        5
#define TM_FUTEX_WAIT_BITSET    9
#define TM_FUTEX_WAKE_BITSET    10
#define TM_FUTEX_PRIVATE_FLAG   128
#define TM_FUTEX_CLOCK_REALTIME 256
#define TM_FUTEX_BITSET_ANY     0xFFFFFFFF

#define TM_FUTEX_TAG            'xFmT'
#define TM_FUTEX_BUCKETS        64

/* Object: the process (private) or the shared mapping's key; Value: the
 * address or the offset in the mapping. Mapping: the referenced mapping key
 * to give back, or NULL. */
typedef struct _TM_FUTEX_KEY
{
    PVOID Object;
    ULONG64 Value;
    PVOID Mapping;
} TM_FUTEX_KEY, *PTM_FUTEX_KEY;

#define TM_FUTEX_HELD_MAPPINGS  4

typedef struct _TM_FUTEX_WAITER
{
    LIST_ENTRY Link;
    PVOID Object;               /* key, with Value */
    ULONG64 Value;
    /* Mapping keys this waiter keeps alive: its own, and those it was
     * requeued to. Released by the waiter when it leaves. */
    PVOID Held[TM_FUTEX_HELD_MAPPINGS];
    ULONG HeldCount;
    ULONG Bitset;
    volatile LONG Bucket;       /* changed only with both bucket locks held (requeue) */
    BOOLEAN Woken;
    KEVENT Event;
} TM_FUTEX_WAITER, *PTM_FUTEX_WAITER;

typedef struct _TM_FUTEX_BUCKET
{
    FAST_MUTEX Lock;
    LIST_ENTRY Waiters;
} TM_FUTEX_BUCKET;

static TM_FUTEX_BUCKET TmFutexBuckets[TM_FUTEX_BUCKETS];

VOID
TmLinuxFutexInitialize(VOID)
{
    ULONG i;

    for (i = 0; i < TM_FUTEX_BUCKETS; i++)
    {
        ExInitializeFastMutex(&TmFutexBuckets[i].Lock);
        InitializeListHead(&TmFutexBuckets[i].Waiters);
    }
}

static
LONG
TmFutexHash(
    _In_ const TM_FUTEX_KEY *Key)
{
    ULONG64 Mixed = (Key->Value >> 2) ^ ((ULONG64)(ULONG_PTR)Key->Object >> 6);

    return (LONG)((Mixed * 0x9E3779B97F4A7C15ULL) >> 58);    /* 64 buckets */
}

/* The key of the futex at Address in the current process */
static
VOID
TmFutexGetKey(
    _In_ ULONG_PTR Address,
    _In_ BOOLEAN Private,
    _Out_ PTM_FUTEX_KEY Key)
{
    PEPROCESS Process = PsGetCurrentProcess();

    Key->Mapping = NULL;
    if (!Private &&
        NT_SUCCESS(MmTmQueryMappingKey(Process, (PVOID)Address, &Key->Mapping, &Key->Value)))
    {
        Key->Object = Key->Mapping;
        return;
    }
    Key->Mapping = NULL;
    Key->Object = Process;
    Key->Value = Address;
}

static
VOID
TmFutexPutKey(
    _In_ PTM_FUTEX_KEY Key)
{
    if (Key->Mapping != NULL)
    {
        MmTmReleaseMappingKey(Key->Mapping);
        Key->Mapping = NULL;
    }
}

/* Read the 32-bit futex word; FALSE on a bad address */
static
BOOLEAN
TmFutexRead(
    _In_ ULONG_PTR Address,
    _Out_ PULONG Value)
{
    __try
    {
        ProbeForRead((PVOID)Address, sizeof(ULONG), sizeof(ULONG));
        *Value = *(volatile ULONG *)Address;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return FALSE;
    }
    return TRUE;
}

/* Wake up to Count waiters on Key whose bitset meets Bitset.
 * The bucket lock is held. Returns how many were woken. */
static
LONG
TmFutexWakeLocked(
    _In_ LONG Bucket,
    _In_ const TM_FUTEX_KEY *Key,
    _In_ ULONG Bitset,
    _In_ LONG Count)
{
    PLIST_ENTRY Entry, Next;
    LONG Woken = 0;

    for (Entry = TmFutexBuckets[Bucket].Waiters.Flink;
         Entry != &TmFutexBuckets[Bucket].Waiters && Woken < Count;
         Entry = Next)
    {
        PTM_FUTEX_WAITER Waiter = CONTAINING_RECORD(Entry, TM_FUTEX_WAITER, Link);

        Next = Entry->Flink;
        if (Waiter->Object == Key->Object && Waiter->Value == Key->Value &&
            (Waiter->Bitset & Bitset) != 0)
        {
            RemoveEntryList(&Waiter->Link);
            Waiter->Woken = TRUE;
            KeSetEvent(&Waiter->Event, IO_NO_INCREMENT, FALSE);
            Woken++;
        }
    }
    return Woken;
}

static
VOID
TmFutexLockTwo(
    _In_ LONG A,
    _In_ LONG B)
{
    if (A == B)
    {
        ExAcquireFastMutex(&TmFutexBuckets[A].Lock);
    }
    else if (A < B)
    {
        ExAcquireFastMutex(&TmFutexBuckets[A].Lock);
        ExAcquireFastMutex(&TmFutexBuckets[B].Lock);
    }
    else
    {
        ExAcquireFastMutex(&TmFutexBuckets[B].Lock);
        ExAcquireFastMutex(&TmFutexBuckets[A].Lock);
    }
}

static
VOID
TmFutexUnlockTwo(
    _In_ LONG A,
    _In_ LONG B)
{
    if (A == B)
    {
        ExReleaseFastMutex(&TmFutexBuckets[A].Lock);
    }
    else if (A < B)
    {
        ExReleaseFastMutex(&TmFutexBuckets[B].Lock);
        ExReleaseFastMutex(&TmFutexBuckets[A].Lock);
    }
    else
    {
        ExReleaseFastMutex(&TmFutexBuckets[A].Lock);
        ExReleaseFastMutex(&TmFutexBuckets[B].Lock);
    }
}

/*
 * Sleep on Address while it holds Value. Deadline: 0 none; otherwise in
 * 100 ns units on the clock given by Realtime (Unix time) or the monotonic
 * clock (interrupt time); Absolute FALSE means Deadline is a duration.
 */
static
LONG_PTR
TmFutexWait(
    _In_ ULONG_PTR Address,
    _In_ BOOLEAN Private,
    _In_ ULONG Value,
    _In_ ULONG Bitset,
    _In_ BOOLEAN HasTimeout,
    _In_ BOOLEAN Absolute,
    _In_ BOOLEAN Realtime,
    _In_ ULONG64 Deadline)
{
    PTM_FUTEX_WAITER Waiter;
    TM_FUTEX_KEY Key;
    LONG Bucket;
    ULONG Current, i;
    NTSTATUS Status;
    BOOLEAN Woken;

    if (Bitset == 0)
    {
        return -TM_EINVAL;
    }
    if (HasTimeout && !Absolute)
    {
        /* A duration is measured on the monotonic clock from now */
        Deadline += KeQueryInterruptTime();
        Absolute = TRUE;
        Realtime = FALSE;
    }

    Waiter = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Waiter), TM_FUTEX_TAG);
    if (Waiter == NULL)
    {
        return -TM_ENOMEM;
    }
    TmFutexGetKey(Address, Private, &Key);
    Bucket = TmFutexHash(&Key);
    Waiter->Object = Key.Object;
    Waiter->Value = Key.Value;
    Waiter->Held[0] = Key.Mapping;      /* the waiter owns the reference now */
    Waiter->HeldCount = (Key.Mapping != NULL) ? 1 : 0;
    Waiter->Bitset = Bitset;
    Waiter->Bucket = Bucket;
    Waiter->Woken = FALSE;
    KeInitializeEvent(&Waiter->Event, NotificationEvent, FALSE);

    ExAcquireFastMutex(&TmFutexBuckets[Bucket].Lock);
    if (!TmFutexRead(Address, &Current))
    {
        ExReleaseFastMutex(&TmFutexBuckets[Bucket].Lock);
        TmFutexPutKey(&Key);
        ExFreePoolWithTag(Waiter, TM_FUTEX_TAG);
        return -TM_EFAULT;
    }
    if (Current != Value)
    {
        ExReleaseFastMutex(&TmFutexBuckets[Bucket].Lock);
        TmFutexPutKey(&Key);
        ExFreePoolWithTag(Waiter, TM_FUTEX_TAG);
        return -TM_EAGAIN;
    }
    InsertTailList(&TmFutexBuckets[Bucket].Waiters, &Waiter->Link);
    ExReleaseFastMutex(&TmFutexBuckets[Bucket].Lock);

    for (;;)
    {
        LARGE_INTEGER Timeout;

        if (HasTimeout)
        {
            ULONG64 Now = Realtime ? TmLinuxUnixTime100ns() : KeQueryInterruptTime();

            if (Now >= Deadline)
            {
                Status = STATUS_TIMEOUT;
                break;
            }
            Timeout.QuadPart = -(LONG64)(Deadline - Now);
        }
        /* Alertable, user mode: a signal (alert or kick) ends the wait */
        Status = KeWaitForSingleObject(&Waiter->Event, UserRequest, UserMode, TRUE,
                                       HasTimeout ? &Timeout : NULL);
        if (Status != STATUS_TIMEOUT)
        {
            break;
        }
        /* A timer may fire a little before the deadline of the other clock */
    }

    /* Leave the queue (a requeue may have moved the waiter to another one) */
    for (;;)
    {
        LONG Current = Waiter->Bucket;

        ExAcquireFastMutex(&TmFutexBuckets[Current].Lock);
        if (Waiter->Bucket == Current)
        {
            Woken = Waiter->Woken;
            if (!Woken)
            {
                RemoveEntryList(&Waiter->Link);
            }
            ExReleaseFastMutex(&TmFutexBuckets[Current].Lock);
            break;
        }
        ExReleaseFastMutex(&TmFutexBuckets[Current].Lock);
    }
    for (i = 0; i < Waiter->HeldCount; i++)
    {
        MmTmReleaseMappingKey(Waiter->Held[i]);
    }
    ExFreePoolWithTag(Waiter, TM_FUTEX_TAG);

    if (Woken)
    {
        return 0;
    }
    return (Status == STATUS_TIMEOUT) ? -TM_ETIMEDOUT : -TM_EINTR;
}

static
LONG_PTR
TmFutexWake(
    _In_ ULONG_PTR Address,
    _In_ BOOLEAN Private,
    _In_ LONG Count,
    _In_ ULONG Bitset)
{
    TM_FUTEX_KEY Key;
    LONG Bucket;
    LONG Woken;

    if (Bitset == 0)
    {
        return -TM_EINVAL;
    }
    if (Count <= 0)
    {
        return 0;
    }
    TmFutexGetKey(Address, Private, &Key);
    Bucket = TmFutexHash(&Key);
    ExAcquireFastMutex(&TmFutexBuckets[Bucket].Lock);
    Woken = TmFutexWakeLocked(Bucket, &Key, Bitset, Count);
    ExReleaseFastMutex(&TmFutexBuckets[Bucket].Lock);
    TmFutexPutKey(&Key);
    return Woken;
}

/* For thread exit (clear_child_tid, robust futexes): wake waiters on the
 * word at Address, which may be in shared memory (process-shared mutexes) */
VOID
TmLinuxFutexWake(
    _In_ PVOID Address,
    _In_ LONG Count)
{
    TmFutexWake((ULONG_PTR)Address, FALSE, Count, TM_FUTEX_BITSET_ANY);
}

/* REQUEUE / CMP_REQUEUE: wake up to WakeCount on Address, move up to
 * RequeueCount of the rest to Address2 */
static
LONG_PTR
TmFutexRequeue(
    _In_ ULONG_PTR Address,
    _In_ ULONG_PTR Address2,
    _In_ BOOLEAN Private,
    _In_ LONG WakeCount,
    _In_ LONG RequeueCount,
    _In_ BOOLEAN Compare,
    _In_ ULONG CompareValue)
{
    TM_FUTEX_KEY K1, K2;
    LONG B1, B2;
    LONG Woken = 0, Moved = 0;
    PLIST_ENTRY Entry, Next;
    LIST_ENTRY ToMove;

    if (WakeCount < 0 || RequeueCount < 0)
    {
        return -TM_EINVAL;
    }
    InitializeListHead(&ToMove);
    TmFutexGetKey(Address, Private, &K1);
    TmFutexGetKey(Address2, Private, &K2);
    B1 = TmFutexHash(&K1);
    B2 = TmFutexHash(&K2);
    TmFutexLockTwo(B1, B2);
    if (Compare)
    {
        ULONG Current;

        if (!TmFutexRead(Address, &Current))
        {
            TmFutexUnlockTwo(B1, B2);
            TmFutexPutKey(&K1);
            TmFutexPutKey(&K2);
            return -TM_EFAULT;
        }
        if (Current != CompareValue)
        {
            TmFutexUnlockTwo(B1, B2);
            TmFutexPutKey(&K1);
            TmFutexPutKey(&K2);
            return -TM_EAGAIN;
        }
    }
    Woken = TmFutexWakeLocked(B1, &K1, TM_FUTEX_BITSET_ANY, WakeCount);
    for (Entry = TmFutexBuckets[B1].Waiters.Flink;
         Entry != &TmFutexBuckets[B1].Waiters && Moved < RequeueCount;
         Entry = Next)
    {
        PTM_FUTEX_WAITER Waiter = CONTAINING_RECORD(Entry, TM_FUTEX_WAITER, Link);

        Next = Entry->Flink;
        if (Waiter->Object == K1.Object && Waiter->Value == K1.Value)
        {
            RemoveEntryList(&Waiter->Link);
            Waiter->Object = K2.Object;
            Waiter->Value = K2.Value;
            /* The waiter keeps its new mapping alive too (if it has room:
             * without, the worst case is a spurious wake-up) */
            if (K2.Mapping != NULL && Waiter->HeldCount < TM_FUTEX_HELD_MAPPINGS)
            {
                MmTmReferenceMappingKey(K2.Mapping);
                Waiter->Held[Waiter->HeldCount++] = K2.Mapping;
            }
            Waiter->Bucket = B2;
            InsertTailList(&ToMove, &Waiter->Link);
            Moved++;
        }
    }
    while (!IsListEmpty(&ToMove))
    {
        Entry = RemoveHeadList(&ToMove);
        InsertTailList(&TmFutexBuckets[B2].Waiters, Entry);
    }
    TmFutexUnlockTwo(B1, B2);
    TmFutexPutKey(&K1);
    TmFutexPutKey(&K2);
    return Woken + Moved;
}

/* WAKE_OP: change the word at Address2, wake on Address, and wake on
 * Address2 too if the old value of Address2 passes the comparison */
static
LONG_PTR
TmFutexWakeOp(
    _In_ ULONG_PTR Address,
    _In_ ULONG_PTR Address2,
    _In_ BOOLEAN Private,
    _In_ LONG WakeCount,
    _In_ LONG WakeCount2,
    _In_ ULONG EncodedOp)
{
    TM_FUTEX_KEY K1, K2;
    LONG B1, B2;
    ULONG Op = (EncodedOp >> 28) & 7;
    BOOLEAN Shift = ((EncodedOp >> 28) & 8) != 0;
    ULONG Cmp = (EncodedOp >> 24) & 15;
    LONG OpArg = ((LONG)(EncodedOp << 8)) >> 20;
    LONG CmpArg = ((LONG)(EncodedOp << 20)) >> 20;
    LONG Old = 0, New;
    BOOLEAN CmpTrue;
    LONG Woken;

    if (Op > 4 || Cmp > 5)
    {
        return -TM_ENOSYS;
    }
    if (Shift)
    {
        OpArg = 1 << (OpArg & 31);
    }

    TmFutexGetKey(Address, Private, &K1);
    TmFutexGetKey(Address2, Private, &K2);
    B1 = TmFutexHash(&K1);
    B2 = TmFutexHash(&K2);
    TmFutexLockTwo(B1, B2);
    __try
    {
        volatile LONG *Word = (volatile LONG *)Address2;

        ProbeForWrite((PVOID)Address2, sizeof(LONG), sizeof(LONG));
        do
        {
            Old = *Word;
            switch (Op)
            {
                case 0:  New = OpArg; break;            /* FUTEX_OP_SET */
                case 1:  New = Old + OpArg; break;      /* FUTEX_OP_ADD */
                case 2:  New = Old | OpArg; break;      /* FUTEX_OP_OR */
                case 3:  New = Old & ~OpArg; break;     /* FUTEX_OP_ANDN */
                default: New = Old ^ OpArg; break;      /* FUTEX_OP_XOR */
            }
        } while (InterlockedCompareExchange((PLONG)Word, New, Old) != Old);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        TmFutexUnlockTwo(B1, B2);
        TmFutexPutKey(&K1);
        TmFutexPutKey(&K2);
        return -TM_EFAULT;
    }

    switch (Cmp)
    {
        case 0:  CmpTrue = (Old == CmpArg); break;
        case 1:  CmpTrue = (Old != CmpArg); break;
        case 2:  CmpTrue = (Old < CmpArg); break;
        case 3:  CmpTrue = (Old <= CmpArg); break;
        case 4:  CmpTrue = (Old > CmpArg); break;
        default: CmpTrue = (Old >= CmpArg); break;
    }

    Woken = (WakeCount > 0) ? TmFutexWakeLocked(B1, &K1, TM_FUTEX_BITSET_ANY, WakeCount) : 0;
    if (CmpTrue && WakeCount2 > 0)
    {
        Woken += TmFutexWakeLocked(B2, &K2, TM_FUTEX_BITSET_ANY, WakeCount2);
    }
    TmFutexUnlockTwo(B1, B2);
    TmFutexPutKey(&K1);
    TmFutexPutKey(&K2);
    return Woken;
}

/*
 * futex(uaddr, op, val, timeout or val2, uaddr2, val3)
 */
LONG_PTR
TmLinuxSysFutex(
    _In_ PVOID UserAddress,
    _In_ ULONG Operation,
    _In_ ULONG Value,
    _In_opt_ PVOID UserTimeout,
    _In_opt_ PVOID UserAddress2,
    _In_ ULONG Value3)
{
    ULONG Command = Operation & ~(TM_FUTEX_PRIVATE_FLAG | TM_FUTEX_CLOCK_REALTIME);
    BOOLEAN Realtime = (Operation & TM_FUTEX_CLOCK_REALTIME) != 0;
    BOOLEAN Private = (Operation & TM_FUTEX_PRIVATE_FLAG) != 0;
    ULONG_PTR Address = (ULONG_PTR)UserAddress;
    ULONG64 Deadline = 0;
    BOOLEAN HasTimeout = FALSE;

    if (Address & 3)
    {
        return -TM_EINVAL;
    }
    if (Realtime && Command != TM_FUTEX_WAIT_BITSET && Command != TM_FUTEX_WAIT)
    {
        return -TM_ENOSYS;
    }

    if ((Command == TM_FUTEX_WAIT || Command == TM_FUTEX_WAIT_BITSET) && UserTimeout != NULL)
    {
        LONG64 Ts[2];

        __try
        {
            ProbeForRead(UserTimeout, sizeof(Ts), sizeof(LONG64));
            RtlCopyMemory(Ts, UserTimeout, sizeof(Ts));
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -TM_EFAULT;
        }
        if (Ts[0] < 0 || Ts[1] < 0 || Ts[1] >= 1000000000)
        {
            return -TM_EINVAL;
        }
        Deadline = (ULONG64)Ts[0] * 10000000ULL + (ULONG64)Ts[1] / 100;
        HasTimeout = TRUE;
    }

    switch (Command)
    {
        case TM_FUTEX_WAIT:
            /* The timeout is a duration (on CLOCK_MONOTONIC) */
            return TmFutexWait(Address, Private, Value, TM_FUTEX_BITSET_ANY, HasTimeout, FALSE,
                               FALSE, Deadline);

        case TM_FUTEX_WAIT_BITSET:
            /* The timeout is an absolute time on the chosen clock */
            return TmFutexWait(Address, Private, Value, Value3, HasTimeout, TRUE, Realtime, Deadline);

        case TM_FUTEX_WAKE:
            return TmFutexWake(Address, Private, (LONG)Value, TM_FUTEX_BITSET_ANY);

        case TM_FUTEX_WAKE_BITSET:
            return TmFutexWake(Address, Private, (LONG)Value, Value3);

        case TM_FUTEX_REQUEUE:
        case TM_FUTEX_CMP_REQUEUE:
            if ((ULONG_PTR)UserAddress2 & 3)
            {
                return -TM_EINVAL;
            }
            return TmFutexRequeue(Address, (ULONG_PTR)UserAddress2, Private, (LONG)Value,
                                  (LONG)(ULONG_PTR)UserTimeout,
                                  Command == TM_FUTEX_CMP_REQUEUE, Value3);

        case TM_FUTEX_WAKE_OP:
            if ((ULONG_PTR)UserAddress2 & 3)
            {
                return -TM_EINVAL;
            }
            return TmFutexWakeOp(Address, (ULONG_PTR)UserAddress2, Private, (LONG)Value,
                                 (LONG)(ULONG_PTR)UserTimeout, Value3);

        default:
            DPRINT1("TMABI LINUX: futex command %lu not supported: -ENOSYS\n", Command);
            return -TM_ENOSYS;
    }
}

#define TM_MEMBARRIER_GLOBAL                        0x001
#define TM_MEMBARRIER_GLOBAL_EXPEDITED              0x002
#define TM_MEMBARRIER_REGISTER_GLOBAL_EXPEDITED     0x004
#define TM_MEMBARRIER_PRIVATE_EXPEDITED             0x008
#define TM_MEMBARRIER_REGISTER_PRIVATE_EXPEDITED    0x010
#define TM_MEMBARRIER_PRIVATE_EXPEDITED_SYNC_CORE   0x020
#define TM_MEMBARRIER_REGISTER_SYNC_CORE            0x040
#define TM_MEMBARRIER_PRIVATE_EXPEDITED_RSEQ        0x080
#define TM_MEMBARRIER_REGISTER_RSEQ                 0x100
#define TM_MEMBARRIER_GET_REGISTRATIONS             0x200
#define TM_MEMBARRIER_FLAG_CPU                      0x001

static
VOID
TmLinuxMembarrierRseq(
    _In_ LONG CpuId)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PETHREAD Self = PsGetCurrentThread(), Thread;

    for (Thread = PsGetNextProcessThread(Process, NULL); Thread != NULL;
         Thread = PsGetNextProcessThread(Process, Thread))
    {
        if (Thread == Self || PsIsThreadTerminating(Thread))
        {
            continue;
        }
        if (CpuId >= 0 && Thread->Tcb.State == Running && Thread->Tcb.NextProcessor != (ULONG)CpuId)
        {
            continue;
        }
        TmLinuxRseqKickThread(Thread);
    }
}

static
ULONG_PTR
NTAPI
TmLinuxMembarrierIpi(
    _In_ ULONG_PTR Argument)
{
    UNREFERENCED_PARAMETER(Argument);
    KeMemoryBarrier();
    return 0;
}

LONG_PTR
TmLinuxSysMembarrier(
    _In_ LONG Command,
    _In_ ULONG Flags,
    _In_ LONG CpuId)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    LONG Registered;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    if (Flags != 0 && !(Flags == TM_MEMBARRIER_FLAG_CPU && Command == TM_MEMBARRIER_PRIVATE_EXPEDITED_RSEQ))
    {
        return -TM_EINVAL;
    }
    Registered = Data->MembarrierRegistrations;
    switch (Command)
    {
        case 0:
            return TM_MEMBARRIER_GLOBAL | TM_MEMBARRIER_GLOBAL_EXPEDITED | TM_MEMBARRIER_REGISTER_GLOBAL_EXPEDITED |
                   TM_MEMBARRIER_PRIVATE_EXPEDITED | TM_MEMBARRIER_REGISTER_PRIVATE_EXPEDITED |
                   TM_MEMBARRIER_PRIVATE_EXPEDITED_SYNC_CORE | TM_MEMBARRIER_REGISTER_SYNC_CORE |
                   TM_MEMBARRIER_PRIVATE_EXPEDITED_RSEQ | TM_MEMBARRIER_REGISTER_RSEQ |
                   TM_MEMBARRIER_GET_REGISTRATIONS;
        case TM_MEMBARRIER_REGISTER_GLOBAL_EXPEDITED:
        case TM_MEMBARRIER_REGISTER_PRIVATE_EXPEDITED:
        case TM_MEMBARRIER_REGISTER_SYNC_CORE:
        case TM_MEMBARRIER_REGISTER_RSEQ:
            InterlockedOr(&Data->MembarrierRegistrations, Command);
            return 0;
        case TM_MEMBARRIER_GET_REGISTRATIONS:
            return Registered;
        case TM_MEMBARRIER_PRIVATE_EXPEDITED:
            if (!(Registered & TM_MEMBARRIER_REGISTER_PRIVATE_EXPEDITED))
            {
                return -TM_EPERM;
            }
            break;
        case TM_MEMBARRIER_PRIVATE_EXPEDITED_SYNC_CORE:
            if (!(Registered & TM_MEMBARRIER_REGISTER_SYNC_CORE))
            {
                return -TM_EPERM;
            }
            break;
        case TM_MEMBARRIER_PRIVATE_EXPEDITED_RSEQ:
            if (!(Registered & TM_MEMBARRIER_REGISTER_RSEQ))
            {
                return -TM_EPERM;
            }
            if ((Flags & TM_MEMBARRIER_FLAG_CPU) && (CpuId < 0 || (ULONG)CpuId >= (ULONG)KeNumberProcessors))
            {
                return 0;
            }
            TmLinuxMembarrierRseq((Flags & TM_MEMBARRIER_FLAG_CPU) ? CpuId : -1);
            break;
        case TM_MEMBARRIER_GLOBAL:
        case TM_MEMBARRIER_GLOBAL_EXPEDITED:
            break;
        default:
            return -TM_EINVAL;
    }
    KeMemoryBarrier();
    KeIpiGenericCall(TmLinuxMembarrierIpi, 0);
    return 0;
}
