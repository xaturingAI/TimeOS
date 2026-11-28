/*
 * PROJECT:     TimeOS (fork of LiberNT) Kernel
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     UEFI GOP-specific boot UI helpers
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF (arif.ing@outlook.com)
 */

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>
#include <drivers/bootvid/bootvid.h>
#include "logo.h"
#include "resource.h"
#include "inbvgop.h"


#ifndef BI_RGB
#define BI_RGB 0
#endif
#ifndef BI_BITFIELDS
#define BI_BITFIELDS 3
#endif
#define INBV_WORDMARK_SCALE_NUM     2
#define INBV_WORDMARK_SCALE_DEN     5
#define INBV_WORDMARK_TOP_VPOS      0.08f
#define INBV_WORDMARK_BGRT_SAFE_TOP 0.35f
#define INBV_CENTERMARK_VPOS        0.625f

#define INBV_LOGO_FRAME_MS          15
#define INBV_LOGO_DEFAULT_INCREMENT 100000UL
#define INBV_LOGO_POOL_TAG          'oLbI'
#define INBV_LOGO_WIDTH             51
#define INBV_LOGO_TOP_WIDTH         64
#define INBV_LOGO_LIFT              20
#define INBV_LOGO_PROGRESS_MAX      10000
#define INBV_LOGO_PROGRESS_CEILING  9500
#define INBV_LOGO_PROGRESS_SHARE    5
#define INBV_LOGO_PROGRESS_RATE     16000
#define INBV_CLOCK_UNITS            400
#define INBV_CLOCK_SUBPIXELS        4
#define INBV_CLOCK_TICK_MS          200
#define INBV_CLOCK_TURN             720
#define INBV_CLOCK_MINUTE_START     96
#define INBV_CLOCK_MINUTE_STEP      12
#define INBV_CLOCK_HOUR_START       608
#define INBV_CLOCK_PSEUDO           4096
#define INBV_CLOCK_RING_INNER       153
#define INBV_CLOCK_RING_OUTER       187
#define INBV_CLOCK_MARK_INNER       108
#define INBV_CLOCK_MARK_OUTER       140
#define INBV_CLOCK_MARK_HALF        13
#define INBV_CLOCK_CAP              24
#define INBV_CLOCK_LIT              4
#define INBV_CLOCK_DIM              1
#define INBV_LOGO_RED               0xE0
#define INBV_LOGO_GREEN             0xE0
#define INBV_LOGO_BLUE              0xE0

typedef struct _INBV_GOP_RECT
{
    ULONG X;
    ULONG Y;
    ULONG Width;
    ULONG Height;
} INBV_GOP_RECT, *PINBV_GOP_RECT;

typedef struct _INBV_CLOCK_HAND
{
    LONG Length;
    LONG Width;
    LONG Head;
    LONG Tail;
} INBV_CLOCK_HAND;

static const INBV_CLOCK_HAND InbvClockHourHand = { 78, 28, 46, 20 };
static const INBV_CLOCK_HAND InbvClockMinuteHand = { 118, 20, 42, 24 };

static const SHORT InbvClockSine[181] =
{
        0,   143,   286,   429,   572,   715,   857,  1000,  1143,  1285,  1428,  1570,
     1713,  1855,  1997,  2139,  2280,  2422,  2563,  2704,  2845,  2986,  3126,  3266,
     3406,  3546,  3686,  3825,  3964,  4102,  4240,  4378,  4516,  4653,  4790,  4927,
     5063,  5199,  5334,  5469,  5604,  5738,  5872,  6005,  6138,  6270,  6402,  6533,
     6664,  6794,  6924,  7053,  7182,  7311,  7438,  7565,  7692,  7818,  7943,  8068,
     8192,  8316,  8438,  8561,  8682,  8803,  8923,  9043,  9162,  9280,  9397,  9514,
     9630,  9746,  9860,  9974, 10087, 10199, 10311, 10422, 10531, 10641, 10749, 10856,
    10963, 11069, 11174, 11278, 11381, 11484, 11585, 11686, 11786, 11885, 11982, 12080,
    12176, 12271, 12365, 12458, 12551, 12642, 12733, 12822, 12911, 12998, 13085, 13170,
    13255, 13338, 13421, 13502, 13583, 13662, 13741, 13818, 13894, 13970, 14044, 14117,
    14189, 14260, 14330, 14399, 14466, 14533, 14598, 14663, 14726, 14788, 14849, 14909,
    14968, 15025, 15082, 15137, 15191, 15244, 15296, 15346, 15396, 15444, 15491, 15537,
    15582, 15626, 15668, 15709, 15749, 15788, 15826, 15862, 15897, 15931, 15964, 15996,
    16026, 16055, 16083, 16110, 16135, 16159, 16182, 16204, 16225, 16244, 16262, 16279,
    16294, 16309, 16322, 16333, 16344, 16353, 16362, 16368, 16374, 16378, 16382, 16383,
    16384,
};

typedef struct _INBV_LOGO_STATE
{
    ULONG Left, Top;
    ULONG Width, Height;
    ULONG Lut[256];
    ULONGLONG FrameInterval;
    PULONG Frame;
} INBV_LOGO_STATE;

typedef struct _INBV_STATUS_LINE
{
    ULONG Top;
    ULONG Height;
    ULONG Width;
    ULONG CharWidth;
    ULONG PixelTop;
    ULONG PixelHeight;
    ULONG PixelWidth;
    PUCHAR Coverage;
    PULONG Row;
    ULONG Lut[256];
    BOOLEAN Ready;
} INBV_STATUS_LINE;

static INBV_LOGO_STATE g_Logo;
static INBV_STATUS_LINE g_Status;
static LONG    g_LogoTarget;
static KEVENT  g_LogoStop;
static KEVENT  g_LogoDone;
static BOOLEAN g_LogoReady = FALSE;

static VOID
InbvGopFillStatusBand(VOID)
{
    VidSolidColorFill(0, g_Status.Top, g_Status.Width - 1, g_Status.Top + g_Status.Height - 1, BV_COLOR_BLACK);
}

static VOID
InbvGopStatusFree(
    _In_opt_ PUCHAR Coverage,
    _In_opt_ PULONG Row)
{
    if (Coverage)
        ExFreePoolWithTag(Coverage, INBV_LOGO_POOL_TAG);
    if (Row)
        ExFreePoolWithTag(Row, INBV_LOGO_POOL_TAG);
    g_Status.Coverage = NULL;
    g_Status.Row = NULL;
}

