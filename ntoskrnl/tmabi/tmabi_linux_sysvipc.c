/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_sysvipc.c
 * PURPOSE:         Linux personality: System V semaphores (semget, semop,
 *                  semtimedop, semctl) and message queues (msgget, msgsnd,
 *                  msgrcv, msgctl). Shared memory is in tmabi_linux_shm.c.
 * PROGRAMMER:      TimeOS contributors
 *
 * Written from the semget(2), semop(2), semctl(2), msgget(2), msgop(2),
 * msgctl(2) and sysvipc(7) manual pages; layouts (struct sembuf, ipc64_perm,
 * semid64_ds, msqid64_ds, seminfo, msginfo) from the x86-64 UAPI headers,
 * values only (docs/THIRD_PARTY.md). Checked by tests/linux-abi/l32_sem_msg.c
 * on Linux 7.3 and TimeOS.
 *
 * semop applies all its operations or none; a call that cannot go on waits
 * (unless IPC_NOWAIT) until another call or semctl changes the set, the set
 * is removed (-EIDRM), the timeout of semtimedop passes (-EAGAIN) or a
 * signal arrives (-EINTR: these calls are never restarted, as on Linux).
 * SEM_UNDO adjustments are kept per process and applied when it ends; fork
 * does not inherit them, execve keeps them. Message queues keep messages in
 * order, with the msgrcv type rules (0, >0, <0, MSG_EXCEPT) and
 * MSG_NOERROR; a full queue makes msgsnd wait.
 *
 * Differences: every process is root (permissions recorded, not checked);
 * MSG_COPY is -ENOSYS (as a kernel without CONFIG_CHECKPOINT_RESTORE).
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_ENOENT       2
#define TM_EINTR        4
#define TM_E2BIG        7
#define TM_EAGAIN       11
#define TM_ENOMEM       12
#define TM_EFAULT       14
#define TM_EEXIST       17
#define TM_EINVAL       22
#define TM_EFBIG        27
#define TM_ENOSPC       28
#define TM_ERANGE       34
#define TM_ENOSYS       38
#define TM_ENOMSG       42
#define TM_EIDRM        43

#define TM_IPC_PRIVATE  0
#define TM_IPC_CREAT    01000
#define TM_IPC_EXCL     02000
#define TM_IPC_NOWAIT   04000
#define TM_IPC_RMID     0
#define TM_IPC_SET      1
#define TM_IPC_STAT     2
#define TM_IPC_INFO     3

#define TM_GETPID       11
#define TM_GETVAL       12
#define TM_GETALL       13
#define TM_GETNCNT      14
#define TM_GETZCNT      15
#define TM_SETVAL       16
#define TM_SETALL       17
#define TM_SEM_STAT     18
#define TM_SEM_INFO     19
#define TM_SEM_STAT_ANY 20
#define TM_SEM_UNDO     0x1000

#define TM_MSG_STAT     11
#define TM_MSG_INFO     12
#define TM_MSG_STAT_ANY 13
#define TM_MSG_NOERROR  010000
#define TM_MSG_EXCEPT   020000
#define TM_MSG_COPY     040000

/* Limits: Linux's defaults */
#define TM_SEMMNI       32000
#define TM_SEMMSL       32000
#define TM_SEMOPM       500
#define TM_SEMVMX       32767
#define TM_SEMAEM       32767
#define TM_MSGMNI       32000
#define TM_MSGMAX       8192
#define TM_MSGMNB       16384
#define TM_IPC_SLOTS    256         /* sets and queues at a time here */
#define TM_SEQ_MULTIPLIER 32768
#define TM_IPC_TAG      'pImT'

typedef struct _TM_IPC_PERM
{
    ULONG Key, Uid, Gid, Cuid, Cgid, Mode, Seq;
} TM_IPC_PERM;

typedef struct _TM_SEM
{
    USHORT Value;
    ULONG Pid;
    ULONG Ncnt, Zcnt;       /* waiting for more / for zero */
} TM_SEM;

typedef struct _TM_SEMSET
{
    TM_IPC_PERM Perm;
    ULONG Count;
    LONG64 Otime, Ctime;
    BOOLEAN Removed;
    TM_SEM Sems[ANYSIZE_ARRAY];
} TM_SEMSET, *PTM_SEMSET;

typedef struct _TM_UNDO
{
    LIST_ENTRY Link;
    ULONG Pid;
    ULONG SetId;
    USHORT Num;
    LONG Adjust;
} TM_UNDO, *PTM_UNDO;

typedef struct _TM_MSG
{
    LIST_ENTRY Link;
    LONG64 Type;
    ULONG Size;
    UCHAR Text[ANYSIZE_ARRAY];
} TM_MSG, *PTM_MSG;

typedef struct _TM_MSGQ
{
    TM_IPC_PERM Perm;
    LIST_ENTRY Messages;
    ULONG Count;
    ULONG Bytes;
    ULONG MaxBytes;
    ULONG Lspid, Lrpid;
    LONG64 Stime, Rtime, Ctime;
    BOOLEAN Removed;
} TM_MSGQ, *PTM_MSGQ;

static FAST_MUTEX TmIpcLock;
static KEVENT TmIpcChanged;         /* notification, pulsed on every change */
static PTM_SEMSET TmSems[TM_IPC_SLOTS];
static PTM_MSGQ TmMsgs[TM_IPC_SLOTS];
static ULONG TmIpcSeq;
static LIST_ENTRY TmUndos;

VOID
NTAPI
TmLinuxSysvIpcInitialize(VOID)
{
    ExInitializeFastMutex(&TmIpcLock);
    KeInitializeEvent(&TmIpcChanged, NotificationEvent, FALSE);
    InitializeListHead(&TmUndos);
}

