/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_input.c
 * PURPOSE:         Linux personality: evdev input devices (/dev/input/eventN)
 *                  fed from kbdclass and mouclass (docs/design/linux-evdev.md)
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include <ntddkbd.h>
#include <ntddmou.h>
#include <drivers/tminput.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_INPUT_TAG        'nImT'
#define TM_INPUT_MAX        16
#define TM_INPUT_QUEUE      64
#define TM_INPUT_MAJOR      13
#define TM_INPUT_MINOR_BASE 64

#define TM_EPERM            1
#define TM_EFAULT           14
#define TM_EBUSY            16
#define TM_ENODEV           19
#define TM_EINVAL           22
#define TM_EMFILE           24
#define TM_ENOMEM           12
#define TM_ENOSYS           38
#define TM_ENOENT           2
#define TM_EAGAIN           11
#define TM_EINTR            4
#define TM_O_NONBLOCK       0x800
#define TM_O_CLOEXEC        0x80000

#define TM_POLLIN           0x0001
#define TM_POLLOUT          0x0004
#define TM_POLLERR          0x0008
#define TM_POLLHUP          0x0010
#define TM_POLLRDNORM       0x0040
#define TM_POLLWRNORM       0x0100

#define TM_EV_SYN           0x00
#define TM_EV_KEY           0x01
#define TM_EV_REL           0x02
#define TM_EV_ABS           0x03
#define TM_EV_MSC           0x04
#define TM_EV_SW            0x05
#define TM_EV_LED           0x11
#define TM_EV_SND           0x12
#define TM_EV_REP           0x14
#define TM_EV_FF            0x15
#define TM_EV_MAX           0x1f

#define TM_SYN_REPORT       0
#define TM_SYN_DROPPED      3
#define TM_KEY_MAX          0x2ff
#define TM_KEY_PAUSE        119
#define TM_KEY_LEFTCTRL     29
#define TM_KEY_LEFTALT      56
#define TM_KEY_F1           59
#define TM_KEY_F10          68
#define TM_KEY_F11          87
#define TM_KEY_F12          88
#define TM_KEY_RIGHTCTRL    97
#define TM_KEY_RIGHTALT     100
#define TM_KEY_MIN_INTERESTING 113
#define TM_BTN_LEFT         0x110
#define TM_BTN_RIGHT        0x111
#define TM_BTN_MIDDLE       0x112
#define TM_BTN_SIDE         0x113
#define TM_BTN_EXTRA        0x114
#define TM_REL_X            0x00
#define TM_REL_Y            0x01
#define TM_REL_HWHEEL       0x06
#define TM_REL_WHEEL        0x08
#define TM_REL_WHEEL_HI_RES 0x0b
#define TM_REL_HWHEEL_HI_RES 0x0c
#define TM_REL_MAX          0x0f
#define TM_ABS_X            0x00
#define TM_ABS_Y            0x01
#define TM_ABS_MAX          0x3f
#define TM_MSC_SCAN         0x04
#define TM_MSC_MAX          0x07
#define TM_LED_MAX          0x0f
#define TM_SND_MAX          0x07
#define TM_SW_MAX           0x11
#define TM_FF_MAX           0x7f
#define TM_PROP_MAX         0x1f
#define TM_REP_DELAY        0
#define TM_REP_PERIOD       1
#define TM_BUS_VIRTUAL      0x06

#define TM_CLOCK_REALTIME   0
#define TM_CLOCK_MONOTONIC  1
#define TM_CLOCK_BOOTTIME   7

#define TM_IOC_NR(x)        ((x) & 0xff)
#define TM_IOC_TYPE(x)      (((x) >> 8) & 0xff)
#define TM_IOC_SIZE(x)      (((x) >> 16) & 0x3fff)
#define TM_IOC_DIR(x)       (((x) >> 30) & 3)
#define TM_IOC_WRITE        1
#define TM_IOC_READ         2

#define TM_INPUT_KEYBOARD   1
#define TM_INPUT_POINTER    2
#define TM_INPUT_TABLET     3

#define TM_BITS_LONGS(max)  (((max) + 64) / 64)

typedef struct _TM_INPUT_EVENT
{
    ULONG64 Real;
    ULONG64 Mono;
    ULONG64 Boot;
    USHORT Type;
    USHORT Code;
    LONG Value;
} TM_INPUT_EVENT, *PTM_INPUT_EVENT;

typedef struct _TM_INPUT_ABSINFO
{
    LONG Value;
    LONG Minimum;
    LONG Maximum;
    LONG Fuzz;
    LONG Flat;
    LONG Resolution;
} TM_INPUT_ABSINFO;

typedef struct _TM_INPUT_DEVICE TM_INPUT_DEVICE, *PTM_INPUT_DEVICE;

typedef struct _TM_INPUT_CLIENT
{
    LIST_ENTRY Entry;
    PTM_INPUT_DEVICE Device;
    ULONG Head;
    ULONG Tail;
    ULONG PacketHead;
    LONG Clock;
    BOOLEAN Revoked;
    TM_INPUT_EVENT Queue[TM_INPUT_QUEUE];
} TM_INPUT_CLIENT, *PTM_INPUT_CLIENT;

struct _TM_INPUT_DEVICE
{
    PDEVICE_OBJECT ClassDevice;
    ULONG Kind;
    ULONG Index;
    CHAR Name[48];
    KSPIN_LOCK Lock;
    LIST_ENTRY Clients;
    PTM_INPUT_CLIENT Grab;
    ULONG64 EvBits[TM_BITS_LONGS(TM_EV_MAX)];
    ULONG64 KeyBits[TM_BITS_LONGS(TM_KEY_MAX)];
    ULONG64 RelBits[TM_BITS_LONGS(TM_REL_MAX)];
    ULONG64 AbsBits[TM_BITS_LONGS(TM_ABS_MAX)];
    ULONG64 MscBits[TM_BITS_LONGS(TM_MSC_MAX)];
    ULONG64 LedBits[TM_BITS_LONGS(TM_LED_MAX)];
    ULONG64 KeyState[TM_BITS_LONGS(TM_KEY_MAX)];
    ULONG64 LedState[TM_BITS_LONGS(TM_LED_MAX)];
    TM_INPUT_ABSINFO Abs[TM_ABS_MAX + 1];
    LONG Rep[2];
    LONG Wheel;
    LONG HWheel;
    ULONG Pending;
    BOOLEAN PauseSequence;
};

static TM_INPUT_DEVICE TmInputDevices[TM_INPUT_MAX];
static ULONG TmInputDeviceCount;
static PCALLBACK_OBJECT TmInputTapObject;
static PVOID TmInputTapRegistration;
static ULONG64 TmInputLoggedIoctls[4];

static const USHORT TmInputSet1[128] =
{
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
    16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
    32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47,
    48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63,
    64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79,
    80, 81, 82, 83, 99, 0, 86, 87, 88, 117, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 183, 184, 185, 186, 187, 188, 189, 190, 191, 192, 193, 0,
    93, 0, 0, 89, 0, 0, 194, 0, 0, 92, 0, 94, 0, 124, 95, 0,
};

