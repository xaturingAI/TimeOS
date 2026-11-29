/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_vtcon.c
 * PURPOSE:         Linux personality: text on virtual consoles 2..63 (screen
 *                  cells, Linux console control sequences, US keyboard),
 *                  drawn on the firmware frame buffer (docs/design/linux-vt.md)
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#include "tmabi_linux_font.h"
#define NDEBUG
#include <debug.h>

#define TM_CON_TAG          'nCmT'
#define TM_CON_MAX          63
#define TM_CON_ROWS_MAX     256
#define TM_CON_PARAMS       8
#define TM_CON_RING         1024

#define TM_KEY_ESC          1
#define TM_KEY_BACKSPACE    14
#define TM_KEY_TAB          15
#define TM_KEY_ENTER        28
#define TM_KEY_LEFTCTRL     29
#define TM_KEY_LEFTSHIFT    42
#define TM_KEY_RIGHTSHIFT   54
#define TM_KEY_LEFTALT      56
#define TM_KEY_SPACE        57
#define TM_KEY_CAPSLOCK     58
#define TM_KEY_KPENTER      96
#define TM_KEY_RIGHTCTRL    97
#define TM_KEY_RIGHTALT     100

typedef struct _TM_CON_CELL
{
    UCHAR Char;
    UCHAR Attr;
} TM_CON_CELL, *PTM_CON_CELL;

typedef struct _TM_CONSOLE
{
    PTM_CON_CELL Cells;
    ULONG X, Y, SavedX, SavedY;
    ULONG Top, Bottom;
    UCHAR Fg, Bg, SavedFg, SavedBg;
    BOOLEAN Bold, Reverse, SavedBold, SavedReverse;
    BOOLEAN CursorOn, WrapPending, Private;
    UCHAR State;
    LONG Params[TM_CON_PARAMS];
    ULONG ParamCount;
    ULONG Utf8Need, Utf8Code;
    ULONG64 Dirty[TM_CON_ROWS_MAX / 64];
} TM_CONSOLE, *PTM_CONSOLE;

static PTM_CONSOLE TmCon[TM_CON_MAX + 1];
static KSPIN_LOCK TmConLock;
static ULONG TmConCols = 80, TmConRows = 25;
static BOOLEAN TmConReady;

static UCHAR TmConRing[TM_CON_RING][2];
static ULONG TmConRingHead, TmConRingCount;
static WORK_QUEUE_ITEM TmConRingItem;
static volatile LONG TmConRingQueued;

static BOOLEAN TmConShift[2], TmConCtrl[2], TmConAlt[2], TmConCaps;

static volatile BOOLEAN TmConBootText;
static ULONG64 TmConBootDeadline;

static PTM_CON_CELL TmConShown;
static ULONG TmConShownVt, TmConShownY;
static BOOLEAN TmConShownCursor;

static const ULONG TmConPalette[16] =
{
    0x000000, 0xaa0000, 0x00aa00, 0xaa5500, 0x0000aa, 0xaa00aa, 0x00aaaa, 0xaaaaaa,
    0x555555, 0xff5555, 0x55ff55, 0xffff55, 0x5555ff, 0xff55ff, 0x55ffff, 0xffffff,
};