static
LONG64
TmIpcNow(VOID)
{
    LARGE_INTEGER Now;

    KeQuerySystemTime(&Now);
    return Now.QuadPart / 10000000LL - 11644473600LL;
}

static
ULONG
TmIpcCurrentPid(VOID)
{
    return (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
}

static
VOID
TmIpcWake(VOID)
{
    KePulseEvent(&TmIpcChanged, IO_NO_INCREMENT, FALSE);
}

/* Wait for a change: 0, -EINTR (signal) or -EAGAIN (Deadline passed) */
static
LONG_PTR
TmIpcWait(
    _In_ ULONG64 Deadline)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    if (TmLinuxSignalPendingForCurrent())
    {
        return -TM_EINTR;
    }
    if (Deadline != 0 && KeQueryInterruptTime() >= Deadline)
    {
        return -TM_EAGAIN;
    }
    Timeout.QuadPart = -1000000LL;      /* 100 ms; a missed pulse cannot hang it */
    Status = KeWaitForSingleObject(&TmIpcChanged, UserRequest, UserMode, TRUE, &Timeout);
    if (Status == STATUS_ALERTED || Status == STATUS_USER_APC || TmLinuxSignalPendingForCurrent())
    {
        return -TM_EINTR;
    }
    return 0;
}

/* struct ipc64_perm (48 bytes) */
static
VOID
TmIpcFillPerm(
    _In_ const TM_IPC_PERM *Perm,
    _Out_writes_bytes_(48) PUCHAR Out)
{
    USHORT Seq = (USHORT)Perm->Seq;

    RtlZeroMemory(Out, 48);
    RtlCopyMemory(Out + 0, &Perm->Key, 4);
    RtlCopyMemory(Out + 4, &Perm->Uid, 4);
    RtlCopyMemory(Out + 8, &Perm->Gid, 4);
    RtlCopyMemory(Out + 12, &Perm->Cuid, 4);
    RtlCopyMemory(Out + 16, &Perm->Cgid, 4);
    RtlCopyMemory(Out + 20, &Perm->Mode, 4);
    RtlCopyMemory(Out + 24, &Seq, 2);
}

/* IPC_SET: uid, gid, mode (low 9 bits) from a user ipc64_perm */
static
LONG_PTR
TmIpcReadPermSet(
    _In_ PVOID User,
    _Out_ PULONG Uid,
    _Out_ PULONG Gid,
    _Out_ PULONG Mode)
{
    UCHAR In[48];

    if (TmLinuxCopyFromUser(In, User, sizeof(In), 8) != 0)
    {
        return -TM_EFAULT;
    }
    RtlCopyMemory(Uid, In + 4, 4);
    RtlCopyMemory(Gid, In + 8, 4);
    RtlCopyMemory(Mode, In + 20, 4);
    return 0;
}

/* ================================================================ semaphores */

static
PTM_SEMSET
TmSemFind(
    _In_ LONG Id,
    _Out_ PULONG Index)
{
    ULONG i = (ULONG)Id % TM_SEQ_MULTIPLIER;

    if (Id < 0 || i >= TM_IPC_SLOTS || TmSems[i] == NULL ||
        TmSems[i]->Perm.Seq * TM_SEQ_MULTIPLIER + i != (ULONG)Id)
    {
        return NULL;
    }
    *Index = i;
    return TmSems[i];
}

LONG_PTR
TmLinuxSysSemget(
    _In_ LONG Key,
    _In_ LONG Count,
    _In_ ULONG Flags)
{
    PTM_SEMSET Set;
    ULONG i, Free = TM_IPC_SLOTS;

    ExAcquireFastMutex(&TmIpcLock);
    if (Key != TM_IPC_PRIVATE)
    {
        for (i = 0; i < TM_IPC_SLOTS; i++)
        {
            Set = TmSems[i];
            if (Set != NULL && Set->Perm.Key == (ULONG)Key)
            {
                LONG_PTR Result = ((Flags & TM_IPC_CREAT) && (Flags & TM_IPC_EXCL)) ? -TM_EEXIST :
                                  (Count < 0 || (ULONG)Count > Set->Count) ? -TM_EINVAL :
                                  (LONG_PTR)(Set->Perm.Seq * TM_SEQ_MULTIPLIER + i);

                ExReleaseFastMutex(&TmIpcLock);
                return Result;
            }
        }
        if (!(Flags & TM_IPC_CREAT))
        {
            ExReleaseFastMutex(&TmIpcLock);
            return -TM_ENOENT;
        }
    }
    if (Count <= 0 || Count > TM_SEMMSL)
    {
        ExReleaseFastMutex(&TmIpcLock);
        return -TM_EINVAL;
    }
    for (i = 0; i < TM_IPC_SLOTS; i++)
    {
        if (TmSems[i] == NULL)
        {
            Free = i;
            break;
        }
    }
    if (Free == TM_IPC_SLOTS)
    {
        ExReleaseFastMutex(&TmIpcLock);
        return -TM_ENOSPC;
    }
    Set = ExAllocatePoolWithTag(NonPagedPool, FIELD_OFFSET(TM_SEMSET, Sems) + (SIZE_T)Count * sizeof(TM_SEM),
                                TM_IPC_TAG);
    if (Set == NULL)
    {
        ExReleaseFastMutex(&TmIpcLock);
        return -TM_ENOMEM;
    }
    RtlZeroMemory(Set, FIELD_OFFSET(TM_SEMSET, Sems) + (SIZE_T)Count * sizeof(TM_SEM));
    Set->Perm.Key = (ULONG)Key;
    Set->Perm.Mode = Flags & 0777;
    Set->Perm.Seq = TmIpcSeq++ % (0x7FFFFFFF / TM_SEQ_MULTIPLIER);
    Set->Count = (ULONG)Count;
    Set->Ctime = TmIpcNow();
    TmSems[Free] = Set;
    ExReleaseFastMutex(&TmIpcLock);
    return (LONG_PTR)(Set->Perm.Seq * TM_SEQ_MULTIPLIER + Free);
}