static const USHORT TmInputSet1E0[128] =
{
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    165, 0, 0, 0, 0, 0, 0, 0, 0, 163, 0, 0, 96, 97, 0, 0,
    113, 140, 164, 0, 166, 0, 0, 0, 0, 0, 0, 0, 0, 0, 114, 0,
    115, 0, 172, 0, 0, 98, 0, 99, 100, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 119, 102, 103, 104, 0, 105, 0, 106, 0, 107,
    108, 109, 110, 111, 0, 0, 0, 0, 0, 0, 0, 125, 126, 127, 116, 142,
    0, 0, 0, 143, 0, 217, 156, 173, 128, 159, 158, 157, 155, 226, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static
VOID
TmInputSetBit(
    _Inout_ PULONG64 Bits,
    _In_ ULONG Bit)
{
    Bits[Bit / 64] |= 1ULL << (Bit % 64);
}

static
VOID
TmInputClearBit(
    _Inout_ PULONG64 Bits,
    _In_ ULONG Bit)
{
    Bits[Bit / 64] &= ~(1ULL << (Bit % 64));
}

static
BOOLEAN
TmInputTestBit(
    _In_ const ULONG64 *Bits,
    _In_ ULONG Bit)
{
    return (Bits[Bit / 64] >> (Bit % 64)) & 1;
}

static
VOID
TmInputStamp(
    _Out_ PTM_INPUT_EVENT Event)
{
    LARGE_INTEGER System;

    KeQuerySystemTimePrecise(&System);
    Event->Real = (ULONG64)System.QuadPart - 116444736000000000ULL;
    Event->Mono = KiQueryInterruptTimePrecise(NULL, TRUE);
    Event->Boot = KiQueryInterruptTimePrecise(NULL, FALSE);
}

static
VOID
TmInputClientPushLocked(
    _Inout_ PTM_INPUT_CLIENT Client,
    _In_ const TM_INPUT_EVENT *Event)
{
    Client->Queue[Client->Head++ % TM_INPUT_QUEUE] = *Event;
    if (Client->Head - Client->Tail == TM_INPUT_QUEUE)
    {
        TM_INPUT_EVENT Dropped = *Event;

        Dropped.Type = TM_EV_SYN;
        Dropped.Code = TM_SYN_DROPPED;
        Dropped.Value = 0;
        Client->Tail = Client->Head - 2;
        Client->Queue[Client->Tail % TM_INPUT_QUEUE] = Dropped;
        Client->PacketHead = Client->Tail;
    }
    if (Event->Type == TM_EV_SYN && Event->Code == TM_SYN_REPORT)
    {
        Client->PacketHead = Client->Head;
    }
}

static
VOID
TmInputEmitLocked(
    _Inout_ PTM_INPUT_DEVICE Device,
    _In_opt_ PTM_INPUT_CLIENT Source,
    _In_ const TM_INPUT_EVENT *Stamp,
    _In_ USHORT Type,
    _In_ USHORT Code,
    _In_ LONG Value)
{
    TM_INPUT_EVENT Event = *Stamp;
    PLIST_ENTRY Entry;

    UNREFERENCED_PARAMETER(Source);
    if (Type == TM_EV_SYN && Code == TM_SYN_REPORT)
    {
        if (Device->Pending == 0)
        {
            return;
        }
        Device->Pending = 0;
    }
    else
    {
        Device->Pending++;
    }
    Event.Type = Type;
    Event.Code = Code;
    Event.Value = Value;
    for (Entry = Device->Clients.Flink; Entry != &Device->Clients; Entry = Entry->Flink)
    {
        PTM_INPUT_CLIENT Client = CONTAINING_RECORD(Entry, TM_INPUT_CLIENT, Entry);

        if (Client->Revoked || (Device->Grab != NULL && Device->Grab != Client))
        {
            continue;
        }
        TmInputClientPushLocked(Client, &Event);
    }
}

static
BOOLEAN
TmInputKeyLocked(
    _Inout_ PTM_INPUT_DEVICE Device,
    _In_opt_ PTM_INPUT_CLIENT Source,
    _In_ const TM_INPUT_EVENT *Stamp,
    _In_ USHORT Code,
    _In_ LONG Value)
{
    if (Value != 2)
    {
        if (TmInputTestBit(Device->KeyState, Code) == (Value != 0))
        {
            return FALSE;
        }
        if (Value != 0)
        {
            TmInputSetBit(Device->KeyState, Code);
        }
        else
        {
            TmInputClearBit(Device->KeyState, Code);
        }
    }
    TmInputEmitLocked(Device, Source, Stamp, TM_EV_KEY, Code, Value);
    return TRUE;
}

static
PTM_INPUT_DEVICE
TmInputFind(
    _In_ PDEVICE_OBJECT ClassDevice,
    _In_ ULONG Kind)
{
    ULONG i;

    for (i = 0; i < TmInputDeviceCount; i++)
    {
        if (TmInputDevices[i].ClassDevice == ClassDevice && TmInputDevices[i].Kind == Kind)
        {
            return &TmInputDevices[i];
        }
    }
    return NULL;
}

static
VOID
TmInputKeyboardPackets(
    _In_ PTM_INPUT_DEVICE Device,
    _In_ PKEYBOARD_INPUT_DATA Data,
    _In_ ULONG Count)
{
    TM_INPUT_EVENT Stamp;
    KIRQL OldIrql;
    ULONG i, Hotkey = 0;

    TmInputStamp(&Stamp);
    KeAcquireSpinLock(&Device->Lock, &OldIrql);
    for (i = 0; i < Count; i++)
    {
        USHORT Code = Data[i].MakeCode & 0x7f;
        USHORT Flags = Data[i].Flags;
        USHORT Key;
        LONG Scan, Value;

        if (Device->PauseSequence && Code == 0x45 && !(Flags & (KEY_E0 | KEY_E1)))
        {
            if (Flags & KEY_BREAK)
            {
                Device->PauseSequence = FALSE;
            }
            continue;
        }
        if (Flags & KEY_E1)
        {
            if (Code != 0x1d)
            {
                continue;
            }
            Device->PauseSequence = TRUE;
            Key = TM_KEY_PAUSE;
            Scan = 0xe11d;
        }
        else
        {
            Key = (Flags & KEY_E0) ? TmInputSet1E0[Code] : TmInputSet1[Code];
            Scan = ((Flags & KEY_E0) ? 0xe000 : 0) | Code;
        }
        if (Key == 0)
        {
            continue;
        }
        TmInputEmitLocked(Device, NULL, &Stamp, TM_EV_MSC, TM_MSC_SCAN, Scan);
        Value = (Flags & KEY_BREAK) ? 0 : TmInputTestBit(Device->KeyState, Key) ? 2 : 1;
        TmInputKeyLocked(Device, NULL, &Stamp, Key, Value);
#ifdef ENABLE_TM_LINUX_VT
        TmLinuxVtConsoleKey(Key, Value);
#endif
        TmInputEmitLocked(Device, NULL, &Stamp, TM_EV_SYN, TM_SYN_REPORT, 0);
        if (!(Flags & KEY_BREAK) &&
            (TmInputTestBit(Device->KeyState, TM_KEY_LEFTCTRL) || TmInputTestBit(Device->KeyState, TM_KEY_RIGHTCTRL)) &&
            (TmInputTestBit(Device->KeyState, TM_KEY_LEFTALT) || TmInputTestBit(Device->KeyState, TM_KEY_RIGHTALT)))
        {
            if (Key >= TM_KEY_F1 && Key <= TM_KEY_F10)
            {
                Hotkey = Key - TM_KEY_F1 + 1;
            }
            else if (Key == TM_KEY_F11 || Key == TM_KEY_F12)
            {
                Hotkey = Key - TM_KEY_F11 + 11;
            }
        }
    }
    KeReleaseSpinLock(&Device->Lock, OldIrql);
#ifdef ENABLE_TM_LINUX_VT
    if (Hotkey != 0 && TmLinuxVtHotkeysOn())
    {
        TmLinuxVtHotkey(Hotkey);
    }
#else
    UNREFERENCED_PARAMETER(Hotkey);
#endif
}

static
VOID
TmInputWheelLocked(
    _Inout_ PTM_INPUT_DEVICE Device,
    _In_ const TM_INPUT_EVENT *Stamp,
    _Inout_ PLONG Accumulated,
    _In_ SHORT Delta,
    _In_ USHORT Code,
    _In_ USHORT HiResCode)
{
    LONG Notches;

    *Accumulated += Delta;
    Notches = *Accumulated / 120;
    *Accumulated -= Notches * 120;
    if (Notches != 0)
    {
        TmInputEmitLocked(Device, NULL, Stamp, TM_EV_REL, Code, Notches);
    }
    TmInputEmitLocked(Device, NULL, Stamp, TM_EV_REL, HiResCode, Delta);
}

static
VOID
TmInputMousePackets(
    _In_ PDEVICE_OBJECT ClassDevice,
    _In_ PMOUSE_INPUT_DATA Data,
    _In_ ULONG Count)
{
    static const struct { USHORT Down; USHORT Up; USHORT Button; } Buttons[] =
    {
        { MOUSE_LEFT_BUTTON_DOWN, MOUSE_LEFT_BUTTON_UP, TM_BTN_LEFT },
        { MOUSE_RIGHT_BUTTON_DOWN, MOUSE_RIGHT_BUTTON_UP, TM_BTN_RIGHT },
        { MOUSE_MIDDLE_BUTTON_DOWN, MOUSE_MIDDLE_BUTTON_UP, TM_BTN_MIDDLE },
        { MOUSE_BUTTON_4_DOWN, MOUSE_BUTTON_4_UP, TM_BTN_SIDE },
        { MOUSE_BUTTON_5_DOWN, MOUSE_BUTTON_5_UP, TM_BTN_EXTRA },
    };
    TM_INPUT_EVENT Stamp;
    KIRQL OldIrql;
    ULONG i, b;

    TmInputStamp(&Stamp);
    for (i = 0; i < Count; i++)
    {
        BOOLEAN Absolute = (Data[i].Flags & MOUSE_MOVE_ABSOLUTE) != 0;
        PTM_INPUT_DEVICE Device = TmInputFind(ClassDevice, Absolute ? TM_INPUT_TABLET : TM_INPUT_POINTER);
        USHORT ButtonFlags = Data[i].ButtonFlags;
        SHORT Delta = (SHORT)Data[i].ButtonData;

        if (Device == NULL)
        {
            continue;
        }
        KeAcquireSpinLock(&Device->Lock, &OldIrql);
        if (Absolute)
        {
            LONG X = min(max(Data[i].LastX, 0), 0xffff);
            LONG Y = min(max(Data[i].LastY, 0), 0xffff);

            if (X != Device->Abs[TM_ABS_X].Value)
            {
                Device->Abs[TM_ABS_X].Value = X;
                TmInputEmitLocked(Device, NULL, &Stamp, TM_EV_ABS, TM_ABS_X, X);
            }
            if (Y != Device->Abs[TM_ABS_Y].Value)
            {
                Device->Abs[TM_ABS_Y].Value = Y;
                TmInputEmitLocked(Device, NULL, &Stamp, TM_EV_ABS, TM_ABS_Y, Y);
            }
        }
        else
        {
            if (Data[i].LastX != 0)
            {
                TmInputEmitLocked(Device, NULL, &Stamp, TM_EV_REL, TM_REL_X, Data[i].LastX);
            }
            if (Data[i].LastY != 0)
            {
                TmInputEmitLocked(Device, NULL, &Stamp, TM_EV_REL, TM_REL_Y, Data[i].LastY);
            }
        }
        for (b = 0; b < RTL_NUMBER_OF(Buttons); b++)
        {
            if (ButtonFlags & Buttons[b].Down)
            {
                TmInputKeyLocked(Device, NULL, &Stamp, Buttons[b].Button, 1);
            }
            if (ButtonFlags & Buttons[b].Up)
            {
                TmInputKeyLocked(Device, NULL, &Stamp, Buttons[b].Button, 0);
            }
        }
        if ((ButtonFlags & MOUSE_WHEEL) && Delta != 0)
        {
            TmInputWheelLocked(Device, &Stamp, &Device->Wheel, Delta, TM_REL_WHEEL, TM_REL_WHEEL_HI_RES);
        }
        if ((ButtonFlags & MOUSE_HWHEEL) && Delta != 0)
        {
            TmInputWheelLocked(Device, &Stamp, &Device->HWheel, Delta, TM_REL_HWHEEL, TM_REL_HWHEEL_HI_RES);
        }
        TmInputEmitLocked(Device, NULL, &Stamp, TM_EV_SYN, TM_SYN_REPORT, 0);
        KeReleaseSpinLock(&Device->Lock, OldIrql);
    }
}

static
VOID
NTAPI
TmInputTap(
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Argument1,
    _In_opt_ PVOID Argument2)
{
    PTM_INPUT_TAP_PACKETS Packets = Argument2;
    PTM_INPUT_DEVICE Device;

    UNREFERENCED_PARAMETER(Context);
    if (Argument1 == NULL || Packets == NULL || Packets->Data == NULL || Packets->Count == 0)
    {
        return;
    }
#ifdef ENABLE_TM_LINUX_DRM
    Packets->HideFromNt = TmLinuxDrmShowsLinux();
#endif
    if (Packets->Kind == TM_INPUT_TAP_KEYBOARD)
    {
        Device = TmInputFind(Argument1, TM_INPUT_KEYBOARD);
        if (Device != NULL)
        {
            TmInputKeyboardPackets(Device, Packets->Data, Packets->Count);
        }
    }
    else if (Packets->Kind == TM_INPUT_TAP_MOUSE)
    {
        TmInputMousePackets(Argument1, Packets->Data, Packets->Count);
    }
}

static
ULONG
TmInputPrintBitmap(
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size,
    _In_ const ULONG64 *Bits,
    _In_ ULONG Longs)
{
    ULONG Used = 0;
    LONG i;

    for (i = (LONG)Longs - 1; i > 0 && Bits[i] == 0; i--);
    for (; i >= 0 && Used < Size; i--)
    {
        int n = _snprintf(Text + Used, Size - Used, "%I64x%s", Bits[i], (i > 0) ? " " : "");

        if (n < 0)
        {
            break;
        }
        Used += (ULONG)n;
    }
    if (Used >= Size)
    {
        Used = Size - 1;
    }
    Text[Used] = '\0';
    return Used;
}

static
ULONG
TmInputModaliasBits(
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size,
    _In_ CHAR Letter,
    _In_opt_ const ULONG64 *Bits,
    _In_ ULONG First,
    _In_ ULONG Max)
{
    ULONG Used = 0, Bit;
    int n;

    if (Size < 2)
    {
        return 0;
    }
    Text[Used++] = Letter;
    for (Bit = First; Bits != NULL && Bit <= Max; Bit++)
    {
        if (!TmInputTestBit(Bits, Bit))
        {
            continue;
        }
        n = _snprintf(Text + Used, Size - Used, "%lX,", Bit);
        if (n < 0 || Used + (ULONG)n >= Size)
        {
            break;
        }
        Used += (ULONG)n;
    }
    Text[Used] = '\0';
    return Used;
}

static
VOID
TmInputSysfs(
    _In_ PTM_INPUT_DEVICE Device,
    _In_ PTMFS_DENTRY DevDirectory)
{
    static const ULONG64 Zero[TM_BITS_LONGS(TM_FF_MAX)] = { 0 };
    static const struct { PCSTR Name; USHORT Ev; PCSTR Key; } Types[] =
    {
        { "KEY", TM_EV_KEY, "key" }, { "REL", TM_EV_REL, "rel" }, { "ABS", TM_EV_ABS, "abs" },
        { "MSC", TM_EV_MSC, "msc" }, { "LED", TM_EV_LED, "led" }, { "SND", TM_EV_SND, "snd" },
        { "FF", TM_EV_FF, "ff" }, { "SW", TM_EV_SW, "sw" },
    };
    const ULONG64 *Maps[RTL_NUMBER_OF(Types)];
    ULONG Longs[RTL_NUMBER_OF(Types)];
    PCHAR Uevent, Line, Alias;
    CHAR Path[96], Text[96];
    PTMFS_DENTRY Input, Event, Caps, Id, Node, InputDir;
    ULONG Used, i, Minor = TM_INPUT_MINOR_BASE + Device->Index;
    const ULONG Size = 4096;

    Maps[0] = Device->KeyBits; Longs[0] = TM_BITS_LONGS(TM_KEY_MAX);
    Maps[1] = Device->RelBits; Longs[1] = TM_BITS_LONGS(TM_REL_MAX);
    Maps[2] = Device->AbsBits; Longs[2] = TM_BITS_LONGS(TM_ABS_MAX);
    Maps[3] = Device->MscBits; Longs[3] = TM_BITS_LONGS(TM_MSC_MAX);
    Maps[4] = Device->LedBits; Longs[4] = TM_BITS_LONGS(TM_LED_MAX);
    Maps[5] = Zero; Longs[5] = TM_BITS_LONGS(TM_SND_MAX);
    Maps[6] = Zero; Longs[6] = TM_BITS_LONGS(TM_FF_MAX);
    Maps[7] = Zero; Longs[7] = TM_BITS_LONGS(TM_SW_MAX);

    Uevent = ExAllocatePoolWithTag(PagedPool, Size, TM_INPUT_TAG);
    Line = ExAllocatePoolWithTag(PagedPool, Size, TM_INPUT_TAG);
    Alias = ExAllocatePoolWithTag(PagedPool, Size, TM_INPUT_TAG);
    if (Uevent == NULL || Line == NULL || Alias == NULL)
    {
        goto Done;
    }

    Used = (ULONG)_snprintf(Alias, Size, "input:b%04Xv%04Xp%04Xe%04X-", TM_BUS_VIRTUAL, 0, Device->Kind, 1);
    Used += TmInputModaliasBits(Alias + Used, Size - Used, 'e', Device->EvBits, 0, TM_EV_MAX);
    Used += TmInputModaliasBits(Alias + Used, Size - Used, 'k', Device->KeyBits, TM_KEY_MIN_INTERESTING, TM_KEY_MAX);
    Used += TmInputModaliasBits(Alias + Used, Size - Used, 'r', Device->RelBits, 0, TM_REL_MAX);
    Used += TmInputModaliasBits(Alias + Used, Size - Used, 'a', Device->AbsBits, 0, TM_ABS_MAX);
    Used += TmInputModaliasBits(Alias + Used, Size - Used, 'm', Device->MscBits, 0, TM_MSC_MAX);
    Used += TmInputModaliasBits(Alias + Used, Size - Used, 'l', Device->LedBits, 0, TM_LED_MAX);
    Used += TmInputModaliasBits(Alias + Used, Size - Used, 's', NULL, 0, 0);
    Used += TmInputModaliasBits(Alias + Used, Size - Used, 'f', NULL, 0, 0);
    TmInputModaliasBits(Alias + Used, Size - Used, 'w', NULL, 0, 0);

    Used = (ULONG)_snprintf(Uevent, Size, "PRODUCT=%x/%x/%x/%x\nNAME=\"%s\"\nPROP=0\nEV=",
                            TM_BUS_VIRTUAL, 0, Device->Kind, 1, Device->Name);
    Used += TmInputPrintBitmap(Uevent + Used, Size - Used, Device->EvBits, TM_BITS_LONGS(TM_EV_MAX));
    for (i = 0; i < RTL_NUMBER_OF(Types); i++)
    {
        if (TmInputTestBit(Device->EvBits, Types[i].Ev) && Used + 8 < Size)
        {
            Used += (ULONG)_snprintf(Uevent + Used, Size - Used, "\n%s=", Types[i].Name);
            Used += TmInputPrintBitmap(Uevent + Used, Size - Used, Maps[i], Longs[i]);
        }
    }
    _snprintf(Uevent + Used, Size - Used, "\nMODALIAS=%s\n", Alias);
    Uevent[Size - 1] = '\0';

    _snprintf(Path, sizeof(Path), "devices/virtual/input/input%lu", Device->Index);
    Input = TmfsSysDevice(Path, "input", 0, 0, FALSE, Uevent);
    if (Input == NULL)
    {
        goto Done;
    }
    _snprintf(Text, sizeof(Text), "%s\n", Device->Name);
    TmfsSysTextFile(Input, "name", Text, 0444, 0);
    TmfsSysTextFile(Input, "phys", "\n", 0444, 0);
    TmfsSysTextFile(Input, "uniq", "\n", 0444, 0);
    TmfsSysTextFile(Input, "properties", "0\n", 0444, 0);
    TmfsSysTextFile(Input, "inhibited", "0\n", 0444, 0);
    _snprintf(Line, Size, "%s\n", Alias);
    TmfsSysTextFile(Input, "modalias", Line, 0444, 0);
    if ((Id = TmfsSysDirectory(Input, "id")) != NULL)
    {
        _snprintf(Text, sizeof(Text), "%04x\n", TM_BUS_VIRTUAL);
        TmfsSysTextFile(Id, "bustype", Text, 0444, 0);
        TmfsSysTextFile(Id, "vendor", "0000\n", 0444, 0);
        _snprintf(Text, sizeof(Text), "%04lx\n", Device->Kind);
        TmfsSysTextFile(Id, "product", Text, 0444, 0);
        TmfsSysTextFile(Id, "version", "0001\n", 0444, 0);
        TmfsDereferenceDentry(Id);
    }
    if ((Caps = TmfsSysDirectory(Input, "capabilities")) != NULL)
    {
        Used = TmInputPrintBitmap(Line, Size - 1, Device->EvBits, TM_BITS_LONGS(TM_EV_MAX));
        Line[Used] = '\n';
        Line[Used + 1] = '\0';
        TmfsSysTextFile(Caps, "ev", Line, 0444, 0);
        for (i = 0; i < RTL_NUMBER_OF(Types); i++)
        {
            Used = TmInputPrintBitmap(Line, Size - 1, Maps[i], Longs[i]);
            Line[Used] = '\n';
            Line[Used + 1] = '\0';
            TmfsSysTextFile(Caps, Types[i].Key, Line, 0444, 0);
        }
        TmfsDereferenceDentry(Caps);
    }

    _snprintf(Path, sizeof(Path), "devices/virtual/input/input%lu/event%lu", Device->Index, Device->Index);
    _snprintf(Line, Size, "MAJOR=%u\nMINOR=%lu\nDEVNAME=input/event%lu\n", TM_INPUT_MAJOR, Minor, Device->Index);
    Event = TmfsSysDevice(Path, "input", TM_INPUT_MAJOR, Minor, FALSE, Line);
    if (Event != NULL)
    {
        _snprintf(Text, sizeof(Text), "../../input%lu", Device->Index);
        TmfsSysLink(Event, "device", Text);
        TmfsDereferenceDentry(Event);
    }
    TmfsDereferenceDentry(Input);

    if (DevDirectory != NULL && (InputDir = TmfsSysDirectory(DevDirectory, "input")) != NULL)
    {
        _snprintf(Text, sizeof(Text), "event%lu", Device->Index);
        if (NT_SUCCESS(TmfsCreateFile(InputDir, Text, (ULONG)strlen(Text), 0600, &Node)))
        {
            Node->Inode->FileType = TMFS_FILE_CHARDEV;
            Node->Inode->DevType = TMFS_DEV_EVDEV;
            Node->Inode->Rdev = (TM_INPUT_MAJOR << 8) | Minor;
            TmfsDereferenceDentry(Node);
        }
        TmfsDereferenceDentry(InputDir);
    }

Done:
    if (Uevent != NULL) ExFreePoolWithTag(Uevent, TM_INPUT_TAG);
    if (Line != NULL) ExFreePoolWithTag(Line, TM_INPUT_TAG);
    if (Alias != NULL) ExFreePoolWithTag(Alias, TM_INPUT_TAG);
}

static
PTM_INPUT_DEVICE
TmInputAdd(
    _In_ PDEVICE_OBJECT ClassDevice,
    _In_ ULONG Kind,
    _In_ ULONG ClassIndex)
{
    PTM_INPUT_DEVICE Device;
    ULONG i;
    PCSTR Base;

    if (TmInputDeviceCount >= TM_INPUT_MAX)
    {
        return NULL;
    }
    Device = &TmInputDevices[TmInputDeviceCount];
    RtlZeroMemory(Device, sizeof(*Device));
    Device->ClassDevice = ClassDevice;
    Device->Kind = Kind;
    Device->Index = TmInputDeviceCount;
    KeInitializeSpinLock(&Device->Lock);
    InitializeListHead(&Device->Clients);
    Base = (Kind == TM_INPUT_KEYBOARD) ? "TimeOS Keyboard" : (Kind == TM_INPUT_POINTER) ? "TimeOS Mouse" : "TimeOS Tablet";
    if (ClassIndex == 0)
    {
        _snprintf(Device->Name, sizeof(Device->Name), "%s", Base);
    }
    else
    {
        _snprintf(Device->Name, sizeof(Device->Name), "%s %lu", Base, ClassIndex);
    }
    Device->Name[sizeof(Device->Name) - 1] = '\0';

    TmInputSetBit(Device->EvBits, TM_EV_SYN);
    TmInputSetBit(Device->EvBits, TM_EV_KEY);
    if (Kind == TM_INPUT_KEYBOARD)
    {
        TmInputSetBit(Device->EvBits, TM_EV_MSC);
        TmInputSetBit(Device->EvBits, TM_EV_LED);
        TmInputSetBit(Device->EvBits, TM_EV_REP);
        for (i = 0; i < 128; i++)
        {
            if (TmInputSet1[i] != 0) TmInputSetBit(Device->KeyBits, TmInputSet1[i]);
            if (TmInputSet1E0[i] != 0) TmInputSetBit(Device->KeyBits, TmInputSet1E0[i]);
        }
        TmInputSetBit(Device->KeyBits, TM_KEY_PAUSE);
        TmInputSetBit(Device->MscBits, TM_MSC_SCAN);
        TmInputSetBit(Device->LedBits, 0);
        TmInputSetBit(Device->LedBits, 1);
        TmInputSetBit(Device->LedBits, 2);
        Device->Rep[TM_REP_DELAY] = 250;
        Device->Rep[TM_REP_PERIOD] = 33;
    }
    else
    {
        TmInputSetBit(Device->EvBits, TM_EV_REL);
        for (i = TM_BTN_LEFT; i <= TM_BTN_EXTRA; i++)
        {
            TmInputSetBit(Device->KeyBits, i);
        }
        TmInputSetBit(Device->RelBits, TM_REL_HWHEEL);
        TmInputSetBit(Device->RelBits, TM_REL_WHEEL);
        TmInputSetBit(Device->RelBits, TM_REL_WHEEL_HI_RES);
        TmInputSetBit(Device->RelBits, TM_REL_HWHEEL_HI_RES);
        if (Kind == TM_INPUT_POINTER)
        {
            TmInputSetBit(Device->RelBits, TM_REL_X);
            TmInputSetBit(Device->RelBits, TM_REL_Y);
        }
        else
        {
            TmInputSetBit(Device->EvBits, TM_EV_ABS);
            TmInputSetBit(Device->AbsBits, TM_ABS_X);
            TmInputSetBit(Device->AbsBits, TM_ABS_Y);
            Device->Abs[TM_ABS_X].Maximum = 0xffff;
            Device->Abs[TM_ABS_Y].Maximum = 0xffff;
        }
    }
    TmInputDeviceCount++;
    return Device;
}

VOID
TmLinuxInputScan(VOID)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMFS_DENTRY Dev = NULL;
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING TapName = RTL_CONSTANT_STRING(TM_INPUT_TAP_NAME);
    ULONG Pass, i, First = TmInputDeviceCount;

    if (TmInputTapRegistration != NULL)
    {
        return;
    }
    if (Superblock != NULL && Superblock->Root != NULL)
    {
        Dev = TmfsLookupCachedDentry(Superblock->Root, "dev", 3);
    }
    for (Pass = 0; Pass < 2; Pass++)
    {
        UNICODE_STRING DriverName;
        PDRIVER_OBJECT Driver;
        PDEVICE_OBJECT Object;
        PCWSTR Prefix = (Pass == 0) ? L"\\Device\\KeyboardClass" : L"\\Device\\PointerClass";
        SIZE_T PrefixLength = wcslen(Prefix);
        ULONG Found[8], FoundCount = 0, j, k;
        PDEVICE_OBJECT FoundObject[8];

        RtlInitUnicodeString(&DriverName, (Pass == 0) ? L"\\Driver\\kbdclass" : L"\\Driver\\mouclass");
        if (!NT_SUCCESS(ObReferenceObjectByName(&DriverName, OBJ_CASE_INSENSITIVE, NULL, 0, IoDriverObjectType,
                                                KernelMode, NULL, (PVOID *)&Driver)))
        {
            continue;
        }
        for (Object = Driver->DeviceObject; Object != NULL && FoundCount < 8; Object = Object->NextDevice)
        {
            UCHAR Buffer[sizeof(OBJECT_NAME_INFORMATION) + 64 * sizeof(WCHAR)];
            POBJECT_NAME_INFORMATION Info = (POBJECT_NAME_INFORMATION)Buffer;
            ULONG Returned, Number = 0;
            SIZE_T Chars, c;

            if (!NT_SUCCESS(ObQueryNameString(Object, Info, sizeof(Buffer), &Returned)) || Info->Name.Buffer == NULL)
            {
                continue;
            }
            Chars = Info->Name.Length / sizeof(WCHAR);
            if (Chars <= PrefixLength || _wcsnicmp(Info->Name.Buffer, Prefix, PrefixLength) != 0)
            {
                continue;
            }
            for (c = PrefixLength; c < Chars && Info->Name.Buffer[c] >= L'0' && Info->Name.Buffer[c] <= L'9'; c++)
            {
                Number = Number * 10 + (Info->Name.Buffer[c] - L'0');
            }
            if (c != Chars)
            {
                continue;
            }
            ObReferenceObject(Object);
            for (j = FoundCount; j > 0 && Found[j - 1] > Number; j--)
            {
                Found[j] = Found[j - 1];
                FoundObject[j] = FoundObject[j - 1];
            }
            Found[j] = Number;
            FoundObject[j] = Object;
            FoundCount++;
        }
        ObDereferenceObject(Driver);
        for (k = 0; k < FoundCount; k++)
        {
            if (Pass == 0)
            {
                TmInputAdd(FoundObject[k], TM_INPUT_KEYBOARD, Found[k]);
            }
            else
            {
                TmInputAdd(FoundObject[k], TM_INPUT_POINTER, Found[k]);
                TmInputAdd(FoundObject[k], TM_INPUT_TABLET, Found[k]);
            }
        }
    }
    for (i = First; i < TmInputDeviceCount; i++)
    {
        TmInputSysfs(&TmInputDevices[i], Dev);
        DPRINT1("TMABI LINUX: /dev/input/event%lu is \"%s\"\n", i, TmInputDevices[i].Name);
    }
    if (Dev != NULL)
    {
        TmfsDereferenceDentry(Dev);
    }

    InitializeObjectAttributes(&Attributes, &TapName, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    if (NT_SUCCESS(ExCreateCallback(&TmInputTapObject, &Attributes, TRUE, TRUE)))
    {
        TmInputTapRegistration = ExRegisterCallback(TmInputTapObject, TmInputTap, NULL);
    }
    if (TmInputTapRegistration == NULL)
    {
        DPRINT1("TMABI LINUX: no input tap, /dev/input stays silent\n");
    }
}

LONG_PTR
TmLinuxEvdevOpen(
    _In_ ULONG64 Rdev,
    _In_ ULONG Flags)
{
    ULONG Minor = (ULONG)(Rdev & 0xff) | (ULONG)((Rdev >> 12) & ~0xffULL);
    PTM_INPUT_DEVICE Device;
    PTM_INPUT_CLIENT Client;
    PTMFS_FILE File;
    KIRQL OldIrql;
    ULONG Fd;

    if (Minor < TM_INPUT_MINOR_BASE || Minor - TM_INPUT_MINOR_BASE >= TmInputDeviceCount)
    {
        return -TM_ENODEV;
    }
    Device = &TmInputDevices[Minor - TM_INPUT_MINOR_BASE];
    Client = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Client), TM_INPUT_TAG);
    if (Client == NULL)
    {
        return -TM_ENOMEM;
    }
    RtlZeroMemory(Client, sizeof(*Client));
    Client->Device = Device;
    Client->Clock = TM_CLOCK_REALTIME;
    File = TmLinuxCreateSpecialFile(TM_SPECIAL_EVDEV, Client, Flags, TMFS_FILE_CHARDEV);
    if (File == NULL)
    {
        ExFreePoolWithTag(Client, TM_INPUT_TAG);
        return -TM_ENOMEM;
    }
    File->Flags = (Flags & 3) | (Flags & TM_O_NONBLOCK);
    File->Inode->DevType = TMFS_DEV_EVDEV;
    File->Inode->Rdev = (TM_INPUT_MAJOR << 8) | Minor;
    File->Inode->Mode = 0600;
    KeAcquireSpinLock(&Device->Lock, &OldIrql);
    InsertTailList(&Device->Clients, &Client->Entry);
    KeReleaseSpinLock(&Device->Lock, OldIrql);
    if (!NT_SUCCESS(TmfsAllocateFd(File, Flags & TM_O_CLOEXEC, &Fd)))
    {
        TmfsCloseFile(File);
        return -TM_EMFILE;
    }
    return (LONG_PTR)Fd;
}

