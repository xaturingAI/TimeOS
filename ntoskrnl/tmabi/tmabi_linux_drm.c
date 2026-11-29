/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_drm.c
 * PURPOSE:         Linux personality: DRM/KMS display device /dev/dri/card0
 *                  over the firmware frame buffer (docs/design/linux-drm.md)
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#include <drivers/tmdisplay.h>
#define NDEBUG
#include <debug.h>

VOID NTAPI InbvSetDisplayOwnership(_In_ BOOLEAN DisplayOwned);

#define TM_DRM_TAG              'rDmT'
#define TM_DRM_MAJOR            226

#define TM_EPERM                1
#define TM_ENOENT               2
#define TM_EINTR                4
#define TM_ENXIO                6
#define TM_EAGAIN               11
#define TM_ENOMEM               12
#define TM_EACCES               13
#define TM_EFAULT               14
#define TM_EBUSY                16
#define TM_ENODEV               19
#define TM_EINVAL               22
#define TM_EBADF                9
#define TM_EMFILE               24
#define TM_ENOTTY               25
#define TM_ENOSPC               28
#define TM_ENOSYS               38
#define TM_EOPNOTSUPP           95
#define TM_O_NONBLOCK           0x800
#define TM_O_CLOEXEC            0x80000
#define TM_POLLIN               0x0001
#define TM_POLLRDNORM           0x0040

#define TM_DRM_ID_PLANE         31
#define TM_DRM_ID_CRTC          32
#define TM_DRM_ID_ENCODER       33
#define TM_DRM_ID_CONNECTOR     34
#define TM_DRM_ID_FIRST         40

#define TM_DRM_PROP_EDID        1
#define TM_DRM_PROP_DPMS        2
#define TM_DRM_PROP_LINK        3
#define TM_DRM_PROP_NONDESKTOP  4
#define TM_DRM_PROP_TILE        5
#define TM_DRM_PROP_TYPE        6
#define TM_DRM_PROP_VRR         7
#define TM_DRM_PROP_FB_ID       8
#define TM_DRM_PROP_IN_FENCE    9
#define TM_DRM_PROP_CRTC_ID     10
#define TM_DRM_PROP_CRTC_X      11
#define TM_DRM_PROP_CRTC_Y      12
#define TM_DRM_PROP_CRTC_W      13
#define TM_DRM_PROP_CRTC_H      14
#define TM_DRM_PROP_SRC_X       15
#define TM_DRM_PROP_SRC_Y       16
#define TM_DRM_PROP_SRC_W       17
#define TM_DRM_PROP_SRC_H       18
#define TM_DRM_PROP_IN_FORMATS  19
#define TM_DRM_PROP_DAMAGE      20
#define TM_DRM_PROP_ACTIVE      21
#define TM_DRM_PROP_MODE_ID     22
#define TM_DRM_PROP_OUT_FENCE   23
#define TM_DRM_PROP_PASSIVE_VRR 24
#define TM_DRM_PROP_COUNT       24
#define TM_DRM_PROPS_MAX        16

#define TM_DRM_OBJ_CRTC         0xccccccccU
#define TM_DRM_OBJ_CONNECTOR    0xc0c0c0c0U
#define TM_DRM_OBJ_ENCODER      0xe0e0e0e0U
#define TM_DRM_OBJ_PROPERTY     0xb0b0b0b0U
#define TM_DRM_OBJ_FB           0xfbfbfbfbU
#define TM_DRM_OBJ_BLOB         0xbbbbbbbbU
#define TM_DRM_OBJ_PLANE        0xeeeeeeeeU

#define TM_DRM_PROP_RANGE       0x02
#define TM_DRM_PROP_IMMUTABLE   0x04
#define TM_DRM_PROP_ENUM        0x08
#define TM_DRM_PROP_BLOB        0x10
#define TM_DRM_PROP_OBJECT      0x40
#define TM_DRM_PROP_SIGNED      0x80
#define TM_DRM_PROP_ATOMIC      0x80000000

#define TM_DRM_ATOMIC_EVENT     0x0001
#define TM_DRM_ATOMIC_ASYNC     0x0002
#define TM_DRM_ATOMIC_TEST_ONLY 0x0100
#define TM_DRM_ATOMIC_NONBLOCK  0x0200
#define TM_DRM_ATOMIC_MODESET   0x0400
#define TM_DRM_ATOMIC_FLAGS     0x0703

#define TM_DRM_FORMAT_XRGB8888  0x34325258
#define TM_DRM_FORMAT_ARGB8888  0x34325241
#define TM_DRM_EVENT_FLIP       0x02
#define TM_DRM_FLIP_EVENT       0x01
#define TM_DRM_FLIP_FLAGS       0x0f
#define TM_DRM_EVENT_SPACE      4096
#define TM_DRM_MAP_BASE         0x100000000ULL
#define TM_DRM_MAP_STRIDE       0x10000000ULL
#define TM_DRM_MAX_DIM          4096
#define TM_DRM_FRAME_100NS      166667
#define TM_DRM_REFRESH_100NS    2500000

typedef struct _TM_DRM_MODEINFO
{
    ULONG Clock;
    USHORT HDisplay, HSyncStart, HSyncEnd, HTotal, HSkew;
    USHORT VDisplay, VSyncStart, VSyncEnd, VTotal, VScan;
    ULONG VRefresh;
    ULONG Flags;
    ULONG Type;
    CHAR Name[32];
} TM_DRM_MODEINFO;

typedef struct _TM_DRM_GEM
{
    LONG Ref;
    ULONG Id;
    PVOID Section;
    PVOID View;
    SIZE_T Size;
    ULONG64 MapOffset;
    PTMFS_FILE DmaBuf;
} TM_DRM_GEM, *PTM_DRM_GEM;

typedef struct _TM_DRM_DMABUF
{
    PTM_DRM_GEM Gem;
    PTMFS_FILE File;
} TM_DRM_DMABUF, *PTM_DRM_DMABUF;

typedef struct _TM_DRM_HANDLE
{
    LIST_ENTRY Entry;
    ULONG Handle;
    PTM_DRM_GEM Gem;
} TM_DRM_HANDLE, *PTM_DRM_HANDLE;

typedef struct _TM_DRM_FILE TM_DRM_FILE, *PTM_DRM_FILE;

typedef struct _TM_DRM_FB
{
    LIST_ENTRY Entry;
    ULONG Id;
    LONG Ref;
    PTM_DRM_FILE Owner;
    ULONG Width, Height, Format, Pitch, Offset;
    PTM_DRM_GEM Gem;
} TM_DRM_FB, *PTM_DRM_FB;

typedef struct _TM_DRM_EVENT
{
    LIST_ENTRY Entry;
    ULONG Length;
    UCHAR Data[32];
} TM_DRM_EVENT, *PTM_DRM_EVENT;

typedef struct _TM_DRM_BLOB
{
    LIST_ENTRY Entry;
    ULONG Id;
    PTM_DRM_FILE Owner;
    ULONG Length;
    UCHAR Data[ANYSIZE_ARRAY];
} TM_DRM_BLOB, *PTM_DRM_BLOB;

struct _TM_DRM_FILE
{
    LIST_ENTRY Entry;
    LIST_ENTRY Handles;
    LIST_ENTRY Events;
    ULONG EventBytes;
    ULONG NextHandle;
    ULONG Magic;
    BOOLEAN Universal;
    BOOLEAN Atomic;
    BOOLEAN Authenticated;
    BOOLEAN WasMaster;
};

typedef struct _TM_DRM_DEVICE
{
    BOOLEAN Present;
    LOADER_PARAMETER_FRAMEBUFFER Fb;
    PUCHAR Screen;
    ULONG Width, Height, ScreenPitch;
    BOOLEAN DirectCopy;
    TM_DRM_MODEINFO Mode;
    KGUARDED_MUTEX Lock;
    LIST_ENTRY Files;
    LIST_ENTRY Fbs;
    LIST_ENTRY Blobs;
    PTM_DRM_FILE Master;
    PTM_DRM_FB CrtcFb;
    BOOLEAN CrtcActive;
    PTM_DRM_FB PendingFb;
    PTM_DRM_FILE PendingFile;
    BOOLEAN PendingEvent;
    ULONG64 PendingUserData;
    ULONG Sequence;
    ULONG NextId;
    ULONG NextMagic;
    ULONG64 DpmsValue;
    BOOLEAN Dirty;
    volatile BOOLEAN Owned;
    BOOLEAN SavedStrings;
    ULONG Vt;
    BOOLEAN PowerOff;
    BOOLEAN TextShown;
    ULONG AtomicMode;
    UCHAR ModeData[68];
    ULONG KernelModeBlob;
    ULONG FormatsBlob;
    ULONG64 LastFull;
    KEVENT Wake;
    HANDLE Thread;
} TM_DRM_DEVICE;

static TM_DRM_DEVICE TmDrm;
static PCALLBACK_OBJECT TmDrmHandoff;
static ULONG64 TmDrmLogged[4];

static
VOID
TmDrmLock(VOID)
{
    KeAcquireGuardedMutex(&TmDrm.Lock);
}

static
VOID
TmDrmUnlock(VOID)
{
    KeReleaseGuardedMutex(&TmDrm.Lock);
}

static
VOID
TmDrmGemRelease(
    _In_ PTM_DRM_GEM Gem)
{
    if (InterlockedDecrement(&Gem->Ref) == 0)
    {
        if (Gem->View != NULL)
        {
            MmUnmapViewInSystemSpace(Gem->View);
        }
        ObDereferenceObject(Gem->Section);
        ExFreePoolWithTag(Gem, TM_DRM_TAG);
    }
}

static
VOID
TmDrmFbReleaseLocked(
    _In_ PTM_DRM_FB Fb)
{
    if (--Fb->Ref == 0)
    {
        TmDrmGemRelease(Fb->Gem);
        ExFreePoolWithTag(Fb, TM_DRM_TAG);
    }
}

static
PTM_DRM_FB
TmDrmFindFbLocked(
    _In_ ULONG Id)
{
    PLIST_ENTRY Entry;

    for (Entry = TmDrm.Fbs.Flink; Entry != &TmDrm.Fbs; Entry = Entry->Flink)
    {
        PTM_DRM_FB Fb = CONTAINING_RECORD(Entry, TM_DRM_FB, Entry);

        if (Fb->Id == Id)
        {
            return Fb;
        }
    }
    return NULL;
}

static
PTM_DRM_HANDLE
TmDrmFindHandleLocked(
    _In_ PTM_DRM_FILE File,
    _In_ ULONG Handle)
{
    PLIST_ENTRY Entry;

    for (Entry = File->Handles.Flink; Entry != &File->Handles; Entry = Entry->Flink)
    {
        PTM_DRM_HANDLE H = CONTAINING_RECORD(Entry, TM_DRM_HANDLE, Entry);

        if (H->Handle == Handle)
        {
            return H;
        }
    }
    return NULL;
}

static
ULONG
TmDrmAddHandleLocked(
    _In_ PTM_DRM_FILE File,
    _In_ PTM_DRM_GEM Gem)
{
    PTM_DRM_HANDLE H = ExAllocatePoolWithTag(NonPagedPool, sizeof(*H), TM_DRM_TAG);

    if (H == NULL)
    {
        return 0;
    }
    InterlockedIncrement(&Gem->Ref);
    H->Gem = Gem;
    H->Handle = ++File->NextHandle;
    InsertTailList(&File->Handles, &H->Entry);
    return H->Handle;
}

static
VOID
TmDrmQueueEventLocked(
    _In_ PTM_DRM_FILE File,
    _In_ ULONG Type,
    _In_ ULONG64 UserData)
{
    PTM_DRM_EVENT Event;
    ULONG64 Now = KiQueryInterruptTimePrecise(NULL, TRUE);
    ULONG Values[4];

    Event = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Event), TM_DRM_TAG);
    if (Event == NULL)
    {
        return;
    }
    RtlZeroMemory(Event, sizeof(*Event));
    Event->Length = 32;
    Values[0] = Type;
    Values[1] = 32;
    RtlCopyMemory(Event->Data, Values, 8);
    RtlCopyMemory(Event->Data + 8, &UserData, 8);
    Values[0] = (ULONG)(Now / 10000000ULL);
    Values[1] = (ULONG)((Now % 10000000ULL) / 10);
    Values[2] = TmDrm.Sequence;
    Values[3] = TM_DRM_ID_CRTC;
    RtlCopyMemory(Event->Data + 16, Values, 16);
    InsertTailList(&File->Events, &Event->Entry);
    File->EventBytes += Event->Length;
}

static
VOID
TmDrmSetCrtcLocked(
    _In_opt_ PTM_DRM_FB Fb)
{
    PTM_DRM_FB Old = TmDrm.CrtcFb;

    if (Fb != NULL)
    {
        Fb->Ref++;
    }
    TmDrm.CrtcFb = Fb;
    TmDrm.CrtcActive = (Fb != NULL);
    TmDrm.PowerOff = FALSE;
    TmDrm.AtomicMode = 0;
    TmDrm.Dirty = TRUE;
    if (Old != NULL)
    {
        TmDrmFbReleaseLocked(Old);
    }
    KeSetEvent(&TmDrm.Wake, IO_NO_INCREMENT, FALSE);
}

static
VOID
TmDrmFinishFlipLocked(
    _In_ PTM_DRM_FB Shown)
{
    PTM_DRM_FB Fb = TmDrm.PendingFb;

    if (Fb == NULL || Fb != Shown)
    {
        return;
    }
    TmDrm.PendingFb = NULL;
    if (TmDrm.PendingEvent && TmDrm.PendingFile != NULL)
    {
        TmDrmQueueEventLocked(TmDrm.PendingFile, TM_DRM_EVENT_FLIP, TmDrm.PendingUserData);
    }
    TmDrm.PendingFile = NULL;
    TmDrm.PendingEvent = FALSE;
    TmDrmFbReleaseLocked(Fb);
}