/* Lock held. The undo entry of (pid, set, num), made if Create */
static
PTM_UNDO
TmSemUndo(
    _In_ ULONG Pid,
    _In_ ULONG SetId,
    _In_ USHORT Num,
    _In_ BOOLEAN Create)
{
    PLIST_ENTRY Entry;
    PTM_UNDO Undo;

    for (Entry = TmUndos.Flink; Entry != &TmUndos; Entry = Entry->Flink)
    {
        Undo = CONTAINING_RECORD(Entry, TM_UNDO, Link);
        if (Undo->Pid == Pid && Undo->SetId == SetId && Undo->Num == Num)
        {
            return Undo;
        }
    }
    if (!Create)
    {
        return NULL;
    }
    Undo = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_UNDO), TM_IPC_TAG);
    if (Undo != NULL)
    {
        Undo->Pid = Pid;
        Undo->SetId = SetId;
        Undo->Num = Num;
        Undo->Adjust = 0;
        InsertTailList(&TmUndos, &Undo->Link);
    }
    return Undo;
}

/* Lock held. Drop the undo entries of a set (removed), or of one semaphore
 * (SETVAL/SETALL reset them, as on Linux): Num 0xFFFF for all */
static
VOID
TmSemDropUndos(
    _In_ ULONG SetId,
    _In_ ULONG Num)
{
    PLIST_ENTRY Entry, Next;

    for (Entry = TmUndos.Flink; Entry != &TmUndos; Entry = Next)
    {
        PTM_UNDO Undo = CONTAINING_RECORD(Entry, TM_UNDO, Link);

        Next = Entry->Flink;
        if (Undo->SetId == SetId && (Num == 0xFFFF || Undo->Num == Num))
        {
            RemoveEntryList(&Undo->Link);
            ExFreePoolWithTag(Undo, TM_IPC_TAG);
        }
    }
}

typedef struct _TM_SEMBUF
{
    USHORT Num;
    SHORT Op;
    SHORT Flags;
} TM_SEMBUF;

/*
 * Lock held. Can all operations go now? 0: done; -EAGAIN: must wait (the
 * semaphore to wait on in *Blocker, and whether for zero); other errors.
 */
static
LONG_PTR
TmSemTry(
    _Inout_ PTM_SEMSET Set,
    _In_ ULONG SetId,
    _In_reads_(Count) const TM_SEMBUF *Ops,
    _In_ ULONG Count,
    _Out_ PULONG Blocker,
    _Out_ PBOOLEAN ForZero)
{
    LONG Values[64];
    ULONG Pid = TmIpcCurrentPid(), i;
    BOOLEAN Small = (Set->Count <= RTL_NUMBER_OF(Values));
    PLONG Work = Values;

    if (!Small)
    {
        Work = ExAllocatePoolWithTag(NonPagedPool, Set->Count * sizeof(LONG), TM_IPC_TAG);
        if (Work == NULL)
        {
            return -TM_ENOMEM;
        }
    }
    for (i = 0; i < Set->Count; i++)
    {
        Work[i] = Set->Sems[i].Value;
    }
    for (i = 0; i < Count; i++)
    {
        LONG Value = Work[Ops[i].Num] + Ops[i].Op;

        if (Ops[i].Op == 0 && Work[Ops[i].Num] != 0)
        {
            *Blocker = Ops[i].Num;
            *ForZero = TRUE;
            if (!Small) ExFreePoolWithTag(Work, TM_IPC_TAG);
            return -TM_EAGAIN;
        }
        if (Value < 0)
        {
            *Blocker = Ops[i].Num;
            *ForZero = FALSE;
            if (!Small) ExFreePoolWithTag(Work, TM_IPC_TAG);
            return -TM_EAGAIN;
        }
        if (Value > TM_SEMVMX)
        {
            if (!Small) ExFreePoolWithTag(Work, TM_IPC_TAG);
            return -TM_ERANGE;
        }
        Work[Ops[i].Num] = Value;
    }
    /* All can go: apply, with undo bookkeeping */
    for (i = 0; i < Count; i++)
    {
        if (Ops[i].Op != 0 && (Ops[i].Flags & TM_SEM_UNDO))
        {
            PTM_UNDO Undo = TmSemUndo(Pid, SetId, Ops[i].Num, TRUE);

            if (Undo == NULL)
            {
                if (!Small) ExFreePoolWithTag(Work, TM_IPC_TAG);
                return -TM_ENOMEM;
            }
            Undo->Adjust -= Ops[i].Op;
        }
    }
    for (i = 0; i < Set->Count; i++)
    {
        Set->Sems[i].Value = (USHORT)Work[i];
    }
    for (i = 0; i < Count; i++)
    {
        Set->Sems[Ops[i].Num].Pid = Pid;
    }
    Set->Otime = TmIpcNow();
    if (!Small) ExFreePoolWithTag(Work, TM_IPC_TAG);
    return 0;
}