VOID
TmLinuxEvdevClosed(
    _In_ PVOID Context)
{
    PTM_INPUT_CLIENT Client = Context;
    PTM_INPUT_DEVICE Device = Client->Device;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Device->Lock, &OldIrql);
    RemoveEntryList(&Client->Entry);
    if (Device->Grab == Client)
    {
        Device->Grab = NULL;
    }
    KeReleaseSpinLock(&Device->Lock, OldIrql);
    ExFreePoolWithTag(Client, TM_INPUT_TAG);
}

VOID
TmLinuxEvdevName(
    _In_ PTMFS_FILE File,
    _Out_writes_(Size) PCHAR Target,
    _In_ ULONG Size)
{
    PTM_INPUT_CLIENT Client = File->SpecialContext;

    _snprintf(Target, Size, "/dev/input/event%lu", (Client != NULL) ? Client->Device->Index : 0);
    Target[Size - 1] = '\0';
}

ULONG
TmLinuxEvdevPoll(
    _In_ PTMFS_FILE File)
{
    PTM_INPUT_CLIENT Client = File->SpecialContext;
    ULONG Events = TM_POLLOUT | TM_POLLWRNORM;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Client->Device->Lock, &OldIrql);
    if (Client->Revoked)
    {
        Events = TM_POLLHUP | TM_POLLERR;
    }
    else if (Client->PacketHead != Client->Tail)
    {
        Events |= TM_POLLIN | TM_POLLRDNORM;
    }
    KeReleaseSpinLock(&Client->Device->Lock, OldIrql);
    return Events;
}

