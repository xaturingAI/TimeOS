/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_vt.c
 * PURPOSE:         Linux personality: virtual consoles /dev/tty0../dev/tty63,
 *                  VT and KD ioctls, console switching (docs/design/linux-vt.md)
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_VT_MAX               63
#define TM_VT_MAJOR             4
#define TM_VT_TTY_GID           5

#define TM_EPERM                1
#define TM_EINTR                4
#define TM_ENXIO                6
#define TM_EFAULT               14
#define TM_EBUSY                16
#define TM_EINVAL               22
#define TM_ENOTTY               25

#define TM_VT_OPENQRY           0x5600
#define TM_VT_GETMODE           0x5601
#define TM_VT_SETMODE           0x5602
#define TM_VT_GETSTATE          0x5603
#define TM_VT_RELDISP           0x5605
#define TM_VT_ACTIVATE          0x5606
#define TM_VT_WAITACTIVE        0x5607
#define TM_VT_DISALLOCATE       0x5608
#define TM_VT_LOCKSWITCH        0x560B
#define TM_VT_UNLOCKSWITCH      0x560C
#define TM_VT_GETHIFONTMASK     0x560D
#define TM_VT_SETACTIVATE       0x560F
#define TM_VT_AUTO              0
#define TM_VT_PROCESS           1
#define TM_VT_ACKACQ            2

#define TM_KDGKBTYPE            0x4B33
#define TM_KDSETMODE            0x4B3A
#define TM_KDGETMODE            0x4B3B
#define TM_KDGKBMODE            0x4B44
#define TM_KDSKBMODE            0x4B45
#define TM_KB_101               2
#define TM_KD_TEXT              0
#define TM_KD_GRAPHICS          1
#define TM_KD_TEXT0             2
#define TM_KD_TEXT1             3
#define TM_K_XLATE              1
#define TM_K_UNICODE            3
#define TM_K_OFF                4

typedef struct _TM_VT_MODE
{
    CHAR Mode;
    CHAR Waitv;
    SHORT Relsig;
    SHORT Acqsig;
    SHORT Frsig;
} TM_VT_MODE;
C_ASSERT(sizeof(TM_VT_MODE) == 8);

typedef struct _TM_VT
{
    PVOID Tty;
    PTMFS_DENTRY Node;
    BOOLEAN Allocated;
    UCHAR KdMode;
    UCHAR KbMode;
    TM_VT_MODE Mode;
    HANDLE ModePid;
    LONG NewVt;
} TM_VT, *PTM_VT;

static TM_VT TmVt[TM_VT_MAX + 1];
static KGUARDED_MUTEX TmVtLock;
static KEVENT TmVtSwitched;
static volatile ULONG TmVtActiveNumber = 1;
static BOOLEAN TmVtNoSwitch;
static BOOLEAN TmVtReady;
static PTMFS_INODE TmVtActiveFile;
static WORK_QUEUE_ITEM TmVtHotkeyItem;
static volatile LONG TmVtHotkeyTarget;
static volatile LONG TmVtHotkeyQueued;
static ULONG64 TmVtLogged[8];

ULONG
TmLinuxVtActive(VOID)
{
    return TmVtActiveNumber;
}

BOOLEAN
TmLinuxVtHotkeysOn(VOID)
{
    UCHAR Mode;

    if (!TmVtReady)
    {
        return FALSE;
    }
    Mode = TmVt[TmVtActiveNumber].KbMode;
    return Mode == TM_K_XLATE || Mode == TM_K_UNICODE;
}

static
VOID
TmVtSetDefaultsLocked(
    _Inout_ PTM_VT Vt)
{
    Vt->KdMode = TM_KD_TEXT;
    Vt->KbMode = TM_K_UNICODE;
    RtlZeroMemory(&Vt->Mode, sizeof(Vt->Mode));
    Vt->ModePid = NULL;
    Vt->NewVt = -1;
}