static
BOOLEAN
TmDrmMapGem(
    _In_ PTM_DRM_GEM Gem)
{
    SIZE_T Size = 0;
    PVOID View = NULL;

    if (Gem->View != NULL)
    {
        return TRUE;
    }
    if (!NT_SUCCESS(MmMapViewInSystemSpace(Gem->Section, &View, &Size)))
    {
        return FALSE;
    }
    if (InterlockedCompareExchangePointer(&Gem->View, View, NULL) != NULL)
    {
        MmUnmapViewInSystemSpace(View);
    }
    return TRUE;
}

static
VOID
TmDrmCopy(
    _In_ PTM_DRM_FB Fb)
{
    PUCHAR Source;
    ULONG Rows = min(Fb->Height, TmDrm.Height), Columns = min(Fb->Width, TmDrm.Width), y, x;

    if (TmDrm.Screen == NULL || !TmDrmMapGem(Fb->Gem))
    {
        return;
    }
    Source = (PUCHAR)Fb->Gem->View + Fb->Offset;
    __try
    {
        for (y = 0; y < Rows; y++)
        {
            PULONG From = (PULONG)(Source + (SIZE_T)y * Fb->Pitch);
            PULONG To = (PULONG)(TmDrm.Screen + (SIZE_T)y * TmDrm.ScreenPitch);

            if (TmDrm.DirectCopy)
            {
                RtlCopyMemory(To, From, (SIZE_T)Columns * 4);
            }
            else
            {
                for (x = 0; x < Columns; x++)
                {
                    ULONG P = From[x];

                    To[x] = ((P >> 16) & 0xff) | (P & 0xff00) | ((P & 0xff) << 16);
                }
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        DPRINT1("TMABI LINUX: drm copy faulted\n");
    }
}

static
VOID
TmDrmOwnScreen(
    _In_ BOOLEAN Own)
{
    if (Own == TmDrm.Owned)
    {
        return;
    }
    if (Own)
    {
        InbvAcquireDisplayOwnership();
        TmDrm.SavedStrings = InbvEnableDisplayString(FALSE);
        TmDrm.Dirty = TRUE;
    }
    else
    {
        InbvEnableDisplayString(TmDrm.SavedStrings);
        InbvSetDisplayOwnership(FALSE);
    }
    TmDrm.Owned = Own;
    if (TmDrmHandoff != NULL)
    {
        ExNotifyCallback(TmDrmHandoff, Own ? TM_DISPLAY_TO_LINUX : TM_DISPLAY_TO_NT, NULL);
    }
    DPRINT1("TMABI LINUX: drm %s the screen\n", Own ? "takes" : "gives back");
}

static
VOID
NTAPI
TmDrmThread(
    _In_ PVOID Context)
{
    LARGE_INTEGER Delay;

    UNREFERENCED_PARAMETER(Context);
    Delay.QuadPart = -(LONGLONG)TM_DRM_FRAME_100NS;
    for (;;)
    {
        PTM_DRM_FB Show = NULL, Flipped = NULL;
        BOOLEAN Want, Text;
        ULONG64 Now;

        KeWaitForSingleObject(&TmDrm.Wake, Executive, KernelMode, FALSE, &Delay);
        Now = KeQueryInterruptTime();
        TmDrmLock();
        TmDrm.Sequence++;
        if (TmDrm.PendingFb != NULL)
        {
            Flipped = TmDrm.PendingFb;
            if (TmDrm.CrtcActive)
            {
                TmDrmSetCrtcLocked(Flipped);
            }
        }
        Want = TmDrm.CrtcActive && !TmDrm.PowerOff && TmDrm.Master != NULL;
        Text = FALSE;
#ifdef ENABLE_TM_LINUX_VT
        Want = Want && TmDrm.Vt == TmLinuxVtActive();
        Text = !Want && TmLinuxVtShowsText();
#endif
        TmDrmOwnScreen(Want || Text);
        if (Want && TmDrm.TextShown)
        {
            TmDrm.Dirty = TRUE;
        }
        if (TmDrm.Owned && Want && TmDrm.CrtcFb != NULL && (TmDrm.Dirty || Now - TmDrm.LastFull >= TM_DRM_REFRESH_100NS))
        {
            Show = TmDrm.CrtcFb;
            Show->Ref++;
            TmDrm.Dirty = FALSE;
            TmDrm.LastFull = Now;
        }
        TmDrmUnlock();

        if (Show != NULL)
        {
            TmDrmCopy(Show);
        }
#ifdef ENABLE_TM_LINUX_VT
        if (Text && TmDrm.Owned && TmDrm.Screen != NULL)
        {
            TmLinuxVtConsoleRender(TmDrm.Screen, TmDrm.ScreenPitch, TmDrm.DirectCopy, !TmDrm.TextShown);
        }
#endif
        TmDrm.TextShown = Text && TmDrm.Owned;

        TmDrmLock();
        if (Show != NULL)
        {
            TmDrmFbReleaseLocked(Show);
        }
        TmDrmFinishFlipLocked(Flipped);
        TmDrmUnlock();
    }
}

static
PTM_DRM_BLOB
TmDrmFindBlobLocked(
    _In_ ULONG Id)
{
    PLIST_ENTRY Entry;

    for (Entry = TmDrm.Blobs.Flink; Entry != &TmDrm.Blobs; Entry = Entry->Flink)
    {
        PTM_DRM_BLOB Blob = CONTAINING_RECORD(Entry, TM_DRM_BLOB, Entry);

        if (Blob->Id == Id)
        {
            return Blob;
        }
    }
    return NULL;
}

static
ULONG
TmDrmAddKernelBlobLocked(
    _In_reads_bytes_(Length) const VOID *Data,
    _In_ ULONG Length)
{
    PTM_DRM_BLOB Blob = ExAllocatePoolWithTag(PagedPool, FIELD_OFFSET(TM_DRM_BLOB, Data) + Length, TM_DRM_TAG);

    if (Blob == NULL)
    {
        return 0;
    }
    RtlCopyMemory(Blob->Data, Data, Length);
    Blob->Length = Length;
    Blob->Owner = NULL;
    Blob->Id = TmDrm.NextId++;
    InsertTailList(&TmDrm.Blobs, &Blob->Entry);
    return Blob->Id;
}

static
PTMFS_DENTRY
TmDrmSysText(
    _In_ PTMFS_DENTRY Directory,
    _In_ PCSTR Name,
    _In_ PCSTR Text)
{
    TmfsSysTextFile(Directory, Name, Text, 0444, 0);
    return Directory;
}

VOID
TmLinuxDrmScan(VOID)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMFS_DENTRY Dev = NULL, Dri, Node, Platform, Card, Connector, Bus;
    PHYSICAL_ADDRESS Physical;
    CHAR Text[160];
    OBJECT_ATTRIBUTES Attributes;

    if (TmDrm.Present || !InbvGetGopFrameBufferInfo(&TmDrm.Fb))
    {
        return;
    }
    if (TmDrm.Fb.HorizontalResolution == 0 || TmDrm.Fb.VerticalResolution == 0 ||
        TmDrm.Fb.PixelsPerScanLine < TmDrm.Fb.HorizontalResolution || TmDrm.Fb.FrameBufferSize == 0)
    {
        return;
    }
    if (!((TmDrm.Fb.RedMask == 0xff0000 && TmDrm.Fb.GreenMask == 0xff00 && TmDrm.Fb.BlueMask == 0xff) ||
          (TmDrm.Fb.RedMask == 0xff && TmDrm.Fb.GreenMask == 0xff00 && TmDrm.Fb.BlueMask == 0xff0000)))
    {
        DPRINT1("TMABI LINUX: frame buffer pixel format not 8:8:8:8, no /dev/dri\n");
        return;
    }
    TmDrm.DirectCopy = (TmDrm.Fb.BlueMask == 0xff);
    TmDrm.Width = min(TmDrm.Fb.HorizontalResolution, (ULONG)TM_DRM_MAX_DIM);
    TmDrm.Height = min(TmDrm.Fb.VerticalResolution, (ULONG)TM_DRM_MAX_DIM);
    TmDrm.ScreenPitch = TmDrm.Fb.PixelsPerScanLine * 4;
    Physical.QuadPart = TmDrm.Fb.FrameBufferBase.QuadPart;
    TmDrm.Screen = MmMapIoSpace(Physical, TmDrm.Fb.FrameBufferSize, MmWriteCombined);
    if (TmDrm.Screen == NULL)
    {
        TmDrm.Screen = MmMapIoSpace(Physical, TmDrm.Fb.FrameBufferSize, MmNonCached);
    }
    if (TmDrm.Screen == NULL)
    {
        return;
    }
#ifdef ENABLE_TM_LINUX_VT
    TmLinuxVtConsoleInit(TmDrm.Width, TmDrm.Height);
    if (TmInitNoGuiBoot)
    {
        TmLinuxVtBootTextBegin();
    }
#endif

    RtlZeroMemory(&TmDrm.Mode, sizeof(TmDrm.Mode));
    TmDrm.Mode.Clock = (ULONG)((ULONG64)TmDrm.Width * TmDrm.Height * 60 / 1000);
    TmDrm.Mode.HDisplay = TmDrm.Mode.HSyncStart = TmDrm.Mode.HSyncEnd = TmDrm.Mode.HTotal = (USHORT)TmDrm.Width;
    TmDrm.Mode.VDisplay = TmDrm.Mode.VSyncStart = TmDrm.Mode.VSyncEnd = TmDrm.Mode.VTotal = (USHORT)TmDrm.Height;
    TmDrm.Mode.VRefresh = 60;
    TmDrm.Mode.Type = 0x48;
    _snprintf(TmDrm.Mode.Name, sizeof(TmDrm.Mode.Name), "%lux%lu", TmDrm.Width, TmDrm.Height);

    KeInitializeGuardedMutex(&TmDrm.Lock);
    InitializeListHead(&TmDrm.Files);
    InitializeListHead(&TmDrm.Fbs);
    InitializeListHead(&TmDrm.Blobs);
    KeInitializeEvent(&TmDrm.Wake, SynchronizationEvent, FALSE);
    {
        UNICODE_STRING Name = RTL_CONSTANT_STRING(TM_DISPLAY_HANDOFF_NAME);
        OBJECT_ATTRIBUTES Handoff;

        InitializeObjectAttributes(&Handoff, &Name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        if (!NT_SUCCESS(ExCreateCallback(&TmDrmHandoff, &Handoff, TRUE, TRUE)))
        {
            TmDrmHandoff = NULL;
        }
    }
    TmDrm.NextId = TM_DRM_ID_FIRST;
    TmDrm.NextMagic = 1;
    {
        ULONG Formats[14];

        RtlZeroMemory(Formats, sizeof(Formats));
        Formats[0] = 1;
        Formats[2] = 1;
        Formats[3] = 24;
        Formats[4] = 1;
        Formats[5] = 32;
        Formats[6] = TM_DRM_FORMAT_XRGB8888;
        Formats[8] = 1;
        C_ASSERT(sizeof(TmDrm.Mode) == 68);
        TmDrm.KernelModeBlob = TmDrmAddKernelBlobLocked(&TmDrm.Mode, sizeof(TmDrm.Mode));
        TmDrm.FormatsBlob = TmDrmAddKernelBlobLocked(Formats, 56);
    }
    TmDrm.Present = TRUE;

    InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(PsCreateSystemThread(&TmDrm.Thread, THREAD_ALL_ACCESS, &Attributes, NULL, NULL, TmDrmThread, NULL)))
    {
        TmDrm.Present = FALSE;
        return;
    }

    if (Superblock != NULL && Superblock->Root != NULL)
    {
        Dev = TmfsLookupCachedDentry(Superblock->Root, "dev", 3);
    }
    if (Dev != NULL && (Dri = TmfsSysDirectory(Dev, "dri")) != NULL)
    {
        if (NT_SUCCESS(TmfsCreateFile(Dri, "card0", 5, 0666, &Node)))
        {
            Node->Inode->FileType = TMFS_FILE_CHARDEV;
            Node->Inode->DevType = TMFS_DEV_DRM;
            Node->Inode->Rdev = (TM_DRM_MAJOR << 8);
            TmfsDereferenceDentry(Node);
        }
        TmfsDereferenceDentry(Dri);
    }
    if (Dev != NULL)
    {
        TmfsDereferenceDentry(Dev);
    }

    if ((Platform = TmfsSysPath("devices/platform/simple-framebuffer.0")) != NULL)
    {
        TmfsSysTextFile(Platform, "uevent", "DRIVER=simple-framebuffer\nMODALIAS=platform:simple-framebuffer\n", 0644,
                        TMFS_DEV_SYS_UEVENT);
        TmfsSysTextFile(Platform, "modalias", "platform:simple-framebuffer\n", 0444, 0);
        TmfsSysLink(Platform, "subsystem", "../../../bus/platform");
        TmfsDereferenceDentry(Platform);
    }
    if ((Bus = TmfsSysPath("bus/platform/devices")) != NULL)
    {
        TmfsSysLink(Bus, "simple-framebuffer.0", "../../../devices/platform/simple-framebuffer.0");
        TmfsDereferenceDentry(Bus);
    }
    if ((Bus = TmfsSysPath("class/drm")) != NULL)
    {
        TmfsSysTextFile(Bus, "version", "drm 1.1.0 20060810\n", 0444, 0);
        TmfsDereferenceDentry(Bus);
    }
    Card = TmfsSysDevice("devices/platform/simple-framebuffer.0/drm/card0", "drm", TM_DRM_MAJOR, 0, FALSE,
                         "MAJOR=226\nMINOR=0\nDEVNAME=dri/card0\nDEVTYPE=drm_minor\n");
    if (Card != NULL)
    {
        TmfsSysLink(Card, "device", "../../../simple-framebuffer.0");
        TmfsDereferenceDentry(Card);
    }
    Connector = TmfsSysDevice("devices/platform/simple-framebuffer.0/drm/card0/card0-Unknown-1", "drm", 0, 0, FALSE,
                              "DEVTYPE=drm_connector\n");
    if (Connector != NULL)
    {
        TmDrmSysText(Connector, "status", "connected\n");
        TmDrmSysText(Connector, "enabled", "disabled\n");
        TmDrmSysText(Connector, "dpms", "On\n");
        _snprintf(Text, sizeof(Text), "%s\n", TmDrm.Mode.Name);
        TmDrmSysText(Connector, "modes", Text);
        _snprintf(Text, sizeof(Text), "%lu\n", TM_DRM_ID_CONNECTOR);
        TmDrmSysText(Connector, "connector_id", Text);
        TmfsSysLink(Connector, "device", "../../card0");
        TmfsDereferenceDentry(Connector);
    }
    DPRINT1("TMABI LINUX: /dev/dri/card0 is the %lux%lu frame buffer\n", TmDrm.Width, TmDrm.Height);
}

LONG_PTR
TmLinuxDrmOpen(
    _In_ ULONG Flags)
{
    PTM_DRM_FILE Drm;
    PTMFS_FILE File;
    ULONG Fd;

    if (!TmDrm.Present)
    {
        return -TM_ENODEV;
    }
    Drm = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Drm), TM_DRM_TAG);
    if (Drm == NULL)
    {
        return -TM_ENOMEM;
    }
    RtlZeroMemory(Drm, sizeof(*Drm));
    InitializeListHead(&Drm->Handles);
    InitializeListHead(&Drm->Events);
    File = TmLinuxCreateSpecialFile(TM_SPECIAL_DRM, Drm, Flags, TMFS_FILE_CHARDEV);
    if (File == NULL)
    {
        ExFreePoolWithTag(Drm, TM_DRM_TAG);
        return -TM_ENOMEM;
    }
    File->Flags = (Flags & 3) | (Flags & TM_O_NONBLOCK);
    File->Inode->DevType = TMFS_DEV_DRM;
    File->Inode->Rdev = (TM_DRM_MAJOR << 8);
    File->Inode->Mode = 0666;
    TmDrmLock();
    InsertTailList(&TmDrm.Files, &Drm->Entry);
    Drm->Magic = TmDrm.NextMagic++;
    if (TmDrm.Master == NULL)
    {
        TmDrm.Master = Drm;
        Drm->WasMaster = TRUE;
        Drm->Authenticated = TRUE;
    }
    TmDrmUnlock();
    if (!NT_SUCCESS(TmfsAllocateFd(File, Flags & TM_O_CLOEXEC, &Fd)))
    {
        TmfsCloseFile(File);
        return -TM_EMFILE;
    }
    return (LONG_PTR)Fd;
}