static const CHAR TmConKeys[2][58] =
{
    { 0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0, 0,
      'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 0, 0,
      'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\',
      'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ' },
    { 0, 0, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0, 0,
      'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0, 0,
      'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|',
      'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' ' },
};

static const struct { USHORT Key; PCSTR Text; } TmConSpecial[] =
{
    { 59, "\033[[A" }, { 60, "\033[[B" }, { 61, "\033[[C" }, { 62, "\033[[D" }, { 63, "\033[[E" },
    { 64, "\033[17~" }, { 65, "\033[18~" }, { 66, "\033[19~" }, { 67, "\033[20~" }, { 68, "\033[21~" },
    { 87, "\033[23~" }, { 88, "\033[24~" },
    { 71, "7" }, { 72, "8" }, { 73, "9" }, { 74, "-" }, { 75, "4" }, { 76, "5" }, { 77, "6" },
    { 78, "+" }, { 79, "1" }, { 80, "2" }, { 81, "3" }, { 82, "0" }, { 83, "." }, { 98, "/" },
    { 102, "\033[1~" }, { 103, "\033[A" }, { 104, "\033[5~" }, { 105, "\033[D" }, { 106, "\033[C" },
    { 107, "\033[4~" }, { 108, "\033[B" }, { 109, "\033[6~" }, { 110, "\033[2~" }, { 111, "\033[3~" },
};

static
VOID
TmConDirtyLocked(
    _Inout_ PTM_CONSOLE Con,
    _In_ ULONG Row)
{
    if (Row < TM_CON_ROWS_MAX)
    {
        Con->Dirty[Row / 64] |= 1ULL << (Row % 64);
    }
}

static
UCHAR
TmConAttrLocked(
    _In_ PTM_CONSOLE Con)
{
    UCHAR Fg = (UCHAR)(Con->Fg | (Con->Bold ? 8 : 0)), Bg = Con->Bg;

    return Con->Reverse ? (UCHAR)((Fg << 4) | Bg) : (UCHAR)((Bg << 4) | Fg);
}

static
VOID
TmConClearLocked(
    _Inout_ PTM_CONSOLE Con,
    _In_ ULONG Row,
    _In_ ULONG From,
    _In_ ULONG To)
{
    UCHAR Attr = (UCHAR)(Con->Bg << 4 | 7);
    ULONG x;

    for (x = From; x < To && x < TmConCols; x++)
    {
        Con->Cells[Row * TmConCols + x].Char = ' ';
        Con->Cells[Row * TmConCols + x].Attr = Attr;
    }
    TmConDirtyLocked(Con, Row);
}

static
VOID
TmConScrollLocked(
    _Inout_ PTM_CONSOLE Con,
    _In_ ULONG Top,
    _In_ ULONG Bottom,
    _In_ BOOLEAN Up,
    _In_ ULONG Lines)
{
    ULONG Height = Bottom - Top + 1, y;

    if (Lines > Height)
    {
        Lines = Height;
    }
    if (Up)
    {
        RtlMoveMemory(&Con->Cells[Top * TmConCols], &Con->Cells[(Top + Lines) * TmConCols],
                      (SIZE_T)(Height - Lines) * TmConCols * sizeof(TM_CON_CELL));
        for (y = Bottom + 1 - Lines; y <= Bottom; y++)
        {
            TmConClearLocked(Con, y, 0, TmConCols);
        }
    }
    else
    {
        RtlMoveMemory(&Con->Cells[(Top + Lines) * TmConCols], &Con->Cells[Top * TmConCols],
                      (SIZE_T)(Height - Lines) * TmConCols * sizeof(TM_CON_CELL));
        for (y = Top; y < Top + Lines; y++)
        {
            TmConClearLocked(Con, y, 0, TmConCols);
        }
    }
    for (y = Top; y <= Bottom; y++)
    {
        TmConDirtyLocked(Con, y);
    }
}

static
VOID
TmConLineFeedLocked(
    _Inout_ PTM_CONSOLE Con)
{
    if (Con->Y == Con->Bottom)
    {
        TmConScrollLocked(Con, Con->Top, Con->Bottom, TRUE, 1);
    }
    else if (Con->Y + 1 < TmConRows)
    {
        Con->Y++;
    }
}

static
VOID
TmConResetLocked(
    _Inout_ PTM_CONSOLE Con)
{
    ULONG y;

    Con->X = Con->Y = Con->SavedX = Con->SavedY = 0;
    Con->Top = 0;
    Con->Bottom = TmConRows - 1;
    Con->Fg = Con->SavedFg = 7;
    Con->Bg = Con->SavedBg = 0;
    Con->Bold = Con->Reverse = Con->SavedBold = Con->SavedReverse = FALSE;
    Con->CursorOn = TRUE;
    Con->WrapPending = FALSE;
    Con->State = 0;
    Con->Utf8Need = 0;
    for (y = 0; y < TmConRows; y++)
    {
        TmConClearLocked(Con, y, 0, TmConCols);
    }
}

static
VOID
TmConQueueInputLocked(
    _In_ ULONG Vt,
    _In_reads_(Length) PCSTR Bytes,
    _In_ ULONG Length)
{
    ULONG i;

    for (i = 0; i < Length && TmConRingCount < TM_CON_RING; i++)
    {
        ULONG Slot = (TmConRingHead + TmConRingCount) % TM_CON_RING;

        TmConRing[Slot][0] = (UCHAR)Vt;
        TmConRing[Slot][1] = (UCHAR)Bytes[i];
        TmConRingCount++;
    }
    if (Length != 0 && InterlockedCompareExchange(&TmConRingQueued, 1, 0) == 0)
    {
        ExQueueWorkItem(&TmConRingItem, DelayedWorkQueue);
    }
}

static
LONG
TmConParam(
    _In_ PTM_CONSOLE Con,
    _In_ ULONG Index,
    _In_ LONG Default)
{
    return (Index < Con->ParamCount && Con->Params[Index] > 0) ? Con->Params[Index] : Default;
}

static
VOID
TmConSgrLocked(
    _Inout_ PTM_CONSOLE Con)
{
    ULONG i;

    if (Con->ParamCount == 0)
    {
        Con->ParamCount = 1;
        Con->Params[0] = 0;
    }
    for (i = 0; i < Con->ParamCount; i++)
    {
        LONG p = Con->Params[i];

        if (p == 0)
        {
            Con->Fg = 7;
            Con->Bg = 0;
            Con->Bold = Con->Reverse = FALSE;
        }
        else if (p == 1)
        {
            Con->Bold = TRUE;
        }
        else if (p == 22)
        {
            Con->Bold = FALSE;
        }
        else if (p == 7)
        {
            Con->Reverse = TRUE;
        }
        else if (p == 27)
        {
            Con->Reverse = FALSE;
        }
        else if (p >= 30 && p <= 37)
        {
            Con->Fg = (UCHAR)(p - 30);
        }
        else if (p == 39)
        {
            Con->Fg = 7;
        }
        else if (p >= 40 && p <= 47)
        {
            Con->Bg = (UCHAR)(p - 40);
        }
        else if (p == 49)
        {
            Con->Bg = 0;
        }
        else if (p >= 90 && p <= 97)
        {
            Con->Fg = (UCHAR)(p - 90 + 8);
        }
        else if (p >= 100 && p <= 107)
        {
            Con->Bg = (UCHAR)(p - 100 + 8);
        }
        else if ((p == 38 || p == 48) && i + 1 < Con->ParamCount)
        {
            if (Con->Params[i + 1] == 5 && i + 2 < Con->ParamCount)
            {
                if (Con->Params[i + 2] < 16)
                {
                    *(p == 38 ? &Con->Fg : &Con->Bg) = (UCHAR)Con->Params[i + 2];
                }
                i += 2;
            }
            else if (Con->Params[i + 1] == 2)
            {
                i += 4;
            }
        }
    }
}

static
VOID
TmConCsiLocked(
    _Inout_ PTM_CONSOLE Con,
    _In_ ULONG Vt,
    _In_ UCHAR Final)
{
    LONG n = TmConParam(Con, 0, 1);
    ULONG y, x;
    CHAR Reply[32];

    if (Con->Private)
    {
        if ((Final == 'h' || Final == 'l') && TmConParam(Con, 0, 0) == 25)
        {
            Con->CursorOn = (Final == 'h');
            TmConDirtyLocked(Con, Con->Y);
        }
        return;
    }
    Con->WrapPending = FALSE;
    switch (Final)
    {
        case 'A':
            Con->Y = (Con->Y >= (ULONG)n) ? Con->Y - n : 0;
            break;
        case 'B':
        case 'e':
            Con->Y = min(Con->Y + n, TmConRows - 1);
            break;
        case 'C':
        case 'a':
            Con->X = min(Con->X + n, TmConCols - 1);
            break;
        case 'D':
            Con->X = (Con->X >= (ULONG)n) ? Con->X - n : 0;
            break;
        case 'E':
            Con->Y = min(Con->Y + n, TmConRows - 1);
            Con->X = 0;
            break;
        case 'F':
            Con->Y = (Con->Y >= (ULONG)n) ? Con->Y - n : 0;
            Con->X = 0;
            break;
        case 'G':
        case '`':
            Con->X = min((ULONG)n - 1, TmConCols - 1);
            break;
        case 'd':
            Con->Y = min((ULONG)n - 1, TmConRows - 1);
            break;
        case 'H':
        case 'f':
            Con->Y = min((ULONG)TmConParam(Con, 0, 1) - 1, TmConRows - 1);
            Con->X = min((ULONG)TmConParam(Con, 1, 1) - 1, TmConCols - 1);
            break;
        case 'J':
            n = TmConParam(Con, 0, 0);
            if (n == 0)
            {
                TmConClearLocked(Con, Con->Y, Con->X, TmConCols);
                for (y = Con->Y + 1; y < TmConRows; y++)
                {
                    TmConClearLocked(Con, y, 0, TmConCols);
                }
            }
            else if (n == 1)
            {
                for (y = 0; y < Con->Y; y++)
                {
                    TmConClearLocked(Con, y, 0, TmConCols);
                }
                TmConClearLocked(Con, Con->Y, 0, Con->X + 1);
            }
            else
            {
                for (y = 0; y < TmConRows; y++)
                {
                    TmConClearLocked(Con, y, 0, TmConCols);
                }
            }
            break;
        case 'K':
            n = TmConParam(Con, 0, 0);
            TmConClearLocked(Con, Con->Y, n == 0 ? Con->X : 0, n == 1 ? Con->X + 1 : TmConCols);
            break;
        case 'L':
        case 'M':
            if (Con->Y >= Con->Top && Con->Y <= Con->Bottom)
            {
                TmConScrollLocked(Con, Con->Y, Con->Bottom, Final == 'M', (ULONG)n);
            }
            break;
        case 'P':
        case '@':
        case 'X':
        {
            PTM_CON_CELL Row = &Con->Cells[Con->Y * TmConCols];
            ULONG Count = min((ULONG)n, TmConCols - Con->X);

            if (Final == 'P')
            {
                RtlMoveMemory(&Row[Con->X], &Row[Con->X + Count], (TmConCols - Con->X - Count) * sizeof(TM_CON_CELL));
                TmConClearLocked(Con, Con->Y, TmConCols - Count, TmConCols);
            }
            else if (Final == '@')
            {
                RtlMoveMemory(&Row[Con->X + Count], &Row[Con->X], (TmConCols - Con->X - Count) * sizeof(TM_CON_CELL));
                TmConClearLocked(Con, Con->Y, Con->X, Con->X + Count);
            }
            else
            {
                TmConClearLocked(Con, Con->Y, Con->X, Con->X + Count);
            }
            break;
        }
        case 'm':
            TmConSgrLocked(Con);
            break;
        case 'r':
        {
            ULONG Top = (ULONG)TmConParam(Con, 0, 1) - 1, Bottom = (ULONG)TmConParam(Con, 1, (LONG)TmConRows) - 1;

            if (Top < Bottom && Bottom < TmConRows)
            {
                Con->Top = Top;
                Con->Bottom = Bottom;
                Con->X = 0;
                Con->Y = 0;
            }
            break;
        }
        case 's':
            Con->SavedX = Con->X;
            Con->SavedY = Con->Y;
            break;
        case 'u':
            Con->X = Con->SavedX;
            Con->Y = Con->SavedY;
            break;
        case 'n':
            if (TmConParam(Con, 0, 0) == 6)
            {
                x = (ULONG)_snprintf(Reply, sizeof(Reply), "\033[%lu;%luR", Con->Y + 1, Con->X + 1);
                TmConQueueInputLocked(Vt, Reply, x);
            }
            else if (TmConParam(Con, 0, 0) == 5)
            {
                TmConQueueInputLocked(Vt, "\033[0n", 4);
            }
            break;
        case 'c':
            TmConQueueInputLocked(Vt, "\033[?6c", 5);
            break;
        default:
            break;
    }
}

static
VOID
TmConPutLocked(
    _Inout_ PTM_CONSOLE Con,
    _In_ ULONG Code)
{
    PTM_CON_CELL Cell;

    if (Con->WrapPending)
    {
        Con->WrapPending = FALSE;
        Con->X = 0;
        TmConLineFeedLocked(Con);
    }
    Cell = &Con->Cells[Con->Y * TmConCols + Con->X];
    Cell->Char = (UCHAR)(Code < 256 ? Code : '?');
    Cell->Attr = TmConAttrLocked(Con);
    TmConDirtyLocked(Con, Con->Y);
    if (Con->X + 1 < TmConCols)
    {
        Con->X++;
    }
    else
    {
        Con->WrapPending = TRUE;
    }
}

static
VOID
TmConByteLocked(
    _Inout_ PTM_CONSOLE Con,
    _In_ ULONG Vt,
    _In_ UCHAR Byte)
{
    ULONG OldY = Con->Y;

    switch (Con->State)
    {
        case 1:
            Con->State = 0;
            switch (Byte)
            {
                case '[':
                    Con->State = 2;
                    Con->ParamCount = 0;
                    Con->Private = FALSE;
                    RtlZeroMemory(Con->Params, sizeof(Con->Params));
                    break;
                case ']':
                    Con->State = 4;
                    break;
                case '(':
                case ')':
                case '%':
                case '#':
                    Con->State = 3;
                    break;
                case '7':
                    Con->SavedX = Con->X;
                    Con->SavedY = Con->Y;
                    Con->SavedFg = Con->Fg;
                    Con->SavedBg = Con->Bg;
                    Con->SavedBold = Con->Bold;
                    Con->SavedReverse = Con->Reverse;
                    break;
                case '8':
                    Con->X = Con->SavedX;
                    Con->Y = Con->SavedY;
                    Con->Fg = Con->SavedFg;
                    Con->Bg = Con->SavedBg;
                    Con->Bold = Con->SavedBold;
                    Con->Reverse = Con->SavedReverse;
                    break;
                case 'c':
                    TmConResetLocked(Con);
                    break;
                case 'D':
                    TmConLineFeedLocked(Con);
                    break;
                case 'E':
                    Con->X = 0;
                    TmConLineFeedLocked(Con);
                    break;
                case 'M':
                    if (Con->Y == Con->Top)
                    {
                        TmConScrollLocked(Con, Con->Top, Con->Bottom, FALSE, 1);
                    }
                    else if (Con->Y > 0)
                    {
                        Con->Y--;
                    }
                    break;
                default:
                    break;
            }
            break;
        case 2:
            if (Byte == '?')
            {
                Con->Private = TRUE;
            }
            else if (Byte >= '0' && Byte <= '9')
            {
                if (Con->ParamCount == 0)
                {
                    Con->ParamCount = 1;
                }
                if (Con->ParamCount <= TM_CON_PARAMS && Con->Params[Con->ParamCount - 1] < 10000)
                {
                    Con->Params[Con->ParamCount - 1] = Con->Params[Con->ParamCount - 1] * 10 + (Byte - '0');
                }
            }
            else if (Byte == ';')
            {
                if (Con->ParamCount == 0)
                {
                    Con->ParamCount = 1;
                }
                if (Con->ParamCount < TM_CON_PARAMS)
                {
                    Con->ParamCount++;
                }
            }
            else if (Byte >= 0x40 && Byte <= 0x7e)
            {
                Con->State = 0;
                TmConCsiLocked(Con, Vt, Byte);
            }
            else if (Byte == 0x1b)
            {
                Con->State = 1;
            }
            break;
        case 3:
            Con->State = 0;
            break;
        case 4:
            if (Byte == 0x07)
            {
                Con->State = 0;
            }
            else if (Byte == 0x1b)
            {
                Con->State = 1;
            }
            break;
        default:
            if (Con->Utf8Need != 0)
            {
                if ((Byte & 0xc0) == 0x80)
                {
                    Con->Utf8Code = (Con->Utf8Code << 6) | (Byte & 0x3f);
                    if (--Con->Utf8Need == 0)
                    {
                        TmConPutLocked(Con, Con->Utf8Code);
                    }
                    break;
                }
                Con->Utf8Need = 0;
                TmConPutLocked(Con, '?');
            }
            if (Byte >= 0xc0 && Byte < 0xf8)
            {
                Con->Utf8Need = (Byte >= 0xf0) ? 3 : (Byte >= 0xe0) ? 2 : 1;
                Con->Utf8Code = Byte & (0x3f >> Con->Utf8Need);
            }
            else if (Byte >= 0x80)
            {
                TmConPutLocked(Con, '?');
            }
            else if (Byte >= 0x20 && Byte != 0x7f)
            {
                TmConPutLocked(Con, Byte);
            }
            else if (Byte == 0x1b)
            {
                Con->State = 1;
            }
            else if (Byte == '\r')
            {
                Con->X = 0;
                Con->WrapPending = FALSE;
            }
            else if (Byte == '\n' || Byte == 0x0b || Byte == 0x0c)
            {
                Con->WrapPending = FALSE;
                TmConLineFeedLocked(Con);
            }
            else if (Byte == '\b')
            {
                Con->WrapPending = FALSE;
                if (Con->X > 0)
                {
                    Con->X--;
                }
            }
            else if (Byte == '\t')
            {
                Con->X = min((Con->X + 8) & ~7UL, TmConCols - 1);
            }
            break;
    }
    if (Con->Y != OldY)
    {
        TmConDirtyLocked(Con, OldY);
        TmConDirtyLocked(Con, Con->Y);
    }
}

VOID
TmLinuxVtConsoleWrite(
    _In_ ULONG Vt,
    _In_ UCHAR Byte)
{
    KIRQL OldIrql;

    if (!TmConReady || Vt == 0 || Vt > TM_CON_MAX)
    {
        return;
    }
    KeAcquireSpinLock(&TmConLock, &OldIrql);
    if (TmCon[Vt] != NULL)
    {
        TmConByteLocked(TmCon[Vt], Vt, Byte);
    }
    KeReleaseSpinLock(&TmConLock, OldIrql);
}

VOID
TmLinuxVtConsoleCreate(
    _In_ ULONG Vt)
{
    PTM_CONSOLE Con;
    KIRQL OldIrql;

    if (!TmConReady || Vt < 2 || Vt > TM_CON_MAX || TmCon[Vt] != NULL)
    {
        return;
    }
    Con = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Con), TM_CON_TAG);
    if (Con == NULL)
    {
        return;
    }
    RtlZeroMemory(Con, sizeof(*Con));
    Con->Cells = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)TmConCols * TmConRows * sizeof(TM_CON_CELL), TM_CON_TAG);
    if (Con->Cells == NULL)
    {
        ExFreePoolWithTag(Con, TM_CON_TAG);
        return;
    }
    TmConResetLocked(Con);
    KeAcquireSpinLock(&TmConLock, &OldIrql);
    if (TmCon[Vt] == NULL)
    {
        TmCon[Vt] = Con;
        Con = NULL;
    }
    KeReleaseSpinLock(&TmConLock, OldIrql);
    if (Con != NULL)
    {
        ExFreePoolWithTag(Con->Cells, TM_CON_TAG);
        ExFreePoolWithTag(Con, TM_CON_TAG);
    }
}