/* semop and semtimedop (Timeout NULL: wait as long as needed) */
LONG_PTR
TmLinuxSysSemtimedop(
    _In_ LONG Id,
    _In_ PVOID UserOps,
    _In_ ULONG Count,
    _In_opt_ PVOID UserTimeout)
{
    TM_SEMBUF Small[16], *Ops = Small;
    ULONG64 Deadline = 0;
    PTM_SEMSET Set;
    ULONG Index, i, Blocker;
    BOOLEAN ForZero, NoWait = FALSE;
    LONG_PTR Result;

    if (Count == 0 || Count > TM_SEMOPM)
    {
        return (Count == 0) ? -TM_EINVAL : -TM_E2BIG;
    }
    if (Count > RTL_NUMBER_OF(Small))
    {
        Ops = ExAllocatePoolWithTag(PagedPool, Count * sizeof(TM_SEMBUF), TM_IPC_TAG);
        if (Ops == NULL)
        {
            return -TM_ENOMEM;
        }
    }
    if (TmLinuxCopyFromUser(Ops, UserOps, Count * sizeof(TM_SEMBUF), 2) != 0)
    {
        Result = -TM_EFAULT;
        goto Done;
    }
    if (UserTimeout != NULL)
    {
        LONG64 Ts[2];

        if (TmLinuxCopyFromUser(Ts, UserTimeout, sizeof(Ts), 8) != 0)
        {
            Result = -TM_EFAULT;
            goto Done;
        }
        if (Ts[0] < 0 || Ts[1] < 0 || Ts[1] >= 1000000000)
        {
            Result = -TM_EINVAL;
            goto Done;
        }
        Deadline = KeQueryInterruptTime() + (ULONG64)Ts[0] * 10000000ULL + (ULONG64)Ts[1] / 100;
        if (Deadline == 0) Deadline = 1;
    }
    for (i = 0; i < Count; i++)
    {
        if (Ops[i].Flags & TM_IPC_NOWAIT)
        {
            NoWait = TRUE;
        }
    }

    for (;;)
    {
        ExAcquireFastMutex(&TmIpcLock);
        Set = TmSemFind(Id, &Index);
        if (Set == NULL)
        {
            ExReleaseFastMutex(&TmIpcLock);
            Result = -TM_EINVAL;
            break;
        }
        for (i = 0; i < Count; i++)
        {
            if (Ops[i].Num >= Set->Count)
            {
                break;
            }
        }
        if (i != Count)
        {
            ExReleaseFastMutex(&TmIpcLock);
            Result = -TM_EFBIG;
            break;
        }
        Result = TmSemTry(Set, (ULONG)Id, Ops, Count, &Blocker, &ForZero);
        if (Result != -TM_EAGAIN || NoWait)
        {
            ExReleaseFastMutex(&TmIpcLock);
            if (Result == 0)
            {
                TmIpcWake();
            }
            break;
        }
        /* Waiting: counted for GETNCNT / GETZCNT */
        if (ForZero) Set->Sems[Blocker].Zcnt++; else Set->Sems[Blocker].Ncnt++;
        ExReleaseFastMutex(&TmIpcLock);
        Result = TmIpcWait(Deadline);
        ExAcquireFastMutex(&TmIpcLock);
        Set = TmSemFind(Id, &Index);
        if (Set != NULL)
        {
            if (ForZero) Set->Sems[Blocker].Zcnt--; else Set->Sems[Blocker].Ncnt--;
        }
        ExReleaseFastMutex(&TmIpcLock);
        if (Set == NULL)
        {
            Result = -TM_EIDRM;     /* removed while we waited */
            break;
        }
        if (Result != 0)
        {
            break;
        }
    }
Done:
    if (Ops != Small)
    {
        ExFreePoolWithTag(Ops, TM_IPC_TAG);
    }
    return Result;
}

/* struct semid64_ds, x86-64: perm(48), otime, unused, ctime, unused, nsems, unused x2 (104) */
static
VOID
TmSemFillDs(
    _In_ PTM_SEMSET Set,
    _Out_writes_bytes_(104) PUCHAR Ds)
{
    ULONG64 Nsems = Set->Count;

    RtlZeroMemory(Ds, 104);
    TmIpcFillPerm(&Set->Perm, Ds);
    RtlCopyMemory(Ds + 48, &Set->Otime, 8);
    RtlCopyMemory(Ds + 64, &Set->Ctime, 8);
    RtlCopyMemory(Ds + 80, &Nsems, 8);
}