static
VOID
TmVtAllocateLocked(
    _In_ ULONG Number)
{
    PTM_VT Vt = &TmVt[Number];

    if (!Vt->Allocated)
    {
        Vt->Allocated = TRUE;
        TmVtSetDefaultsLocked(Vt);
    }
    TmLinuxVtConsoleCreate(Number);
}

PVOID
TmLinuxVtTty(
    _In_ ULONG Number)
{
    return (TmVtReady && Number >= 1 && Number <= TM_VT_MAX) ? TmVt[Number].Tty : NULL;
}

BOOLEAN
TmLinuxVtShowsText(VOID)
{
    ULONG Number = TmVtActiveNumber;

    if (Number == 1 && TmLinuxVtBootTextActive())
    {
        return TRUE;
    }
    return TmVtReady && Number >= 2 && TmVt[Number].KdMode == TM_KD_TEXT && TmLinuxVtConsoleExists(Number);
}

static
BOOLEAN
TmVtInUseLocked(
    _In_ ULONG Number)
{
    return TmVt[Number].Tty != NULL && TmLinuxTtyOpenFiles(TmVt[Number].Tty) > 0;
}

static
BOOLEAN
TmVtSignal(
    _In_opt_ HANDLE Pid,
    _In_ LONG Signal)
{
    PEPROCESS Process;
    LONG_PTR Result;

    if (Pid == NULL || Signal < 0 || Signal > 64)
    {
        return FALSE;
    }
    if (!NT_SUCCESS(PsLookupProcessByProcessId(Pid, &Process)))
    {
        return FALSE;
    }
    Result = TmLinuxSendSignal(Process, (ULONG)Signal);
    ObDereferenceObject(Process);
    return Result == 0;
}

static
VOID
TmVtUpdateActiveFileLocked(VOID)
{
    CHAR Text[16];
    ULONG Length;

    if (TmVtActiveFile == NULL)
    {
        return;
    }
    Length = (ULONG)_snprintf(Text, sizeof(Text), "tty%lu\n", TmVtActiveNumber);
    ExAcquireFastMutex(&TmVtActiveFile->Lock);
    if (TmVtActiveFile->Data != NULL && TmVtActiveFile->DataCapacity >= Length)
    {
        RtlCopyMemory(TmVtActiveFile->Data, Text, Length);
        TmVtActiveFile->Size = Length;
        TmVtActiveFile->DataSize = Length;
    }
    ExReleaseFastMutex(&TmVtActiveFile->Lock);
}

static
VOID
TmVtCompleteLocked(
    _In_ ULONG Number)
{
    ULONG Old = TmVtActiveNumber;
    PTM_VT Vt = &TmVt[Number];

    TmVtAllocateLocked(Number);
    TmVtActiveNumber = Number;
    if (Vt->Mode.Mode == TM_VT_PROCESS && !TmVtSignal(Vt->ModePid, Vt->Mode.Acqsig))
    {
        TmVtSetDefaultsLocked(Vt);
    }
    TmVtUpdateActiveFileLocked();
    KePulseEvent(&TmVtSwitched, IO_NO_INCREMENT, FALSE);
#ifdef ENABLE_TM_LINUX_DRM
    TmLinuxDrmVtChanged();
#endif
    DPRINT1("TMABI LINUX: vt %lu -> %lu\n", Old, Number);
}

static
VOID
TmVtChangeLocked(
    _In_ ULONG Number)
{
    PTM_VT Current = &TmVt[TmVtActiveNumber];

    if (Number == TmVtActiveNumber || TmVtNoSwitch)
    {
        return;
    }
    if (Current->Mode.Mode == TM_VT_PROCESS)
    {
        if (TmVtSignal(Current->ModePid, Current->Mode.Relsig))
        {
            Current->NewVt = (LONG)Number;
            return;
        }
        TmVtSetDefaultsLocked(Current);
    }
    else if (Current->KdMode == TM_KD_GRAPHICS)
    {
        return;
    }
    TmVtCompleteLocked(Number);
}