VOID
TmLinuxDrmClosed(
    _In_ PVOID Context)
{
    PTM_DRM_FILE Drm = Context;
    PLIST_ENTRY Entry, Next;

    TmDrmLock();
    RemoveEntryList(&Drm->Entry);
    if (TmDrm.PendingFile == Drm)
    {
        TmDrm.PendingFile = NULL;
        TmDrm.PendingEvent = FALSE;
    }
    for (Entry = TmDrm.Fbs.Flink; Entry != &TmDrm.Fbs; Entry = Next)
    {
        PTM_DRM_FB Fb = CONTAINING_RECORD(Entry, TM_DRM_FB, Entry);

        Next = Entry->Flink;
        if (Fb->Owner != Drm)
        {
            continue;
        }
        RemoveEntryList(&Fb->Entry);
        Fb->Owner = NULL;
        if (TmDrm.CrtcFb == Fb)
        {
            TmDrmSetCrtcLocked(NULL);
        }
        TmDrmFbReleaseLocked(Fb);
    }
    for (Entry = TmDrm.Blobs.Flink; Entry != &TmDrm.Blobs; Entry = Next)
    {
        PTM_DRM_BLOB Blob = CONTAINING_RECORD(Entry, TM_DRM_BLOB, Entry);

        Next = Entry->Flink;
        if (Blob->Owner == Drm)
        {
            RemoveEntryList(&Blob->Entry);
            ExFreePoolWithTag(Blob, TM_DRM_TAG);
        }
    }
    if (TmDrm.Master == Drm)
    {
        TmDrm.Master = NULL;
        KeSetEvent(&TmDrm.Wake, IO_NO_INCREMENT, FALSE);
    }
    while (!IsListEmpty(&Drm->Handles))
    {
        PTM_DRM_HANDLE H = CONTAINING_RECORD(RemoveHeadList(&Drm->Handles), TM_DRM_HANDLE, Entry);

        TmDrmGemRelease(H->Gem);
        ExFreePoolWithTag(H, TM_DRM_TAG);
    }
    while (!IsListEmpty(&Drm->Events))
    {
        ExFreePoolWithTag(CONTAINING_RECORD(RemoveHeadList(&Drm->Events), TM_DRM_EVENT, Entry), TM_DRM_TAG);
    }
    TmDrmUnlock();
    ExFreePoolWithTag(Drm, TM_DRM_TAG);
}

VOID
TmLinuxDrmName(
    _In_ PTMFS_FILE File,
    _Out_writes_(Size) PCHAR Target,
    _In_ ULONG Size)
{
    UNREFERENCED_PARAMETER(File);
    _snprintf(Target, Size, "/dev/dri/card0");
    Target[Size - 1] = '\0';
}

ULONG
TmLinuxDrmPoll(
    _In_ PTMFS_FILE File)
{
    PTM_DRM_FILE Drm = File->SpecialContext;
    ULONG Events = 0;

    TmDrmLock();
    if (!IsListEmpty(&Drm->Events))
    {
        Events = TM_POLLIN | TM_POLLRDNORM;
    }
    TmDrmUnlock();
    return Events;
}