BOOLEAN
TmLinuxVtBootTextActive(VOID)
{
    if (TmConBootText && KeQueryInterruptTime() > TmConBootDeadline)
    {
        TmConBootText = FALSE;
        DPRINT1("TMABI LINUX: boot text: time is up, the screen goes to the NT desktop\n");
#ifdef ENABLE_TM_LINUX_DRM
        TmLinuxDrmVtChanged();
#endif
    }
    return TmConBootText;
}

BOOLEAN
TmLinuxVtConsoleExists(
    _In_ ULONG Vt)
{
    return TmConReady && Vt <= TM_CON_MAX && TmCon[Vt] != NULL && (Vt >= 2 || (Vt == 1 && TmConBootText));
}

static
VOID
TmConBootTap(
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length)
{
    ULONG i;

    if (!TmConBootText)
    {
        return;
    }
    __try
    {
        for (i = 0; i < Length; i++)
        {
            UCHAR Byte = ((PUCHAR)Buffer)[i];

            if (Byte == '\n')
            {
                TmLinuxVtConsoleWrite(1, '\r');
            }
            TmLinuxVtConsoleWrite(1, Byte);
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

VOID
TmLinuxVtBootTextBegin(VOID)
{
    static const CHAR Banner[] = "\033[1;36mTimeOS\033[0m  starting services (Dinit)\r\n\r\n";
    PTM_CONSOLE Con;
    ULONG i;

    if (!TmConReady || TmCon[1] != NULL)
    {
        return;
    }
    Con = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Con), TM_CON_TAG);
    if (Con == NULL)
    {
        return;
    }
    RtlZeroMemory(Con, sizeof(*Con));
    Con->Cells = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)TmConCols * TmConRows * sizeof(TM_CON_CELL), TM_CON_TAG);
    if (Con->Cells == NULL)
    {
        ExFreePoolWithTag(Con, TM_CON_TAG);
        return;
    }
    TmConResetLocked(Con);
    Con->CursorOn = FALSE;
    TmCon[1] = Con;
    TmConBootDeadline = KeQueryInterruptTime() + 180ULL * 10000000ULL;
    TmConBootText = TRUE;
    for (i = 0; i < sizeof(Banner) - 1; i++)
    {
        TmLinuxVtConsoleWrite(1, (UCHAR)Banner[i]);
    }
    TmfsConsoleTap = TmConBootTap;
    DPRINT1("TMABI LINUX: boot text on the screen (no boot animation)\n");
}