/* SETVAL, SETALL, IPC_RMID free and wake under the lock's release */
LONG_PTR
TmLinuxSysSemctl(
    _In_ LONG Id,
    _In_ LONG Num,
    _In_ LONG Command,
    _In_ ULONG_PTR Argument)
{
    PTM_SEMSET Set;
    ULONG Index, i;
    UCHAR Ds[104];
    LONG_PTR Result = 0;
    PUSHORT All = NULL;
    PTM_SEMSET Gone = NULL;

    Command &= ~0x100;      /* IPC_64 */
    switch (Command)
    {
        case TM_IPC_INFO:
        case TM_SEM_INFO:
        {
            /* struct seminfo: semmap, semmni, semmns, semmnu, semmsl, semopm,
             * semume, semusz, semvmx, semaem (SEM_INFO: semusz = sets in
             * use, semaem = semaphores in use) */
            LONG Info[10] = { TM_SEMMNI, TM_SEMMNI, TM_SEMMNI * TM_SEMMSL, TM_SEMMNI * TM_SEMMSL, TM_SEMMSL,
                              TM_SEMOPM, TM_SEMOPM, 16, TM_SEMVMX, TM_SEMAEM };
            LONG Highest = 0, Sets = 0, Sems = 0;

            ExAcquireFastMutex(&TmIpcLock);
            for (i = 0; i < TM_IPC_SLOTS; i++)
            {
                if (TmSems[i] != NULL)
                {
                    Highest = (LONG)i;
                    Sets++;
                    Sems += (LONG)TmSems[i]->Count;
                }
            }
            ExReleaseFastMutex(&TmIpcLock);
            if (Command == TM_SEM_INFO)
            {
                Info[7] = Sets;
                Info[9] = Sems;
            }
            Result = TmLinuxCopyToUser((PVOID)Argument, Info, sizeof(Info), 4);
            return (Result == 0) ? Highest : Result;
        }

        case TM_SEM_STAT:
        case TM_SEM_STAT_ANY:
            ExAcquireFastMutex(&TmIpcLock);
            if (Id < 0 || Id >= TM_IPC_SLOTS || TmSems[Id] == NULL)
            {
                ExReleaseFastMutex(&TmIpcLock);
                return -TM_EINVAL;
            }
            TmSemFillDs(TmSems[Id], Ds);
            Result = (LONG_PTR)(TmSems[Id]->Perm.Seq * TM_SEQ_MULTIPLIER + (ULONG)Id);
            ExReleaseFastMutex(&TmIpcLock);
            {
                LONG_PTR Copy = TmLinuxCopyToUser((PVOID)Argument, Ds, sizeof(Ds), 8);
                return (Copy == 0) ? Result : Copy;
            }
    }

    if (Command == TM_SETALL)
    {
        /* The values first, outside the lock */
        ExAcquireFastMutex(&TmIpcLock);
        Set = TmSemFind(Id, &Index);
        i = (Set != NULL) ? Set->Count : 0;
        ExReleaseFastMutex(&TmIpcLock);
        if (Set == NULL)
        {
            return -TM_EINVAL;
        }
        All = ExAllocatePoolWithTag(PagedPool, i * sizeof(USHORT), TM_IPC_TAG);
        if (All == NULL)
        {
            return -TM_ENOMEM;
        }
        if (TmLinuxCopyFromUser(All, (PVOID)Argument, i * sizeof(USHORT), 2) != 0)
        {
            ExFreePoolWithTag(All, TM_IPC_TAG);
            return -TM_EFAULT;
        }
    }
    if (Command == TM_GETALL)
    {
        ExAcquireFastMutex(&TmIpcLock);
        Set = TmSemFind(Id, &Index);
        i = (Set != NULL) ? Set->Count : 0;
        ExReleaseFastMutex(&TmIpcLock);
        if (Set == NULL)
        {
            return -TM_EINVAL;
        }
        All = ExAllocatePoolWithTag(PagedPool, i * sizeof(USHORT), TM_IPC_TAG);
        if (All == NULL)
        {
            return -TM_ENOMEM;
        }
    }

    ExAcquireFastMutex(&TmIpcLock);
    Set = TmSemFind(Id, &Index);
    if (Set == NULL)
    {
        ExReleaseFastMutex(&TmIpcLock);
        if (All != NULL) ExFreePoolWithTag(All, TM_IPC_TAG);
        return -TM_EINVAL;
    }
    switch (Command)
    {
        case TM_IPC_STAT:
            TmSemFillDs(Set, Ds);
            break;
        case TM_IPC_SET:
            break;      /* below, without the lock (user copy) */
        case TM_IPC_RMID:
            TmSems[Index] = NULL;
            TmSemDropUndos((ULONG)Id, 0xFFFF);
            Gone = Set;
            break;
        case TM_GETVAL:
        case TM_GETPID:
        case TM_GETNCNT:
        case TM_GETZCNT:
        case TM_SETVAL:
            if (Num < 0 || (ULONG)Num >= Set->Count)
            {
                Result = -TM_EINVAL;
                break;
            }
            if (Command == TM_GETVAL) Result = Set->Sems[Num].Value;
            else if (Command == TM_GETPID) Result = Set->Sems[Num].Pid;
            else if (Command == TM_GETNCNT) Result = Set->Sems[Num].Ncnt;
            else if (Command == TM_GETZCNT) Result = Set->Sems[Num].Zcnt;
            else
            {
                LONG Value = (LONG)Argument;

                if (Value < 0 || Value > TM_SEMVMX)
                {
                    Result = -TM_ERANGE;
                    break;
                }
                Set->Sems[Num].Value = (USHORT)Value;
                Set->Sems[Num].Pid = TmIpcCurrentPid();
                Set->Ctime = TmIpcNow();
                TmSemDropUndos((ULONG)Id, (ULONG)Num);
            }
            break;
        case TM_GETALL:
            for (i = 0; i < Set->Count; i++)
            {
                All[i] = Set->Sems[i].Value;
            }
            break;
        case TM_SETALL:
            for (i = 0; i < Set->Count; i++)
            {
                if (All[i] > TM_SEMVMX)
                {
                    Result = -TM_ERANGE;
                    break;
                }
            }
            if (Result == 0)
            {
                for (i = 0; i < Set->Count; i++)
                {
                    Set->Sems[i].Value = All[i];
                    Set->Sems[i].Pid = TmIpcCurrentPid();
                }
                Set->Ctime = TmIpcNow();
                TmSemDropUndos((ULONG)Id, 0xFFFF);
            }
            break;
        default:
            Result = -TM_EINVAL;
            break;
    }
    i = Set->Count;
    ExReleaseFastMutex(&TmIpcLock);

    if (Command == TM_IPC_STAT && Result == 0)
    {
        Result = TmLinuxCopyToUser((PVOID)Argument, Ds, sizeof(Ds), 8);
    }
    else if (Command == TM_IPC_SET)
    {
        ULONG Uid, Gid, Mode;

        Result = TmIpcReadPermSet((PVOID)Argument, &Uid, &Gid, &Mode);
        if (Result == 0)
        {
            ExAcquireFastMutex(&TmIpcLock);
            Set = TmSemFind(Id, &Index);
            if (Set != NULL)
            {
                Set->Perm.Uid = Uid;
                Set->Perm.Gid = Gid;
                Set->Perm.Mode = Mode & 0777;
                Set->Ctime = TmIpcNow();
            }
            ExReleaseFastMutex(&TmIpcLock);
            Result = (Set != NULL) ? 0 : -TM_EINVAL;
        }
    }
    else if (Command == TM_GETALL && Result == 0)
    {
        Result = TmLinuxCopyToUser((PVOID)Argument, All, i * sizeof(USHORT), 2);
    }
    if (All != NULL)
    {
        ExFreePoolWithTag(All, TM_IPC_TAG);
    }
    if (Gone != NULL)
    {
        ExFreePoolWithTag(Gone, TM_IPC_TAG);
    }
    if (Command == TM_IPC_RMID || Command == TM_SETVAL || Command == TM_SETALL)
    {
        TmIpcWake();    /* waiters look again (or learn of the removal) */
    }
    return Result;
}