LONG_PTR
TmLinuxDrmRead(
    _In_ PTMFS_FILE File,
    _Out_writes_bytes_(Length) PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTM_DRM_FILE Drm = File->SpecialContext;
    UCHAR Chunk[8 * 32];
    SIZE_T Done = 0;

    for (;;)
    {
        ULONG Used = 0;

        TmDrmLock();
        while (!IsListEmpty(&Drm->Events))
        {
            PTM_DRM_EVENT Event = CONTAINING_RECORD(Drm->Events.Flink, TM_DRM_EVENT, Entry);

            if (Used + Event->Length > sizeof(Chunk) || Done + Used + Event->Length > Length)
            {
                break;
            }
            RemoveEntryList(&Event->Entry);
            Drm->EventBytes -= Event->Length;
            RtlCopyMemory(Chunk + Used, Event->Data, Event->Length);
            Used += Event->Length;
            ExFreePoolWithTag(Event, TM_DRM_TAG);
        }
        TmDrmUnlock();
        if (Used != 0)
        {
            if (TmLinuxCopyToUser((PUCHAR)UserBuffer + Done, Chunk, Used, 1) != 0)
            {
                return (Done != 0) ? (LONG_PTR)Done : -TM_EFAULT;
            }
            Done += Used;
            continue;
        }
        if (Done != 0)
        {
            return (LONG_PTR)Done;
        }
        TmDrmLock();
        Used = IsListEmpty(&Drm->Events) ? 0 : 1;
        TmDrmUnlock();
        if (Used != 0)
        {
            return 0;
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
TmLinuxDrmMmap(
    _In_ PTMFS_FILE File,
    _Inout_ PULONG64 Offset,
    _In_ SIZE_T Length,
    _Out_ PVOID *Section)
{
    PTM_DRM_FILE Drm = File->SpecialContext;
    PLIST_ENTRY Entry;
    LONG_PTR Result = -TM_EINVAL;

    *Section = NULL;
    TmDrmLock();
    for (Entry = Drm->Handles.Flink; Entry != &Drm->Handles; Entry = Entry->Flink)
    {
        PTM_DRM_GEM Gem = CONTAINING_RECORD(Entry, TM_DRM_HANDLE, Entry)->Gem;

        if (Gem->MapOffset == *Offset)
        {
            if (Length <= ((Gem->Size + PAGE_SIZE - 1) & ~(SIZE_T)(PAGE_SIZE - 1)))
            {
                ObReferenceObject(Gem->Section);
                *Section = Gem->Section;
                *Offset = 0;
                Result = 0;
            }
            break;
        }
    }
    TmDrmUnlock();
    return Result;
}

static
BOOLEAN
TmDrmIsMaster(
    _In_ PTM_DRM_FILE Drm)
{
    return TmDrm.Master == Drm;
}

static
VOID
TmDrmModeToUser(
    _Out_ PUCHAR Out)
{
    RtlCopyMemory(Out, &TmDrm.Mode, sizeof(TmDrm.Mode));
}

static
BOOLEAN
TmDrmModeMatches(
    _In_ const UCHAR *In)
{
    TM_DRM_MODEINFO Mode;

    RtlCopyMemory(&Mode, In, sizeof(Mode));
    return Mode.HDisplay == TmDrm.Mode.HDisplay && Mode.VDisplay == TmDrm.Mode.VDisplay &&
           Mode.Clock != 0 && Mode.HTotal >= Mode.HDisplay && Mode.VTotal >= Mode.VDisplay;
}

static
LONG_PTR
TmDrmCopyIds(
    _In_ ULONG64 UserPointer,
    _In_ ULONG UserCount,
    _In_reads_(Count) const ULONG *Ids,
    _In_ ULONG Count)
{
    ULONG n = min(UserCount, Count);

    if (n == 0)
    {
        return 0;
    }
    return TmLinuxCopyToUser((PVOID)(ULONG_PTR)UserPointer, (PVOID)Ids, (SIZE_T)n * 4, 1) ? -TM_EFAULT : 0;
}

typedef struct _TM_DRM_PROP
{
    ULONG Id;
    PCSTR Name;
    ULONG Flags;
    ULONG Values;
    LONG64 Value[4];
    PCSTR Enum[4];
} TM_DRM_PROP;

#define TM_DRM_ATOMIC_RANGE     (TM_DRM_PROP_ATOMIC | TM_DRM_PROP_RANGE)
#define TM_DRM_ATOMIC_SIGNED    (TM_DRM_PROP_ATOMIC | TM_DRM_PROP_SIGNED)
#define TM_DRM_ATOMIC_OBJECT    (TM_DRM_PROP_ATOMIC | TM_DRM_PROP_OBJECT)
#define TM_DRM_ATOMIC_BLOB      (TM_DRM_PROP_ATOMIC | TM_DRM_PROP_BLOB)

static const TM_DRM_PROP TmDrmProps[TM_DRM_PROP_COUNT] =
{
    { TM_DRM_PROP_EDID, "EDID", TM_DRM_PROP_BLOB | TM_DRM_PROP_IMMUTABLE, 0, { 0 }, { NULL } },
    { TM_DRM_PROP_DPMS, "DPMS", TM_DRM_PROP_ENUM, 4, { 0, 1, 2, 3 }, { "On", "Standby", "Suspend", "Off" } },
    { TM_DRM_PROP_LINK, "link-status", TM_DRM_PROP_ENUM, 2, { 0, 1 }, { "Good", "Bad" } },
    { TM_DRM_PROP_NONDESKTOP, "non-desktop", TM_DRM_PROP_RANGE | TM_DRM_PROP_IMMUTABLE, 2, { 0, 1 }, { NULL } },
    { TM_DRM_PROP_TILE, "TILE", TM_DRM_PROP_BLOB | TM_DRM_PROP_IMMUTABLE, 0, { 0 }, { NULL } },
    { TM_DRM_PROP_TYPE, "type", TM_DRM_PROP_ENUM | TM_DRM_PROP_IMMUTABLE, 3, { 0, 1, 2 }, { "Overlay", "Primary", "Cursor" } },
    { TM_DRM_PROP_VRR, "VRR_ENABLED", TM_DRM_PROP_RANGE, 2, { 0, 1 }, { NULL } },
    { TM_DRM_PROP_FB_ID, "FB_ID", TM_DRM_ATOMIC_OBJECT, 1, { (LONG64)TM_DRM_OBJ_FB }, { NULL } },
    { TM_DRM_PROP_IN_FENCE, "IN_FENCE_FD", TM_DRM_ATOMIC_SIGNED, 2, { -1, 0x7fffffff }, { NULL } },
    { TM_DRM_PROP_CRTC_ID, "CRTC_ID", TM_DRM_ATOMIC_OBJECT, 1, { (LONG64)TM_DRM_OBJ_CRTC }, { NULL } },
    { TM_DRM_PROP_CRTC_X, "CRTC_X", TM_DRM_ATOMIC_SIGNED, 2, { -0x80000000LL, 0x7fffffff }, { NULL } },
    { TM_DRM_PROP_CRTC_Y, "CRTC_Y", TM_DRM_ATOMIC_SIGNED, 2, { -0x80000000LL, 0x7fffffff }, { NULL } },
    { TM_DRM_PROP_CRTC_W, "CRTC_W", TM_DRM_ATOMIC_RANGE, 2, { 0, 0x7fffffff }, { NULL } },
    { TM_DRM_PROP_CRTC_H, "CRTC_H", TM_DRM_ATOMIC_RANGE, 2, { 0, 0x7fffffff }, { NULL } },
    { TM_DRM_PROP_SRC_X, "SRC_X", TM_DRM_ATOMIC_RANGE, 2, { 0, 0xffffffffLL }, { NULL } },
    { TM_DRM_PROP_SRC_Y, "SRC_Y", TM_DRM_ATOMIC_RANGE, 2, { 0, 0xffffffffLL }, { NULL } },
    { TM_DRM_PROP_SRC_W, "SRC_W", TM_DRM_ATOMIC_RANGE, 2, { 0, 0xffffffffLL }, { NULL } },
    { TM_DRM_PROP_SRC_H, "SRC_H", TM_DRM_ATOMIC_RANGE, 2, { 0, 0xffffffffLL }, { NULL } },
    { TM_DRM_PROP_IN_FORMATS, "IN_FORMATS", TM_DRM_PROP_BLOB | TM_DRM_PROP_IMMUTABLE, 0, { 0 }, { NULL } },
    { TM_DRM_PROP_DAMAGE, "FB_DAMAGE_CLIPS", TM_DRM_ATOMIC_BLOB, 0, { 0 }, { NULL } },
    { TM_DRM_PROP_ACTIVE, "ACTIVE", TM_DRM_ATOMIC_RANGE, 2, { 0, 1 }, { NULL } },
    { TM_DRM_PROP_MODE_ID, "MODE_ID", TM_DRM_ATOMIC_BLOB, 0, { 0 }, { NULL } },
    { TM_DRM_PROP_OUT_FENCE, "OUT_FENCE_PTR", TM_DRM_ATOMIC_RANGE, 2, { 0, -1 }, { NULL } },
    { TM_DRM_PROP_PASSIVE_VRR, "PASSIVE_VRR_DISABLED", TM_DRM_PROP_RANGE, 2, { 0, 1 }, { NULL } },
};

static
ULONG
TmDrmModeBlobLocked(VOID)
{
    if (!TmDrm.CrtcActive)
    {
        return 0;
    }
    return TmDrm.AtomicMode != 0 ? TmDrm.AtomicMode : TmDrm.KernelModeBlob;
}

static
ULONG
TmDrmObjectProps(
    _In_ ULONG Id,
    _In_ ULONG Type,
    _In_ BOOLEAN Atomic,
    _Out_writes_(TM_DRM_PROPS_MAX) PULONG Props,
    _Out_writes_(TM_DRM_PROPS_MAX) PULONG64 Values,
    _Out_ PBOOLEAN Found)
{
    ULONG n = 0;

#define TM_DRM_ADD(P, V) do { Props[n] = (P); Values[n] = (ULONG64)(V); n++; } while (0)
    *Found = TRUE;
    if (Id == TM_DRM_ID_CONNECTOR && (Type == 0 || Type == TM_DRM_OBJ_CONNECTOR))
    {
        TM_DRM_ADD(TM_DRM_PROP_EDID, 0);
        TM_DRM_ADD(TM_DRM_PROP_DPMS, TmDrm.DpmsValue);
        TM_DRM_ADD(TM_DRM_PROP_LINK, 0);
        TM_DRM_ADD(TM_DRM_PROP_NONDESKTOP, 0);
        TM_DRM_ADD(TM_DRM_PROP_TILE, 0);
        if (Atomic)
        {
            TM_DRM_ADD(TM_DRM_PROP_CRTC_ID, TmDrm.CrtcActive ? TM_DRM_ID_CRTC : 0);
        }
        return n;
    }
    if (Id == TM_DRM_ID_PLANE && (Type == 0 || Type == TM_DRM_OBJ_PLANE))
    {
        BOOLEAN On = (TmDrm.CrtcFb != NULL);

        TM_DRM_ADD(TM_DRM_PROP_TYPE, 1);
        if (Atomic)
        {
            TM_DRM_ADD(TM_DRM_PROP_FB_ID, On ? TmDrm.CrtcFb->Id : 0);
            TM_DRM_ADD(TM_DRM_PROP_IN_FENCE, -1LL);
            TM_DRM_ADD(TM_DRM_PROP_CRTC_ID, On ? TM_DRM_ID_CRTC : 0);
            TM_DRM_ADD(TM_DRM_PROP_CRTC_X, 0);
            TM_DRM_ADD(TM_DRM_PROP_CRTC_Y, 0);
            TM_DRM_ADD(TM_DRM_PROP_CRTC_W, On ? TmDrm.Width : 0);
            TM_DRM_ADD(TM_DRM_PROP_CRTC_H, On ? TmDrm.Height : 0);
            TM_DRM_ADD(TM_DRM_PROP_SRC_X, 0);
            TM_DRM_ADD(TM_DRM_PROP_SRC_Y, 0);
            TM_DRM_ADD(TM_DRM_PROP_SRC_W, On ? (ULONG64)TmDrm.Width << 16 : 0);
            TM_DRM_ADD(TM_DRM_PROP_SRC_H, On ? (ULONG64)TmDrm.Height << 16 : 0);
        }
        TM_DRM_ADD(TM_DRM_PROP_IN_FORMATS, TmDrm.FormatsBlob);
        if (Atomic)
        {
            TM_DRM_ADD(TM_DRM_PROP_DAMAGE, 0);
        }
        return n;
    }
    if (Id == TM_DRM_ID_CRTC && (Type == 0 || Type == TM_DRM_OBJ_CRTC))
    {
        if (Atomic)
        {
            TM_DRM_ADD(TM_DRM_PROP_ACTIVE, TmDrm.CrtcActive && !TmDrm.PowerOff);
            TM_DRM_ADD(TM_DRM_PROP_MODE_ID, TmDrmModeBlobLocked());
            TM_DRM_ADD(TM_DRM_PROP_OUT_FENCE, 0);
        }
        TM_DRM_ADD(TM_DRM_PROP_VRR, 0);
        TM_DRM_ADD(TM_DRM_PROP_PASSIVE_VRR, 0);
        return n;
    }
#undef TM_DRM_ADD
    if (Id == TM_DRM_ID_ENCODER && (Type == 0 || Type == TM_DRM_OBJ_ENCODER))
    {
        return 0;
    }
    *Found = FALSE;
    return 0;
}

static
LONG_PTR
TmDrmSetProperty(
    _In_ PTM_DRM_FILE Drm,
    _In_ ULONG ObjectId,
    _In_ ULONG ObjectType,
    _In_ ULONG PropertyId,
    _In_ ULONG64 Value)
{
    ULONG Props[TM_DRM_PROPS_MAX];
    ULONG64 Values[TM_DRM_PROPS_MAX];
    BOOLEAN Found;
    ULONG Count, i;

    if (!TmDrmIsMaster(Drm))
    {
        return -TM_EACCES;
    }
    Count = TmDrmObjectProps(ObjectId, ObjectType, FALSE, Props, Values, &Found);
    if (!Found)
    {
        return -TM_ENOENT;
    }
    for (i = 0; i < Count && Props[i] != PropertyId; i++);
    if (i == Count)
    {
        return -TM_EINVAL;
    }
    if (PropertyId == TM_DRM_PROP_DPMS && Value <= 3)
    {
        TmDrm.DpmsValue = Value;
        return 0;
    }
    if ((PropertyId == TM_DRM_PROP_VRR || PropertyId == TM_DRM_PROP_PASSIVE_VRR) && Value == 0)
    {
        return 0;
    }
    return -TM_EINVAL;
}

static
LONG_PTR
TmDrmCreateDumb(
    _In_ PTM_DRM_FILE Drm,
    _Inout_ PUCHAR Arg)
{
    ULONG Height = *(PULONG)(Arg + 0), Width = *(PULONG)(Arg + 4), Bpp = *(PULONG)(Arg + 8), Flags = *(PULONG)(Arg + 12);
    ULONG64 Pitch, Size;
    OBJECT_ATTRIBUTES Attributes;
    LARGE_INTEGER Maximum;
    HANDLE Handle;
    PTM_DRM_GEM Gem;
    ULONG Id;

    if (Width == 0 || Height == 0 || Bpp == 0 || Flags != 0 || Bpp > 32)
    {
        return -TM_EINVAL;
    }
    Pitch = ((ULONG64)Width * Bpp + 7) / 8;
    Size = Pitch * Height;
    if (Pitch > 0xffffffffULL || Size > 0x10000000ULL)
    {
        return -TM_EINVAL;
    }
    Size = (Size + PAGE_SIZE - 1) & ~(ULONG64)(PAGE_SIZE - 1);
    Gem = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Gem), TM_DRM_TAG);
    if (Gem == NULL)
    {
        return -TM_ENOMEM;
    }
    RtlZeroMemory(Gem, sizeof(*Gem));
    InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Maximum.QuadPart = (LONGLONG)Size;
    if (!NT_SUCCESS(ZwCreateSection(&Handle, SECTION_ALL_ACCESS, &Attributes, &Maximum, PAGE_READWRITE, SEC_COMMIT, NULL)))
    {
        ExFreePoolWithTag(Gem, TM_DRM_TAG);
        return -TM_ENOMEM;
    }
    if (!NT_SUCCESS(ObReferenceObjectByHandle(Handle, SECTION_ALL_ACCESS, MmSectionObjectType, KernelMode,
                                              &Gem->Section, NULL)))
    {
        ZwClose(Handle);
        ExFreePoolWithTag(Gem, TM_DRM_TAG);
        return -TM_ENOMEM;
    }
    ZwClose(Handle);
    Gem->Ref = 1;
    Gem->Size = (SIZE_T)Size;
    TmDrmLock();
    Id = TmDrm.NextId++;
    Gem->Id = Id;
    Gem->MapOffset = TM_DRM_MAP_BASE + (ULONG64)Id * TM_DRM_MAP_STRIDE;
    *(PULONG)(Arg + 16) = TmDrmAddHandleLocked(Drm, Gem);
    TmDrmUnlock();
    TmDrmGemRelease(Gem);
    if (*(PULONG)(Arg + 16) == 0)
    {
        return -TM_ENOMEM;
    }
    *(PULONG)(Arg + 20) = (ULONG)Pitch;
    *(PULONG64)(Arg + 24) = Size;
    return 0;
}

static
LONG_PTR
TmDrmAddFb(
    _In_ PTM_DRM_FILE Drm,
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ ULONG Format,
    _In_ ULONG Flags,
    _In_ ULONG Handle,
    _In_ ULONG Pitch,
    _In_ ULONG Offset,
    _Out_ PULONG FbId)
{
    PTM_DRM_HANDLE H;
    PTM_DRM_FB Fb;
    ULONG64 Need;

    if (Flags != 0)
    {
        return -TM_EINVAL;
    }
    if (Width < TmDrm.Width || Width > TM_DRM_MAX_DIM || Height < TmDrm.Height || Height > TM_DRM_MAX_DIM)
    {
        return -TM_EINVAL;
    }
    if (Format != TM_DRM_FORMAT_XRGB8888)
    {
        return -TM_EINVAL;
    }
    if (Handle == 0 || Pitch < Width * 4)
    {
        return -TM_EINVAL;
    }
    Fb = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Fb), TM_DRM_TAG);
    if (Fb == NULL)
    {
        return -TM_ENOMEM;
    }
    TmDrmLock();
    H = TmDrmFindHandleLocked(Drm, Handle);
    if (H == NULL)
    {
        TmDrmUnlock();
        ExFreePoolWithTag(Fb, TM_DRM_TAG);
        return -TM_ENOENT;
    }
    Need = (ULONG64)Offset + (ULONG64)Pitch * (Height - 1) + (ULONG64)Width * 4;
    if (Need > H->Gem->Size)
    {
        TmDrmUnlock();
        ExFreePoolWithTag(Fb, TM_DRM_TAG);
        return -TM_EINVAL;
    }
    RtlZeroMemory(Fb, sizeof(*Fb));
    Fb->Id = TmDrm.NextId++;
    Fb->Ref = 1;
    Fb->Owner = Drm;
    Fb->Width = Width;
    Fb->Height = Height;
    Fb->Format = Format;
    Fb->Pitch = Pitch;
    Fb->Offset = Offset;
    Fb->Gem = H->Gem;
    InterlockedIncrement(&H->Gem->Ref);
    InsertTailList(&TmDrm.Fbs, &Fb->Entry);
    *FbId = Fb->Id;
    TmDrmUnlock();
    return 0;
}

static
LONG_PTR
TmDrmRemoveFb(
    _In_ PTM_DRM_FILE Drm,
    _In_ ULONG Id,
    _In_ BOOLEAN Disable)
{
    PTM_DRM_FB Fb;

    TmDrmLock();
    Fb = TmDrmFindFbLocked(Id);
    if (Fb == NULL || Fb->Owner != Drm)
    {
        TmDrmUnlock();
        return -TM_ENOENT;
    }
    RemoveEntryList(&Fb->Entry);
    Fb->Owner = NULL;
    if (Disable && TmDrm.CrtcFb == Fb)
    {
        TmDrmSetCrtcLocked(NULL);
    }
    TmDrmFbReleaseLocked(Fb);
    TmDrmUnlock();
    return 0;
}