VOID
TmLinuxVtBootTextEnd(VOID)
{
    if (TmConBootText)
    {
        TmConBootText = FALSE;
        DPRINT1("TMABI LINUX: boot text done, the screen goes to the NT desktop\n");
#ifdef ENABLE_TM_LINUX_DRM
        TmLinuxDrmVtChanged();
#endif
    }
}

VOID
TmLinuxVtConsoleSize(
    _Out_ PUSHORT Rows,
    _Out_ PUSHORT Columns)
{
    *Rows = (USHORT)TmConRows;
    *Columns = (USHORT)TmConCols;
}

static
VOID
NTAPI
TmConRingWork(
    _In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    for (;;)
    {
        UCHAR Bytes[64];
        ULONG Vt = 0, Count = 0;
        KIRQL OldIrql;
        PVOID Tty;

        KeAcquireSpinLock(&TmConLock, &OldIrql);
        while (TmConRingCount != 0 && Count < sizeof(Bytes) &&
               (Count == 0 || TmConRing[TmConRingHead][0] == Vt))
        {
            Vt = TmConRing[TmConRingHead][0];
            Bytes[Count++] = TmConRing[TmConRingHead][1];
            TmConRingHead = (TmConRingHead + 1) % TM_CON_RING;
            TmConRingCount--;
        }
        if (Count == 0)
        {
            InterlockedExchange(&TmConRingQueued, 0);
        }
        KeReleaseSpinLock(&TmConLock, OldIrql);
        if (Count == 0)
        {
            return;
        }
        Tty = TmLinuxVtTty(Vt);
        if (Tty != NULL)
        {
            TmLinuxTtyMasterWrite(Tty, Bytes, Count);
        }
    }
}