extern VOID NTAPI InbvAcquireLock(VOID);
extern VOID NTAPI InbvReleaseLock(VOID);

CODE_SEG("INIT")
static
BOOLEAN
InbvGopQueryInfo(
    _Out_ LOADER_PARAMETER_FRAMEBUFFER *FbInfo)
{
    if (!FbInfo)
        return FALSE;

    RtlZeroMemory(FbInfo, sizeof(*FbInfo));

    if (!InbvGetGopFrameBufferInfo(FbInfo))
        return FALSE;

    if (FbInfo->FrameBufferSize == 0 ||
        FbInfo->HorizontalResolution == 0 ||
        FbInfo->VerticalResolution == 0)
    {
        return FALSE;
    }

    return TRUE;
}

static ULONG InbvMaskShift(ULONG Mask)
{
    ULONG Shift = 0;
    if (!Mask) return 0;
    while ((Mask & 1) == 0) { Shift++; Mask >>= 1; }
    return Shift;
}

static ULONG InbvMaskMax(ULONG Mask)
{
    ULONG Value = 0;
    while (Mask) { Value = (Value << 1) | 1; Mask >>= 1; }
    return Value;
}

static ULONG InbvPackColor(ULONG RedMask, ULONG GreenMask, ULONG BlueMask,
                           ULONG RedShift, ULONG GreenShift, ULONG BlueShift,
                           ULONG RedMax, ULONG GreenMax, ULONG BlueMax,
                           UCHAR r, UCHAR g, UCHAR b)
{
    ULONG R = RedMask   ? ((ULONG)r * RedMax   + 127) / 255 : 0;
    ULONG G = GreenMask ? ((ULONG)g * GreenMax + 127) / 255 : 0;
    ULONG B = BlueMask  ? ((ULONG)b * BlueMax  + 127) / 255 : 0;
    return (RedMask   ? ((R << RedShift)   & RedMask)   : 0) |
           (GreenMask ? ((G << GreenShift) & GreenMask) : 0) |
           (BlueMask  ? ((B << BlueShift)  & BlueMask)  : 0);
}

static ULONG
InbvGopNormalizeDpi(ULONG Dpi)
{
    if (Dpi < LOADER_PARAMETER_FRAMEBUFFER_DPI_MIN || Dpi > LOADER_PARAMETER_FRAMEBUFFER_DPI_MAX)
    {
        return LOADER_PARAMETER_FRAMEBUFFER_DPI_DEFAULT;
    }

    return Dpi;
}

static ULONG
InbvGopScaleForDpi(ULONG Value, ULONG Dpi)
{
    return (ULONG)(((ULONGLONG)Value * InbvGopNormalizeDpi(Dpi) +
                    LOADER_PARAMETER_FRAMEBUFFER_DPI_DEFAULT / 2) /
                   LOADER_PARAMETER_FRAMEBUFFER_DPI_DEFAULT);
}

static BOOLEAN
InbvGopValidateWordmarkHeader(_In_ const BITMAPINFOHEADER *Header)
{
    if (!Header ||
        Header->biSize < sizeof(BITMAPINFOHEADER) ||
        Header->biPlanes != 1 ||
        Header->biWidth <= 0 ||
        Header->biHeight == 0 ||
        Header->biHeight == (LONG)MINLONG)
    {
        return FALSE;
    }

    if (Header->biBitCount == 4)
        return Header->biCompression == BI_RGB;

    if (Header->biBitCount == 32)
    {
        return Header->biCompression == BI_RGB || Header->biCompression == BI_BITFIELDS;
    }

    return FALSE;
}

static
BOOLEAN
InbvGopComputeWordmarkRect(
    _In_ ULONG ScreenWidth,
    _In_ ULONG ScreenHeight,
    _In_ ULONG Dpi,
    _Out_ PINBV_GOP_RECT Rect)
{
    PBITMAPINFOHEADER Header;
    ULONG SrcWidth, SrcHeight;
    ULONG DstWidth, DstHeight;
    ULONG MaxWidth, SafeBottom;

    if (!Rect)
        return FALSE;

    Header = (PBITMAPINFOHEADER)InbvGetResourceAddress(IDB_REACTOS_GOP_LOGO);
    if (!InbvGopValidateWordmarkHeader(Header))
        return FALSE;

    SrcWidth = (ULONG)Header->biWidth;
    SrcHeight = (Header->biHeight < 0) ? (ULONG)(-Header->biHeight) : (ULONG)Header->biHeight;
    if (!SrcWidth || !SrcHeight)
        return FALSE;

    DstWidth = (ULONG)(((ULONGLONG)SrcWidth * INBV_WORDMARK_SCALE_NUM +
                        INBV_WORDMARK_SCALE_DEN / 2) /
                       INBV_WORDMARK_SCALE_DEN);
    DstWidth = InbvGopScaleForDpi(DstWidth, Dpi);
    if (DstWidth == 0)
        DstWidth = 1;

    DstHeight = (ULONG)(((ULONGLONG)SrcHeight * INBV_WORDMARK_SCALE_NUM +
                         INBV_WORDMARK_SCALE_DEN / 2) /
                        INBV_WORDMARK_SCALE_DEN);
    DstHeight = InbvGopScaleForDpi(DstHeight, Dpi);
    if (DstHeight == 0)
        DstHeight = 1;

    /*
     * Preserve the logo aspect ratio if an extreme configured scale would
     * overlap the display edge or the firmware-logo safe area.
     */
    MaxWidth = max((ScreenWidth * 9) / 10, 1UL);
    SafeBottom = max((ULONG)(ScreenHeight * INBV_WORDMARK_BGRT_SAFE_TOP), 1UL);
    if (DstWidth > MaxWidth)
    {
        DstHeight = max((ULONG)(((ULONGLONG)DstHeight * MaxWidth) / DstWidth), 1UL);
        DstWidth = MaxWidth;
    }
    if (DstHeight > SafeBottom)
    {
        DstWidth = max((ULONG)(((ULONGLONG)DstWidth * SafeBottom) / DstHeight), 1UL);
        DstHeight = SafeBottom;
    }

    Rect->Width = DstWidth;
    Rect->Height = DstHeight;
    Rect->X = (ScreenWidth > DstWidth) ? ((ScreenWidth - DstWidth) / 2) : 0;

    {
        ULONG TopMargin = (ULONG)(ScreenHeight * INBV_WORDMARK_TOP_VPOS + 0.5f);
        if (TopMargin + DstHeight > SafeBottom)
            TopMargin = (SafeBottom > DstHeight) ? (SafeBottom - DstHeight) : 0;
        if (TopMargin + DstHeight > ScreenHeight)
            TopMargin = (ScreenHeight > DstHeight) ? (ScreenHeight - DstHeight) : 0;
        Rect->Y = TopMargin;
    }
    return TRUE;
}