static
LONG_PTR
TmDrmSetCrtc(
    _In_ PTM_DRM_FILE Drm,
    _Inout_ PUCHAR Arg)
{
    ULONG64 Connectors = *(PULONG64)(Arg + 0);
    ULONG Count = *(PULONG)(Arg + 8), CrtcId = *(PULONG)(Arg + 12), FbId = *(PULONG)(Arg + 16);
    ULONG X = *(PULONG)(Arg + 20), Y = *(PULONG)(Arg + 24), ModeValid = *(PULONG)(Arg + 32);
    PTM_DRM_FB Fb = NULL;
    ULONG i;

    if (!TmDrmIsMaster(Drm))
    {
        return -TM_EACCES;
    }
    if (CrtcId != TM_DRM_ID_CRTC)
    {
        return -TM_ENOENT;
    }
    if (!ModeValid)
    {
        if (Count != 0)
        {
            return -TM_EINVAL;
        }
        TmDrmLock();
        TmDrmSetCrtcLocked(NULL);
        TmDrmUnlock();
        return 0;
    }
    if (Count == 0)
    {
        return -TM_EINVAL;
    }
    for (i = 0; i < Count; i++)
    {
        ULONG Connector;

        if (TmLinuxCopyFromUser(&Connector, (PVOID)(ULONG_PTR)(Connectors + 4 * i), 4, 1) != 0)
        {
            return -TM_EFAULT;
        }
        if (Connector != TM_DRM_ID_CONNECTOR)
        {
            return -TM_ENOENT;
        }
    }
    if (!TmDrmModeMatches(Arg + 36))
    {
        return -TM_EINVAL;
    }
    TmDrmLock();
    Fb = (FbId == 0xffffffff) ? TmDrm.CrtcFb : TmDrmFindFbLocked(FbId);
    if (Fb == NULL)
    {
        TmDrmUnlock();
        return -TM_ENOENT;
    }
    if (X != 0 || Y != 0 || Fb->Width < TmDrm.Width || Fb->Height < TmDrm.Height)
    {
        TmDrmUnlock();
        return -TM_ENOSPC;
    }
#ifdef ENABLE_TM_LINUX_VT
    TmDrm.Vt = TmLinuxVtActive();
#endif
    TmDrmSetCrtcLocked(Fb);
    RtlCopyMemory(TmDrm.ModeData, &TmDrm.Mode, sizeof(TmDrm.ModeData));
    TmDrmUnlock();
    return 0;
}

BOOLEAN
TmLinuxDrmShowsLinux(VOID)
{
    return TmDrm.Owned;
}

VOID
TmLinuxDrmVtChanged(VOID)
{
    if (TmDrm.Present)
    {
        KeSetEvent(&TmDrm.Wake, IO_NO_INCREMENT, FALSE);
    }
}

static
LONG_PTR
TmDrmPageFlip(
    _In_ PTM_DRM_FILE Drm,
    _In_ PUCHAR Arg)
{
    ULONG CrtcId = *(PULONG)(Arg + 0), FbId = *(PULONG)(Arg + 4), Flags = *(PULONG)(Arg + 8);
    ULONG Reserved = *(PULONG)(Arg + 12);
    ULONG64 UserData = *(PULONG64)(Arg + 16);
    PTM_DRM_FB Fb;

    if (!TmDrmIsMaster(Drm))
    {
        return -TM_EACCES;
    }
    if ((Flags & ~TM_DRM_FLIP_FLAGS) || Reserved != 0 || (Flags & ~TM_DRM_FLIP_EVENT))
    {
        return -TM_EINVAL;
    }
    if (CrtcId != TM_DRM_ID_CRTC)
    {
        return -TM_ENOENT;
    }
    TmDrmLock();
    if (TmDrm.CrtcFb == NULL)
    {
        TmDrmUnlock();
        return -TM_EBUSY;
    }
    Fb = TmDrmFindFbLocked(FbId);
    if (Fb == NULL)
    {
        TmDrmUnlock();
        return -TM_ENOENT;
    }
    if (Fb->Width < TmDrm.Width || Fb->Height < TmDrm.Height)
    {
        TmDrmUnlock();
        return -TM_ENOSPC;
    }
    if (TmDrm.PendingFb != NULL)
    {
        TmDrmUnlock();
        return -TM_EBUSY;
    }
    if ((Flags & TM_DRM_FLIP_EVENT) && Drm->EventBytes + 32 > TM_DRM_EVENT_SPACE)
    {
        TmDrmUnlock();
        return -TM_ENOMEM;
    }
    Fb->Ref++;
    TmDrm.PendingFb = Fb;
    TmDrm.PendingFile = Drm;
    TmDrm.PendingEvent = (Flags & TM_DRM_FLIP_EVENT) != 0;
    TmDrm.PendingUserData = UserData;
    KeSetEvent(&TmDrm.Wake, IO_NO_INCREMENT, FALSE);
    TmDrmUnlock();
    return 0;
}

static
LONG_PTR
TmDrmGetResources(
    _In_ PTM_DRM_FILE Drm,
    _Inout_ PUCHAR Arg)
{
    ULONG Crtcs[1] = { TM_DRM_ID_CRTC }, Connectors[1] = { TM_DRM_ID_CONNECTOR }, Encoders[1] = { TM_DRM_ID_ENCODER };
    ULONG Fbs[64], FbCount = 0;
    PLIST_ENTRY Entry;
    LONG_PTR Result;

    TmDrmLock();
    for (Entry = TmDrm.Fbs.Flink; Entry != &TmDrm.Fbs && FbCount < 64; Entry = Entry->Flink)
    {
        PTM_DRM_FB Fb = CONTAINING_RECORD(Entry, TM_DRM_FB, Entry);

        if (Fb->Owner == Drm)
        {
            Fbs[FbCount++] = Fb->Id;
        }
    }
    TmDrmUnlock();
    if ((Result = TmDrmCopyIds(*(PULONG64)(Arg + 0), *(PULONG)(Arg + 32), Fbs, FbCount)) != 0 ||
        (Result = TmDrmCopyIds(*(PULONG64)(Arg + 8), *(PULONG)(Arg + 36), Crtcs, 1)) != 0 ||
        (Result = TmDrmCopyIds(*(PULONG64)(Arg + 16), *(PULONG)(Arg + 40), Connectors, 1)) != 0 ||
        (Result = TmDrmCopyIds(*(PULONG64)(Arg + 24), *(PULONG)(Arg + 44), Encoders, 1)) != 0)
    {
        return Result;
    }
    *(PULONG)(Arg + 32) = FbCount;
    *(PULONG)(Arg + 36) = 1;
    *(PULONG)(Arg + 40) = 1;
    *(PULONG)(Arg + 44) = 1;
    *(PULONG)(Arg + 48) = TmDrm.Width;
    *(PULONG)(Arg + 52) = TM_DRM_MAX_DIM;
    *(PULONG)(Arg + 56) = TmDrm.Height;
    *(PULONG)(Arg + 60) = TM_DRM_MAX_DIM;
    return 0;
}

static
LONG_PTR
TmDrmGetConnector(
    _In_ PTM_DRM_FILE Drm,
    _Inout_ PUCHAR Arg)
{
    ULONG Props[TM_DRM_PROPS_MAX];
    ULONG64 Values[TM_DRM_PROPS_MAX];
    BOOLEAN Found;
    ULONG PropCount = TmDrmObjectProps(TM_DRM_ID_CONNECTOR, TM_DRM_OBJ_CONNECTOR, Drm->Atomic, Props, Values, &Found);
    ULONG Encoders[1] = { TM_DRM_ID_ENCODER };
    ULONG Dpi = TmDrm.Fb.Dpi ? TmDrm.Fb.Dpi : 96;
    UCHAR Mode[68];

    if (*(PULONG)(Arg + 48) != TM_DRM_ID_CONNECTOR)
    {
        return -TM_ENOENT;
    }
    if (*(PULONG)(Arg + 32) >= 1 && *(PULONG64)(Arg + 8) != 0)
    {
        TmDrmModeToUser(Mode);
        if (TmLinuxCopyToUser((PVOID)(ULONG_PTR)*(PULONG64)(Arg + 8), Mode, 68, 1) != 0)
        {
            return -TM_EFAULT;
        }
    }
    if (*(PULONG)(Arg + 36) >= PropCount && *(PULONG64)(Arg + 16) != 0)
    {
        if (TmLinuxCopyToUser((PVOID)(ULONG_PTR)*(PULONG64)(Arg + 16), Props, PropCount * 4, 1) != 0 ||
            TmLinuxCopyToUser((PVOID)(ULONG_PTR)*(PULONG64)(Arg + 24), Values, PropCount * 8, 1) != 0)
        {
            return -TM_EFAULT;
        }
    }
    if (*(PULONG)(Arg + 40) >= 1 && *(PULONG64)(Arg + 0) != 0)
    {
        if (TmLinuxCopyToUser((PVOID)(ULONG_PTR)*(PULONG64)(Arg + 0), Encoders, 4, 1) != 0)
        {
            return -TM_EFAULT;
        }
    }
    *(PULONG)(Arg + 32) = 1;
    *(PULONG)(Arg + 36) = PropCount;
    *(PULONG)(Arg + 40) = 1;
    *(PULONG)(Arg + 44) = TmDrm.CrtcActive ? TM_DRM_ID_ENCODER : 0;
    *(PULONG)(Arg + 52) = 0;
    *(PULONG)(Arg + 56) = 1;
    *(PULONG)(Arg + 60) = 1;
    *(PULONG)(Arg + 64) = (ULONG)((ULONG64)TmDrm.Width * 254 / (Dpi * 10));
    *(PULONG)(Arg + 68) = (ULONG)((ULONG64)TmDrm.Height * 254 / (Dpi * 10));
    *(PULONG)(Arg + 72) = 0;
    return 0;
}

static
LONG_PTR
TmDrmGetProperty(
    _Inout_ PUCHAR Arg)
{
    ULONG Id = *(PULONG)(Arg + 16), i;
    const TM_DRM_PROP *Prop = NULL;
    ULONG Enums;

    for (i = 0; i < TM_DRM_PROP_COUNT; i++)
    {
        if (TmDrmProps[i].Id == Id)
        {
            Prop = &TmDrmProps[i];
        }
    }
    if (Prop == NULL)
    {
        return -TM_ENOENT;
    }
    Enums = (Prop->Flags & TM_DRM_PROP_ENUM) ? Prop->Values : 0;
    if (*(PULONG)(Arg + 56) >= Prop->Values && Prop->Values != 0 && *(PULONG64)(Arg + 0) != 0)
    {
        if (TmLinuxCopyToUser((PVOID)(ULONG_PTR)*(PULONG64)(Arg + 0), (PVOID)Prop->Value, Prop->Values * 8, 1) != 0)
        {
            return -TM_EFAULT;
        }
    }
    if (*(PULONG)(Arg + 60) >= Enums && Enums != 0 && *(PULONG64)(Arg + 8) != 0)
    {
        for (i = 0; i < Enums; i++)
        {
            UCHAR Entry[40];

            RtlZeroMemory(Entry, sizeof(Entry));
            RtlCopyMemory(Entry, &Prop->Value[i], 8);
            RtlCopyMemory(Entry + 8, Prop->Enum[i], strlen(Prop->Enum[i]));
            if (TmLinuxCopyToUser((PVOID)(ULONG_PTR)(*(PULONG64)(Arg + 8) + 40 * i), Entry, 40, 1) != 0)
            {
                return -TM_EFAULT;
            }
        }
    }
    *(PULONG)(Arg + 20) = Prop->Flags;
    RtlZeroMemory(Arg + 24, 32);
    RtlCopyMemory(Arg + 24, Prop->Name, strlen(Prop->Name));
    *(PULONG)(Arg + 56) = Prop->Values;
    *(PULONG)(Arg + 60) = Enums;
    return 0;
}

static
LONG_PTR
TmDrmObjGetProperties(
    _In_ PTM_DRM_FILE Drm,
    _Inout_ PUCHAR Arg)
{
    ULONG Props[TM_DRM_PROPS_MAX];
    ULONG64 Values[TM_DRM_PROPS_MAX];
    BOOLEAN Found;
    ULONG Count = TmDrmObjectProps(*(PULONG)(Arg + 20), *(PULONG)(Arg + 24), Drm->Atomic, Props, Values, &Found);

    if (!Found)
    {
        return -TM_ENOENT;
    }
    if (*(PULONG)(Arg + 20) == TM_DRM_ID_ENCODER)
    {
        return -TM_EINVAL;
    }
    if (*(PULONG)(Arg + 16) >= Count && Count != 0)
    {
        if (TmLinuxCopyToUser((PVOID)(ULONG_PTR)*(PULONG64)(Arg + 0), Props, Count * 4, 1) != 0 ||
            TmLinuxCopyToUser((PVOID)(ULONG_PTR)*(PULONG64)(Arg + 8), Values, Count * 8, 1) != 0)
        {
            return -TM_EFAULT;
        }
    }
    *(PULONG)(Arg + 16) = Count;
    return 0;
}

static
LONG_PTR
TmDrmGetFb(
    _In_ PTM_DRM_FILE Drm,
    _Inout_ PUCHAR Arg,
    _In_ BOOLEAN Two)
{
    PTM_DRM_FB Fb;
    ULONG Handle = 0;

    TmDrmLock();
    Fb = TmDrmFindFbLocked(*(PULONG)Arg);
    if (Fb == NULL)
    {
        TmDrmUnlock();
        return -TM_ENOENT;
    }
    if (TmDrmIsMaster(Drm))
    {
        Handle = TmDrmAddHandleLocked(Drm, Fb->Gem);
    }
    if (Two)
    {
        RtlZeroMemory(Arg + 4, 100);
        *(PULONG)(Arg + 4) = Fb->Width;
        *(PULONG)(Arg + 8) = Fb->Height;
        *(PULONG)(Arg + 12) = Fb->Format;
        *(PULONG)(Arg + 20) = Handle;
        *(PULONG)(Arg + 36) = Fb->Pitch;
        *(PULONG)(Arg + 52) = Fb->Offset;
    }
    else
    {
        *(PULONG)(Arg + 4) = Fb->Width;
        *(PULONG)(Arg + 8) = Fb->Height;
        *(PULONG)(Arg + 12) = Fb->Pitch;
        *(PULONG)(Arg + 16) = 32;
        *(PULONG)(Arg + 20) = 24;
        *(PULONG)(Arg + 24) = Handle;
    }
    TmDrmUnlock();
    return 0;
}