/* A process ended: its SEM_UNDO adjustments are applied (clamped at 0 and
 * SEMVMX, as Linux does) */
VOID
TmLinuxSysvIpcExit(
    _In_ ULONG Pid)
{
    PLIST_ENTRY Entry, Next;
    BOOLEAN Changed = FALSE;

    if (TmUndos.Flink == NULL)
    {
        return;
    }
    ExAcquireFastMutex(&TmIpcLock);
    for (Entry = TmUndos.Flink; Entry != &TmUndos; Entry = Next)
    {
        PTM_UNDO Undo = CONTAINING_RECORD(Entry, TM_UNDO, Link);
        ULONG Index;
        PTM_SEMSET Set;

        Next = Entry->Flink;
        if (Undo->Pid != Pid)
        {
            continue;
        }
        Set = TmSemFind((LONG)Undo->SetId, &Index);
        if (Set != NULL && Undo->Num < Set->Count && Undo->Adjust != 0)
        {
            LONG Value = (LONG)Set->Sems[Undo->Num].Value + Undo->Adjust;

            Set->Sems[Undo->Num].Value = (USHORT)max(0, min(Value, TM_SEMVMX));
            Set->Sems[Undo->Num].Pid = Pid;
            Changed = TRUE;
        }
        RemoveEntryList(&Undo->Link);
        ExFreePoolWithTag(Undo, TM_IPC_TAG);
    }
    ExReleaseFastMutex(&TmIpcLock);
    if (Changed)
    {
        TmIpcWake();
    }
}

/* ============================================================ message queues */

static
PTM_MSGQ
TmMsgFind(
    _In_ LONG Id,
    _Out_ PULONG Index)
{
    ULONG i = (ULONG)Id % TM_SEQ_MULTIPLIER;

    if (Id < 0 || i >= TM_IPC_SLOTS || TmMsgs[i] == NULL ||
        TmMsgs[i]->Perm.Seq * TM_SEQ_MULTIPLIER + i != (ULONG)Id)
    {
        return NULL;
    }
    *Index = i;
    return TmMsgs[i];
}

LONG_PTR
TmLinuxSysMsgget(
    _In_ LONG Key,
    _In_ ULONG Flags)
{
    PTM_MSGQ Queue;
    ULONG i, Free = TM_IPC_SLOTS;

    ExAcquireFastMutex(&TmIpcLock);
    if (Key != TM_IPC_PRIVATE)
    {
        for (i = 0; i < TM_IPC_SLOTS; i++)
        {
            Queue = TmMsgs[i];
            if (Queue != NULL && Queue->Perm.Key == (ULONG)Key)
            {
                LONG_PTR Result = ((Flags & TM_IPC_CREAT) && (Flags & TM_IPC_EXCL)) ? -TM_EEXIST :
                                  (LONG_PTR)(Queue->Perm.Seq * TM_SEQ_MULTIPLIER + i);

                ExReleaseFastMutex(&TmIpcLock);
                return Result;
            }
        }
        if (!(Flags & TM_IPC_CREAT))
        {
            ExReleaseFastMutex(&TmIpcLock);
            return -TM_ENOENT;
        }
    }
    for (i = 0; i < TM_IPC_SLOTS; i++)
    {
        if (TmMsgs[i] == NULL)
        {
            Free = i;
            break;
        }
    }
    Queue = (Free != TM_IPC_SLOTS) ? ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_MSGQ), TM_IPC_TAG) : NULL;
    if (Queue == NULL)
    {
        ExReleaseFastMutex(&TmIpcLock);
        return (Free == TM_IPC_SLOTS) ? -TM_ENOSPC : -TM_ENOMEM;
    }
    RtlZeroMemory(Queue, sizeof(*Queue));
    Queue->Perm.Key = (ULONG)Key;
    Queue->Perm.Mode = Flags & 0777;
    Queue->Perm.Seq = TmIpcSeq++ % (0x7FFFFFFF / TM_SEQ_MULTIPLIER);
    InitializeListHead(&Queue->Messages);
    Queue->MaxBytes = TM_MSGMNB;
    Queue->Ctime = TmIpcNow();
    TmMsgs[Free] = Queue;
    ExReleaseFastMutex(&TmIpcLock);
    return (LONG_PTR)(Queue->Perm.Seq * TM_SEQ_MULTIPLIER + Free);
}