static VOID
InbvGopLogoResetState(VOID)
{
    if (g_Logo.Frame)
        ExFreePoolWithTag(g_Logo.Frame, INBV_LOGO_POOL_TAG);
    RtlZeroMemory(&g_Logo, sizeof(g_Logo));
}

static BOOLEAN
InbvGopLogoBlit(VOID)
{
    const INBV_LOGO_STATE *S = &g_Logo;

    InbvAcquireLock();
    if (!InbvIsBootDriverInstalled() ||
        InbvGetDisplayState() != INBV_DISPLAY_STATE_OWNED)
    {
        InbvReleaseLock();
        return FALSE;
    }
    VidBufferToScreenBlt((PUCHAR)S->Frame, S->Left, S->Top,
                         S->Width, S->Height, S->Width * sizeof(ULONG));
    InbvReleaseLock();
    return TRUE;
}

static LONG
InbvClockSin(
    _In_ ULONG Angle)
{
    Angle %= INBV_CLOCK_TURN;
    if (Angle <= 180)
        return InbvClockSine[Angle];
    if (Angle <= 360)
        return InbvClockSine[360 - Angle];
    if (Angle <= 540)
        return -InbvClockSine[Angle - 360];
    return -InbvClockSine[INBV_CLOCK_TURN - Angle];
}

static LONG
InbvClockCos(
    _In_ ULONG Angle)
{
    return InbvClockSin(Angle + 180);
}

static LONG
InbvClockPseudoAngle(
    _In_ LONG X,
    _In_ LONG Up)
{
    const LONG K = INBV_CLOCK_PSEUDO;

    if (X >= 0 && Up > 0)
        return (LONG)(((LONGLONG)X * K) / (X + Up));
    if (X > 0 && Up <= 0)
        return K + (LONG)(((LONGLONG)-Up * K) / (X - Up));
    if (X <= 0 && Up < 0)
        return 2 * K + (LONG)(((LONGLONG)-X * K) / (-X - Up));
    if (X < 0 && Up >= 0)
        return 3 * K + (LONG)(((LONGLONG)Up * K) / (Up - X));
    return 0;
}

static BOOLEAN
InbvClockInHand(
    _In_ const INBV_CLOCK_HAND *Hand,
    _In_ LONG Sin,
    _In_ LONG Cos,
    _In_ LONG X,
    _In_ LONG Y)
{
    LONG Along = (LONG)(((LONGLONG)X * Sin - (LONGLONG)Y * Cos) >> 14);
    LONG Across = (LONG)(((LONGLONG)X * Cos + (LONGLONG)Y * Sin) >> 14);
    LONG Tip = Hand->Length * 16;
    LONG Base = (Hand->Length - Hand->Head) * 16;

    if (Across < 0)
        Across = -Across;
    if (Along < -Hand->Tail * 16 || Along > Tip)
        return FALSE;
    if (Along <= Base)
        return Across * 2 <= Hand->Width * 16;
    return Across * 4 <= (Tip - Along) * 3;
}

static BOOLEAN
InbvClockInMark(
    _In_ LONG X,
    _In_ LONG Y)
{
    const LONG Half = INBV_CLOCK_MARK_HALF * 16;
    const LONG Inner = INBV_CLOCK_MARK_INNER * 16;
    const LONG Outer = INBV_CLOCK_MARK_OUTER * 16;
    LONG AbsX = (X < 0) ? -X : X;
    LONG AbsY = (Y < 0) ? -Y : Y;

    return (AbsX <= Half && AbsY >= Inner && AbsY <= Outer) ||
           (AbsY <= Half && AbsX >= Inner && AbsX <= Outer);
}

static ULONG
InbvClockSweep(
    _In_ ULONG Progress)
{
    return (ULONG)(((ULONGLONG)min(Progress, (ULONG)INBV_LOGO_PROGRESS_MAX) * INBV_CLOCK_TURN) /
                   INBV_LOGO_PROGRESS_MAX);
}

static VOID
InbvClockRender(
    _In_ ULONG Sweep,
    _In_ ULONG Tick)
{
    const INBV_LOGO_STATE *S = &g_Logo;
    const LONG Center = INBV_CLOCK_UNITS * 8;
    const LONG Scale = INBV_CLOCK_UNITS * 16;
    const LONG Inner2 = (INBV_CLOCK_RING_INNER * 16) * (INBV_CLOCK_RING_INNER * 16);
    const LONG Outer2 = (INBV_CLOCK_RING_OUTER * 16) * (INBV_CLOCK_RING_OUTER * 16);
    const LONG Cap2 = (INBV_CLOCK_CAP * 16) * (INBV_CLOCK_CAP * 16);
    const ULONG Full = INBV_CLOCK_SUBPIXELS * INBV_CLOCK_SUBPIXELS * INBV_CLOCK_LIT;
    ULONG MinuteAngle = (INBV_CLOCK_MINUTE_START + Tick * INBV_CLOCK_MINUTE_STEP) % INBV_CLOCK_TURN;
    ULONG HourAngle = (INBV_CLOCK_HOUR_START + Tick) % INBV_CLOCK_TURN;
    LONG MinuteSin = InbvClockSin(MinuteAngle), MinuteCos = InbvClockCos(MinuteAngle);
    LONG HourSin = InbvClockSin(HourAngle), HourCos = InbvClockCos(HourAngle);
    LONG Lit;
    LONGLONG Den = 2LL * INBV_CLOCK_SUBPIXELS * S->Width;
    ULONG x, y, sx, sy;

    Lit = (Sweep >= INBV_CLOCK_TURN) ? 4 * INBV_CLOCK_PSEUDO :
          InbvClockPseudoAngle(InbvClockSin(Sweep), InbvClockCos(Sweep));

    for (y = 0; y < S->Height; y++)
    {
        PULONG Row = S->Frame + (SIZE_T)y * S->Width;

        for (x = 0; x < S->Width; x++)
        {
            ULONG Sum = 0;

            for (sy = 0; sy < INBV_CLOCK_SUBPIXELS; sy++)
            {
                LONG Y = (LONG)(((LONGLONG)((y * INBV_CLOCK_SUBPIXELS + sy) * 2 + 1) * Scale) / Den) - Center;

                for (sx = 0; sx < INBV_CLOCK_SUBPIXELS; sx++)
                {
                    LONG X = (LONG)(((LONGLONG)((x * INBV_CLOCK_SUBPIXELS + sx) * 2 + 1) * Scale) / Den) - Center;
                    LONG Distance2 = X * X + Y * Y;

                    if (Distance2 >= Inner2 && Distance2 <= Outer2)
                    {
                        Sum += (InbvClockPseudoAngle(X, -Y) < Lit) ? INBV_CLOCK_LIT : INBV_CLOCK_DIM;
                    }
                    else if (Distance2 <= Cap2 ||
                             InbvClockInMark(X, Y) ||
                             InbvClockInHand(&InbvClockHourHand, HourSin, HourCos, X, Y) ||
                             InbvClockInHand(&InbvClockMinuteHand, MinuteSin, MinuteCos, X, Y))
                    {
                        Sum += INBV_CLOCK_LIT;
                    }
                }
            }

            Row[x] = S->Lut[min((Sum * 255) / Full, 255UL)];
        }
    }
}