typedef struct _TM_DRM_ATOMIC_STATE
{
    BOOLEAN Active;
    ULONG ModeId;
    UCHAR Mode[68];
    ULONG ConnCrtc;
    ULONG FbId;
    PTM_DRM_FB Fb;
    ULONG PlaneCrtc;
    LONG64 CrtcX, CrtcY;
    ULONG64 CrtcW, CrtcH, SrcX, SrcY, SrcW, SrcH;
    BOOLEAN CrtcTouched;
    BOOLEAN OthersTouched;
} TM_DRM_ATOMIC_STATE;

static
LONG_PTR
TmDrmAtomicSetLocked(
    _Inout_ TM_DRM_ATOMIC_STATE *New,
    _In_ ULONG Object,
    _In_ ULONG Property,
    _In_ ULONG64 Value)
{
    ULONG Props[TM_DRM_PROPS_MAX];
    ULONG64 Values[TM_DRM_PROPS_MAX];
    BOOLEAN Found;
    ULONG Count, i;

    Count = TmDrmObjectProps(Object, 0, TRUE, Props, Values, &Found);
    if (!Found)
    {
        return -TM_ENOENT;
    }
    for (i = 0; i < Count && Props[i] != Property; i++);
    if (i == Count)
    {
        return -TM_ENOENT;
    }
    if (Object == TM_DRM_ID_CRTC)
    {
        New->CrtcTouched = TRUE;
    }
    else
    {
        New->OthersTouched = TRUE;
    }
    switch (Property)
    {
        case TM_DRM_PROP_FB_ID:
            if (Value == 0)
            {
                New->Fb = NULL;
            }
            else if (Value > 0xffffffffULL || (New->Fb = TmDrmFindFbLocked((ULONG)Value)) == NULL)
            {
                return -TM_EINVAL;
            }
            New->FbId = (ULONG)Value;
            return 0;
        case TM_DRM_PROP_IN_FENCE:
            return ((LONG64)Value == -1) ? 0 : -TM_EINVAL;
        case TM_DRM_PROP_CRTC_ID:
            if (Value != 0 && Value != TM_DRM_ID_CRTC)
            {
                return -TM_EINVAL;
            }
            if (Object == TM_DRM_ID_CONNECTOR)
            {
                New->ConnCrtc = (ULONG)Value;
            }
            else
            {
                New->PlaneCrtc = (ULONG)Value;
            }
            if (Value != 0)
            {
                New->CrtcTouched = TRUE;
            }
            return 0;
        case TM_DRM_PROP_CRTC_X:
        case TM_DRM_PROP_CRTC_Y:
            if ((LONG64)Value < -0x80000000LL || (LONG64)Value > 0x7fffffffLL)
            {
                return -TM_EINVAL;
            }
            *(Property == TM_DRM_PROP_CRTC_X ? &New->CrtcX : &New->CrtcY) = (LONG64)Value;
            return 0;
        case TM_DRM_PROP_CRTC_W:
        case TM_DRM_PROP_CRTC_H:
            if (Value > 0x7fffffffULL)
            {
                return -TM_EINVAL;
            }
            *(Property == TM_DRM_PROP_CRTC_W ? &New->CrtcW : &New->CrtcH) = Value;
            return 0;
        case TM_DRM_PROP_SRC_X:
        case TM_DRM_PROP_SRC_Y:
        case TM_DRM_PROP_SRC_W:
        case TM_DRM_PROP_SRC_H:
            if (Value > 0xffffffffULL)
            {
                return -TM_EINVAL;
            }
            *(Property == TM_DRM_PROP_SRC_X ? &New->SrcX : Property == TM_DRM_PROP_SRC_Y ? &New->SrcY :
              Property == TM_DRM_PROP_SRC_W ? &New->SrcW : &New->SrcH) = Value;
            return 0;
        case TM_DRM_PROP_DAMAGE:
            return (Value == 0 || (Value <= 0xffffffffULL && TmDrmFindBlobLocked((ULONG)Value) != NULL)) ? 0 : -TM_EINVAL;
        case TM_DRM_PROP_ACTIVE:
            if (Value > 1)
            {
                return -TM_EINVAL;
            }
            New->Active = (BOOLEAN)Value;
            return 0;
        case TM_DRM_PROP_MODE_ID:
        {
            PTM_DRM_BLOB Blob;

            if (Value == 0)
            {
                New->ModeId = 0;
                return 0;
            }
            Blob = (Value <= 0xffffffffULL) ? TmDrmFindBlobLocked((ULONG)Value) : NULL;
            if (Blob == NULL || Blob->Length != sizeof(New->Mode))
            {
                return -TM_EINVAL;
            }
            New->ModeId = (ULONG)Value;
            RtlCopyMemory(New->Mode, Blob->Data, sizeof(New->Mode));
            return 0;
        }
        case TM_DRM_PROP_OUT_FENCE:
        case TM_DRM_PROP_VRR:
        case TM_DRM_PROP_PASSIVE_VRR:
            return (Value == 0) ? 0 : -TM_EINVAL;
        case TM_DRM_PROP_LINK:
            return (Value == 0) ? 0 : -TM_EINVAL;
        default:
            return -TM_EINVAL;
    }
}

static
LONG_PTR
TmDrmAtomic(
    _In_ PTM_DRM_FILE Drm,
    _In_ PUCHAR Arg)
{
    ULONG Flags = *(PULONG)(Arg + 0), ObjCount = *(PULONG)(Arg + 4);
    ULONG64 ObjsPtr = *(PULONG64)(Arg + 8), CountsPtr = *(PULONG64)(Arg + 16);
    ULONG64 PropsPtr = *(PULONG64)(Arg + 24), ValuesPtr = *(PULONG64)(Arg + 32);
    ULONG64 Reserved = *(PULONG64)(Arg + 40), UserData = *(PULONG64)(Arg + 48);
    ULONG Objs[64], Counts[64], Props[256], Total = 0, i, k;
    ULONG64 Values[256];
    TM_DRM_ATOMIC_STATE New;
    BOOLEAN WasEnabled, WasActive, Enabled, Modeset;
    LONG_PTR Result = 0;
    PTM_DRM_FB Waiting = NULL;

    if (!TmDrmIsMaster(Drm))
    {
        return -TM_EACCES;
    }
    if (!Drm->Atomic || (Flags & ~TM_DRM_ATOMIC_FLAGS) || Reserved != 0 ||
        ((Flags & TM_DRM_ATOMIC_TEST_ONLY) && (Flags & TM_DRM_ATOMIC_EVENT)) ||
        (Flags & TM_DRM_ATOMIC_ASYNC))
    {
        return -TM_EINVAL;
    }
    if (ObjCount > RTL_NUMBER_OF(Objs))
    {
        return -TM_ENOSPC;
    }
    if (ObjCount != 0 &&
        (TmLinuxCopyFromUser(Objs, (PVOID)(ULONG_PTR)ObjsPtr, ObjCount * 4, 1) != 0 ||
         TmLinuxCopyFromUser(Counts, (PVOID)(ULONG_PTR)CountsPtr, ObjCount * 4, 1) != 0))
    {
        return -TM_EFAULT;
    }
    for (i = 0; i < ObjCount; i++)
    {
        if (Counts[i] > RTL_NUMBER_OF(Props) - Total)
        {
            return -TM_ENOSPC;
        }
        Total += Counts[i];
    }
    if (Total != 0 &&
        (TmLinuxCopyFromUser(Props, (PVOID)(ULONG_PTR)PropsPtr, Total * 4, 1) != 0 ||
         TmLinuxCopyFromUser(Values, (PVOID)(ULONG_PTR)ValuesPtr, Total * 8, 1) != 0))
    {
        return -TM_EFAULT;
    }

    TmDrmLock();
    WasEnabled = TmDrm.CrtcActive;
    WasActive = TmDrm.CrtcActive && !TmDrm.PowerOff;
    RtlZeroMemory(&New, sizeof(New));
    New.Active = WasActive;
    New.ModeId = TmDrmModeBlobLocked();
    if (WasEnabled)
    {
        RtlCopyMemory(New.Mode, TmDrm.ModeData, sizeof(New.Mode));
        New.ConnCrtc = TM_DRM_ID_CRTC;
    }
    if (TmDrm.CrtcFb != NULL)
    {
        New.Fb = TmDrm.CrtcFb;
        New.FbId = TmDrm.CrtcFb->Id;
        New.PlaneCrtc = TM_DRM_ID_CRTC;
        New.CrtcW = TmDrm.Width;
        New.CrtcH = TmDrm.Height;
        New.SrcW = (ULONG64)TmDrm.Width << 16;
        New.SrcH = (ULONG64)TmDrm.Height << 16;
    }
    for (i = 0, k = 0; i < ObjCount && Result == 0; i++)
    {
        ULONG n;

        for (n = 0; n < Counts[i] && Result == 0; n++, k++)
        {
            Result = TmDrmAtomicSetLocked(&New, Objs[i], Props[k], Values[k]);
        }
        if (Counts[i] == 0)
        {
            BOOLEAN Found;
            ULONG P[TM_DRM_PROPS_MAX];
            ULONG64 V[TM_DRM_PROPS_MAX];

            TmDrmObjectProps(Objs[i], 0, TRUE, P, V, &Found);
            Result = Found ? 0 : -TM_ENOENT;
        }
    }
    if (Result != 0)
    {
        TmDrmUnlock();
        return Result;
    }

    if (New.OthersTouched && (New.PlaneCrtc != 0 || New.ConnCrtc != 0 || WasEnabled))
    {
        New.CrtcTouched = TRUE;
    }
    Enabled = (New.ModeId != 0);
    if ((New.Active && !Enabled) ||
        (Enabled && (!TmDrmModeMatches(New.Mode) || New.ConnCrtc != TM_DRM_ID_CRTC || New.Fb == NULL ||
                     New.PlaneCrtc != TM_DRM_ID_CRTC)) ||
        (!Enabled && (New.ConnCrtc != 0 || New.Fb != NULL || New.PlaneCrtc != 0)) ||
        ((New.Fb == NULL) != (New.PlaneCrtc == 0)))
    {
        TmDrmUnlock();
        return -TM_EINVAL;
    }
    if (New.Fb != NULL &&
        (New.CrtcX != 0 || New.CrtcY != 0 || New.CrtcW != TmDrm.Width || New.CrtcH != TmDrm.Height ||
         New.SrcX != 0 || New.SrcY != 0 || New.SrcW != ((ULONG64)TmDrm.Width << 16) ||
         New.SrcH != ((ULONG64)TmDrm.Height << 16) || New.Fb->Width < TmDrm.Width || New.Fb->Height < TmDrm.Height))
    {
        TmDrmUnlock();
        return -TM_EINVAL;
    }
    Modeset = (Enabled != WasEnabled) || (New.Active != WasActive) ||
              (Enabled && WasEnabled && RtlCompareMemory(New.Mode, TmDrm.ModeData, sizeof(New.Mode)) != sizeof(New.Mode));
    if (Modeset && !(Flags & TM_DRM_ATOMIC_MODESET))
    {
        TmDrmUnlock();
        return -TM_EINVAL;
    }
    if ((Flags & TM_DRM_ATOMIC_EVENT) && (!New.CrtcTouched || (!New.Active && !WasActive)))
    {
        TmDrmUnlock();
        return -TM_EINVAL;
    }
    if (TmDrm.PendingFb != NULL && (Flags & TM_DRM_ATOMIC_NONBLOCK))
    {
        TmDrmUnlock();
        return -TM_EBUSY;
    }
    if (Flags & TM_DRM_ATOMIC_TEST_ONLY)
    {
        TmDrmUnlock();
        return 0;
    }
    if ((Flags & TM_DRM_ATOMIC_EVENT) && Drm->EventBytes + 32 > TM_DRM_EVENT_SPACE)
    {
        TmDrmUnlock();
        return -TM_ENOMEM;
    }
    while (TmDrm.PendingFb != NULL)
    {
        LARGE_INTEGER Delay;

        TmDrmUnlock();
        Delay.QuadPart = -20000;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
        TmDrmLock();
    }

    if (!Enabled)
    {
        if (TmDrm.CrtcFb != NULL)
        {
            TmDrmSetCrtcLocked(NULL);
        }
        if (Flags & TM_DRM_ATOMIC_EVENT)
        {
            TmDrmQueueEventLocked(Drm, TM_DRM_EVENT_FLIP, UserData);
        }
    }
    else if (Modeset || (New.Fb != TmDrm.CrtcFb && !New.Active))
    {
#ifdef ENABLE_TM_LINUX_VT
        TmDrm.Vt = TmLinuxVtActive();
#endif
        TmDrmSetCrtcLocked(New.Fb);
        TmDrm.PowerOff = !New.Active;
        TmDrm.AtomicMode = New.ModeId;
        RtlCopyMemory(TmDrm.ModeData, New.Mode, sizeof(New.Mode));
        if (Flags & TM_DRM_ATOMIC_EVENT)
        {
            TmDrmQueueEventLocked(Drm, TM_DRM_EVENT_FLIP, UserData);
        }
    }
    else
    {
        if (New.ModeId != TmDrmModeBlobLocked())
        {
            TmDrm.AtomicMode = New.ModeId;
        }
        New.Fb->Ref++;
        TmDrm.PendingFb = New.Fb;
        TmDrm.PendingFile = Drm;
        TmDrm.PendingEvent = (Flags & TM_DRM_ATOMIC_EVENT) != 0;
        TmDrm.PendingUserData = UserData;
        TmDrm.Dirty = TRUE;
        KeSetEvent(&TmDrm.Wake, IO_NO_INCREMENT, FALSE);
        if (!(Flags & TM_DRM_ATOMIC_NONBLOCK))
        {
            Waiting = New.Fb;
        }
    }
    while (Waiting != NULL && TmDrm.PendingFb == Waiting)
    {
        LARGE_INTEGER Delay;

        TmDrmUnlock();
        Delay.QuadPart = -20000;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
        TmDrmLock();
    }
    TmDrmUnlock();
    return 0;
}