LONG_PTR
TmLinuxSysMsgsnd(
    _In_ LONG Id,
    _In_ PVOID UserMessage,
    _In_ SIZE_T Size,
    _In_ ULONG Flags)
{
    PTM_MSG Message;
    PTM_MSGQ Queue;
    ULONG Index;
    LONG_PTR Result;

    if (Size > TM_MSGMAX)
    {
        return -TM_EINVAL;
    }
    Message = ExAllocatePoolWithTag(NonPagedPool, FIELD_OFFSET(TM_MSG, Text) + Size + 1, TM_IPC_TAG);
    if (Message == NULL)
    {
        return -TM_ENOMEM;
    }
    if (TmLinuxCopyFromUser(&Message->Type, UserMessage, sizeof(LONG64), 8) != 0 ||
        (Size != 0 && TmLinuxCopyFromUser(Message->Text, (PUCHAR)UserMessage + sizeof(LONG64), Size, 1) != 0))
    {
        ExFreePoolWithTag(Message, TM_IPC_TAG);
        return -TM_EFAULT;
    }
    if (Message->Type < 1)
    {
        ExFreePoolWithTag(Message, TM_IPC_TAG);
        return -TM_EINVAL;
    }
    Message->Size = (ULONG)Size;
    for (;;)
    {
        ExAcquireFastMutex(&TmIpcLock);
        Queue = TmMsgFind(Id, &Index);
        if (Queue == NULL)
        {
            ExReleaseFastMutex(&TmIpcLock);
            ExFreePoolWithTag(Message, TM_IPC_TAG);
            return -TM_EINVAL;
        }
        if (Queue->Bytes + Size <= Queue->MaxBytes && Queue->Count < Queue->MaxBytes)
        {
            InsertTailList(&Queue->Messages, &Message->Link);
            Queue->Count++;
            Queue->Bytes += (ULONG)Size;
            Queue->Lspid = TmIpcCurrentPid();
            Queue->Stime = TmIpcNow();
            ExReleaseFastMutex(&TmIpcLock);
            TmIpcWake();
            return 0;
        }
        ExReleaseFastMutex(&TmIpcLock);
        if (Flags & TM_IPC_NOWAIT)
        {
            ExFreePoolWithTag(Message, TM_IPC_TAG);
            return -TM_EAGAIN;
        }
        Result = TmIpcWait(0);
        if (Result != 0)
        {
            ExFreePoolWithTag(Message, TM_IPC_TAG);
            return Result;
        }
        ExAcquireFastMutex(&TmIpcLock);
        Queue = TmMsgFind(Id, &Index);
        ExReleaseFastMutex(&TmIpcLock);
        if (Queue == NULL)
        {
            ExFreePoolWithTag(Message, TM_IPC_TAG);
            return -TM_EIDRM;
        }
    }
}

/* Lock held. The message msgrcv takes, by its type rules */
static
PTM_MSG
TmMsgPick(
    _In_ PTM_MSGQ Queue,
    _In_ LONG64 Type,
    _In_ ULONG Flags)
{
    PLIST_ENTRY Entry;
    PTM_MSG Best = NULL;

    for (Entry = Queue->Messages.Flink; Entry != &Queue->Messages; Entry = Entry->Flink)
    {
        PTM_MSG Message = CONTAINING_RECORD(Entry, TM_MSG, Link);

        if (Type == 0)
        {
            return Message;
        }
        if (Type > 0)
        {
            if ((Flags & TM_MSG_EXCEPT) ? (Message->Type != Type) : (Message->Type == Type))
            {
                return Message;
            }
        }
        else if (Message->Type <= -Type && (Best == NULL || Message->Type < Best->Type))
        {
            Best = Message;     /* the lowest type up to |Type|, first of equals */
        }
    }
    return Best;
}

LONG_PTR
TmLinuxSysMsgrcv(
    _In_ LONG Id,
    _In_ PVOID UserMessage,
    _In_ SIZE_T Size,
    _In_ LONG64 Type,
    _In_ ULONG Flags)
{
    PTM_MSGQ Queue;
    PTM_MSG Message;
    ULONG Index, Copy;
    LONG_PTR Result;

    if (Flags & TM_MSG_COPY)
    {
        return -TM_ENOSYS;
    }
    if ((LONG64)Size < 0)
    {
        return -TM_EINVAL;
    }
    for (;;)
    {
        ExAcquireFastMutex(&TmIpcLock);
        Queue = TmMsgFind(Id, &Index);
        if (Queue == NULL)
        {
            ExReleaseFastMutex(&TmIpcLock);
            return -TM_EINVAL;
        }
        Message = TmMsgPick(Queue, Type, Flags);
        if (Message != NULL)
        {
            if (Message->Size > Size && !(Flags & TM_MSG_NOERROR))
            {
                ExReleaseFastMutex(&TmIpcLock);
                return -TM_E2BIG;
            }
            RemoveEntryList(&Message->Link);
            Queue->Count--;
            Queue->Bytes -= Message->Size;
            Queue->Lrpid = TmIpcCurrentPid();
            Queue->Rtime = TmIpcNow();
            ExReleaseFastMutex(&TmIpcLock);
            TmIpcWake();
            /* The type, then the text (cut to Size with MSG_NOERROR) */
            Copy = (ULONG)min((SIZE_T)Message->Size, Size);
            Result = TmLinuxCopyToUser(UserMessage, &Message->Type, sizeof(LONG64), 8);
            if (Result == 0 && Copy != 0)
            {
                Result = TmLinuxCopyToUser((PUCHAR)UserMessage + sizeof(LONG64), Message->Text, Copy, 1);
            }
            ExFreePoolWithTag(Message, TM_IPC_TAG);
            return (Result == 0) ? (LONG_PTR)Copy : Result;
        }
        ExReleaseFastMutex(&TmIpcLock);
        if (Flags & TM_IPC_NOWAIT)
        {
            return -TM_ENOMSG;
        }
        Result = TmIpcWait(0);
        if (Result != 0)
        {
            return Result;
        }
        ExAcquireFastMutex(&TmIpcLock);
        Queue = TmMsgFind(Id, &Index);
        ExReleaseFastMutex(&TmIpcLock);
        if (Queue == NULL)
        {
            return -TM_EIDRM;
        }
    }
}

/* struct msqid64_ds, x86-64: perm(48), stime, rtime, ctime, cbytes, qnum,
 * qbytes, lspid, lrpid (int), unused x2 (120) */