VOID
TmLinuxVtConsoleKey(
    _In_ USHORT Key,
    _In_ LONG Value)
{
    BOOLEAN Down = (Value != 0), Shift, Ctrl, Alt;
    CHAR Text[8];
    ULONG Length = 0, Vt, i;
    KIRQL OldIrql;

    switch (Key)
    {
        case TM_KEY_LEFTSHIFT: TmConShift[0] = Down; return;
        case TM_KEY_RIGHTSHIFT: TmConShift[1] = Down; return;
        case TM_KEY_LEFTCTRL: TmConCtrl[0] = Down; return;
        case TM_KEY_RIGHTCTRL: TmConCtrl[1] = Down; return;
        case TM_KEY_LEFTALT: TmConAlt[0] = Down; return;
        case TM_KEY_RIGHTALT: TmConAlt[1] = Down; return;
        default: break;
    }
    if (Value == 0 || !TmConReady)
    {
        return;
    }
    if (Key == TM_KEY_CAPSLOCK)
    {
        if (Value == 1)
        {
            TmConCaps = !TmConCaps;
        }
        return;
    }
    Vt = TmLinuxVtActive();
    if (Vt < 2 || !TmLinuxVtConsoleExists(Vt) || !TmLinuxVtHotkeysOn())
    {
        return;
    }
    Shift = TmConShift[0] || TmConShift[1];
    Ctrl = TmConCtrl[0] || TmConCtrl[1];
    Alt = TmConAlt[0] || TmConAlt[1];
    if (Ctrl && Alt)
    {
        return;
    }
    if (Key == TM_KEY_ESC)
    {
        Text[Length++] = 0x1b;
    }
    else if (Key == TM_KEY_BACKSPACE)
    {
        Text[Length++] = 0x7f;
    }
    else if (Key == TM_KEY_TAB)
    {
        Text[Length++] = '\t';
    }
    else if (Key == TM_KEY_ENTER || Key == TM_KEY_KPENTER)
    {
        Text[Length++] = '\r';
    }
    else if (Key < RTL_NUMBER_OF(TmConKeys[0]) && TmConKeys[0][Key] != 0)
    {
        CHAR c = TmConKeys[Shift ? 1 : 0][Key];

        if (TmConCaps && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
        {
            c ^= 0x20;
        }
        if (Ctrl)
        {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
            {
                c &= 0x1f;
            }
            else if (c == ' ' || c == '@' || c == '2')
            {
                c = 0;
            }
            else if (c == '[' || c == '{')
            {
                c = 0x1b;
            }
            else if (c == '\\' || c == '|')
            {
                c = 0x1c;
            }
            else if (c == ']' || c == '}')
            {
                c = 0x1d;
            }
            else if (c == '/' || c == '_' || c == '-')
            {
                c = 0x1f;
            }
        }
        if (Alt)
        {
            Text[Length++] = 0x1b;
        }
        Text[Length++] = c;
    }
    else
    {
        for (i = 0; i < RTL_NUMBER_OF(TmConSpecial); i++)
        {
            if (TmConSpecial[i].Key == Key)
            {
                Length = (ULONG)strlen(TmConSpecial[i].Text);
                RtlCopyMemory(Text, TmConSpecial[i].Text, Length);
                break;
            }
        }
    }
    if (Length == 0)
    {
        return;
    }
    KeAcquireSpinLock(&TmConLock, &OldIrql);
    TmConQueueInputLocked(Vt, Text, Length);
    KeReleaseSpinLock(&TmConLock, OldIrql);
}

static
VOID
TmConDrawCell(
    _Inout_ PUCHAR Screen,
    _In_ ULONG Pitch,
    _In_ ULONG Column,
    _In_ ULONG Row,
    _In_ TM_CON_CELL Cell,
    _In_ BOOLEAN Cursor,
    _In_ BOOLEAN Bgr)
{
    ULONG Fg = TmConPalette[Cell.Attr & 15], Bg = TmConPalette[(Cell.Attr >> 4) & 15];
    const UCHAR *Glyph = &TmLinuxFont[Cell.Char * TM_FONT_HEIGHT];
    ULONG y, x;

    if (!Bgr)
    {
        Fg = ((Fg >> 16) & 0xff) | (Fg & 0xff00) | ((Fg & 0xff) << 16);
        Bg = ((Bg >> 16) & 0xff) | (Bg & 0xff00) | ((Bg & 0xff) << 16);
    }
    for (y = 0; y < TM_FONT_HEIGHT; y++)
    {
        PULONG Line = (PULONG)(Screen + (SIZE_T)(Row * TM_FONT_HEIGHT + y) * Pitch) + Column * TM_FONT_WIDTH;
        UCHAR Bits = Glyph[y];

        if (Cursor && y >= TM_FONT_HEIGHT - 2)
        {
            Bits = 0xff;
        }
        for (x = 0; x < TM_FONT_WIDTH; x++)
        {
            Line[x] = (Bits & (0x80 >> x)) ? Fg : Bg;
        }
    }
}

BOOLEAN
TmLinuxVtConsoleRender(
    _Inout_ PUCHAR Screen,
    _In_ ULONG Pitch,
    _In_ BOOLEAN Bgr,
    _In_ BOOLEAN Full)
{
    ULONG Vt = TmLinuxVtActive(), y, x;
    ULONG64 Dirty[TM_CON_ROWS_MAX / 64];
    ULONG CursorX, CursorY;
    BOOLEAN Cursor;
    PTM_CONSOLE Con;
    KIRQL OldIrql;

    if (!TmConReady || TmConShown == NULL || !TmLinuxVtConsoleExists(Vt))
    {
        return FALSE;
    }
    KeAcquireSpinLock(&TmConLock, &OldIrql);
    Con = TmCon[Vt];
    if (Full || TmConShownVt != Vt)
    {
        RtlFillMemory(Con->Dirty, sizeof(Con->Dirty), 0xff);
    }
    if (TmConShownCursor && TmConShownY < TmConRows)
    {
        TmConDirtyLocked(Con, TmConShownY);
    }
    if (Con->CursorOn)
    {
        TmConDirtyLocked(Con, Con->Y);
    }
    RtlCopyMemory(Dirty, Con->Dirty, sizeof(Dirty));
    RtlZeroMemory(Con->Dirty, sizeof(Con->Dirty));
    for (y = 0; y < TmConRows; y++)
    {
        if (Dirty[y / 64] & (1ULL << (y % 64)))
        {
            RtlCopyMemory(&TmConShown[y * TmConCols], &Con->Cells[y * TmConCols], TmConCols * sizeof(TM_CON_CELL));
        }
    }
    CursorX = Con->X;
    CursorY = Con->Y;
    Cursor = Con->CursorOn;
    KeReleaseSpinLock(&TmConLock, OldIrql);

    TmConShownVt = Vt;
    TmConShownY = CursorY;
    TmConShownCursor = Cursor;
    __try
    {
        for (y = 0; y < TmConRows; y++)
        {
            if (!(Dirty[y / 64] & (1ULL << (y % 64))))
            {
                continue;
            }
            for (x = 0; x < TmConCols; x++)
            {
                TmConDrawCell(Screen, Pitch, x, y, TmConShown[y * TmConCols + x],
                              Cursor && y == CursorY && x == CursorX, Bgr);
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        DPRINT1("TMABI LINUX: console drawing faulted\n");
    }
    return TRUE;
}

VOID
TmLinuxVtConsoleInit(
    _In_ ULONG Width,
    _In_ ULONG Height)
{
    if (TmConReady || Width < TM_FONT_WIDTH * 20 || Height < TM_FONT_HEIGHT * 5)
    {
        return;
    }
    KeInitializeSpinLock(&TmConLock);
    ExInitializeWorkItem(&TmConRingItem, TmConRingWork, NULL);
    TmConCols = Width / TM_FONT_WIDTH;
    TmConRows = min(Height / TM_FONT_HEIGHT, (ULONG)TM_CON_ROWS_MAX);
    TmConShown = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)TmConCols * TmConRows * sizeof(TM_CON_CELL), TM_CON_TAG);
    if (TmConShown == NULL)
    {
        return;
    }
    TmConReady = TRUE;
    DPRINT1("TMABI LINUX: text consoles %lux%lu\n", TmConCols, TmConRows);
}