static
LONG_PTR
TmDrmPrimeExport(
    _In_ PTM_DRM_FILE Drm,
    _Inout_ PUCHAR Arg)
{
    ULONG Handle = *(PULONG)Arg, Flags = *(PULONG)(Arg + 4);
    PTM_DRM_HANDLE H;
    PTM_DRM_GEM Gem;
    PTM_DRM_DMABUF Context;
    PTMFS_FILE File = NULL;
    LONG Ref;
    LONG_PTR Fd;

    if (Flags & ~(ULONG)(TM_O_CLOEXEC | 2))
    {
        return -TM_EINVAL;
    }
    TmDrmLock();
    H = TmDrmFindHandleLocked(Drm, Handle);
    if (H == NULL)
    {
        TmDrmUnlock();
        return -TM_ENOENT;
    }
    Gem = H->Gem;
    if (Gem->DmaBuf != NULL)
    {
        File = Gem->DmaBuf;
        for (;;)
        {
            Ref = File->RefCount;
            if (Ref <= 0)
            {
                File = NULL;
                break;
            }
            if (InterlockedCompareExchange(&File->RefCount, Ref + 1, Ref) == Ref)
            {
                break;
            }
        }
    }
    if (File == NULL)
    {
        Context = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Context), TM_DRM_TAG);
        if (Context == NULL)
        {
            TmDrmUnlock();
            return -TM_ENOMEM;
        }
        File = TmLinuxCreateSpecialFile(TM_SPECIAL_DMABUF, Context, 0, TMFS_FILE_REGULAR);
        if (File == NULL)
        {
            TmDrmUnlock();
            ExFreePoolWithTag(Context, TM_DRM_TAG);
            return -TM_ENOMEM;
        }
        InterlockedIncrement(&Gem->Ref);
        Context->Gem = Gem;
        Context->File = File;
        File->Flags = (Flags & 2) ? 2 : 0;
        Gem->DmaBuf = File;
    }
    TmDrmUnlock();
    Fd = TmLinuxInstallSpecialFile(File, Flags & TM_O_CLOEXEC);
    if (Fd < 0)
    {
        return Fd;
    }
    *(PLONG)(Arg + 8) = (LONG)Fd;
    return 0;
}

static
LONG_PTR
TmDrmPrimeImport(
    _In_ PTM_DRM_FILE Drm,
    _Inout_ PUCHAR Arg)
{
    LONG Fd = *(PLONG)(Arg + 8);
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    PTM_DRM_GEM Gem;
    PLIST_ENTRY Entry;
    ULONG Handle = 0;

    if (File == NULL)
    {
        return -TM_EBADF;
    }
    if (File->SpecialType != TM_SPECIAL_DMABUF)
    {
        return -TM_EINVAL;
    }
    Gem = ((PTM_DRM_DMABUF)File->SpecialContext)->Gem;
    TmDrmLock();
    for (Entry = Drm->Handles.Flink; Entry != &Drm->Handles; Entry = Entry->Flink)
    {
        PTM_DRM_HANDLE H = CONTAINING_RECORD(Entry, TM_DRM_HANDLE, Entry);

        if (H->Gem == Gem)
        {
            Handle = H->Handle;
            break;
        }
    }
    if (Handle == 0)
    {
        Handle = TmDrmAddHandleLocked(Drm, Gem);
    }
    TmDrmUnlock();
    if (Handle == 0)
    {
        return -TM_ENOMEM;
    }
    *(PULONG)Arg = Handle;
    return 0;
}

static
LONG_PTR
TmDrmDispatch(
    _In_ PTM_DRM_FILE Drm,
    _In_ ULONG Nr,
    _Inout_ PUCHAR Arg)
{
    LONG_PTR Result;

    switch (Nr)
    {
        case 0x00:
        {
            static const CHAR Name[] = "tmsimpledrm", Date[] = "0", Desc[] = "TimeOS DRM driver for the firmware frame buffer";
            const struct { ULONG Offset; PCSTR Text; ULONG Length; } Strings[3] =
            {
                { 16, Name, sizeof(Name) - 1 }, { 32, Date, sizeof(Date) - 1 }, { 48, Desc, sizeof(Desc) - 1 },
            };
            ULONG i;

            *(PULONG)(Arg + 0) = 1;
            *(PULONG)(Arg + 4) = 0;
            *(PULONG)(Arg + 8) = 0;
            for (i = 0; i < 3; i++)
            {
                ULONG64 Room = *(PULONG64)(Arg + Strings[i].Offset);
                PVOID To = (PVOID)(ULONG_PTR)*(PULONG64)(Arg + Strings[i].Offset + 8);

                if (Room != 0 && To != NULL &&
                    TmLinuxCopyToUser(To, (PVOID)Strings[i].Text, (SIZE_T)min(Room, (ULONG64)Strings[i].Length), 1) != 0)
                {
                    return -TM_EFAULT;
                }
                *(PULONG64)(Arg + Strings[i].Offset) = Strings[i].Length;
            }
            return 0;
        }

        case 0x01:
        {
            static const CHAR Unique[] = "simple-framebuffer.0";
            ULONG64 Room = *(PULONG64)(Arg + 0);

            if (Room >= sizeof(Unique) - 1 && *(PULONG64)(Arg + 8) != 0 &&
                TmLinuxCopyToUser((PVOID)(ULONG_PTR)*(PULONG64)(Arg + 8), (PVOID)Unique, sizeof(Unique) - 1, 1) != 0)
            {
                return -TM_EFAULT;
            }
            *(PULONG64)(Arg + 0) = sizeof(Unique) - 1;
            return 0;
        }

        case 0x02:
            *(PULONG)Arg = Drm->Magic;
            return 0;

        case 0x07:
            if (!TmDrmIsMaster(Drm))
            {
                return -TM_EACCES;
            }
            if (*(PLONG)(Arg + 0) != -1 && (*(PLONG)(Arg + 0) != 1 || *(PLONG)(Arg + 4) > 4))
            {
                return -TM_EINVAL;
            }
            *(PLONG)(Arg + 0) = 1;
            *(PLONG)(Arg + 4) = 4;
            *(PLONG)(Arg + 8) = 1;
            *(PLONG)(Arg + 12) = 0;
            return 0;

        case 0x09:
        {
            PTM_DRM_HANDLE H;

            TmDrmLock();
            H = TmDrmFindHandleLocked(Drm, *(PULONG)Arg);
            if (H != NULL)
            {
                RemoveEntryList(&H->Entry);
            }
            TmDrmUnlock();
            if (H == NULL)
            {
                return -TM_EINVAL;
            }
            TmDrmGemRelease(H->Gem);
            ExFreePoolWithTag(H, TM_DRM_TAG);
            return 0;
        }

        case 0x0c:
        {
            ULONG64 Cap = *(PULONG64)Arg, Value;

            switch (Cap)
            {
                case 0x1: Value = 1; break;
                case 0x2: Value = 1; break;
                case 0x3: Value = 24; break;
                case 0x4: Value = 0; break;
                case 0x5: Value = 3; break;
                case 0x6: Value = 1; break;
                case 0x7: Value = 0; break;
                case 0x8: Value = 64; break;
                case 0x9: Value = 64; break;
                case 0x10: Value = 0; break;
                case 0x11: Value = 0; break;
                case 0x12: Value = 1; break;
                case 0x13: Value = 0; break;
                case 0x14: Value = 0; break;
                case 0x15: Value = 0; break;
                default: return -TM_EINVAL;
            }
            *(PULONG64)(Arg + 8) = Value;
            return 0;
        }

        case 0x0d:
        {
            ULONG64 Cap = *(PULONG64)Arg, Value = *(PULONG64)(Arg + 8);

            switch (Cap)
            {
                case 1:
                case 4:
                    return (Value > 1) ? -TM_EINVAL : 0;
                case 2:
                    if (Value > 1)
                    {
                        return -TM_EINVAL;
                    }
                    Drm->Universal = (BOOLEAN)Value;
                    return 0;
                case 3:
                    if (Value > 2)
                    {
                        return -TM_EINVAL;
                    }
                    Drm->Atomic = (Value != 0);
                    if (Value != 0)
                    {
                        Drm->Universal = TRUE;
                    }
                    return 0;
                default:
                    return -TM_EINVAL;
            }
        }

        case 0x11:
        {
            PLIST_ENTRY Entry;

            if (!TmDrmIsMaster(Drm))
            {
                return -TM_EACCES;
            }
            Result = -TM_EINVAL;
            TmDrmLock();
            for (Entry = TmDrm.Files.Flink; Entry != &TmDrm.Files; Entry = Entry->Flink)
            {
                PTM_DRM_FILE Other = CONTAINING_RECORD(Entry, TM_DRM_FILE, Entry);

                if (Other->Magic == *(PULONG)Arg)
                {
                    Other->Authenticated = TRUE;
                    Result = 0;
                }
            }
            TmDrmUnlock();
            return Result;
        }

        case 0x1e:
            TmDrmLock();
            if (TmDrm.Master == Drm)
            {
                Result = 0;
            }
            else if (TmDrm.Master != NULL)
            {
                Result = -TM_EBUSY;
            }
            else
            {
                TmDrm.Master = Drm;
                Drm->WasMaster = TRUE;
                KeSetEvent(&TmDrm.Wake, IO_NO_INCREMENT, FALSE);
                Result = 0;
            }
            TmDrmUnlock();
            return Result;

        case 0x1f:
            TmDrmLock();
            if (TmDrm.Master != Drm)
            {
                Result = -TM_EINVAL;
            }
            else
            {
                TmDrm.Master = NULL;
                KeSetEvent(&TmDrm.Wake, IO_NO_INCREMENT, FALSE);
                Result = 0;
            }
            TmDrmUnlock();
            return Result;

        case 0x2d:
            return TmDrmPrimeExport(Drm, Arg);

        case 0x2e:
            return TmDrmPrimeImport(Drm, Arg);

        case 0x3a:
        case 0x3b:
        case 0x3c:
            return -TM_EOPNOTSUPP;

        case 0xa0:
            return TmDrmGetResources(Drm, Arg);

        case 0xa1:
            if (*(PULONG)(Arg + 12) != TM_DRM_ID_CRTC)
            {
                return -TM_ENOENT;
            }
            TmDrmLock();
            *(PULONG)(Arg + 8) = 0;
            *(PULONG)(Arg + 16) = (TmDrm.CrtcFb != NULL) ? TmDrm.CrtcFb->Id : 0;
            *(PULONG)(Arg + 20) = 0;
            *(PULONG)(Arg + 24) = 0;
            *(PULONG)(Arg + 28) = 0;
            *(PULONG)(Arg + 32) = TmDrm.CrtcActive ? 1 : 0;
            RtlZeroMemory(Arg + 36, 68);
            if (TmDrm.CrtcActive)
            {
                TmDrmModeToUser(Arg + 36);
            }
            TmDrmUnlock();
            return 0;

        case 0xa2:
            return TmDrmSetCrtc(Drm, Arg);

        case 0xa3:
        case 0xbb:
            return -TM_ENXIO;

        case 0xa4:
            if (*(PULONG)(Arg + 0) != TM_DRM_ID_CRTC)
            {
                return -TM_ENOENT;
            }
            return (*(PULONG)(Arg + 4) != 0) ? -TM_EINVAL : 0;

        case 0xa5:
            if (!TmDrmIsMaster(Drm))
            {
                return -TM_EACCES;
            }
            if (*(PULONG)(Arg + 0) != TM_DRM_ID_CRTC)
            {
                return -TM_ENOENT;
            }
            return -TM_ENOSYS;

        case 0xa6:
            if (*(PULONG)(Arg + 0) != TM_DRM_ID_ENCODER)
            {
                return -TM_ENOENT;
            }
            *(PULONG)(Arg + 4) = 0;
            *(PULONG)(Arg + 8) = TmDrm.CrtcActive ? TM_DRM_ID_CRTC : 0;
            *(PULONG)(Arg + 12) = 1;
            *(PULONG)(Arg + 16) = 1;
            return 0;

        case 0xa7:
            return TmDrmGetConnector(Drm, Arg);

        case 0xaa:
            return TmDrmGetProperty(Arg);

        case 0xab:
            return TmDrmSetProperty(Drm, *(PULONG)(Arg + 12), TM_DRM_OBJ_CONNECTOR, *(PULONG)(Arg + 8),
                                    *(PULONG64)(Arg + 0));

        case 0xac:
        {
            PLIST_ENTRY Entry;
            ULONG Id = *(PULONG)(Arg + 0);

            Result = -TM_ENOENT;
            TmDrmLock();
            for (Entry = TmDrm.Blobs.Flink; Entry != &TmDrm.Blobs; Entry = Entry->Flink)
            {
                PTM_DRM_BLOB Blob = CONTAINING_RECORD(Entry, TM_DRM_BLOB, Entry);

                if (Blob->Id != Id)
                {
                    continue;
                }
                Result = 0;
                if (*(PULONG)(Arg + 4) >= Blob->Length && Blob->Length != 0 &&
                    TmLinuxCopyToUser((PVOID)(ULONG_PTR)*(PULONG64)(Arg + 8), Blob->Data, Blob->Length, 1) != 0)
                {
                    Result = -TM_EFAULT;
                }
                *(PULONG)(Arg + 4) = Blob->Length;
                break;
            }
            TmDrmUnlock();
            return Result;
        }

        case 0xad:
            return TmDrmGetFb(Drm, Arg, FALSE);

        case 0xce:
            return TmDrmGetFb(Drm, Arg, TRUE);

        case 0xae:
        {
            ULONG Bpp = *(PULONG)(Arg + 16), Depth = *(PULONG)(Arg + 20);

            if (Bpp != 32 || Depth != 24)
            {
                return -TM_EINVAL;
            }
            return TmDrmAddFb(Drm, *(PULONG)(Arg + 4), *(PULONG)(Arg + 8), TM_DRM_FORMAT_XRGB8888, 0,
                              *(PULONG)(Arg + 24), *(PULONG)(Arg + 12), 0, (PULONG)(Arg + 0));
        }

        case 0xb8:
        {
            ULONG i;

            for (i = 1; i < 4; i++)
            {
                if (*(PULONG)(Arg + 20 + 4 * i) != 0)
                {
                    return -TM_EINVAL;
                }
            }
            return TmDrmAddFb(Drm, *(PULONG)(Arg + 4), *(PULONG)(Arg + 8), *(PULONG)(Arg + 12), *(PULONG)(Arg + 16),
                              *(PULONG)(Arg + 20), *(PULONG)(Arg + 36), *(PULONG)(Arg + 52), (PULONG)(Arg + 0));
        }

        case 0xaf:
            return TmDrmRemoveFb(Drm, *(PULONG)Arg, TRUE);

        case 0xd0:
            return TmDrmRemoveFb(Drm, *(PULONG)Arg, FALSE);

        case 0xb0:
            return TmDrmPageFlip(Drm, Arg);

        case 0xb1:
        {
            ULONG Flags = *(PULONG)(Arg + 4), Clips = *(PULONG)(Arg + 12);

            if ((Flags & ~3) || Clips > 256 || (Clips != 0 && *(PULONG64)(Arg + 16) == 0))
            {
                return -TM_EINVAL;
            }
            TmDrmLock();
            if (TmDrmFindFbLocked(*(PULONG)Arg) == NULL)
            {
                Result = -TM_ENOENT;
            }
            else
            {
                if (TmDrm.CrtcFb != NULL && TmDrm.CrtcFb->Id == *(PULONG)Arg)
                {
                    TmDrm.Dirty = TRUE;
                    KeSetEvent(&TmDrm.Wake, IO_NO_INCREMENT, FALSE);
                }
                Result = 0;
            }
            TmDrmUnlock();
            return Result;
        }

        case 0xb2:
            return TmDrmCreateDumb(Drm, Arg);

        case 0xb3:
        {
            PTM_DRM_HANDLE H;

            TmDrmLock();
            H = TmDrmFindHandleLocked(Drm, *(PULONG)Arg);
            if (H != NULL)
            {
                *(PULONG64)(Arg + 8) = H->Gem->MapOffset;
            }
            TmDrmUnlock();
            return (H != NULL) ? 0 : -TM_ENOENT;
        }

        case 0xb4:
            return TmDrmDispatch(Drm, 0x09, Arg);

        case 0xb5:
        {
            ULONG Planes[1] = { TM_DRM_ID_PLANE }, Count = Drm->Universal ? 1 : 0;

            if ((Result = TmDrmCopyIds(*(PULONG64)Arg, *(PULONG)(Arg + 8), Planes, Count)) != 0)
            {
                return Result;
            }
            *(PULONG)(Arg + 8) = Count;
            return 0;
        }

        case 0xb6:
        {
            ULONG Formats[1] = { TM_DRM_FORMAT_XRGB8888 };

            if (*(PULONG)(Arg + 0) != TM_DRM_ID_PLANE)
            {
                return -TM_ENOENT;
            }
            if (*(PULONG)(Arg + 20) >= 1 && *(PULONG64)(Arg + 24) != 0 &&
                TmLinuxCopyToUser((PVOID)(ULONG_PTR)*(PULONG64)(Arg + 24), Formats, 4, 1) != 0)
            {
                return -TM_EFAULT;
            }
            TmDrmLock();
            *(PULONG)(Arg + 4) = TmDrm.CrtcActive ? TM_DRM_ID_CRTC : 0;
            *(PULONG)(Arg + 8) = (TmDrm.CrtcFb != NULL) ? TmDrm.CrtcFb->Id : 0;
            TmDrmUnlock();
            *(PULONG)(Arg + 12) = 1;
            *(PULONG)(Arg + 16) = 0;
            *(PULONG)(Arg + 20) = 1;
            return 0;
        }

        case 0xb7:
        {
            ULONG PlaneId = *(PULONG)(Arg + 0), CrtcId = *(PULONG)(Arg + 4), FbId = *(PULONG)(Arg + 8);
            PTM_DRM_FB Fb;

            if (!TmDrmIsMaster(Drm))
            {
                return -TM_EACCES;
            }
            if (PlaneId != TM_DRM_ID_PLANE)
            {
                return -TM_ENOENT;
            }
            TmDrmLock();
            if (FbId == 0)
            {
                TmDrmSetCrtcLocked(NULL);
                TmDrmUnlock();
                return 0;
            }
            Fb = TmDrmFindFbLocked(FbId);
            if (CrtcId != TM_DRM_ID_CRTC || Fb == NULL)
            {
                TmDrmUnlock();
                return -TM_ENOENT;
            }
            if (*(PLONG)(Arg + 16) != 0 || *(PLONG)(Arg + 20) != 0 || *(PULONG)(Arg + 24) != TmDrm.Width ||
                *(PULONG)(Arg + 28) != TmDrm.Height || Fb->Width < TmDrm.Width || Fb->Height < TmDrm.Height)
            {
                TmDrmUnlock();
                return -TM_EINVAL;
            }
            TmDrmSetCrtcLocked(Fb);
            TmDrmUnlock();
            return 0;
        }

        case 0xb9:
            return TmDrmObjGetProperties(Drm, Arg);

        case 0xba:
            return TmDrmSetProperty(Drm, *(PULONG)(Arg + 12), *(PULONG)(Arg + 16), *(PULONG)(Arg + 8),
                                    *(PULONG64)(Arg + 0));

        case 0xbc:
            return TmDrmAtomic(Drm, Arg);

        case 0xbd:
        {
            ULONG Length = *(PULONG)(Arg + 8);
            PTM_DRM_BLOB Blob;

            if (Length == 0 || Length > 0x100000)
            {
                return -TM_EINVAL;
            }
            Blob = ExAllocatePoolWithTag(PagedPool, FIELD_OFFSET(TM_DRM_BLOB, Data) + Length, TM_DRM_TAG);
            if (Blob == NULL)
            {
                return -TM_ENOMEM;
            }
            if (TmLinuxCopyFromUser(Blob->Data, (PVOID)(ULONG_PTR)*(PULONG64)Arg, Length, 1) != 0)
            {
                ExFreePoolWithTag(Blob, TM_DRM_TAG);
                return -TM_EFAULT;
            }
            Blob->Length = Length;
            Blob->Owner = Drm;
            TmDrmLock();
            Blob->Id = TmDrm.NextId++;
            InsertTailList(&TmDrm.Blobs, &Blob->Entry);
            TmDrmUnlock();
            *(PULONG)(Arg + 12) = Blob->Id;
            return 0;
        }

        case 0xbe:
        {
            PLIST_ENTRY Entry;

            Result = -TM_ENOENT;
            TmDrmLock();
            for (Entry = TmDrm.Blobs.Flink; Entry != &TmDrm.Blobs; Entry = Entry->Flink)
            {
                PTM_DRM_BLOB Blob = CONTAINING_RECORD(Entry, TM_DRM_BLOB, Entry);

                if (Blob->Id == *(PULONG)Arg)
                {
                    if (Blob->Owner != Drm)
                    {
                        Result = -TM_EPERM;
                        break;
                    }
                    RemoveEntryList(&Blob->Entry);
                    ExFreePoolWithTag(Blob, TM_DRM_TAG);
                    Result = 0;
                    break;
                }
            }
            TmDrmUnlock();
            return Result;
        }

        default:
            break;
    }
    if (!(TmDrmLogged[Nr / 64] & (1ULL << (Nr % 64))))
    {
        TmDrmLogged[Nr / 64] |= 1ULL << (Nr % 64);
        DPRINT1("TMABI LINUX: drm ioctl nr 0x%lx not supported (-EINVAL)\n", Nr);
    }
    return -TM_EINVAL;
}