static
VOID
NTAPI
TmVtHotkeyWork(
    _In_ PVOID Context)
{
    LONG Number;

    UNREFERENCED_PARAMETER(Context);
    InterlockedExchange(&TmVtHotkeyQueued, 0);
    Number = InterlockedExchange(&TmVtHotkeyTarget, 0);
    if (Number < 1 || Number > TM_VT_MAX)
    {
        return;
    }
    KeAcquireGuardedMutex(&TmVtLock);
    if (TmLinuxVtHotkeysOn())
    {
        TmVtAllocateLocked((ULONG)Number);
        TmVtChangeLocked((ULONG)Number);
    }
    KeReleaseGuardedMutex(&TmVtLock);
}

VOID
TmLinuxVtHotkey(
    _In_ ULONG Number)
{
    if (!TmVtReady || Number < 1 || Number > TM_VT_MAX)
    {
        return;
    }
    InterlockedExchange(&TmVtHotkeyTarget, (LONG)Number);
    if (InterlockedCompareExchange(&TmVtHotkeyQueued, 1, 0) == 0)
    {
        ExQueueWorkItem(&TmVtHotkeyItem, DelayedWorkQueue);
    }
}

LONG_PTR
TmLinuxVtOpen(
    _In_ ULONG Minor,
    _In_ ULONG Flags)
{
    ULONG Number;
    PVOID Tty;

    if (!TmVtReady || Minor > TM_VT_MAX)
    {
        return -TM_ENXIO;
    }
    KeAcquireGuardedMutex(&TmVtLock);
    Number = (Minor == 0) ? TmVtActiveNumber : Minor;
    TmVtAllocateLocked(Number);
    if (TmVt[Number].Tty == NULL)
    {
        TmVt[Number].Tty = TmLinuxTtyConsoleCreate(Number, TmVt[Number].Node);
    }
    Tty = TmVt[Number].Tty;
    KeReleaseGuardedMutex(&TmVtLock);
    if (Tty == NULL)
    {
        return -TM_ENXIO;
    }
    return TmLinuxTtyOpenConsole(Tty, Flags);
}

static
LONG_PTR
TmVtCopyOut(
    _In_opt_ PVOID UserArgument,
    _In_reads_bytes_(Size) const VOID *Value,
    _In_ ULONG Size)
{
    __try
    {
        ProbeForWrite(UserArgument, Size, 1);
        RtlCopyMemory(UserArgument, Value, Size);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }
    return 0;
}

static
LONG_PTR
TmVtCopyIn(
    _Out_writes_bytes_(Size) PVOID Value,
    _In_opt_ PVOID UserArgument,
    _In_ ULONG Size)
{
    __try
    {
        ProbeForRead(UserArgument, Size, 1);
        RtlCopyMemory(Value, UserArgument, Size);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }
    return 0;
}

static
LONG_PTR
TmVtWaitActive(
    _In_ ULONG Number)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    for (;;)
    {
        if (TmVtActiveNumber == Number)
        {
            return 0;
        }
        if (TmLinuxSignalPendingForCurrent())
        {
            return -TM_EINTR;
        }
        Timeout.QuadPart = -1000000LL;
        Status = KeWaitForSingleObject(&TmVtSwitched, UserRequest, UserMode, TRUE, &Timeout);
        if (Status == STATUS_ALERTED || Status == STATUS_USER_APC)
        {
            return -TM_EINTR;
        }
    }
}

static
VOID
TmVtDisallocateLocked(
    _In_ ULONG Number)
{
    if (Number > 1)
    {
        TmVt[Number].Allocated = FALSE;
        TmVtSetDefaultsLocked(&TmVt[Number]);
    }
}

static
BOOLEAN
TmVtBusyLocked(
    _In_ ULONG Number)
{
    return !TmVt[Number].Allocated || TmVtInUseLocked(Number) || Number == TmVtActiveNumber;
}