static
VOID
TmInputToUser(
    _In_ const TM_INPUT_EVENT *Event,
    _In_ LONG Clock,
    _Out_writes_bytes_(24) PUCHAR Out)
{
    ULONG64 Time = (Clock == TM_CLOCK_MONOTONIC) ? Event->Mono : (Clock == TM_CLOCK_BOOTTIME) ? Event->Boot : Event->Real;
    LONG64 Seconds = (LONG64)(Time / 10000000ULL);
    LONG64 Micro = (LONG64)((Time % 10000000ULL) / 10);

    RtlCopyMemory(Out, &Seconds, 8);
    RtlCopyMemory(Out + 8, &Micro, 8);
    RtlCopyMemory(Out + 16, &Event->Type, 2);
    RtlCopyMemory(Out + 18, &Event->Code, 2);
    RtlCopyMemory(Out + 20, &Event->Value, 4);
}

LONG_PTR
TmLinuxEvdevRead(
    _In_ PTMFS_FILE File,
    _Out_writes_bytes_(Length) PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTM_INPUT_CLIENT Client = File->SpecialContext;
    PTM_INPUT_DEVICE Device = Client->Device;
    UCHAR Chunk[16 * 24];
    SIZE_T Done = 0;
    KIRQL OldIrql;

    if (Length < 24)
    {
        return -TM_EINVAL;
    }
    for (;;)
    {
        ULONG Count = 0;
        BOOLEAN Revoked;

        KeAcquireSpinLock(&Device->Lock, &OldIrql);
        Revoked = Client->Revoked;
        while (!Revoked && Client->PacketHead != Client->Tail && Count < 16 && Done + (Count + 1) * 24 <= Length)
        {
            TmInputToUser(&Client->Queue[Client->Tail++ % TM_INPUT_QUEUE], Client->Clock, Chunk + Count * 24);
            Count++;
        }
        KeReleaseSpinLock(&Device->Lock, OldIrql);

        if (Revoked)
        {
            return (Done != 0) ? (LONG_PTR)Done : -TM_ENODEV;
        }
        if (Count != 0)
        {
            if (TmLinuxCopyToUser((PUCHAR)UserBuffer + Done, Chunk, Count * 24, 1) != 0)
            {
                return (Done != 0) ? (LONG_PTR)Done : -TM_EFAULT;
            }
            Done += Count * 24;
            if (Count == 16 && Done + 24 <= Length)
            {
                continue;
            }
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

static
BOOLEAN
TmInputSupported(
    _In_ PTM_INPUT_DEVICE Device,
    _In_ USHORT Type,
    _In_ USHORT Code)
{
    if (Type > TM_EV_MAX || !TmInputTestBit(Device->EvBits, Type))
    {
        return FALSE;
    }
    switch (Type)
    {
        case TM_EV_SYN: return TRUE;
        case TM_EV_KEY: return Code <= TM_KEY_MAX && TmInputTestBit(Device->KeyBits, Code);
        case TM_EV_REL: return Code <= TM_REL_MAX && TmInputTestBit(Device->RelBits, Code);
        case TM_EV_ABS: return Code <= TM_ABS_MAX && TmInputTestBit(Device->AbsBits, Code);
        case TM_EV_MSC: return Code <= TM_MSC_MAX && TmInputTestBit(Device->MscBits, Code);
        case TM_EV_LED: return Code <= TM_LED_MAX && TmInputTestBit(Device->LedBits, Code);
        case TM_EV_REP: return Code <= TM_REP_PERIOD;
        default: return FALSE;
    }
}

static
VOID
TmInputInjectLocked(
    _Inout_ PTM_INPUT_DEVICE Device,
    _In_ PTM_INPUT_CLIENT Source,
    _In_ const TM_INPUT_EVENT *Stamp,
    _In_ USHORT Type,
    _In_ USHORT Code,
    _In_ LONG Value)
{
    if (!TmInputSupported(Device, Type, Code))
    {
        return;
    }
    switch (Type)
    {
        case TM_EV_KEY:
            TmInputKeyLocked(Device, Source, Stamp, Code, Value);
            return;
        case TM_EV_ABS:
            if (Device->Abs[Code].Value == Value)
            {
                return;
            }
            Device->Abs[Code].Value = Value;
            break;
        case TM_EV_LED:
            if (TmInputTestBit(Device->LedState, Code) == (Value != 0))
            {
                return;
            }
            if (Value != 0) TmInputSetBit(Device->LedState, Code);
            else TmInputClearBit(Device->LedState, Code);
            break;
        case TM_EV_REP:
            if (Value < 0 || Device->Rep[Code] == Value)
            {
                return;
            }
            Device->Rep[Code] = Value;
            break;
        case TM_EV_REL:
            if (Value == 0)
            {
                return;
            }
            break;
        default:
            break;
    }
    TmInputEmitLocked(Device, Source, Stamp, Type, Code, Value);
}

LONG_PTR
TmLinuxEvdevWrite(
    _In_ PTMFS_FILE File,
    _In_reads_bytes_(Length) PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTM_INPUT_CLIENT Client = File->SpecialContext;
    PTM_INPUT_DEVICE Device = Client->Device;
    TM_INPUT_EVENT Stamp;
    SIZE_T Done = 0;
    KIRQL OldIrql;

    if (Length < 24)
    {
        return -TM_EINVAL;
    }
    if (Client->Revoked)
    {
        return -TM_ENODEV;
    }
    while (Done + 24 <= Length)
    {
        UCHAR Raw[24];
        USHORT Type, Code;
        LONG Value;

        if (TmLinuxCopyFromUser(Raw, (PUCHAR)UserBuffer + Done, 24, 1) != 0)
        {
            return (Done != 0) ? (LONG_PTR)Done : -TM_EFAULT;
        }
        RtlCopyMemory(&Type, Raw + 16, 2);
        RtlCopyMemory(&Code, Raw + 18, 2);
        RtlCopyMemory(&Value, Raw + 20, 4);
        TmInputStamp(&Stamp);
        KeAcquireSpinLock(&Device->Lock, &OldIrql);
        TmInputInjectLocked(Device, Client, &Stamp, Type, Code, Value);
        KeReleaseSpinLock(&Device->Lock, OldIrql);
        Done += 24;
    }
    return (LONG_PTR)Done;
}

static
LONG_PTR
TmInputBitsToUser(
    _In_ PVOID Argument,
    _In_ ULONG MaxLength,
    _In_ const ULONG64 *Bits,
    _In_ ULONG Max)
{
    ULONG Length = TM_BITS_LONGS(Max) * 8;

    if (Length > MaxLength)
    {
        Length = MaxLength;
    }
    if (Length != 0 && TmLinuxCopyToUser(Argument, (PVOID)Bits, Length, 1) != 0)
    {
        return -TM_EFAULT;
    }
    return (LONG_PTR)Length;
}

static
LONG_PTR
TmInputStringToUser(
    _In_ PVOID Argument,
    _In_ ULONG MaxLength,
    _In_opt_ PCSTR String)
{
    ULONG Length;

    if (String == NULL)
    {
        return -TM_ENOENT;
    }
    Length = (ULONG)strlen(String) + 1;
    if (Length > MaxLength)
    {
        Length = MaxLength;
    }
    if (Length != 0 && TmLinuxCopyToUser(Argument, (PVOID)String, Length, 1) != 0)
    {
        return -TM_EFAULT;
    }
    return (LONG_PTR)Length;
}

LONG_PTR
TmLinuxEvdevIoctl(
    _In_ PTMFS_FILE File,
    _In_ ULONG Request,
    _In_ PVOID Argument)
{
    static const ULONG64 Zero[TM_BITS_LONGS(TM_FF_MAX)] = { 0 };
    PTM_INPUT_CLIENT Client = File->SpecialContext;
    PTM_INPUT_DEVICE Device = Client->Device;
    ULONG Nr = TM_IOC_NR(Request), Size = TM_IOC_SIZE(Request), Dir = TM_IOC_DIR(Request);
    ULONG64 Snapshot[TM_BITS_LONGS(TM_KEY_MAX)];
    TM_INPUT_EVENT Stamp;
    KIRQL OldIrql;
    LONG Value;
    LONG_PTR Result = 0;

    if (Client->Revoked)
    {
        return -TM_ENODEV;
    }
    if (TM_IOC_TYPE(Request) != 'E')
    {
        return -TM_EINVAL;
    }

    switch (Request)
    {
        case 0x80044501:
            Value = 0x010001;
            return TmLinuxCopyToUser(Argument, &Value, 4, 1) ? -TM_EFAULT : 0;

        case 0x80084502:
        {
            USHORT Id[4] = { TM_BUS_VIRTUAL, 0, (USHORT)Device->Kind, 1 };

            return TmLinuxCopyToUser(Argument, Id, sizeof(Id), 1) ? -TM_EFAULT : 0;
        }

        case 0x80084503:
        {
            LONG Rep[2];

            if (!TmInputTestBit(Device->EvBits, TM_EV_REP))
            {
                return -TM_ENOSYS;
            }
            KeAcquireSpinLock(&Device->Lock, &OldIrql);
            Rep[0] = Device->Rep[0];
            Rep[1] = Device->Rep[1];
            KeReleaseSpinLock(&Device->Lock, OldIrql);
            return TmLinuxCopyToUser(Argument, Rep, sizeof(Rep), 1) ? -TM_EFAULT : 0;
        }

        case 0x40084503:
        {
            LONG Rep[2];

            if (!TmInputTestBit(Device->EvBits, TM_EV_REP))
            {
                return -TM_ENOSYS;
            }
            if (TmLinuxCopyFromUser(Rep, Argument, sizeof(Rep), 1) != 0)
            {
                return -TM_EFAULT;
            }
            TmInputStamp(&Stamp);
            KeAcquireSpinLock(&Device->Lock, &OldIrql);
            TmInputInjectLocked(Device, Client, &Stamp, TM_EV_REP, TM_REP_DELAY, Rep[0]);
            TmInputInjectLocked(Device, Client, &Stamp, TM_EV_REP, TM_REP_PERIOD, Rep[1]);
            KeReleaseSpinLock(&Device->Lock, OldIrql);
            return 0;
        }

        case 0x80044584:
            Value = 0;
            return TmLinuxCopyToUser(Argument, &Value, 4, 1) ? -TM_EFAULT : 0;

        case 0x40304580:
        case 0x40044581:
            return -TM_ENOSYS;

        case 0x40044590:
            KeAcquireSpinLock(&Device->Lock, &OldIrql);
            if (Argument != NULL)
            {
                if (Device->Grab != NULL)
                {
                    Result = -TM_EBUSY;
                }
                else
                {
                    Device->Grab = Client;
                }
            }
            else if (Device->Grab != Client)
            {
                Result = -TM_EINVAL;
            }
            else
            {
                Device->Grab = NULL;
            }
            KeReleaseSpinLock(&Device->Lock, OldIrql);
            return Result;

        case 0x40044591:
            if (Argument != NULL)
            {
                return -TM_EINVAL;
            }
            KeAcquireSpinLock(&Device->Lock, &OldIrql);
            Client->Revoked = TRUE;
            if (Device->Grab == Client)
            {
                Device->Grab = NULL;
            }
            Client->Tail = Client->PacketHead = Client->Head;
            KeReleaseSpinLock(&Device->Lock, OldIrql);
            return 0;

        case 0x400445a0:
            if (TmLinuxCopyFromUser(&Value, Argument, 4, 1) != 0)
            {
                return -TM_EFAULT;
            }
            if (Value != TM_CLOCK_REALTIME && Value != TM_CLOCK_MONOTONIC && Value != TM_CLOCK_BOOTTIME)
            {
                return -TM_EINVAL;
            }
            KeAcquireSpinLock(&Device->Lock, &OldIrql);
            if (Client->Clock != Value)
            {
                Client->Clock = Value;
                if (Client->Head != Client->Tail)
                {
                    TM_INPUT_EVENT Dropped;

                    TmInputStamp(&Dropped);
                    Dropped.Type = TM_EV_SYN;
                    Dropped.Code = TM_SYN_DROPPED;
                    Dropped.Value = 0;
                    Client->Head = Client->PacketHead = Client->Tail;
                    Client->Queue[Client->Head++ % TM_INPUT_QUEUE] = Dropped;
                }
            }
            KeReleaseSpinLock(&Device->Lock, OldIrql);
            return 0;

        default:
            break;
    }

    if (Dir == TM_IOC_READ)
    {
        switch (Nr)
        {
            case 0x06:
                return TmInputStringToUser(Argument, Size, Device->Name);
            case 0x07:
            case 0x08:
                return TmInputStringToUser(Argument, Size, NULL);
            case 0x09:
                return TmInputBitsToUser(Argument, Size, Zero, TM_PROP_MAX);
            case 0x18:
            case 0x19:
                KeAcquireSpinLock(&Device->Lock, &OldIrql);
                RtlCopyMemory(Snapshot, (Nr == 0x18) ? Device->KeyState : Device->LedState,
                              (Nr == 0x18) ? sizeof(Device->KeyState) : sizeof(Device->LedState));
                KeReleaseSpinLock(&Device->Lock, OldIrql);
                return TmInputBitsToUser(Argument, Size, Snapshot, (Nr == 0x18) ? TM_KEY_MAX : TM_LED_MAX);
            case 0x1a:
                return TmInputBitsToUser(Argument, Size, Zero, TM_SND_MAX);
            case 0x1b:
                return TmInputBitsToUser(Argument, Size, Zero, TM_SW_MAX);
            default:
                break;
        }
        if ((Nr & ~TM_EV_MAX) == 0x20)
        {
            switch (Nr & TM_EV_MAX)
            {
                case 0: return TmInputBitsToUser(Argument, Size, Device->EvBits, TM_EV_MAX);
                case TM_EV_KEY: return TmInputBitsToUser(Argument, Size, Device->KeyBits, TM_KEY_MAX);
                case TM_EV_REL: return TmInputBitsToUser(Argument, Size, Device->RelBits, TM_REL_MAX);
                case TM_EV_ABS: return TmInputBitsToUser(Argument, Size, Device->AbsBits, TM_ABS_MAX);
                case TM_EV_MSC: return TmInputBitsToUser(Argument, Size, Device->MscBits, TM_MSC_MAX);
                case TM_EV_LED: return TmInputBitsToUser(Argument, Size, Device->LedBits, TM_LED_MAX);
                case TM_EV_SND: return TmInputBitsToUser(Argument, Size, Zero, TM_SND_MAX);
                case TM_EV_FF: return TmInputBitsToUser(Argument, Size, Zero, TM_FF_MAX);
                case TM_EV_SW: return TmInputBitsToUser(Argument, Size, Zero, TM_SW_MAX);
                default: return -TM_EINVAL;
            }
        }
        if ((Nr & ~TM_ABS_MAX) == 0x40)
        {
            TM_INPUT_ABSINFO Info;

            if (!TmInputTestBit(Device->EvBits, TM_EV_ABS))
            {
                return -TM_EINVAL;
            }
            KeAcquireSpinLock(&Device->Lock, &OldIrql);
            Info = Device->Abs[Nr & TM_ABS_MAX];
            KeReleaseSpinLock(&Device->Lock, OldIrql);
            return TmLinuxCopyToUser(Argument, &Info, min(Size, (ULONG)sizeof(Info)), 1) ? -TM_EFAULT : 0;
        }
    }
    else if (Dir == TM_IOC_WRITE && (Nr & ~TM_ABS_MAX) == 0xc0)
    {
        TM_INPUT_ABSINFO Info;

        if (!TmInputTestBit(Device->EvBits, TM_EV_ABS))
        {
            return -TM_EINVAL;
        }
        KeAcquireSpinLock(&Device->Lock, &OldIrql);
        Info = Device->Abs[Nr & TM_ABS_MAX];
        KeReleaseSpinLock(&Device->Lock, OldIrql);
        if (TmLinuxCopyFromUser(&Info, Argument, min(Size, (ULONG)sizeof(Info)), 1) != 0)
        {
            return -TM_EFAULT;
        }
        KeAcquireSpinLock(&Device->Lock, &OldIrql);
        Device->Abs[Nr & TM_ABS_MAX] = Info;
        KeReleaseSpinLock(&Device->Lock, OldIrql);
        return 0;
    }

    if (!TmInputTestBit(TmInputLoggedIoctls, Nr))
    {
        TmInputSetBit(TmInputLoggedIoctls, Nr);
        DPRINT1("TMABI LINUX: evdev ioctl 0x%lx not supported (-EINVAL)\n", Request);
    }
    return -TM_EINVAL;
}