LONG_PTR
TmLinuxDrmIoctl(
    _In_ PTMFS_FILE File,
    _In_ ULONG Request,
    _In_ PVOID Argument)
{
    static const UCHAR Sizes[256] =
    {
        [0x00] = 64, [0x01] = 16, [0x02] = 4, [0x07] = 16, [0x09] = 8, [0x0c] = 16, [0x0d] = 16, [0x11] = 4,
        [0x1e] = 0, [0x1f] = 0, [0x2d] = 12, [0x2e] = 12, [0x3a] = 24, [0x3b] = 24, [0x3c] = 24,
        [0xa0] = 64, [0xa1] = 104, [0xa2] = 104, [0xa3] = 28, [0xa4] = 32, [0xa5] = 32, [0xa6] = 20, [0xa7] = 80,
        [0xaa] = 64, [0xab] = 16, [0xac] = 16, [0xad] = 28, [0xae] = 28, [0xaf] = 4, [0xb0] = 24, [0xb1] = 24,
        [0xb2] = 32, [0xb3] = 16, [0xb4] = 4, [0xb5] = 16, [0xb6] = 32, [0xb7] = 48, [0xb8] = 104, [0xb9] = 32,
        [0xba] = 24, [0xbb] = 36, [0xbc] = 56, [0xbd] = 16, [0xbe] = 4, [0xce] = 104, [0xd0] = 8,
    };
    PTM_DRM_FILE Drm = File->SpecialContext;
    ULONG Nr = Request & 0xff, Size = (Request >> 16) & 0x3fff, Dir = (Request >> 30) & 3;
    UCHAR Buffer[128];
    ULONG Kernel, Copy;
    LONG_PTR Result;

    if (((Request >> 8) & 0xff) != 'd')
    {
        return -TM_EINVAL;
    }
    Kernel = Sizes[Nr];
    if (Kernel == 0 && Nr != 0x1e && Nr != 0x1f)
    {
        if (!(TmDrmLogged[Nr / 64] & (1ULL << (Nr % 64))))
        {
            TmDrmLogged[Nr / 64] |= 1ULL << (Nr % 64);
            DPRINT1("TMABI LINUX: drm ioctl 0x%lx not supported (-EINVAL)\n", Request);
        }
        return -TM_EINVAL;
    }
    RtlZeroMemory(Buffer, sizeof(Buffer));
    Copy = min(Size, Kernel);
    if ((Dir & 1) && Copy != 0 && TmLinuxCopyFromUser(Buffer, Argument, Copy, 1) != 0)
    {
        return -TM_EFAULT;
    }
    Result = TmDrmDispatch(Drm, Nr, Buffer);
    if (Result == 0 && (Dir & 2) && Copy != 0 && TmLinuxCopyToUser(Argument, Buffer, Copy, 1) != 0)
    {
        return -TM_EFAULT;
    }
    return Result;
}

VOID
TmLinuxDmaBufClosed(
    _In_ PVOID Context)
{
    PTM_DRM_DMABUF DmaBuf = Context;

    TmDrmLock();
    if (DmaBuf->Gem->DmaBuf == DmaBuf->File)
    {
        DmaBuf->Gem->DmaBuf = NULL;
    }
    TmDrmUnlock();
    TmDrmGemRelease(DmaBuf->Gem);
    ExFreePoolWithTag(DmaBuf, TM_DRM_TAG);
}

LONG_PTR
TmLinuxDmaBufMmap(
    _In_ PTMFS_FILE File,
    _In_ ULONG64 Offset,
    _In_ SIZE_T Length,
    _Out_ PVOID *Section)
{
    PTM_DRM_GEM Gem = ((PTM_DRM_DMABUF)File->SpecialContext)->Gem;
    ULONG64 Pages = ((ULONG64)Gem->Size + PAGE_SIZE - 1) & ~(ULONG64)(PAGE_SIZE - 1);

    *Section = NULL;
    if (Offset >= Pages || Length > Pages - Offset)
    {
        return -TM_EINVAL;
    }
    ObReferenceObject(Gem->Section);
    *Section = Gem->Section;
    return 0;
}

LONG_PTR
TmLinuxDmaBufLseek(
    _In_ PTMFS_FILE File,
    _In_ LONG64 Offset,
    _In_ ULONG Whence)
{
    PTM_DRM_GEM Gem = ((PTM_DRM_DMABUF)File->SpecialContext)->Gem;

    if (Offset != 0)
    {
        return -TM_EINVAL;
    }
    if (Whence == 0)
    {
        return 0;
    }
    if (Whence == 2)
    {
        return (LONG_PTR)Gem->Size;
    }
    return -TM_EINVAL;
}

LONG_PTR
TmLinuxDmaBufIoctl(
    _In_ PTMFS_FILE File,
    _In_ ULONG Request,
    _In_ PVOID Argument)
{
    ULONG64 Flags;

    UNREFERENCED_PARAMETER(File);
    if (Request != 0x40086200)
    {
        return -TM_ENOTTY;
    }
    if (TmLinuxCopyFromUser(&Flags, Argument, sizeof(Flags), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if ((Flags & ~(ULONG64)7) != 0 || (Flags & 3) == 0)
    {
        return -TM_EINVAL;
    }
    return 0;
}