static VOID NTAPI
InbvGopLogoThread(PVOID Context)
{
    LARGE_INTEGER Delay;
    ULONGLONG Now, Last, Next, Start;
    ULONG Shown = 0, Target, Tick, Sweep;
    ULONG DrawnSweep = MAXULONG, DrawnTick = MAXULONG;

    UNREFERENCED_PARAMETER(Context);
    Start = Last = Next = KeQueryInterruptTime();

    for (;;)
    {
        Now = KeQueryInterruptTime();
        Target = (ULONG)ReadNoFence(&g_LogoTarget);
        if (Shown < Target)
        {
            Shown = (ULONG)min((ULONGLONG)Target,
                               Shown + (Now - Last) * INBV_LOGO_PROGRESS_RATE / 10000000);
        }
        Sweep = InbvClockSweep(Shown);
        Tick = (ULONG)((Now - Start) / ((ULONGLONG)INBV_CLOCK_TICK_MS * 10000));
        if (Sweep != DrawnSweep || Tick != DrawnTick)
        {
            InbvClockRender(Sweep, Tick);
            if (!InbvGopLogoBlit())
                break;
            DrawnSweep = Sweep;
            DrawnTick = Tick;
        }

        Last = Now;
        Next += g_Logo.FrameInterval;
        Now = KeQueryInterruptTime();
        if (Next <= Now)
            Next = Now + g_Logo.FrameInterval;
        Delay.QuadPart = (LONGLONG)(Now - Next);
        if (KeWaitForSingleObject(&g_LogoStop,
                                  Executive,
                                  KernelMode,
                                  FALSE,
                                  &Delay) != STATUS_TIMEOUT)
        {
            break;
        }
    }

    InbvClockRender(INBV_CLOCK_TURN, (DrawnTick == MAXULONG) ? 0 : DrawnTick);
    InbvGopLogoBlit();

    InbvGopLogoResetState();
    KeSetEvent(&g_LogoDone, IO_NO_INCREMENT, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

CODE_SEG("INIT")
static BOOLEAN
InbvGopLogoSetup(
    _In_ ULONG ScreenWidth,
    _In_ ULONG ScreenHeight)
{
    INBV_LOGO_STATE *S = &g_Logo;
    LOADER_PARAMETER_FRAMEBUFFER FbInfo;
    ULONG RedShift, GreenShift, BlueShift;
    ULONG RedMax, GreenMax, BlueMax;
    ULONG HalfHeight, CenterY, TopHalf, Lift, i, Root;
    ULONG Increment, Frame100ns;

    RtlZeroMemory(S, sizeof(*S));

    if (!InbvGopQueryInfo(&FbInfo))
        return FALSE;

    S->Width = InbvGopScaleForDpi(INBV_LOGO_WIDTH, FbInfo.Dpi);
    S->Height = S->Width;

    if (S->Width == 0 ||
        S->Width > ScreenWidth ||
        S->Height > ScreenHeight)
    {
        return FALSE;
    }

    S->Left = (ScreenWidth - S->Width) / 2;

    HalfHeight = ScreenHeight / 2;
    CenterY = (ULONG)(HalfHeight +
                      (ScreenHeight - HalfHeight) * INBV_CENTERMARK_VPOS);
    TopHalf = (ULONG)(((ULONGLONG)S->Height * INBV_LOGO_TOP_WIDTH) / (2 * INBV_LOGO_WIDTH));
    Lift = InbvGopScaleForDpi(INBV_LOGO_LIFT, FbInfo.Dpi);
    S->Top = (CenterY > TopHalf + Lift) ? (CenterY - TopHalf - Lift) : 0;
    if (S->Top + S->Height > ScreenHeight)
        S->Top = ScreenHeight - S->Height;

    {
        VID_DISPLAY_INFO DisplayInfo;
        ULONG LogoBottom;

        InbvQueryDisplayInfo(&DisplayInfo);
        if (DisplayInfo.PhysicalHeight && DisplayInfo.Height && DisplayInfo.Width &&
            DisplayInfo.CharacterWidth && DisplayInfo.CharacterHeight < DisplayInfo.Height)
        {
            LogoBottom = (ULONG)(((ULONGLONG)(S->Top + S->Height) * DisplayInfo.Height) /
                                 DisplayInfo.PhysicalHeight);
            g_Status.Width = DisplayInfo.Width;
            g_Status.CharWidth = DisplayInfo.CharacterWidth;
            g_Status.Height = DisplayInfo.CharacterHeight;
            g_Status.Top = (LogoBottom + DisplayInfo.Height) / 2 - DisplayInfo.CharacterHeight / 2;
            if (g_Status.Top + g_Status.Height > DisplayInfo.Height)
                g_Status.Top = DisplayInfo.Height - g_Status.Height;
            g_Status.PixelTop = (ULONG)(((ULONGLONG)g_Status.Top * DisplayInfo.PhysicalHeight) /
                                        DisplayInfo.Height);
            g_Status.PixelHeight = (ULONG)(((ULONGLONG)g_Status.Height * DisplayInfo.PhysicalHeight) /
                                           DisplayInfo.Height);
            g_Status.PixelWidth = DisplayInfo.PhysicalWidth;
            if (g_Status.PixelWidth && g_Status.PixelHeight)
            {
                g_Status.Coverage = ExAllocatePoolWithTag(NonPagedPool,
                                                          (SIZE_T)g_Status.PixelWidth *
                                                          g_Status.PixelHeight,
                                                          INBV_LOGO_POOL_TAG);
                g_Status.Row = ExAllocatePoolWithTag(NonPagedPool,
                                                     (SIZE_T)g_Status.PixelWidth * sizeof(ULONG),
                                                     INBV_LOGO_POOL_TAG);
                if (!g_Status.Coverage || !g_Status.Row)
                    InbvGopStatusFree(g_Status.Coverage, g_Status.Row);
            }
            g_Status.Ready = TRUE;
        }
    }

    RedShift   = InbvMaskShift(FbInfo.RedMask);
    GreenShift = InbvMaskShift(FbInfo.GreenMask);
    BlueShift  = InbvMaskShift(FbInfo.BlueMask);
    RedMax     = InbvMaskMax(FbInfo.RedMask   >> RedShift);
    GreenMax   = InbvMaskMax(FbInfo.GreenMask >> GreenShift);
    BlueMax    = InbvMaskMax(FbInfo.BlueMask  >> BlueShift);

    for (i = 0; i < RTL_NUMBER_OF(S->Lut); ++i)
    {
        S->Lut[i] = InbvPackColor(FbInfo.RedMask, FbInfo.GreenMask, FbInfo.BlueMask,
                                  RedShift, GreenShift, BlueShift,
                                  RedMax, GreenMax, BlueMax,
                                  (UCHAR)(INBV_LOGO_RED * i / 255),
                                  (UCHAR)(INBV_LOGO_GREEN * i / 255),
                                  (UCHAR)(INBV_LOGO_BLUE * i / 255));
        for (Root = 0; (Root + 1) * (Root + 1) <= i * 255; Root++);
        if (i * 255 - Root * Root > Root)
            Root++;
        g_Status.Lut[i] = InbvPackColor(FbInfo.RedMask, FbInfo.GreenMask, FbInfo.BlueMask,
                                        RedShift, GreenShift, BlueShift,
                                        RedMax, GreenMax, BlueMax,
                                        (UCHAR)(INBV_LOGO_RED * Root / 255),
                                        (UCHAR)(INBV_LOGO_GREEN * Root / 255),
                                        (UCHAR)(INBV_LOGO_BLUE * Root / 255));
    }

    Increment = KeQueryTimeIncrement();
    if (Increment == 0)
        Increment = INBV_LOGO_DEFAULT_INCREMENT;

    Frame100ns = (ULONG)INBV_LOGO_FRAME_MS * 10000;
    Frame100ns = ((Frame100ns + Increment - 1) / Increment) * Increment;
    if (Frame100ns == 0)
        Frame100ns = Increment;

    S->FrameInterval = Frame100ns;

    S->Frame = ExAllocatePoolWithTag(NonPagedPool,
                                     (SIZE_T)S->Width * S->Height * sizeof(ULONG),
                                     INBV_LOGO_POOL_TAG);
    if (!S->Frame)
        return FALSE;

    return TRUE;
}

CODE_SEG("INIT")
static VOID
InbvGopLogoStart(
    _In_ ULONG ScreenWidth,
    _In_ ULONG ScreenHeight)
{
    HANDLE Thread;
    OBJECT_ATTRIBUTES ObjAttr;

    if (g_LogoReady)
        return;

    if (!InbvGopLogoSetup(ScreenWidth, ScreenHeight))
        return;

    KeInitializeEvent(&g_LogoStop, NotificationEvent, FALSE);
    KeInitializeEvent(&g_LogoDone, NotificationEvent, FALSE);
    g_LogoReady = TRUE;

    InitializeObjectAttributes(&ObjAttr, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(PsCreateSystemThread(&Thread, 0, &ObjAttr, NULL, NULL,
                                        InbvGopLogoThread, NULL)))
    {
        ZwClose(Thread);
    }
    else
    {
        InbvGopLogoResetState();
        g_LogoReady = FALSE;
    }
}

VOID
NTAPI
InbvIndicateProgress(VOID)
{
    LONG Old, New;

    do
    {
        Old = ReadNoFence(&g_LogoTarget);
        New = Old + (INBV_LOGO_PROGRESS_CEILING - Old) / INBV_LOGO_PROGRESS_SHARE;
        if (New <= Old)
            return;
    } while (InterlockedCompareExchange(&g_LogoTarget, New, Old) != Old);
}

VOID
NTAPI
InbvGopLogoComplete(VOID)
{
    InterlockedExchange(&g_LogoTarget, INBV_LOGO_PROGRESS_MAX);
}

VOID
NTAPI
InbvGopLogoStop(VOID)
{
    if (!g_LogoReady)
        return;

    KeSetEvent(&g_LogoStop, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(&g_LogoDone, Executive, KernelMode, FALSE, NULL);
    g_LogoReady = FALSE;
}

BOOLEAN
NTAPI
InbvGopDisplayStatus(
    _In_ PCSTR String)
{
    CHAR Line[128];
    SIZE_T Start, End, Length, MaxChars;
    ULONG Left, x, y;

    if (!g_Status.Ready)
        return FALSE;

    End = strlen(String);
    while (End != 0 && (String[End - 1] == '\r' || String[End - 1] == '\n' || String[End - 1] == ' '))
        End--;
    Start = End;
    while (Start != 0 && String[Start - 1] != '\r' && String[Start - 1] != '\n')
        Start--;
    while (Start < End && String[Start] == ' ')
        Start++;

    MaxChars = g_Status.Width / g_Status.CharWidth;
    MaxChars = (MaxChars > 2) ? (MaxChars - 2) : 0;
    if (MaxChars >= sizeof(Line))
        MaxChars = sizeof(Line) - 1;
    Length = End - Start;
    if (Length > MaxChars)
        Length = MaxChars;
    if (Length == 0)
        return TRUE;
    RtlCopyMemory(Line, String + Start, Length);
    Line[Length] = '\0';

    InbvAcquireLock();
    if (g_Status.Ready &&
        InbvIsBootDriverInstalled() &&
        InbvGetDisplayState() == INBV_DISPLAY_STATE_OWNED)
    {
        if (g_Status.Coverage &&
            VidRenderStatusText(Line, g_Status.Coverage, g_Status.PixelWidth, g_Status.PixelHeight))
        {
            for (y = 0; y < g_Status.PixelHeight; y++)
            {
                const UCHAR *Source = g_Status.Coverage + (SIZE_T)y * g_Status.PixelWidth;

                for (x = 0; x < g_Status.PixelWidth; x++)
                    g_Status.Row[x] = g_Status.Lut[Source[x]];
                VidBufferToScreenBlt((PUCHAR)g_Status.Row,
                                     0,
                                     g_Status.PixelTop + y,
                                     g_Status.PixelWidth,
                                     1,
                                     g_Status.PixelWidth * sizeof(ULONG));
            }
        }
        else
        {
            InbvGopFillStatusBand();
            Left = (g_Status.Width - (ULONG)Length * g_Status.CharWidth + g_Status.CharWidth) /
                   (2 * g_Status.CharWidth) * g_Status.CharWidth;
            VidSetScrollRegion(Left,
                               g_Status.Top,
                               min(Left + ((ULONG)Length + 1) * g_Status.CharWidth, g_Status.Width) - 1,
                               g_Status.Top + g_Status.Height - 1);
            VidDisplayString(Line);
        }
    }
    InbvReleaseLock();
    return TRUE;
}

VOID
NTAPI
InbvGopClearStatus(VOID)
{
    PUCHAR Coverage;
    PULONG Row;

    if (!g_Status.Ready)
        return;

    InbvAcquireLock();
    if (InbvIsBootDriverInstalled() && InbvGetDisplayState() == INBV_DISPLAY_STATE_OWNED)
        InbvGopFillStatusBand();
    g_Status.Ready = FALSE;
    Coverage = g_Status.Coverage;
    Row = g_Status.Row;
    InbvReleaseLock();

    InbvGopStatusFree(Coverage, Row);
}

static VOID
NTAPI
InbvGopDisplayFilter(
    _Inout_ PCSTR *String)
{
    InbvGopDisplayStatus(*String);
    *String = "";
}

typedef struct _INBV_GOP_RGB
{
    ULONG Red;
    ULONG Green;
    ULONG Blue;
} INBV_GOP_RGB, *PINBV_GOP_RGB;

static UCHAR
InbvGopExtractChannel(ULONG Pixel, ULONG Mask)
{
    ULONG Shift;
    ULONG MaxValue;
    ULONG Value;

    if (!Mask)
        return 0;

    Shift = InbvMaskShift(Mask);
    MaxValue = InbvMaskMax(Mask >> Shift);
    if (!MaxValue)
        return 0;

    Value = (Pixel & Mask) >> Shift;
    return (UCHAR)(((ULONGLONG)Value * 255 + MaxValue / 2) / MaxValue);
}

static PULONG InbvBootScreen;
static ULONG InbvBootScreenWidth;
static ULONG InbvBootScreenHeight;

BOOLEAN
NTAPI
InbvGopCaptureScreen(VOID)
{
    LOADER_PARAMETER_FRAMEBUFFER FbInfo;
    VID_DISPLAY_INFO DisplayInfo;
    PULONG Pixels;
    SIZE_T Count, i;

    if (InbvBootScreen)
        return TRUE;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        !InbvIsBootDriverInstalled() ||
        InbvGetDisplayState() != INBV_DISPLAY_STATE_OWNED ||
        !InbvGetGopFrameBufferInfo(&FbInfo) ||
        !FbInfo.RedMask || !FbInfo.GreenMask || !FbInfo.BlueMask)
    {
        return FALSE;
    }

    InbvQueryDisplayInfo(&DisplayInfo);
    if (!DisplayInfo.PhysicalWidth || !DisplayInfo.PhysicalHeight ||
        DisplayInfo.PhysicalWidth > MAXULONG / sizeof(ULONG) / DisplayInfo.PhysicalHeight)
    {
        return FALSE;
    }

    Count = (SIZE_T)DisplayInfo.PhysicalWidth * DisplayInfo.PhysicalHeight;
    Pixels = ExAllocatePoolWithTag(PagedPool, Count * sizeof(ULONG), INBV_LOGO_POOL_TAG);
    if (!Pixels)
        return FALSE;

    VidScreenToBufferBlt((PUCHAR)Pixels,
                         0,
                         0,
                         DisplayInfo.PhysicalWidth,
                         DisplayInfo.PhysicalHeight,
                         DisplayInfo.PhysicalWidth * sizeof(ULONG));

    if (FbInfo.RedMask == 0x00FF0000 && FbInfo.GreenMask == 0x0000FF00 && FbInfo.BlueMask == 0x000000FF)
    {
        for (i = 0; i < Count; i++)
            Pixels[i] &= 0x00FFFFFF;
    }
    else
    {
        for (i = 0; i < Count; i++)
        {
            ULONG Pixel = Pixels[i];

            Pixels[i] = ((ULONG)InbvGopExtractChannel(Pixel, FbInfo.RedMask) << 16) |
                        ((ULONG)InbvGopExtractChannel(Pixel, FbInfo.GreenMask) << 8) |
                        (ULONG)InbvGopExtractChannel(Pixel, FbInfo.BlueMask);
        }
    }

    InbvBootScreenWidth = DisplayInfo.PhysicalWidth;
    InbvBootScreenHeight = DisplayInfo.PhysicalHeight;
    InterlockedExchangePointer((PVOID *)&InbvBootScreen, Pixels);
    return TRUE;
}

NTSTATUS
NTAPI
InbvQueryBootScreen(
    _Out_writes_bytes_opt_(*Height * Stride) PVOID Bits,
    _In_ LONG Stride,
    _Inout_ PULONG Width,
    _Inout_ PULONG Height)
{
    PULONG Pixels;
    ULONG y;

    if (!Width || !Height)
        return STATUS_INVALID_PARAMETER;

    if (!InbvGopCaptureScreen())
        return STATUS_NOT_FOUND;

    if (!Bits)
    {
        *Width = InbvBootScreenWidth;
        *Height = InbvBootScreenHeight;
        return STATUS_BUFFER_TOO_SMALL;
    }

    if (*Width != InbvBootScreenWidth ||
        *Height != InbvBootScreenHeight ||
        (ULONG)((Stride < 0) ? -Stride : Stride) < InbvBootScreenWidth * sizeof(ULONG))
    {
        return STATUS_INVALID_PARAMETER;
    }

    Pixels = InterlockedExchangePointer((PVOID *)&InbvBootScreen, NULL);
    if (!Pixels)
        return STATUS_NOT_FOUND;

    for (y = 0; y < InbvBootScreenHeight; y++)
    {
        RtlCopyMemory((PUCHAR)Bits + (LONG_PTR)y * Stride,
                      Pixels + (SIZE_T)y * InbvBootScreenWidth,
                      InbvBootScreenWidth * sizeof(ULONG));
    }
    ExFreePoolWithTag(Pixels, INBV_LOGO_POOL_TAG);
    return STATUS_SUCCESS;
}

VOID
NTAPI
InbvDiscardBootScreen(VOID)
{
    PVOID Pixels = InterlockedExchangePointer((PVOID *)&InbvBootScreen, NULL);

    if (Pixels)
        ExFreePoolWithTag(Pixels, INBV_LOGO_POOL_TAG);
}

static VOID
InbvGopReadWordmarkPixel(
    _In_reads_bytes_(Stride * SrcHeight) const UCHAR *Bits,
    ULONG Stride,
    ULONG BitCount,
    BOOLEAN TopDown,
    ULONG SrcHeight,
    ULONG X,
    ULONG Y,
    _In_reads_opt_(PaletteCount) const RGBQUAD *Palette,
    ULONG PaletteCount,
    ULONG RedMask,
    ULONG GreenMask,
    ULONG BlueMask,
    ULONG AlphaMask,
    _Out_ PINBV_GOP_RGB Color)
{
    const UCHAR *Row;

    Row = Bits + (SIZE_T)(TopDown ? Y : (SrcHeight - 1 - Y)) * Stride;
    if (BitCount == 4)
    {
        UCHAR Value = Row[X / 2];
        ULONG Index = (X & 1) ? (Value & 0x0f) : (Value >> 4);

        if (Index >= PaletteCount)
            Index = 0;

        Color->Red = Palette[Index].rgbRed;
        Color->Green = Palette[Index].rgbGreen;
        Color->Blue = Palette[Index].rgbBlue;
    }
    else
    {
        ULONG Pixel;
        ULONG Alpha = 255;

        RtlCopyMemory(&Pixel, Row + (SIZE_T)X * sizeof(Pixel), sizeof(Pixel));
        Color->Red = InbvGopExtractChannel(Pixel, RedMask);
        Color->Green = InbvGopExtractChannel(Pixel, GreenMask);
        Color->Blue = InbvGopExtractChannel(Pixel, BlueMask);

        if (AlphaMask)
            Alpha = InbvGopExtractChannel(Pixel, AlphaMask);

        /* The boot background is black, so premultiply transparent pixels. */
        Color->Red = (Color->Red * Alpha + 127) / 255;
        Color->Green = (Color->Green * Alpha + 127) / 255;
        Color->Blue = (Color->Blue * Alpha + 127) / 255;
    }
}

static
BOOLEAN
InbvGopDrawWordmark(
    _In_ ULONG ScreenWidth,
    _In_ ULONG ScreenHeight,
    _In_opt_ const INBV_GOP_RECT *WordmarkRectOverride)
{
    PUCHAR Bitmap;
    PBITMAPINFOHEADER Header;
    ULONG SrcWidth, SrcHeight, SrcDelta;
    INBV_GOP_RECT WordmarkRect;
    ULONG DstWidth, DstHeight, DestX, DestY;
    BOOLEAN TopDown = FALSE;
    PUCHAR Bits;
    LPRGBQUAD Palette = NULL;
    ULONG PaletteCount = 0;
    ULONG SourceRedMask = 0x00ff0000;
    ULONG SourceGreenMask = 0x0000ff00;
    ULONG SourceBlueMask = 0x000000ff;
    ULONG SourceAlphaMask = 0;

    LOADER_PARAMETER_FRAMEBUFFER FbInfo;
    ULONG RedMask = 0, GreenMask = 0, BlueMask = 0;
    ULONG RedShift = 0, GreenShift = 0, BlueShift = 0;
    ULONG RedMax = 0, GreenMax = 0, BlueMax = 0;

    Bitmap = InbvGetResourceAddress(IDB_REACTOS_GOP_LOGO);
    Header = (PBITMAPINFOHEADER)Bitmap;
    if (!InbvGopValidateWordmarkHeader(Header))
        return FALSE;

    SrcWidth = (ULONG)Header->biWidth;
    SrcHeight = (Header->biHeight < 0) ? (ULONG)(-Header->biHeight) : (ULONG)Header->biHeight;
    TopDown = (Header->biHeight < 0);
    if (!SrcWidth || !SrcHeight)
        return FALSE;

    if (!InbvGopQueryInfo(&FbInfo))
        return FALSE;

    if (WordmarkRectOverride)
    {
        WordmarkRect = *WordmarkRectOverride;
    }
    else
    {
        if (!InbvGopComputeWordmarkRect(ScreenWidth, ScreenHeight, FbInfo.Dpi, &WordmarkRect))
            return FALSE;
    }

    DstWidth = WordmarkRect.Width;
    DstHeight = WordmarkRect.Height;
    DestX = WordmarkRect.X;
    DestY = WordmarkRect.Y;

    if (!DstWidth || !DstHeight || DestX >= ScreenWidth || DestY >= ScreenHeight)
    {
        return FALSE;
    }

    DstWidth = min(DstWidth, ScreenWidth - DestX);
    DstHeight = min(DstHeight, ScreenHeight - DestY);

    RedMask = FbInfo.RedMask; GreenMask = FbInfo.GreenMask; BlueMask = FbInfo.BlueMask;
    RedShift = InbvMaskShift(RedMask); GreenShift = InbvMaskShift(GreenMask); BlueShift = InbvMaskShift(BlueMask);
    RedMax = InbvMaskMax(RedMask >> RedShift); GreenMax = InbvMaskMax(GreenMask >> GreenShift); BlueMax = InbvMaskMax(BlueMask >> BlueShift);

    Bits = Bitmap + Header->biSize;
    if (Header->biBitCount == 4)
    {
        PaletteCount = Header->biClrUsed ? min(Header->biClrUsed, 16UL) : 16;
        Palette = (LPRGBQUAD)Bits;
        Bits += PaletteCount * sizeof(*Palette);
    }
    else if (Header->biCompression == BI_BITFIELDS)
    {
        const ULONG *Masks = (const ULONG *)(Bitmap + sizeof(BITMAPINFOHEADER));

        SourceRedMask = Masks[0];
        SourceGreenMask = Masks[1];
        SourceBlueMask = Masks[2];

        /*
         * V4/V5 headers embed four masks after the common 40-byte header.
         * A 40-byte BITMAPINFOHEADER stores three masks immediately before
         * the pixel array instead.
         */
        if (Header->biSize >= sizeof(BITMAPINFOHEADER) + 4 * sizeof(ULONG))
            SourceAlphaMask = Masks[3];
        else
            Bits += 3 * sizeof(*Masks);

        if (!SourceRedMask || !SourceGreenMask || !SourceBlueMask)
            return FALSE;
    }

    SrcDelta = (ULONG)((((ULONGLONG)SrcWidth * Header->biBitCount + 31) / 32) * 4);
    if (!SrcDelta)
        return FALSE;

    for (ULONG dy = 0; dy < DstHeight; dy++)
    {
        ULONG sy = (ULONG)min((ULONGLONG)SrcHeight - 1,
                              ((ULONGLONG)dy * SrcHeight) / DstHeight);
        ULONG sy1 = (DstHeight < SrcHeight) ? min(sy + 1, SrcHeight - 1) : sy;

        static ULONG LineBuf[1024];
        ULONG produced = 0;
        while (produced < DstWidth)
        {
            ULONG toDo = min((ULONG)1024, DstWidth - produced);
            for (ULONG dx = 0; dx < toDo; dx++)
            {
                ULONG sx0 = (ULONG)min((ULONGLONG)SrcWidth - 1,
                                       ((ULONGLONG)(produced + dx) * SrcWidth) /
                                       DstWidth);
                ULONG sx1 = (DstWidth < SrcWidth) ? min(sx0 + 1, SrcWidth - 1) : sx0;
                INBV_GOP_RGB C00, C10, C01, C11;
                ULONG r, g, b;

                InbvGopReadWordmarkPixel(Bits, SrcDelta, Header->biBitCount,
                                         TopDown, SrcHeight, sx0, sy,
                                         Palette, PaletteCount,
                                         SourceRedMask, SourceGreenMask,
                                         SourceBlueMask, SourceAlphaMask, &C00);
                InbvGopReadWordmarkPixel(Bits, SrcDelta, Header->biBitCount,
                                         TopDown, SrcHeight, sx1, sy,
                                         Palette, PaletteCount,
                                         SourceRedMask, SourceGreenMask,
                                         SourceBlueMask, SourceAlphaMask, &C10);
                InbvGopReadWordmarkPixel(Bits, SrcDelta, Header->biBitCount,
                                         TopDown, SrcHeight, sx0, sy1,
                                         Palette, PaletteCount,
                                         SourceRedMask, SourceGreenMask,
                                         SourceBlueMask, SourceAlphaMask, &C01);
                InbvGopReadWordmarkPixel(Bits, SrcDelta, Header->biBitCount,
                                         TopDown, SrcHeight, sx1, sy1,
                                         Palette, PaletteCount,
                                         SourceRedMask, SourceGreenMask,
                                         SourceBlueMask, SourceAlphaMask, &C11);

                r = (C00.Red + C10.Red + C01.Red + C11.Red) / 4;
                g = (C00.Green + C10.Green + C01.Green + C11.Green) / 4;
                b = (C00.Blue + C10.Blue + C01.Blue + C11.Blue) / 4;

                LineBuf[dx] = InbvPackColor(RedMask,GreenMask,BlueMask,
                                             RedShift,GreenShift,BlueShift,
                                             RedMax,GreenMax,BlueMax,
                                             (UCHAR)r,(UCHAR)g,(UCHAR)b);
            }
            VidBufferToScreenBlt((PUCHAR)LineBuf,
                                 DestX + produced,
                                 DestY + dy,
                                 toDo,
                                 1,
                                 toDo * sizeof(ULONG));
            produced += toDo;
        }
    }

    return TRUE;
}

CODE_SEG("INIT")
BOOLEAN
NTAPI
InbvGopHandleBootBitmap(VOID)
{
    LOADER_PARAMETER_FRAMEBUFFER FbInfo;
    VID_DISPLAY_INFO DisplayInfo;
    ULONG Width, Height;
    BOOLEAN WordmarkDrawn;

    if (!InbvGopQueryInfo(&FbInfo))
        return FALSE;

    /* Native 32-bit blits use physical dimensions after rotation. */
    InbvQueryDisplayInfo(&DisplayInfo);
    Width = DisplayInfo.PhysicalWidth;
    Height = DisplayInfo.PhysicalHeight;
    if ((Width == 0) || (Height == 0))
        return FALSE;

    InbvSetTextColor(BV_COLOR_WHITE);
    InbvInstallDisplayStringFilter(InbvGopDisplayFilter);

    WordmarkDrawn = InbvGopDrawWordmark(Width, Height, NULL);
    InbvGopLogoStart(Width, Height);

    if (!WordmarkDrawn)
    {
        static const CHAR LoadingMsg[] = "ReactOS";
        ULONG CharW;
        ULONG msgPx;
        ULONG x;
        ULONG y;

        CharW = DisplayInfo.CharacterWidth ? DisplayInfo.CharacterWidth : 8;
        msgPx = (ULONG)(sizeof(LoadingMsg) - 1) * CharW;
        x = (DisplayInfo.Width > msgPx) ? ((DisplayInfo.Width - msgPx) / 2) : 0;
        y = (ULONG)(DisplayInfo.Height * INBV_WORDMARK_TOP_VPOS + 0.5f);
        VidDisplayStringXY(LoadingMsg, x, y, TRUE);
    }

    InbvEnableDisplayString(FALSE);
    return TRUE;
}