LONG_PTR
TmLinuxVtIoctl(
    _In_ ULONG Number,
    _In_ BOOLEAN Perm,
    _In_ ULONG Request,
    _In_opt_ PVOID UserArgument)
{
    ULONG_PTR Arg = (ULONG_PTR)UserArgument;
    PTM_VT Vt = &TmVt[Number];
    LONG_PTR Result = 0;
    TM_VT_MODE Mode;
    LONG Value;
    ULONG i;

    if (!TmVtReady || Number == 0 || Number > TM_VT_MAX)
    {
        return -TM_ENXIO;
    }

    switch (Request)
    {
        case TM_VT_SETMODE:
        case TM_VT_RELDISP:
        case TM_VT_ACTIVATE:
        case TM_VT_SETACTIVATE:
        case TM_VT_WAITACTIVE:
        case TM_KDSETMODE:
        case TM_KDSKBMODE:
            if (!Perm)
            {
                return -TM_EPERM;
            }
            break;
        case TM_VT_LOCKSWITCH:
        case TM_VT_UNLOCKSWITCH:
            if (!TmLinuxCapable(TM_LINUX_CAP_SYS_TTY_CONFIG))
            {
                return -TM_EPERM;
            }
            break;
        default:
            break;
    }

    switch (Request)
    {
        case TM_VT_OPENQRY:
            KeAcquireGuardedMutex(&TmVtLock);
            Value = -1;
            for (i = 1; i <= TM_VT_MAX; i++)
            {
                if (!TmVtInUseLocked(i))
                {
                    Value = (LONG)i;
                    break;
                }
            }
            KeReleaseGuardedMutex(&TmVtLock);
            return TmVtCopyOut(UserArgument, &Value, sizeof(Value));

        case TM_VT_GETMODE:
            KeAcquireGuardedMutex(&TmVtLock);
            Mode = Vt->Mode;
            KeReleaseGuardedMutex(&TmVtLock);
            return TmVtCopyOut(UserArgument, &Mode, sizeof(Mode));

        case TM_VT_SETMODE:
            Result = TmVtCopyIn(&Mode, UserArgument, sizeof(Mode));
            if (Result != 0)
            {
                return Result;
            }
            if (Mode.Mode != TM_VT_AUTO && Mode.Mode != TM_VT_PROCESS)
            {
                return -TM_EINVAL;
            }
            KeAcquireGuardedMutex(&TmVtLock);
            Mode.Frsig = 0;
            Vt->Mode = Mode;
            Vt->ModePid = PsGetCurrentProcessId();
            Vt->NewVt = -1;
            KeReleaseGuardedMutex(&TmVtLock);
            return 0;

        case TM_VT_GETSTATE:
        {
            USHORT Active, State = 1;

            KeAcquireGuardedMutex(&TmVtLock);
            Active = (USHORT)TmVtActiveNumber;
            for (i = 1; i < 16; i++)
            {
                if (TmVtInUseLocked(i))
                {
                    State |= (USHORT)(1 << i);
                }
            }
            KeReleaseGuardedMutex(&TmVtLock);
            Result = TmVtCopyOut(UserArgument, &Active, sizeof(Active));
            if (Result == 0)
            {
                Result = TmVtCopyOut((PUCHAR)UserArgument + 4, &State, sizeof(State));
            }
            return Result;
        }

        case TM_VT_RELDISP:
            KeAcquireGuardedMutex(&TmVtLock);
            if (Vt->Mode.Mode != TM_VT_PROCESS)
            {
                Result = -TM_EINVAL;
            }
            else if (Vt->NewVt < 0)
            {
                Result = (Arg == TM_VT_ACKACQ) ? 0 : -TM_EINVAL;
            }
            else if (Arg == 0)
            {
                Vt->NewVt = -1;
            }
            else
            {
                ULONG Target = (ULONG)Vt->NewVt;

                Vt->NewVt = -1;
                TmVtCompleteLocked(Target);
            }
            KeReleaseGuardedMutex(&TmVtLock);
            return Result;

        case TM_VT_ACTIVATE:
            if (Arg == 0 || Arg > TM_VT_MAX)
            {
                return -TM_ENXIO;
            }
            KeAcquireGuardedMutex(&TmVtLock);
            TmVtAllocateLocked((ULONG)Arg);
            TmVtChangeLocked((ULONG)Arg);
            KeReleaseGuardedMutex(&TmVtLock);
            return 0;

        case TM_VT_SETACTIVATE:
        {
            struct { ULONG Console; TM_VT_MODE Mode; } Set;

            C_ASSERT(sizeof(Set) == 12);
            Result = TmVtCopyIn(&Set, UserArgument, sizeof(Set));
            if (Result != 0)
            {
                return Result;
            }
            if (Set.Console == 0 || Set.Console > TM_VT_MAX)
            {
                return -TM_ENXIO;
            }
            KeAcquireGuardedMutex(&TmVtLock);
            TmVtAllocateLocked(Set.Console);
            Set.Mode.Frsig = 0;
            TmVt[Set.Console].Mode = Set.Mode;
            TmVt[Set.Console].ModePid = PsGetCurrentProcessId();
            TmVt[Set.Console].NewVt = -1;
            TmVtChangeLocked(Set.Console);
            KeReleaseGuardedMutex(&TmVtLock);
            return 0;
        }

        case TM_VT_WAITACTIVE:
            if (Arg == 0 || Arg > TM_VT_MAX)
            {
                return -TM_ENXIO;
            }
            return TmVtWaitActive((ULONG)Arg);

        case TM_VT_DISALLOCATE:
            if (Arg > TM_VT_MAX)
            {
                return -TM_ENXIO;
            }
            KeAcquireGuardedMutex(&TmVtLock);
            if (Arg == 0)
            {
                for (i = 2; i <= TM_VT_MAX; i++)
                {
                    if (!TmVtBusyLocked(i))
                    {
                        TmVtDisallocateLocked(i);
                    }
                }
            }
            else if (TmVtBusyLocked((ULONG)Arg))
            {
                Result = -TM_EBUSY;
            }
            else
            {
                TmVtDisallocateLocked((ULONG)Arg);
            }
            KeReleaseGuardedMutex(&TmVtLock);
            return Result;

        case TM_VT_LOCKSWITCH:
        case TM_VT_UNLOCKSWITCH:
            KeAcquireGuardedMutex(&TmVtLock);
            TmVtNoSwitch = (Request == TM_VT_LOCKSWITCH);
            KeReleaseGuardedMutex(&TmVtLock);
            return 0;

        case TM_VT_GETHIFONTMASK:
        {
            USHORT Mask = 0;

            return TmVtCopyOut(UserArgument, &Mask, sizeof(Mask));
        }

        case TM_KDGKBTYPE:
        {
            CHAR Type = TM_KB_101;

            return TmVtCopyOut(UserArgument, &Type, sizeof(Type));
        }

        case TM_KDGETMODE:
            Value = Vt->KdMode;
            return TmVtCopyOut(UserArgument, &Value, sizeof(Value));

        case TM_KDSETMODE:
            if (Arg == TM_KD_TEXT0 || Arg == TM_KD_TEXT1)
            {
                Arg = TM_KD_TEXT;
            }
            if (Arg != TM_KD_TEXT && Arg != TM_KD_GRAPHICS)
            {
                return -TM_EINVAL;
            }
            KeAcquireGuardedMutex(&TmVtLock);
            Vt->KdMode = (UCHAR)Arg;
            KeReleaseGuardedMutex(&TmVtLock);
            return 0;

        case TM_KDGKBMODE:
            Value = Vt->KbMode;
            return TmVtCopyOut(UserArgument, &Value, sizeof(Value));

        case TM_KDSKBMODE:
            if (Arg > TM_K_OFF)
            {
                return -TM_EINVAL;
            }
            KeAcquireGuardedMutex(&TmVtLock);
            Vt->KbMode = (UCHAR)Arg;
            KeReleaseGuardedMutex(&TmVtLock);
            if (Vt->Tty != NULL)
            {
                TmLinuxTtyConsoleFlushInput(Vt->Tty);
            }
            return 0;

        default:
            i = (((Request >> 8) & 0xff) == 0x56 ? 4 : 0) + (Request & 0xff) / 64;
            if (!(TmVtLogged[i] & (1ULL << (Request % 64))))
            {
                TmVtLogged[i] |= 1ULL << (Request % 64);
                DPRINT1("TMABI LINUX: vt ioctl 0x%lx not supported: -ENOTTY\n", Request);
            }
            return -TM_ENOTTY;
    }
}