static
VOID
TmMsgFillDs(
    _In_ PTM_MSGQ Queue,
    _Out_writes_bytes_(120) PUCHAR Ds)
{
    ULONG64 Cbytes = Queue->Bytes, Qnum = Queue->Count, Qbytes = Queue->MaxBytes;

    RtlZeroMemory(Ds, 120);
    TmIpcFillPerm(&Queue->Perm, Ds);
    RtlCopyMemory(Ds + 48, &Queue->Stime, 8);
    RtlCopyMemory(Ds + 56, &Queue->Rtime, 8);
    RtlCopyMemory(Ds + 64, &Queue->Ctime, 8);
    RtlCopyMemory(Ds + 72, &Cbytes, 8);
    RtlCopyMemory(Ds + 80, &Qnum, 8);
    RtlCopyMemory(Ds + 88, &Qbytes, 8);
    RtlCopyMemory(Ds + 96, &Queue->Lspid, 4);
    RtlCopyMemory(Ds + 100, &Queue->Lrpid, 4);
}

LONG_PTR
TmLinuxSysMsgctl(
    _In_ LONG Id,
    _In_ LONG Command,
    _In_opt_ PVOID UserBuffer)
{
    PTM_MSGQ Queue, Gone = NULL;
    ULONG Index, i;
    UCHAR Ds[120];
    LONG_PTR Result = 0;

    Command &= ~0x100;      /* IPC_64 */
    switch (Command)
    {
        case TM_IPC_INFO:
        case TM_MSG_INFO:
        {
            /* struct msginfo: msgpool, msgmap, msgmax, msgmnb, msgmni,
             * msgssz, msgtql (int), msgseg (unsigned short). MSG_INFO:
             * msgpool = queues in use, msgmap = messages, msgtql = bytes */
            LONG Info[8] = { TM_MSGMNI * TM_MSGMNB / 1024, TM_MSGMNB, TM_MSGMAX, TM_MSGMNB, TM_MSGMNI, 16,
                             TM_MSGMNB, 0xFFFF };
            LONG Highest = 0, Queues = 0, Messages = 0, Bytes = 0;

            ExAcquireFastMutex(&TmIpcLock);
            for (i = 0; i < TM_IPC_SLOTS; i++)
            {
                if (TmMsgs[i] != NULL)
                {
                    Highest = (LONG)i;
                    Queues++;
                    Messages += (LONG)TmMsgs[i]->Count;
                    Bytes += (LONG)TmMsgs[i]->Bytes;
                }
            }
            ExReleaseFastMutex(&TmIpcLock);
            if (Command == TM_MSG_INFO)
            {
                Info[0] = Queues;
                Info[1] = Messages;
                Info[6] = Bytes;
            }
            Result = TmLinuxCopyToUser(UserBuffer, Info, sizeof(Info), 4);
            return (Result == 0) ? Highest : Result;
        }

        case TM_MSG_STAT:
        case TM_MSG_STAT_ANY:
            ExAcquireFastMutex(&TmIpcLock);
            if (Id < 0 || Id >= TM_IPC_SLOTS || TmMsgs[Id] == NULL)
            {
                ExReleaseFastMutex(&TmIpcLock);
                return -TM_EINVAL;
            }
            TmMsgFillDs(TmMsgs[Id], Ds);
            Result = (LONG_PTR)(TmMsgs[Id]->Perm.Seq * TM_SEQ_MULTIPLIER + (ULONG)Id);
            ExReleaseFastMutex(&TmIpcLock);
            {
                LONG_PTR Copy = TmLinuxCopyToUser(UserBuffer, Ds, sizeof(Ds), 8);
                return (Copy == 0) ? Result : Copy;
            }

        case TM_IPC_STAT:
            ExAcquireFastMutex(&TmIpcLock);
            Queue = TmMsgFind(Id, &Index);
            if (Queue != NULL)
            {
                TmMsgFillDs(Queue, Ds);
            }
            ExReleaseFastMutex(&TmIpcLock);
            return (Queue != NULL) ? TmLinuxCopyToUser(UserBuffer, Ds, sizeof(Ds), 8) : -TM_EINVAL;

        case TM_IPC_SET:
        {
            ULONG Uid, Gid, Mode;
            ULONG64 Qbytes;

            if (TmLinuxCopyFromUser(Ds, UserBuffer, sizeof(Ds), 8) != 0)
            {
                return -TM_EFAULT;
            }
            RtlCopyMemory(&Uid, Ds + 4, 4);
            RtlCopyMemory(&Gid, Ds + 8, 4);
            RtlCopyMemory(&Mode, Ds + 20, 4);
            RtlCopyMemory(&Qbytes, Ds + 88, 8);
            ExAcquireFastMutex(&TmIpcLock);
            Queue = TmMsgFind(Id, &Index);
            if (Queue != NULL)
            {
                /* Raising msg_qbytes past MSGMNB needs CAP_SYS_RESOURCE: root has it */
                Queue->Perm.Uid = Uid;
                Queue->Perm.Gid = Gid;
                Queue->Perm.Mode = Mode & 0777;
                Queue->MaxBytes = (ULONG)min(Qbytes, 0x7FFFFFFFULL);
                Queue->Ctime = TmIpcNow();
            }
            ExReleaseFastMutex(&TmIpcLock);
            TmIpcWake();
            return (Queue != NULL) ? 0 : -TM_EINVAL;
        }

        case TM_IPC_RMID:
            ExAcquireFastMutex(&TmIpcLock);
            Queue = TmMsgFind(Id, &Index);
            if (Queue != NULL)
            {
                TmMsgs[Index] = NULL;
                Gone = Queue;
            }
            ExReleaseFastMutex(&TmIpcLock);
            if (Gone == NULL)
            {
                return -TM_EINVAL;
            }
            while (!IsListEmpty(&Gone->Messages))
            {
                ExFreePoolWithTag(CONTAINING_RECORD(RemoveHeadList(&Gone->Messages), TM_MSG, Link), TM_IPC_TAG);
            }
            ExFreePoolWithTag(Gone, TM_IPC_TAG);
            TmIpcWake();    /* waiters learn of it: -EIDRM */
            return 0;

        default:
            return -TM_EINVAL;
    }
}