VOID
TmLinuxVtScan(VOID)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMFS_DENTRY Dev = NULL, Node, Device;
    CHAR Name[16], Path[48], Uevent[64];
    ULONG i;

    if (TmVtReady)
    {
        return;
    }
    KeInitializeGuardedMutex(&TmVtLock);
    KeInitializeEvent(&TmVtSwitched, NotificationEvent, FALSE);
    ExInitializeWorkItem(&TmVtHotkeyItem, TmVtHotkeyWork, NULL);
    for (i = 0; i <= TM_VT_MAX; i++)
    {
        TmVtSetDefaultsLocked(&TmVt[i]);
    }
    TmVt[1].Allocated = TRUE;
    TmVtActiveNumber = 1;

    if (Superblock == NULL || Superblock->Root == NULL ||
        !NT_SUCCESS(TmfsLookupPathAnsi(Superblock->Root, "/dev", 0, &Dev)))
    {
        Dev = NULL;
    }
    for (i = 0; i <= TM_VT_MAX; i++)
    {
        _snprintf(Name, sizeof(Name), "tty%lu", i);
        if (Dev != NULL && NT_SUCCESS(TmfsCreateFile(Dev, Name, (ULONG)strlen(Name), 0620, &Node)))
        {
            Node->Inode->FileType = TMFS_FILE_CHARDEV;
            Node->Inode->DevType = TMFS_DEV_VT;
            Node->Inode->Rdev = (TM_VT_MAJOR << 8) | i;
            Node->Inode->Gid = TM_VT_TTY_GID;
            if (i != 0)
            {
                TmVt[i].Node = Node;
            }
            else
            {
                TmfsDereferenceDentry(Node);
            }
        }
        _snprintf(Path, sizeof(Path), "devices/virtual/tty/%s", Name);
        _snprintf(Uevent, sizeof(Uevent), "MAJOR=%u\nMINOR=%lu\nDEVNAME=%s\n", TM_VT_MAJOR, i, Name);
        Device = TmfsSysDevice(Path, "tty", TM_VT_MAJOR, i, FALSE, Uevent);
        if (Device != NULL)
        {
            if (i == 0)
            {
                PTMFS_DENTRY Active;

                TmfsSysTextFile(Device, "active", "tty1\n          ", 0444, 0);
                Active = TmfsLookupCachedDentry(Device, (PCHAR)"active", 6);
                if (Active != NULL)
                {
                    TmVtActiveFile = TmfsReferenceInode(Active->Inode);
                    TmfsDereferenceDentry(Active);
                }
            }
            TmfsDereferenceDentry(Device);
        }
    }
    if (Dev != NULL)
    {
        TmfsDereferenceDentry(Dev);
    }
    TmVtReady = TRUE;
    KeAcquireGuardedMutex(&TmVtLock);
    TmVtUpdateActiveFileLocked();
    KeReleaseGuardedMutex(&TmVtLock);
    DPRINT1("TMABI LINUX: vt: /dev/tty0../dev/tty%u, active 1\n", TM_VT_MAX);
}
