/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_mmap.c
 * PURPOSE:         Linux personality: memory mappings at 4 KB granularity
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/linux-mmap.md (approved 2026-11-13), step 1. Written
 * from mmap(2), munmap(2), mprotect(2), pread(2) and proc(5). Flag values:
 * Linux UAPI asm-generic/mman-common.h, asm-generic/mman.h (values only,
 * logged in docs/THIRD_PARTY.md).
 *
 * Linux maps, unmaps and protects single 4 KB pages anywhere. NT reserves
 * address space in 64 KB units and frees an allocation only as a whole.
 * The bridge is NT's own placeholder mechanism (the VirtualAlloc2 model),
 * with no change to the memory manager:
 *
 *   arena   a 64 KB-aligned range reserved as a placeholder. Linux mappings
 *           live inside arenas.
 *   block   a piece of an arena that was split off (at any page boundary)
 *           and replaced by a private NT allocation.
 *   gap     the rest of an arena: always one placeholder piece between two
 *           blocks (pieces are coalesced whenever a block goes away).
 *   hole    pages inside a block that were unmapped while other pages of
 *           the block stay mapped: decommitted (an NT allocation cannot be
 *           freed in part). A later private mapping there commits them
 *           again. When nothing of a block is mapped any more, the whole
 *           block goes back to being a placeholder, and an arena with no
 *           block left is released.
 *
 * On top of that, a per-process list of Linux mappings ("VMAs": range,
 * protection, flags, file and offset) is the source of truth for munmap,
 * mprotect and /proc/<pid>/maps. The program image and the first stack are
 * made by the loader as plain NT allocations; they are not in the list and
 * are handled by the older, NT-state based code (tmabi_linux_fs.c).
 *
 * Step 1 limits: file mappings are private copies read at map time
 * (MAP_SHARED of a file opened for writing is refused with -ENODEV rather
 * than faked); MAP_SHARED | MAP_ANONYMOUS is not shared across fork yet
 * (step 2); mremap is not here.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#include "../tmfs/tmfs.h"
#define NDEBUG
#include <debug.h>

#define TM_EPERM            1
#define TM_EBADF            9
#define TM_ENOMEM           12
#define TM_EACCES           13
#define TM_EFAULT           14
#define TM_EBUSY            16
#define TM_EEXIST           17
#define TM_ENODEV           19
#define TM_EINVAL           22
#define TM_ESPIPE           29

#define TM_PROT_READ        0x1
#define TM_PROT_WRITE       0x2
#define TM_PROT_EXEC        0x4

#define TM_MAP_SHARED           0x01
#define TM_MAP_PRIVATE          0x02
#define TM_MAP_TYPE             0x0F
#define TM_MAP_FIXED            0x10
#define TM_MAP_ANONYMOUS        0x20
#define TM_MAP_HUGETLB          0x40000
#define TM_MAP_FIXED_NOREPLACE  0x100000

#define TM_MM_TAG           'mMmT'
#define TM_GRANULARITY      0x10000ULL
#define TM_PAGE_UP(x)       (((x) + PAGE_SIZE - 1) & ~(ULONG_PTR)(PAGE_SIZE - 1))
#define TM_64K_DOWN(x)      ((x) & ~(ULONG_PTR)(TM_GRANULARITY - 1))
#define TM_64K_UP(x)        (((x) + TM_GRANULARITY - 1) & ~(ULONG_PTR)(TM_GRANULARITY - 1))

typedef struct _TM_RANGE
{
    LIST_ENTRY Link;
    ULONG_PTR Start, End;
} TM_RANGE, *PTM_RANGE;

typedef struct _TM_VMA
{
    TM_RANGE Range;             /* must be first */
    ULONG Prot;
    ULONG Flags;
    ULONG64 Offset;
    ULONG64 InodeNumber;
    BOOLEAN NoWrite;
    BOOLEAN SealNoWrite;
    CHAR Name[80];              /* file path, or "" */
} TM_VMA, *PTM_VMA;

typedef struct _TM_BLOCK
{
    TM_RANGE Range;
    PVOID Section;
    ULONG64 SectionOffset;
} TM_BLOCK, *PTM_BLOCK;

typedef struct _TM_LINUX_MM
{
    LONG References;
    KGUARDED_MUTEX Lock;
    LIST_ENTRY Vmas;            /* TM_VMA, sorted, not overlapping */
    LIST_ENTRY Blocks;          /* TM_BLOCK */
    LIST_ENTRY Arenas;          /* TM_RANGE */
} TM_LINUX_MM, *PTM_LINUX_MM;

static
VOID
TmMmCopyString(
    _Out_writes_(Size) PCHAR To,
    _In_ SIZE_T Size,
    _In_ PCSTR From)
{
    SIZE_T i;

    for (i = 0; i + 1 < Size && From[i] != '\0'; i++)
    {
        To[i] = From[i];
    }
    To[i] = '\0';
}

/* Lists ***********************************************************************/

/* The first range that ends after Address (it contains Address, or is the
 * next one above it), or NULL */
static
PTM_RANGE
TmMmFirstAbove(
    _In_ PLIST_ENTRY Head,
    _In_ ULONG_PTR Address)
{
    PLIST_ENTRY Entry;

    for (Entry = Head->Flink; Entry != Head; Entry = Entry->Flink)
    {
        PTM_RANGE Range = CONTAINING_RECORD(Entry, TM_RANGE, Link);

        if (Range->End > Address)
        {
            return Range;
        }
    }
    return NULL;
}

static
PTM_RANGE
TmMmContaining(
    _In_ PLIST_ENTRY Head,
    _In_ ULONG_PTR Address)
{
    PTM_RANGE Range = TmMmFirstAbove(Head, Address);

    return (Range != NULL && Range->Start <= Address) ? Range : NULL;
}

static
VOID
TmMmInsert(
    _In_ PLIST_ENTRY Head,
    _In_ PTM_RANGE New)
{
    PLIST_ENTRY Entry;

    for (Entry = Head->Flink; Entry != Head; Entry = Entry->Flink)
    {
        if (CONTAINING_RECORD(Entry, TM_RANGE, Link)->Start >= New->End)
        {
            break;
        }
    }
    InsertTailList(Entry, &New->Link);
}

static
BOOLEAN
TmMmOverlaps(
    _In_ PLIST_ENTRY Head,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End)
{
    PTM_RANGE Range = TmMmFirstAbove(Head, Start);

    return Range != NULL && Range->Start < End;
}

static
PTM_RANGE
TmMmNewRange(
    _In_ PLIST_ENTRY Head,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End,
    _In_ SIZE_T Size)
{
    PTM_RANGE Range = ExAllocatePoolWithTag(PagedPool, Size, TM_MM_TAG);

    if (Range != NULL)
    {
        RtlZeroMemory(Range, Size);
        Range->Start = Start;
        Range->End = End;
        TmMmInsert(Head, Range);
    }
    return Range;
}

/* The gap (one placeholder piece) of Arena around Address, which is not in
 * a block */
static
VOID
TmMmGap(
    _In_ PTM_LINUX_MM Mm,
    _In_ PTM_RANGE Arena,
    _In_ ULONG_PTR Address,
    _Out_ PULONG_PTR GapStart,
    _Out_ PULONG_PTR GapEnd)
{
    PLIST_ENTRY Entry;

    *GapStart = Arena->Start;
    *GapEnd = Arena->End;
    for (Entry = Mm->Blocks.Flink; Entry != &Mm->Blocks; Entry = Entry->Flink)
    {
        PTM_RANGE Block = CONTAINING_RECORD(Entry, TM_RANGE, Link);

        if (Block->End <= Address)
        {
            if (Block->End > *GapStart)
            {
                *GapStart = Block->End;
            }
        }
        else
        {
            if (Block->Start < *GapEnd)
            {
                *GapEnd = Block->Start;
            }
            break;
        }
    }
}

/* The table of a process ********************************************************/

static
PTM_LINUX_MM
TmMmCreate(VOID)
{
    PTM_LINUX_MM Mm = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Mm), TM_MM_TAG);

    if (Mm != NULL)
    {
        Mm->References = 1;
        KeInitializeGuardedMutex(&Mm->Lock);
        InitializeListHead(&Mm->Vmas);
        InitializeListHead(&Mm->Blocks);
        InitializeListHead(&Mm->Arenas);
    }
    return Mm;
}

static
VOID
TmMmFreeList(
    _In_ PLIST_ENTRY Head)
{
    while (!IsListEmpty(Head))
    {
        ExFreePoolWithTag(CONTAINING_RECORD(RemoveHeadList(Head), TM_RANGE, Link), TM_MM_TAG);
    }
}

/* Drop a reference; the lists describe an address space that is gone or is
 * being torn down by its owner, so only the records are freed */
static
VOID
TmMmFreeBlock(
    _In_ PTM_BLOCK Block)
{
    if (Block->Section != NULL)
    {
        ObDereferenceObject(Block->Section);
    }
    ExFreePoolWithTag(Block, TM_MM_TAG);
}

VOID
TmLinuxMmRelease(
    _In_opt_ PVOID Table)
{
    PTM_LINUX_MM Mm = Table;

    if (Mm != NULL && InterlockedDecrement(&Mm->References) == 0)
    {
        TmMmFreeList(&Mm->Vmas);
        while (!IsListEmpty(&Mm->Blocks))
        {
            TmMmFreeBlock(CONTAINING_RECORD(RemoveHeadList(&Mm->Blocks), TM_BLOCK, Range.Link));
        }
        TmMmFreeList(&Mm->Arenas);
        ExFreePoolWithTag(Mm, TM_MM_TAG);
    }
}

/* The current process's table, created on first use */
static
PTM_LINUX_MM
TmMmCurrent(VOID)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    PTM_LINUX_MM Mm;

    if (Data == NULL)
    {
        return NULL;
    }
    Mm = Data->Mm;
    if (Mm == NULL)
    {
        Mm = TmMmCreate();
        if (Mm != NULL &&
            InterlockedCompareExchangePointer(&Data->Mm, Mm, NULL) != NULL)
        {
            TmLinuxMmRelease(Mm);       /* another thread was first */
            Mm = Data->Mm;
        }
    }
    return Mm;
}

static
BOOLEAN
TmMmCopyList(
    _In_ PLIST_ENTRY From,
    _In_ PLIST_ENTRY To,
    _In_ SIZE_T Size)
{
    PLIST_ENTRY Entry;

    for (Entry = From->Flink; Entry != From; Entry = Entry->Flink)
    {
        PTM_RANGE Copy = ExAllocatePoolWithTag(PagedPool, Size, TM_MM_TAG);

        if (Copy == NULL)
        {
            return FALSE;
        }
        RtlCopyMemory(Copy, CONTAINING_RECORD(Entry, TM_RANGE, Link), Size);
        InsertTailList(To, &Copy->Link);
    }
    return TRUE;
}

/* fork: the child's address space is a copy (placeholders, blocks and
 * holes included), so its table is a copy too. NULL if there is nothing to
 * copy or no memory (the child then starts with an empty table, and its
 * inherited mappings are handled by the NT-state based code). */
PVOID
TmLinuxMmFork(
    _In_opt_ PVOID ParentTable)
{
    PTM_LINUX_MM Parent = ParentTable, Child;
    BOOLEAN Ok;

    if (Parent == NULL || (Child = TmMmCreate()) == NULL)
    {
        return NULL;
    }
    KeAcquireGuardedMutex(&Parent->Lock);
    Ok = TmMmCopyList(&Parent->Vmas, &Child->Vmas, sizeof(TM_VMA)) &&
         TmMmCopyList(&Parent->Blocks, &Child->Blocks, sizeof(TM_BLOCK)) &&
         TmMmCopyList(&Parent->Arenas, &Child->Arenas, sizeof(TM_RANGE));
    KeReleaseGuardedMutex(&Parent->Lock);
    {
        PLIST_ENTRY Entry;

        for (Entry = Child->Blocks.Flink; Entry != &Child->Blocks; Entry = Entry->Flink)
        {
            PTM_BLOCK Block = CONTAINING_RECORD(Entry, TM_BLOCK, Range.Link);

            if (Block->Section != NULL)
            {
                ObReferenceObject(Block->Section);
            }
        }
    }
    if (!Ok)
    {
        DPRINT1("TMABI LINUX: fork: no memory for the child's mapping table\n");
        TmLinuxMmRelease(Child);
        return NULL;
    }
    return Child;
}

/* NT operations (on the current process) ***************************************/

static
ULONG
TmMmProtToNt(
    _In_ ULONG Prot)
{
    if (Prot & TM_PROT_EXEC)
    {
        return (Prot & TM_PROT_WRITE) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    }
    if (Prot & TM_PROT_WRITE)
    {
        return PAGE_READWRITE;
    }
    return (Prot & TM_PROT_READ) ? PAGE_READONLY : PAGE_NOACCESS;
}

static
NTSTATUS
TmMmNtFree(
    _In_ ULONG_PTR Start,
    _In_ SIZE_T Size,
    _In_ ULONG FreeType)
{
    PVOID Base = (PVOID)Start;

    return ZwFreeVirtualMemory(NtCurrentProcess(), &Base, &Size, FreeType);
}

static
NTSTATUS
TmMmNtAllocate(
    _Inout_ PULONG_PTR Start,
    _In_ SIZE_T Size,
    _In_ ULONG Type,
    _In_ ULONG Protect)
{
    PVOID Base = (PVOID)*Start;
    NTSTATUS Status;

    Status = ZwAllocateVirtualMemoryEx(NtCurrentProcess(), &Base, &Size, Type, Protect, NULL, 0);
    if (NT_SUCCESS(Status))
    {
        *Start = (ULONG_PTR)Base;
    }
    return Status;
}

/* A block has gone back to being a placeholder at [Start, End): join it
 * with the gap pieces next to it, and release the arena if it is empty */
static
VOID
TmMmBlockGone(
    _In_ PTM_LINUX_MM Mm,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End)
{
    PTM_RANGE Arena = TmMmContaining(&Mm->Arenas, Start);
    ULONG_PTR GapStart, GapEnd;
    NTSTATUS Status;

    if (Arena == NULL)
    {
        return;
    }
    TmMmGap(Mm, Arena, Start, &GapStart, &GapEnd);
    if (GapStart != Start || GapEnd != End)
    {
        Status = TmMmNtFree(GapStart, GapEnd - GapStart, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMABI LINUX: mmap: cannot join placeholders %p-%p: 0x%lx\n",
                    (PVOID)GapStart, (PVOID)GapEnd, Status);
        }
    }
    if (GapStart == Arena->Start && GapEnd == Arena->End)
    {
        Status = TmMmNtFree(Arena->Start, 0, MEM_RELEASE);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMABI LINUX: mmap: cannot release arena %p: 0x%lx\n", (PVOID)Arena->Start, Status);
        }
        RemoveEntryList(&Arena->Link);
        ExFreePoolWithTag(Arena, TM_MM_TAG);
    }
}

/* Table operations (the lock is held) *******************************************/

/* Take [Start, End) out of the list of Linux mappings */
static
BOOLEAN
TmMmRemoveVmas(
    _In_ PTM_LINUX_MM Mm,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End)
{
    PTM_RANGE Range;

    while ((Range = TmMmFirstAbove(&Mm->Vmas, Start)) != NULL && Range->Start < End)
    {
        PTM_VMA Vma = (PTM_VMA)Range;

        if (Range->Start < Start && Range->End > End)
        {
            /* cut out of the middle: a second record for the upper part */
            PTM_VMA Upper = ExAllocatePoolWithTag(PagedPool, sizeof(*Upper), TM_MM_TAG);

            if (Upper == NULL)
            {
                return FALSE;
            }
            *Upper = *Vma;
            Upper->Range.Start = End;
            Upper->Offset += End - Range->Start;
            Range->End = Start;
            InsertHeadList(&Range->Link, &Upper->Range.Link);
            break;
        }
        if (Range->Start < Start)
        {
            Range->End = Start;
        }
        else if (Range->End > End)
        {
            Vma->Offset += End - Range->Start;
            Range->Start = End;
            break;
        }
        else
        {
            RemoveEntryList(&Range->Link);
            ExFreePoolWithTag(Range, TM_MM_TAG);
        }
    }
    return TRUE;
}

static
LONG_PTR
TmMmMap(
    _In_ PTM_LINUX_MM Mm,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End,
    _In_ ULONG Protect,
    _In_opt_ PVOID Section,
    _In_ ULONG64 SectionOffset);

static
VOID
TmMmUnmapView(
    _In_ PTM_LINUX_MM Mm,
    _In_ PTM_BLOCK Block)
{
    ULONG_PTR BlockStart = Block->Range.Start, BlockEnd = Block->Range.End, Cursor;
    PVOID Section = Block->Section;
    ULONG64 SectionOffset = Block->SectionOffset;
    NTSTATUS Status;

    Status = MmTmUnmapViewToPlaceholder(PsGetCurrentProcess(), (PVOID)BlockStart);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: munmap: view %p-%p to placeholder: 0x%lx\n",
                (PVOID)BlockStart, (PVOID)BlockEnd, Status);
        return;
    }
    RemoveEntryList(&Block->Range.Link);
    Block->Section = NULL;
    ExFreePoolWithTag(Block, TM_MM_TAG);
    TmMmBlockGone(Mm, BlockStart, BlockEnd);

    for (Cursor = BlockStart; Cursor < BlockEnd; )
    {
        PTM_RANGE Range = TmMmFirstAbove(&Mm->Vmas, Cursor);
        ULONG_PTR From, To;

        if (Range == NULL || Range->Start >= BlockEnd)
        {
            break;
        }
        From = max(Range->Start, Cursor);
        To = min(Range->End, BlockEnd);
        if (TmMmMap(Mm, From, To, TmMmProtToNt(((PTM_VMA)Range)->Prot), Section,
                    SectionOffset + (From - BlockStart)) != 0)
        {
            DPRINT1("TMABI LINUX: munmap: cannot map back %p-%p of a shared mapping\n", (PVOID)From, (PVOID)To);
            TmMmRemoveVmas(Mm, From, To);
        }
        Cursor = To;
    }
    ObDereferenceObject(Section);
}

/*
 * munmap of [Start, End) for the parts that lie in arenas: the Linux
 * mappings go, then the memory: a block with nothing mapped left becomes a
 * placeholder again, otherwise the pages are decommitted (a hole).
 */
static
LONG_PTR
TmMmUnmap(
    _In_ PTM_LINUX_MM Mm,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End)
{
    PTM_RANGE Block;
    ULONG_PTR Cursor = Start;

    if (!TmMmRemoveVmas(Mm, Start, End))
    {
        return -TM_ENOMEM;
    }
    while ((Block = TmMmFirstAbove(&Mm->Blocks, Cursor)) != NULL && Block->Start < End)
    {
        ULONG_PTR From = max(Start, Block->Start), To = min(End, Block->End);
        NTSTATUS Status;

        Cursor = Block->End;
        if (((PTM_BLOCK)Block)->Section != NULL)
        {
            TmMmUnmapView(Mm, (PTM_BLOCK)Block);
        }
        else if (TmMmOverlaps(&Mm->Vmas, Block->Start, Block->End))
        {
            Status = TmMmNtFree(From, To - From, MEM_DECOMMIT);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("TMABI LINUX: munmap: decommit %p-%p: 0x%lx\n", (PVOID)From, (PVOID)To, Status);
            }
        }
        else
        {
            ULONG_PTR BlockStart = Block->Start, BlockEnd = Block->End;

            Status = TmMmNtFree(BlockStart, BlockEnd - BlockStart, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("TMABI LINUX: munmap: block %p-%p to placeholder: 0x%lx\n",
                        (PVOID)BlockStart, (PVOID)BlockEnd, Status);
                continue;
            }
            RemoveEntryList(&Block->Link);
            TmMmFreeBlock((PTM_BLOCK)Block);
            TmMmBlockGone(Mm, BlockStart, BlockEnd);
        }
    }
    return 0;
}

/* Is [Start, End) free of Linux mappings, and of anything else of NT's
 * outside the arenas? */
static
BOOLEAN
TmMmRangeAvailable(
    _In_ PTM_LINUX_MM Mm,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End)
{
    ULONG_PTR Cursor;

    if (TmMmOverlaps(&Mm->Vmas, Start, End))
    {
        return FALSE;
    }
    for (Cursor = TM_64K_DOWN(Start); Cursor < End; )
    {
        PTM_RANGE Arena = TmMmFirstAbove(&Mm->Arenas, Cursor);
        MEMORY_BASIC_INFORMATION Info;
        ULONG_PTR Limit = TM_64K_UP(End);

        if (Arena != NULL && Arena->Start <= Cursor)
        {
            Cursor = Arena->End;
            continue;
        }
        if (Arena != NULL && Arena->Start < Limit)
        {
            Limit = Arena->Start;
        }
        if (!NT_SUCCESS(ZwQueryVirtualMemory(NtCurrentProcess(), (PVOID)Cursor, MemoryBasicInformation,
                                             &Info, sizeof(Info), NULL)) ||
            Info.State != MEM_FREE ||
            (ULONG_PTR)Info.BaseAddress + Info.RegionSize < Limit)
        {
            return FALSE;
        }
        Cursor = Limit;
    }
    return TRUE;
}

/*
 * Make [Start, End), which holds no Linux mapping, committed private
 * zero-filled memory with protection Protect: holes are committed again,
 * gap pieces are split off and replaced, and address space outside every
 * arena gets a new arena first.
 */
static
NTSTATUS
TmMmMapView(
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End,
    _In_ ULONG Protect,
    _In_ PVOID Section,
    _In_ ULONG64 SectionOffset)
{
    PVOID Base = (PVOID)Start;
    SIZE_T ViewSize = End - Start;
    LARGE_INTEGER Offset;
    NTSTATUS Status;

    Offset.QuadPart = (LONGLONG)SectionOffset;
    Status = MmMapViewOfSection(Section, PsGetCurrentProcess(), &Base, 0, 0, &Offset, &ViewSize, ViewShare,
                                MEM_REPLACE_PLACEHOLDER, (Protect == PAGE_NOACCESS) ? PAGE_READWRITE : Protect);
    if (NT_SUCCESS(Status) && (Base != (PVOID)Start || ViewSize != End - Start))
    {
        MmTmUnmapViewToPlaceholder(PsGetCurrentProcess(), Base);
        Status = STATUS_CONFLICTING_ADDRESSES;
    }
    if (NT_SUCCESS(Status) && Protect == PAGE_NOACCESS)
    {
        ULONG Old;

        Status = ZwProtectVirtualMemory(NtCurrentProcess(), &Base, &ViewSize, PAGE_NOACCESS, &Old);
        if (!NT_SUCCESS(Status))
        {
            MmTmUnmapViewToPlaceholder(PsGetCurrentProcess(), (PVOID)Start);
        }
    }
    return Status;
}

static
LONG_PTR
TmMmMap(
    _In_ PTM_LINUX_MM Mm,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End,
    _In_ ULONG Protect,
    _In_opt_ PVOID Section,
    _In_ ULONG64 SectionOffset)
{
    ULONG_PTR Cursor = Start;
    NTSTATUS Status;

    while (Cursor < End)
    {
        PTM_RANGE Block = TmMmContaining(&Mm->Blocks, Cursor);
        PTM_RANGE Arena;
        ULONG_PTR To;

        if (Block != NULL)
        {
            ULONG_PTR Base = Cursor;

            if (Section != NULL || ((PTM_BLOCK)Block)->Section != NULL)
            {
                DPRINT1("TMABI LINUX: mmap: %p is inside a mapping that is still partly in use; "
                        "a shared mapping cannot be laid into it\n", (PVOID)Cursor);
                return -TM_ENOMEM;
            }
            To = min(End, Block->End);
            Status = TmMmNtAllocate(&Base, To - Cursor, MEM_COMMIT, Protect);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("TMABI LINUX: mmap: commit %p-%p: 0x%lx\n", (PVOID)Cursor, (PVOID)To, Status);
                return -TM_ENOMEM;
            }
            Cursor = To;
            continue;
        }

        Arena = TmMmContaining(&Mm->Arenas, Cursor);
        if (Arena == NULL)
        {
            PTM_RANGE Next = TmMmFirstAbove(&Mm->Arenas, Cursor);
            ULONG_PTR ArenaStart = TM_64K_DOWN(Cursor), ArenaEnd = TM_64K_UP(End);

            if (Next != NULL && Next->Start < ArenaEnd)
            {
                ArenaEnd = Next->Start;
            }
            Status = TmMmNtAllocate(&ArenaStart, ArenaEnd - ArenaStart,
                                    MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS);
            if (!NT_SUCCESS(Status))
            {
                DPRINT("TMABI LINUX: mmap: no placeholder at %p: 0x%lx\n", (PVOID)ArenaStart, Status);
                return -TM_ENOMEM;
            }
            if (TmMmNewRange(&Mm->Arenas, ArenaStart, ArenaEnd, sizeof(TM_RANGE)) == NULL)
            {
                TmMmNtFree(ArenaStart, 0, MEM_RELEASE);
                return -TM_ENOMEM;
            }
            continue;
        }

        {
            ULONG_PTR GapStart, GapEnd, Base = Cursor;
            PTM_BLOCK NewBlock;

            TmMmGap(Mm, Arena, Cursor, &GapStart, &GapEnd);
            To = min(End, GapEnd);
            if (Cursor != GapStart || To != GapEnd)
            {
                Status = TmMmNtFree(Cursor, To - Cursor, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
                if (!NT_SUCCESS(Status))
                {
                    DPRINT1("TMABI LINUX: mmap: split placeholder %p-%p: 0x%lx\n",
                            (PVOID)Cursor, (PVOID)To, Status);
                    return -TM_ENOMEM;
                }
            }
            if (Section != NULL)
            {
                Status = TmMmMapView(Cursor, To, Protect, Section, SectionOffset + (Cursor - Start));
            }
            else
            {
                Status = TmMmNtAllocate(&Base, To - Cursor,
                                        MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER, Protect);
            }
            NewBlock = NT_SUCCESS(Status) ?
                       (PTM_BLOCK)TmMmNewRange(&Mm->Blocks, Cursor, To, sizeof(TM_BLOCK)) : NULL;
            if (NewBlock == NULL)
            {
                DPRINT1("TMABI LINUX: mmap: replace placeholder %p-%p: 0x%lx\n",
                        (PVOID)Cursor, (PVOID)To, Status);
                if (NT_SUCCESS(Status))
                {
                    if (Section != NULL)
                    {
                        MmTmUnmapViewToPlaceholder(PsGetCurrentProcess(), (PVOID)Cursor);
                    }
                    else
                    {
                        TmMmNtFree(Cursor, To - Cursor, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
                    }
                }
                TmMmBlockGone(Mm, Cursor, To);
                return -TM_ENOMEM;
            }
            if (Section != NULL)
            {
                ObReferenceObject(Section);
                NewBlock->Section = Section;
                NewBlock->SectionOffset = SectionOffset + (Cursor - Start);
            }
            Cursor = To;
        }
    }
    return 0;
}

/* The lowest gap of an existing arena that holds Size bytes, or 0 */
static
ULONG_PTR
TmMmFindGap(
    _In_ PTM_LINUX_MM Mm,
    _In_ SIZE_T Size)
{
    PLIST_ENTRY Entry;

    for (Entry = Mm->Arenas.Flink; Entry != &Mm->Arenas; Entry = Entry->Flink)
    {
        PTM_RANGE Arena = CONTAINING_RECORD(Entry, TM_RANGE, Link);
        ULONG_PTR Cursor = Arena->Start;

        while (Cursor < Arena->End)
        {
            PTM_RANGE Block = TmMmFirstAbove(&Mm->Blocks, Cursor);
            ULONG_PTR GapEnd = (Block != NULL && Block->Start < Arena->End) ? Block->Start : Arena->End;

            if (Block != NULL && Block->Start <= Cursor)
            {
                Cursor = Block->End;
                continue;
            }
            if (GapEnd - Cursor >= Size)
            {
                return Cursor;
            }
            Cursor = GapEnd;
        }
    }
    return 0;
}

/* Files ***********************************************************************/

/* Read from a regular file at an offset; the file's own position stays */
NTSTATUS
TmLinuxFileReadAt(
    _In_ PTMFS_FILE File,
    _In_ ULONG64 Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead)
{
    TMFS_FILE Positional = *File;

    Positional.Offset = Offset;
    return TmfsReadFile(&Positional, Buffer, Length, BytesRead);
}

/* Fill [Start, Start + Length) from the file at Offset; what lies past the
 * end of the file stays zero */
static
LONG_PTR
TmMmReadFile(
    _In_ PTMFS_FILE File,
    _In_ ULONG_PTR Start,
    _In_ SIZE_T Length,
    _In_ ULONG64 Offset)
{
    ULONG Chunk = 64 * 1024;
    PVOID Buffer = ExAllocatePoolWithTag(PagedPool, Chunk, TM_MM_TAG);
    SIZE_T Done = 0;
    LONG_PTR Result = 0;

    if (Buffer == NULL)
    {
        return -TM_ENOMEM;
    }
    while (Done < Length)
    {
        ULONG Want = (ULONG)min((SIZE_T)Chunk, Length - Done), Got = 0;
        NTSTATUS Status = TmLinuxFileReadAt(File, Offset + Done, Buffer, Want, &Got);

        if (!NT_SUCCESS(Status) || Got == 0)
        {
            break;      /* end of file */
        }
        __try
        {
            RtlCopyMemory((PVOID)(Start + Done), Buffer, Got);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            Result = -TM_EFAULT;
            break;
        }
        Done += Got;
    }
    ExFreePoolWithTag(Buffer, TM_MM_TAG);
    return Result;
}

/* System calls ******************************************************************/

/* memfd seals ********************************************************************/

static KGUARDED_MUTEX TmMemfdSealLock;
static LONG TmMemfdSealLockReady;

static
VOID
TmMemfdSealAcquire(VOID)
{
    if (TmMemfdSealLockReady != 2)
    {
        if (InterlockedCompareExchange(&TmMemfdSealLockReady, 1, 0) == 0)
        {
            KeInitializeGuardedMutex(&TmMemfdSealLock);
            InterlockedExchange(&TmMemfdSealLockReady, 2);
        }
        while (TmMemfdSealLockReady != 2)
        {
            YieldProcessor();
        }
    }
    KeAcquireGuardedMutex(&TmMemfdSealLock);
}

static
BOOLEAN
TmMemfdMayWriteShared(
    _In_ ULONG64 InodeNumber)
{
    PEPROCESS Self = PsGetCurrentProcess(), Target;
    BOOLEAN Found = FALSE;

    for (Target = PsGetNextProcess(NULL); Target != NULL; Target = PsGetNextProcess(Target))
    {
        PTM_LINUX_PROCESS_DATA Data;
        PTM_LINUX_MM Mm = NULL;
        PLIST_ENTRY Entry;

        if (Found || Target->AbiPersonality != Self->AbiPersonality)
        {
            continue;
        }
        TmLinuxSignalLockProcessData();
        Data = Target->AbiProcessData;
        if (Data != NULL && Data->Mm != NULL)
        {
            Mm = Data->Mm;
            InterlockedIncrement(&Mm->References);
        }
        TmLinuxSignalUnlockProcessData();
        if (Mm == NULL)
        {
            continue;
        }
        KeAcquireGuardedMutex(&Mm->Lock);
        for (Entry = Mm->Vmas.Flink; Entry != &Mm->Vmas; Entry = Entry->Flink)
        {
            PTM_VMA Vma = CONTAINING_RECORD(Entry, TM_VMA, Range.Link);

            if (Vma->InodeNumber == InodeNumber && (Vma->Flags & TM_MAP_TYPE) != TM_MAP_PRIVATE &&
                !Vma->NoWrite && !Vma->SealNoWrite)
            {
                Found = TRUE;
                break;
            }
        }
        KeReleaseGuardedMutex(&Mm->Lock);
        TmLinuxMmRelease(Mm);
    }
    return Found;
}

LONG_PTR
TmLinuxMemfdAddSeals(
    _In_ PTMFS_INODE Inode,
    _In_ ULONG Seals)
{
    LONG_PTR Result = 0;

    if (Seals & ~(ULONG)(TMFS_SEAL_SEAL | TMFS_SEAL_SHRINK | TMFS_SEAL_GROW |
                         TMFS_SEAL_WRITE | TMFS_SEAL_FUTURE_WRITE))
    {
        return -TM_EINVAL;
    }
    TmMemfdSealAcquire();
    if (Inode->Seals & TMFS_SEAL_SEAL)
    {
        Result = -TM_EPERM;
    }
    else if ((Seals & TMFS_SEAL_WRITE) && !(Inode->Seals & TMFS_SEAL_WRITE) &&
             TmMemfdMayWriteShared(Inode->InodeNumber))
    {
        Result = -TM_EBUSY;
    }
    if (Result == 0)
    {
        ExAcquireFastMutex(&Inode->Lock);
        Inode->Seals |= Seals;
        ExReleaseFastMutex(&Inode->Lock);
    }
    KeReleaseGuardedMutex(&TmMemfdSealLock);
    return Result;
}

static
LONG_PTR
TmLinuxMmapCore(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length,
    _In_ ULONG Prot,
    _In_ ULONG Flags,
    _In_ LONG Fd,
    _In_ ULONG64 Offset)
{
    PTM_LINUX_MM Mm = TmMmCurrent();
    PTMFS_FILE File = NULL;
    ULONG_PTR Start, End, Limit = (ULONG_PTR)MmHighestUserAddress - TM_GRANULARITY;
    ULONG Type = Flags & TM_MAP_TYPE;
    ULONG Protect = TmMmProtToNt(Prot);
    LONG_PTR Result;
    PTM_VMA Vma;
    PVOID Section = NULL;

    if (Mm == NULL)
    {
        return -TM_ENOMEM;
    }
    if (!(Flags & TM_MAP_ANONYMOUS))
    {
        File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
        if (File == NULL)
        {
            return -TM_EBADF;
        }
    }
    if (Length == 0 || (Offset & (PAGE_SIZE - 1)) || (Prot & ~7UL) ||
        (Type != TM_MAP_SHARED && Type != TM_MAP_PRIVATE && Type != 3 /* MAP_SHARED_VALIDATE */) ||
        (Flags & TM_MAP_HUGETLB))
    {
        return -TM_EINVAL;
    }
    if (Length > Limit)
    {
        return -TM_ENOMEM;
    }
    Length = TM_PAGE_UP(Length);
    if (Flags & TM_MAP_FIXED_NOREPLACE)
    {
        Flags |= TM_MAP_FIXED;
    }
    if ((Flags & TM_MAP_FIXED) &&
        ((Address & (PAGE_SIZE - 1)) || Address < TM_GRANULARITY))
    {
        return -TM_EINVAL;
    }
    if ((Flags & TM_MAP_FIXED) && (Address > Limit || Length > Limit - Address))
    {
        return -TM_ENOMEM;
    }

#ifdef ENABLE_TM_LINUX_DRM
    if (File != NULL && File->SpecialType == TM_SPECIAL_DRM)
    {
        if (Type == TM_MAP_PRIVATE)
        {
            return -TM_EINVAL;
        }
        if ((Prot & TM_PROT_WRITE) && (File->Flags & 3) != 2)
        {
            return -TM_EACCES;
        }
        Result = TmLinuxDrmMmap(File, &Offset, Length, &Section);
        if (Result != 0)
        {
            return Result;
        }
    }
    else if (File != NULL && File->SpecialType == TM_SPECIAL_DMABUF)
    {
        if (Type == TM_MAP_PRIVATE)
        {
            return -TM_EINVAL;
        }
        if ((Prot & TM_PROT_WRITE) && (File->Flags & 3) != 2)
        {
            return -TM_EACCES;
        }
        Result = TmLinuxDmaBufMmap(File, Offset, Length, &Section);
        if (Result != 0)
        {
            return Result;
        }
    }
    else
#endif
    if (File != NULL)
    {
        if (File->Inode == NULL || File->Inode->FileType != TMFS_FILE_REGULAR)
        {
            return -TM_ENODEV;
        }
        if ((File->Flags & 3) == 1 /* O_WRONLY */)
        {
            return -TM_EACCES;
        }
        if (Type != TM_MAP_PRIVATE)
        {
            NTSTATUS Status;

            if ((Prot & TM_PROT_WRITE) && (File->Flags & 3) != 2 /* O_RDWR */)
            {
                return -TM_EACCES;
            }
            if (File->Inode->DevType != 0)
            {
                return -TM_ENODEV;
            }
            if (Offset > 0xFFFFF000ULL || Length > 0xFFFFF000ULL - Offset)
            {
                return -TM_ENOMEM;
            }
            Status = TmfsGetFileSection(File->Inode, Offset + Length, &Section);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("TMABI LINUX: mmap(MAP_SHARED) of a file: no section: 0x%lx\n", Status);
                return -TM_ENOMEM;
            }
        }
    }
    else if (Type != TM_MAP_PRIVATE)
    {
        OBJECT_ATTRIBUTES Attributes;
        LARGE_INTEGER MaximumSize;
        HANDLE Handle;
        NTSTATUS Status;

        InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        MaximumSize.QuadPart = (LONGLONG)Length;
        Status = ZwCreateSection(&Handle, SECTION_ALL_ACCESS, &Attributes, &MaximumSize,
                                 PAGE_EXECUTE_READWRITE, SEC_COMMIT, NULL);
        if (!NT_SUCCESS(Status))
        {
            return -TM_ENOMEM;
        }
        Status = ObReferenceObjectByHandle(Handle, SECTION_ALL_ACCESS, MmSectionObjectType, KernelMode,
                                           &Section, NULL);
        ZwClose(Handle);
        if (!NT_SUCCESS(Status))
        {
            return -TM_ENOMEM;
        }
    }

    KeAcquireGuardedMutex(&Mm->Lock);

    if (Flags & TM_MAP_FIXED)
    {
        Start = Address;
        End = Start + Length;
        if (Flags & TM_MAP_FIXED_NOREPLACE)
        {
            if (!TmMmRangeAvailable(Mm, Start, End))
            {
                KeReleaseGuardedMutex(&Mm->Lock);
                if (Section != NULL)
                {
                    ObDereferenceObject(Section);
                }
                return -TM_EEXIST;
            }
        }
        else
        {
            Result = TmMmUnmap(Mm, Start, End);
            if (Result != 0)
            {
                KeReleaseGuardedMutex(&Mm->Lock);
                if (Section != NULL)
                {
                    ObDereferenceObject(Section);
                }
                return Result;
            }
        }
    }
    else
    {
        /* A hint is used when the range is free; else the lowest gap that
         * fits; else a new arena where NT has room */
        Start = Address & ~(ULONG_PTR)(PAGE_SIZE - 1);
        if (Start < TM_GRANULARITY || Start > Limit || Length > Limit - Start ||
            !TmMmRangeAvailable(Mm, Start, Start + Length))
        {
            Start = TmMmFindGap(Mm, Length);
        }
        if (Start == 0)
        {
            SIZE_T ArenaSize = TM_64K_UP(Length);
            NTSTATUS Status = TmMmNtAllocate(&Start, ArenaSize, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
                                             PAGE_NOACCESS);

            if (!NT_SUCCESS(Status))
            {
                KeReleaseGuardedMutex(&Mm->Lock);
                if (Section != NULL)
                {
                    ObDereferenceObject(Section);
                }
                return -TM_ENOMEM;
            }
            if (TmMmNewRange(&Mm->Arenas, Start, Start + ArenaSize, sizeof(TM_RANGE)) == NULL)
            {
                TmMmNtFree(Start, 0, MEM_RELEASE);
                KeReleaseGuardedMutex(&Mm->Lock);
                if (Section != NULL)
                {
                    ObDereferenceObject(Section);
                }
                return -TM_ENOMEM;
            }
        }
        End = Start + Length;
    }

    /* A file's bytes are copied in while the pages are writable */
    Result = TmMmMap(Mm, Start, End, (File != NULL && Section == NULL) ? PAGE_READWRITE : Protect, Section,
                     (File != NULL) ? Offset : 0);
    if (Result == 0 && File != NULL && Section == NULL)
    {
        Result = TmMmReadFile(File, Start, Length, Offset);
        if (Result == 0 && Protect != PAGE_READWRITE)
        {
            ULONG_PTR Cursor = Start;

            while (Cursor < End)
            {
                PTM_RANGE Block = TmMmContaining(&Mm->Blocks, Cursor);
                PVOID Base = (PVOID)Cursor;
                SIZE_T Size = (Block != NULL ? min(End, Block->End) : End) - Cursor;
                ULONG Old;

                ZwProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, Protect, &Old);
                Cursor += Size;
            }
        }
    }
    if (Result == 0)
    {
        Vma = (PTM_VMA)TmMmNewRange(&Mm->Vmas, Start, End, sizeof(TM_VMA));
        if (Vma == NULL)
        {
            Result = -TM_ENOMEM;
        }
        else
        {
            Vma->Prot = Prot;
            Vma->Flags = Flags;
            Vma->Offset = Offset;
            if (File != NULL && File->Dentry != NULL)
            {
                TmLinuxDentryPathFor(File->Dentry, Vma->Name, sizeof(Vma->Name));
            }
            if (File != NULL && File->Inode != NULL)
            {
                Vma->InodeNumber = File->Inode->InodeNumber;
            }
            if (Section != NULL && File == NULL)
            {
                TmMmCopyString(Vma->Name, sizeof(Vma->Name), "/dev/zero (deleted)");
            }
            if (Section != NULL && File != NULL && (File->Flags & 3) != 2)
            {
                Vma->NoWrite = TRUE;
            }
        }
    }
    if (Result != 0)
    {
        TmMmUnmap(Mm, Start, End);      /* gives back what was made */
    }
    KeReleaseGuardedMutex(&Mm->Lock);
    if (Section != NULL)
    {
        ObDereferenceObject(Section);
    }
    return (Result == 0) ? (LONG_PTR)Start : Result;
}

/* Does the list of Linux mappings cover every page of [Start, End)? */
static
BOOLEAN
TmMmCovered(
    _In_ PTM_LINUX_MM Mm,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End)
{
    while (Start < End)
    {
        PTM_RANGE Range = TmMmContaining(&Mm->Vmas, Start);

        if (Range == NULL)
        {
            return FALSE;
        }
        Start = Range->End;
    }
    return TRUE;
}

LONG_PTR
TmLinuxSysMmap(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length,
    _In_ ULONG Prot,
    _In_ ULONG Flags,
    _In_ LONG Fd,
    _In_ ULONG64 Offset)
{
    PTMFS_FILE File = (!(Flags & TM_MAP_ANONYMOUS) && Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    PTM_LINUX_MM Mm;
    LONG_PTR Result;
    ULONG_PTR Cursor;

    if (File == NULL || File->Inode == NULL || !File->Inode->Memfd ||
        (Flags & TM_MAP_TYPE) == TM_MAP_PRIVATE)
    {
        return TmLinuxMmapCore(Address, Length, Prot, Flags, Fd, Offset);
    }

    TmMemfdSealAcquire();
    if (File->Inode->Seals & (TMFS_SEAL_WRITE | TMFS_SEAL_FUTURE_WRITE))
    {
        if (Prot & TM_PROT_WRITE)
        {
            KeReleaseGuardedMutex(&TmMemfdSealLock);
            return -TM_EPERM;
        }
        Result = TmLinuxMmapCore(Address, Length, Prot, Flags, Fd, Offset);
        Mm = TmMmCurrent();
        if (Result >= 0 && Mm != NULL)
        {
            KeAcquireGuardedMutex(&Mm->Lock);
            for (Cursor = (ULONG_PTR)Result; Cursor < (ULONG_PTR)Result + Length; )
            {
                PTM_VMA Vma = (PTM_VMA)TmMmContaining(&Mm->Vmas, Cursor);

                if (Vma == NULL)
                {
                    break;
                }
                Vma->SealNoWrite = TRUE;
                Cursor = Vma->Range.End;
            }
            KeReleaseGuardedMutex(&Mm->Lock);
        }
    }
    else
    {
        Result = TmLinuxMmapCore(Address, Length, Prot, Flags, Fd, Offset);
    }
    KeReleaseGuardedMutex(&TmMemfdSealLock);
    return Result;
}

LONG_PTR
TmLinuxSysMunmap(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length)
{
    PTM_LINUX_MM Mm = TmMmCurrent();
    ULONG_PTR End, Cursor;
    LONG_PTR Result = 0;

    if ((Address & (PAGE_SIZE - 1)) || Length == 0 ||
        Address > (ULONG_PTR)MmHighestUserAddress || Length > (ULONG_PTR)MmHighestUserAddress - Address)
    {
        return -TM_EINVAL;
    }
    End = Address + TM_PAGE_UP(Length);
    if (Mm == NULL)
    {
        return TmLinuxLegacyMunmap(Address, End - Address);
    }

    KeAcquireGuardedMutex(&Mm->Lock);
    Result = TmMmUnmap(Mm, Address, End);
    /* What is outside the arenas is the loader's (image, first stack) */
    for (Cursor = Address; Result == 0 && Cursor < End; )
    {
        PTM_RANGE Arena = TmMmFirstAbove(&Mm->Arenas, Cursor);
        ULONG_PTR To = End;

        if (Arena != NULL && Arena->Start <= Cursor)
        {
            Cursor = Arena->End;
            continue;
        }
        if (Arena != NULL && Arena->Start < End)
        {
            To = Arena->Start;
        }
        Result = TmLinuxLegacyMunmap(Cursor, To - Cursor);
        Cursor = To;
    }
    KeReleaseGuardedMutex(&Mm->Lock);
    return Result;
}

static
ULONG_PTR
TmMmPickAddress(
    _In_ PTM_LINUX_MM Mm,
    _In_ SIZE_T Length)
{
    ULONG_PTR Start = TmMmFindGap(Mm, Length);
    SIZE_T ArenaSize;

    if (Start != 0)
    {
        return Start;
    }
    ArenaSize = TM_64K_UP(Length);
    if (!NT_SUCCESS(TmMmNtAllocate(&Start, ArenaSize, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS)))
    {
        return 0;
    }
    if (TmMmNewRange(&Mm->Arenas, Start, Start + ArenaSize, sizeof(TM_RANGE)) == NULL)
    {
        TmMmNtFree(Start, 0, MEM_RELEASE);
        return 0;
    }
    return Start;
}

static
BOOLEAN
TmMmCloneVma(
    _In_ PTM_LINUX_MM Mm,
    _In_ const TM_VMA *Template,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End,
    _In_ ULONG64 Offset)
{
    PTM_VMA Vma = (PTM_VMA)TmMmNewRange(&Mm->Vmas, Start, End, sizeof(TM_VMA));

    if (Vma == NULL)
    {
        return FALSE;
    }
    Vma->Prot = Template->Prot;
    Vma->Flags = Template->Flags;
    Vma->Offset = Offset;
    Vma->InodeNumber = Template->InodeNumber;
    Vma->NoWrite = Template->NoWrite;
    Vma->SealNoWrite = Template->SealNoWrite;
    RtlCopyMemory(Vma->Name, Template->Name, sizeof(Vma->Name));
    return TRUE;
}

static
LONG_PTR
TmMmFillTail(
    _In_ PTM_LINUX_MM Mm,
    _In_ PTMFS_INODE Inode,
    _In_ ULONG_PTR Start,
    _In_ SIZE_T Length,
    _In_ ULONG64 Offset,
    _In_ ULONG Protect)
{
    TMFS_FILE Reader;
    LONG_PTR Result;
    ULONG_PTR Cursor = Start, End = Start + Length;

    RtlZeroMemory(&Reader, sizeof(Reader));
    Reader.Inode = Inode;
    Result = TmMmReadFile(&Reader, Start, Length, Offset);
    while (Result == 0 && Protect != PAGE_READWRITE && Cursor < End)
    {
        PTM_RANGE Block = TmMmContaining(&Mm->Blocks, Cursor);
        PVOID Base = (PVOID)Cursor;
        SIZE_T Size = (Block != NULL ? min(End, Block->End) : End) - Cursor;
        ULONG Old;

        ZwProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, Protect, &Old);
        Cursor += Size;
    }
    return Result;
}

static
VOID
TmMmRefused(
    _In_ PCSTR Why)
{
    static LONG Logged;

    if (InterlockedExchange(&Logged, 1) == 0)
    {
        DPRINT1("TMABI LINUX: mremap %s: -EINVAL (logged once)\n", Why);
    }
}

LONG_PTR
TmLinuxSysMremap(
    _In_ ULONG_PTR OldAddress,
    _In_ SIZE_T OldSize,
    _In_ SIZE_T NewSize,
    _In_ ULONG Flags,
    _In_ ULONG_PTR NewAddress)
{
    PTM_LINUX_MM Mm = TmMmCurrent();
    ULONG_PTR Limit = (ULONG_PTR)MmHighestUserAddress - TM_GRANULARITY, OldEnd, Dest;
    TM_VMA Template;
    PTM_VMA Vma;
    PTM_BLOCK Block;
    PVOID Section = NULL;
    PTMFS_INODE TailInode = NULL;
    ULONG64 SectionOffset = 0, VmaOffset;
    BOOLEAN Private, FileBacked, MayMove = (Flags & 1) != 0, Fixed = (Flags & 2) != 0, DontUnmap = (Flags & 4) != 0;
    LONG_PTR Result = 0;

    if ((Flags & ~7UL) || (Fixed && !MayMove) || (DontUnmap && !MayMove) || (OldAddress & (PAGE_SIZE - 1)))
    {
        return -TM_EINVAL;
    }
    if (NewSize == 0 || NewSize > Limit || OldSize > Limit)
    {
        return -TM_EINVAL;
    }
    OldSize = TM_PAGE_UP(OldSize);
    NewSize = TM_PAGE_UP(NewSize);
    if (DontUnmap && OldSize != NewSize)
    {
        return -TM_EINVAL;
    }
    if (Fixed && ((NewAddress & (PAGE_SIZE - 1)) || NewAddress < TM_GRANULARITY || NewAddress > Limit - NewSize ||
                  (NewAddress < OldAddress + OldSize && OldAddress < NewAddress + NewSize)))
    {
        return -TM_EINVAL;
    }
    if (Mm == NULL || OldAddress > Limit - OldSize)
    {
        return -TM_EFAULT;
    }

    KeAcquireGuardedMutex(&Mm->Lock);
    Vma = (PTM_VMA)TmMmContaining(&Mm->Vmas, OldAddress);
    if (Vma != NULL)
    {
        PTM_VMA Last = Vma;

        while (Last->Range.End < OldAddress + OldSize)
        {
            PTM_VMA Next = (PTM_VMA)TmMmContaining(&Mm->Vmas, Last->Range.End);

            if (Next == NULL || Next->Prot != Vma->Prot || Next->Flags != Vma->Flags ||
                Next->InodeNumber != Vma->InodeNumber || Next->NoWrite != Vma->NoWrite ||
                Next->SealNoWrite != Vma->SealNoWrite ||
                strcmp(Next->Name, Vma->Name) != 0 ||
                ((Vma->InodeNumber != 0 || (Vma->Flags & TM_MAP_TYPE) != TM_MAP_PRIVATE) &&
                 Next->Offset != Last->Offset + (Last->Range.End - Last->Range.Start)))
            {
                break;
            }
            Last = Next;
        }
        if (Last->Range.End < OldAddress + OldSize)
        {
            Vma = NULL;
        }
    }
    if (Vma == NULL)
    {
        KeReleaseGuardedMutex(&Mm->Lock);
        if (TmMmContaining(&Mm->Arenas, OldAddress) == NULL && Vma == NULL)
        {
            TmMmRefused("of memory the loader made, or of nothing");
        }
        return -TM_EFAULT;
    }
    Template = *Vma;
    VmaOffset = Vma->Offset + (OldAddress - Vma->Range.Start);
    Private = (BOOLEAN)((Vma->Flags & TM_MAP_TYPE) == TM_MAP_PRIVATE);
    FileBacked = (BOOLEAN)(Vma->InodeNumber != 0);
    Block = (PTM_BLOCK)TmMmContaining(&Mm->Blocks, OldAddress);
    if (Block != NULL && Block->Section != NULL)
    {
        Section = Block->Section;
        SectionOffset = Block->SectionOffset + (OldAddress - Block->Range.Start);
        ObReferenceObject(Section);
    }

    if (OldSize == 0)
    {
        if (Section == NULL || !MayMove)
        {
            Result = -TM_EINVAL;
            goto Done;
        }
    }
    else if (NewSize < OldSize)
    {
        Result = TmMmUnmap(Mm, OldAddress + NewSize, OldAddress + OldSize);
        if (Result != 0)
        {
            goto Done;
        }
        OldSize = NewSize;
        if (!Fixed && !DontUnmap)
        {
            Result = (LONG_PTR)OldAddress;
            goto Done;
        }
    }
    if (Private && FileBacked && NewSize > OldSize)
    {
        TailInode = TmfsFindInode(Template.InodeNumber);
        if (TailInode == NULL)
        {
            TmMmRefused("growing a private mapping of a file that no longer exists");
            Result = -TM_EINVAL;
            goto Done;
        }
    }
    if (Section != NULL && NewSize > OldSize &&
        !NT_SUCCESS(MmTmExtendSection(Section, SectionOffset + NewSize)))
    {
        Result = -TM_ENOMEM;
        goto Done;
    }

    OldEnd = OldAddress + OldSize;
    if (!Fixed && !DontUnmap && OldSize != 0 && NewSize > OldSize &&
        OldAddress + NewSize <= Limit && TmMmRangeAvailable(Mm, OldEnd, OldAddress + NewSize))
    {
        Result = TmMmMap(Mm, OldEnd, OldAddress + NewSize,
                         (TailInode != NULL) ? PAGE_READWRITE : TmMmProtToNt(Template.Prot), Section,
                         SectionOffset + OldSize);
        if (Result == 0 && TailInode != NULL)
        {
            Result = TmMmFillTail(Mm, TailInode, OldEnd, NewSize - OldSize, VmaOffset + OldSize,
                                  TmMmProtToNt(Template.Prot));
        }
        if (Result == 0 && !TmMmCloneVma(Mm, &Template, OldEnd, OldAddress + NewSize, VmaOffset + OldSize))
        {
            TmMmUnmap(Mm, OldEnd, OldAddress + NewSize);
            Result = -TM_ENOMEM;
        }
        if (Result == 0)
        {
            Result = (LONG_PTR)OldAddress;
        }
        goto Done;
    }
    if (!MayMove)
    {
        Result = -TM_ENOMEM;
        goto Done;
    }

    if (Fixed)
    {
        Result = TmMmUnmap(Mm, NewAddress, NewAddress + NewSize);
        if (Result != 0)
        {
            goto Done;
        }
        Dest = NewAddress;
    }
    else
    {
        Dest = TmMmPickAddress(Mm, NewSize);
        if (Dest == 0)
        {
            Result = -TM_ENOMEM;
            goto Done;
        }
    }

    if (Section != NULL)
    {
        Result = TmMmMap(Mm, Dest, Dest + NewSize, TmMmProtToNt(Template.Prot), Section, SectionOffset);
    }
    else
    {
        Result = TmMmMap(Mm, Dest, Dest + NewSize, PAGE_READWRITE, NULL, 0);
        if (Result == 0)
        {
            PVOID Base = (PVOID)OldAddress;
            SIZE_T Size = OldSize;
            ULONG Old;

            if (!(Template.Prot & TM_PROT_READ))
            {
                ZwProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, PAGE_READONLY, &Old);
            }
            __try
            {
                RtlCopyMemory((PVOID)Dest, (PVOID)OldAddress, OldSize);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Result = -TM_EFAULT;
            }
            if (!(Template.Prot & TM_PROT_READ))
            {
                Base = (PVOID)OldAddress;
                Size = OldSize;
                ZwProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, TmMmProtToNt(Template.Prot), &Old);
            }
            if (Result == 0 && TailInode != NULL)
            {
                Result = TmMmFillTail(Mm, TailInode, Dest + OldSize, NewSize - OldSize, VmaOffset + OldSize,
                                      PAGE_READWRITE);
            }
            if (Result == 0 && TmMmProtToNt(Template.Prot) != PAGE_READWRITE)
            {
                Base = (PVOID)Dest;
                Size = NewSize;
                ZwProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, TmMmProtToNt(Template.Prot), &Old);
            }
        }
    }
    if (Result == 0 && !TmMmCloneVma(Mm, &Template, Dest, Dest + NewSize, VmaOffset))
    {
        Result = -TM_ENOMEM;
    }
    if (Result != 0)
    {
        TmMmUnmap(Mm, Dest, Dest + NewSize);
        goto Done;
    }

    if (OldSize != 0)
    {
        if (DontUnmap)
        {
            if (Section == NULL)
            {
                ULONG_PTR Base = OldAddress;

                TmMmNtFree(OldAddress, OldSize, MEM_DECOMMIT);
                TmMmNtAllocate(&Base, OldSize, MEM_COMMIT, TmMmProtToNt(Template.Prot));
            }
        }
        else
        {
            TmMmUnmap(Mm, OldAddress, OldAddress + OldSize);
        }
    }
    Result = (LONG_PTR)Dest;

Done:
    KeReleaseGuardedMutex(&Mm->Lock);
    if (Section != NULL)
    {
        ObDereferenceObject(Section);
    }
    if (TailInode != NULL)
    {
        TmfsDereferenceInode(TailInode);
    }
    return Result;
}

LONG_PTR
TmLinuxSysMprotect(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length,
    _In_ ULONG Prot)
{
    PTM_LINUX_MM Mm = TmMmCurrent();
    ULONG_PTR End, Cursor;
    PTM_RANGE Range;
    LONG_PTR Result = 0;

    if ((Address & (PAGE_SIZE - 1)) || (Prot & ~7UL))
    {
        return -TM_EINVAL;
    }
    if (Length == 0)
    {
        return 0;
    }
    if (Address > (ULONG_PTR)MmHighestUserAddress || Length > (ULONG_PTR)MmHighestUserAddress - Address)
    {
        return -TM_ENOMEM;
    }
    End = Address + TM_PAGE_UP(Length);
    if (Mm == NULL)
    {
        return TmLinuxLegacyMprotect(Address, End - Address, Prot);
    }

    KeAcquireGuardedMutex(&Mm->Lock);
    if (TmMmContaining(&Mm->Arenas, Address) == NULL)
    {
        /* the loader's memory: by NT state */
        KeReleaseGuardedMutex(&Mm->Lock);
        return TmLinuxLegacyMprotect(Address, End - Address, Prot);
    }
    if (!TmMmCovered(Mm, Address, End))
    {
        KeReleaseGuardedMutex(&Mm->Lock);
        return -TM_ENOMEM;
    }
    if (Prot & TM_PROT_WRITE)
    {
        for (Cursor = Address; Cursor < End; Cursor = Range->End)
        {
            PTM_VMA Vma = (PTM_VMA)(Range = TmMmContaining(&Mm->Vmas, Cursor));

            if (Vma->NoWrite || Vma->SealNoWrite)
            {
                KeReleaseGuardedMutex(&Mm->Lock);
                return -TM_EACCES;
            }
        }
    }

    for (Cursor = Address; Cursor < End; )
    {
        PTM_RANGE Block = TmMmContaining(&Mm->Blocks, Cursor);
        PVOID Base = (PVOID)Cursor;
        SIZE_T Size;
        ULONG Old;
        NTSTATUS Status;

        if (Block == NULL)
        {
            Result = -TM_ENOMEM;
            break;
        }
        Size = min(End, Block->End) - Cursor;
        Status = ZwProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, TmMmProtToNt(Prot), &Old);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMABI LINUX: mprotect %p+0x%Ix: 0x%lx\n", (PVOID)Cursor, Size, Status);
            Result = -TM_EACCES;
            break;
        }
        Cursor = min(End, Block->End);
    }

    /* Record it: cut the mappings at both ends, then set the protection */
    for (Cursor = Address; Result == 0 && Cursor < End; Cursor = Range->End)
    {
        PTM_VMA Vma, Piece;

        Range = TmMmContaining(&Mm->Vmas, Cursor);
        Vma = (PTM_VMA)Range;
        if (Vma->Prot == Prot)
        {
            continue;
        }
        if (Range->Start < Cursor)
        {
            Piece = ExAllocatePoolWithTag(PagedPool, sizeof(*Piece), TM_MM_TAG);
            if (Piece == NULL)
            {
                Result = -TM_ENOMEM;
                break;
            }
            *Piece = *Vma;
            Piece->Range.Start = Cursor;
            Piece->Offset += Cursor - Range->Start;
            Range->End = Cursor;
            InsertHeadList(&Range->Link, &Piece->Range.Link);
            Range = &Piece->Range;
            Vma = Piece;
        }
        if (Range->End > End)
        {
            Piece = ExAllocatePoolWithTag(PagedPool, sizeof(*Piece), TM_MM_TAG);
            if (Piece == NULL)
            {
                Result = -TM_ENOMEM;
                break;
            }
            *Piece = *Vma;
            Piece->Range.Start = End;
            Piece->Offset += End - Range->Start;
            Range->End = End;
            InsertHeadList(&Range->Link, &Piece->Range.Link);
        }
        Vma->Prot = Prot;
    }
    KeReleaseGuardedMutex(&Mm->Lock);
    return Result;
}

static
VOID
TmMmMadviseRefused(
    _In_ ULONG Advice,
    _In_ PCSTR Why)
{
    static LONG Logged;

    if (InterlockedExchange(&Logged, 1) == 0)
    {
        DPRINT1("TMABI LINUX: madvise(%lu) %s: -EINVAL (logged once)\n", Advice, Why);
    }
}

LONG_PTR
TmLinuxSysMadvise(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length,
    _In_ ULONG Advice)
{
    PTM_LINUX_MM Mm = TmMmCurrent();
    ULONG_PTR End, Cursor;
    LONG_PTR Result = 0;
    BOOLEAN Drop = FALSE, FreeOnly = FALSE;

    if (Address & (PAGE_SIZE - 1))
    {
        return -TM_EINVAL;
    }
    if (Length == 0)
    {
        return 0;
    }
    if (Address > (ULONG_PTR)MmHighestUserAddress || Length > (ULONG_PTR)MmHighestUserAddress - Address)
    {
        return -TM_EINVAL;
    }
    End = Address + TM_PAGE_UP(Length);

    switch (Advice)
    {
        case 0: case 1: case 2: case 3: case 11: case 12: case 13: case 14: case 15:
        case 16: case 17: case 19: case 20: case 21: case 22: case 23: case 25:
            break;
        case 4: case 24:
            Drop = TRUE;
            break;
        case 8:
            FreeOnly = TRUE;
            break;
        case 9:
            TmMmMadviseRefused(Advice, "MADV_REMOVE is not supported");
            return -TM_EINVAL;
        case 10: case 18:
            TmMmMadviseRefused(Advice, "fork behaviour per range is not supported");
            return -TM_EINVAL;
        default:
            return -TM_EINVAL;
    }
    if (Mm == NULL)
    {
        return -TM_ENOMEM;
    }

    KeAcquireGuardedMutex(&Mm->Lock);
    for (Cursor = Address; Result == 0 && Cursor < End; )
    {
        PTM_RANGE Arena = TmMmContaining(&Mm->Arenas, Cursor);
        MEMORY_BASIC_INFORMATION Info;

        if (Arena == NULL)
        {
            if (!NT_SUCCESS(ZwQueryVirtualMemory(NtCurrentProcess(), (PVOID)Cursor, MemoryBasicInformation,
                                                 &Info, sizeof(Info), NULL)) ||
                Info.State == MEM_FREE || Info.RegionSize == 0)
            {
                Result = -TM_ENOMEM;
                break;
            }
            if (Drop || FreeOnly)
            {
                TmMmMadviseRefused(Advice, "on memory the loader made (program image, first stack)");
                Result = -TM_EINVAL;
                break;
            }
            Cursor = (ULONG_PTR)Info.BaseAddress + Info.RegionSize;
            continue;
        }
        {
            PTM_VMA Vma = (PTM_VMA)TmMmContaining(&Mm->Vmas, Cursor);
            ULONG_PTR To;
            BOOLEAN Shared, FileBacked;

            if (Vma == NULL)
            {
                Result = -TM_ENOMEM;
                break;
            }
            To = min(End, Vma->Range.End);
            Shared = (BOOLEAN)((Vma->Flags & TM_MAP_TYPE) != TM_MAP_PRIVATE);
            FileBacked = (BOOLEAN)(Vma->InodeNumber != 0);
            if (FreeOnly && (Shared || FileBacked))
            {
                Result = -TM_EINVAL;
                break;
            }
            if (Drop && !Shared)
            {
                ULONG_PTR Base = Cursor;

                if (FileBacked)
                {
                    TmMmMadviseRefused(Advice, "on a private file mapping");
                    Result = -TM_EINVAL;
                    break;
                }
                if (!NT_SUCCESS(TmMmNtFree(Cursor, To - Cursor, MEM_DECOMMIT)) ||
                    !NT_SUCCESS(TmMmNtAllocate(&Base, To - Cursor, MEM_COMMIT, TmMmProtToNt(Vma->Prot))))
                {
                    Result = -TM_ENOMEM;
                    break;
                }
            }
            Cursor = To;
        }
    }
    KeReleaseGuardedMutex(&Mm->Lock);
    return Result;
}

LONG_PTR
TmLinuxSysMsync(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length,
    _In_ ULONG Flags)
{
    PTM_LINUX_MM Mm = TmMmCurrent();
    ULONG_PTR End, Cursor;
    LONG_PTR Result = 0;

    if ((Address & (PAGE_SIZE - 1)) || (Flags & ~7UL) || ((Flags & 1) && (Flags & 4)))
    {
        return -TM_EINVAL;
    }
    if (Address > (ULONG_PTR)MmHighestUserAddress || Length > (ULONG_PTR)MmHighestUserAddress - Address)
    {
        return -TM_ENOMEM;
    }
    End = Address + TM_PAGE_UP(Length);
    if (Mm != NULL)
    {
        KeAcquireGuardedMutex(&Mm->Lock);
    }
    for (Cursor = Address; Cursor < End; )
    {
        PTM_RANGE Arena = (Mm != NULL) ? TmMmContaining(&Mm->Arenas, Cursor) : NULL;
        MEMORY_BASIC_INFORMATION Info;

        if (Arena != NULL)
        {
            PTM_RANGE Range = TmMmContaining(&Mm->Vmas, Cursor);

            if (Range == NULL)
            {
                Result = -TM_ENOMEM;
                break;
            }
            Cursor = Range->End;
            continue;
        }
        if (!NT_SUCCESS(ZwQueryVirtualMemory(NtCurrentProcess(), (PVOID)Cursor, MemoryBasicInformation,
                                             &Info, sizeof(Info), NULL)) ||
            Info.State == MEM_FREE || Info.RegionSize == 0)
        {
            Result = -TM_ENOMEM;
            break;
        }
        Cursor = (ULONG_PTR)Info.BaseAddress + Info.RegionSize;
    }
    if (Mm != NULL)
    {
        KeReleaseGuardedMutex(&Mm->Lock);
    }
    return Result;
}

/* pread64 / pwrite64: at an offset, the file position stays */
LONG_PTR
TmLinuxSysPread(
    _In_ LONG Fd,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ LONG64 Offset,
    _In_ BOOLEAN Write)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;
    ULONG Chunk = 64 * 1024, Did = 0;
    SIZE_T Done = 0;
    LONG_PTR Result = 0;
    PVOID Buffer;

    if (File == NULL)
    {
        return -TM_EBADF;
    }
    if (Offset < 0)
    {
        return -TM_EINVAL;
    }
    if (File->Inode == NULL || File->Inode->FileType != TMFS_FILE_REGULAR ||
        File->IsPipeReadEnd || File->IsPipeWriteEnd || File->SpecialType != 0)
    {
        return -TM_ESPIPE;
    }
    if ((File->Flags & 3) == (Write ? 0 : 1))
    {
        return -TM_EBADF;
    }
    if (Length > 0x7FFFF000)
    {
        Length = 0x7FFFF000;
    }
    Buffer = ExAllocatePoolWithTag(PagedPool, Chunk, TM_MM_TAG);
    if (Buffer == NULL)
    {
        return -TM_ENOMEM;
    }
    while (Done < Length)
    {
        ULONG Want = (ULONG)min((SIZE_T)Chunk, Length - Done);
        NTSTATUS Status;

        __try
        {
            if (Write)
            {
                TMFS_FILE Positional = *File;

                ProbeForRead((PUCHAR)UserBuffer + Done, Want, 1);
                RtlCopyMemory(Buffer, (PUCHAR)UserBuffer + Done, Want);
                Positional.Offset = (ULONG64)Offset + Done;
                Status = TmfsWriteFile(&Positional, Buffer, Want, &Did);
            }
            else
            {
                Status = TmLinuxFileReadAt(File, (ULONG64)Offset + Done, Buffer, Want, &Did);
                if (NT_SUCCESS(Status) && Did != 0)
                {
                    ProbeForWrite((PUCHAR)UserBuffer + Done, Did, 1);
                    RtlCopyMemory((PUCHAR)UserBuffer + Done, Buffer, Did);
                }
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            Result = -TM_EFAULT;
            break;
        }
        if (!NT_SUCCESS(Status))
        {
            if (Status != STATUS_END_OF_FILE)
            {
                Result = TmLinuxErrno(Status);
            }
            break;
        }
        if (Did == 0)
        {
            break;
        }
        Done += Did;
        if (Did < Want)
        {
            break;
        }
    }
    ExFreePoolWithTag(Buffer, TM_MM_TAG);
    return (Done != 0 || Result == 0) ? (LONG_PTR)Done : Result;
}

/* /proc/<pid>/maps *************************************************************/

typedef struct _TM_MAPS_LINE
{
    ULONG_PTR Start, End;
    ULONG64 Offset;
    ULONG64 InodeNumber;
    CHAR Perms[5];
    CHAR Name[80];
} TM_MAPS_LINE, *PTM_MAPS_LINE;

#define TM_MAPS_MAX_LINES   256

static
VOID
TmMmAddLine(
    _Inout_updates_(TM_MAPS_MAX_LINES) PTM_MAPS_LINE Lines,
    _Inout_ PULONG Count,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End,
    _In_ ULONG Prot,
    _In_ BOOLEAN Shared,
    _In_ ULONG64 Offset,
    _In_ ULONG64 InodeNumber,
    _In_ PCSTR Name)
{
    ULONG i = *Count;
    PTM_MAPS_LINE Line;

    if (i >= TM_MAPS_MAX_LINES)
    {
        return;
    }
    /* sorted by address; the same protection and name next to each other is one line */
    while (i > 0 && Lines[i - 1].Start > Start)
    {
        Lines[i] = Lines[i - 1];
        i--;
    }
    Line = &Lines[i];
    Line->Start = Start;
    Line->End = End;
    Line->Offset = Offset;
    Line->InodeNumber = InodeNumber;
    Line->Perms[0] = (Prot & TM_PROT_READ) ? 'r' : '-';
    Line->Perms[1] = (Prot & TM_PROT_WRITE) ? 'w' : '-';
    Line->Perms[2] = (Prot & TM_PROT_EXEC) ? 'x' : '-';
    Line->Perms[3] = Shared ? 's' : 'p';
    Line->Perms[4] = '\0';
    TmMmCopyString(Line->Name, sizeof(Line->Name), Name);
    (*Count)++;
}

/* The loader's memory in [Start, End) of the current (attached) process,
 * as NT has it: one line per run of pages with the same protection */
static
VOID
TmMmAddNtRange(
    _Inout_updates_(TM_MAPS_MAX_LINES) PTM_MAPS_LINE Lines,
    _Inout_ PULONG Count,
    _In_ ULONG_PTR Start,
    _In_ ULONG_PTR End,
    _In_ PCSTR Name)
{
    ULONG_PTR Cursor = Start;

    while (Cursor < End)
    {
        MEMORY_BASIC_INFORMATION Info;
        ULONG_PTR RegionEnd;
        ULONG Prot;

        if (!NT_SUCCESS(ZwQueryVirtualMemory(NtCurrentProcess(), (PVOID)Cursor, MemoryBasicInformation,
                                             &Info, sizeof(Info), NULL)) ||
            Info.RegionSize == 0)
        {
            break;
        }
        RegionEnd = min(End, (ULONG_PTR)Info.BaseAddress + Info.RegionSize);
        if (Info.State == MEM_COMMIT)
        {
            switch (Info.Protect & 0xFF)
            {
                case PAGE_READONLY:             Prot = 1; break;
                case PAGE_READWRITE:
                case PAGE_WRITECOPY:            Prot = 3; break;
                case PAGE_EXECUTE:
                case PAGE_EXECUTE_READ:         Prot = 5; break;
                case PAGE_EXECUTE_READWRITE:
                case PAGE_EXECUTE_WRITECOPY:    Prot = 7; break;
                default:                        Prot = 0; break;
            }
            TmMmAddLine(Lines, Count, Cursor, RegionEnd, Prot, FALSE, Cursor - Start, 0, Name);
        }
        Cursor = RegionEnd;
    }
}

/*
 * The text of /proc/<pid>/maps for Process into Text (at most Size bytes;
 * whole lines only). Returns the length. Format (proc(5)):
 *   start-end perms offset dev inode   path
 */
ULONG
TmLinuxMmFormatMaps(
    _In_ PEPROCESS Process,
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    PTM_LINUX_PROCESS_DATA Data;
    PTM_LINUX_MM Mm = NULL;
    PTM_MAPS_LINE Lines;
    ULONG Count = 0, Length = 0, i;
    ULONG_PTR ImageStart = 0, ImageEnd = 0, StackStart = 0, StackEnd = 0, InterpStart = 0, InterpEnd = 0;
    ULONG_PTR VdsoStart = 0, VdsoEnd = 0;
    CHAR ExePath[80] = "";
    CHAR InterpPath[80] = "";
    KAPC_STATE ApcState;
    PLIST_ENTRY Entry;

    Lines = ExAllocatePoolWithTag(PagedPool, TM_MAPS_MAX_LINES * sizeof(TM_MAPS_LINE), TM_MM_TAG);
    if (Lines == NULL)
    {
        return 0;
    }

    TmLinuxSignalLockProcessData();
    Data = Process->AbiProcessData;
    if (Data != NULL)
    {
        Mm = Data->Mm;
        if (Mm != NULL)
        {
            InterlockedIncrement(&Mm->References);
        }
        ImageStart = (ULONG_PTR)Data->ImageBase & ~(ULONG_PTR)(PAGE_SIZE - 1);
        ImageEnd = TM_PAGE_UP((ULONG_PTR)Data->ImageBase + Data->ImageSize);
        StackStart = (ULONG_PTR)Data->StackBase;
        StackEnd = StackStart + Data->StackSize;
        TmMmCopyString(ExePath, sizeof(ExePath), Data->ExePath);
        if (Data->NeedsInterpreter)
        {
            InterpStart = (ULONG_PTR)Data->InterpreterLow;
            InterpEnd = InterpStart + Data->InterpreterSize;
            TmMmCopyString(InterpPath, sizeof(InterpPath), Data->InterpreterPath);
        }
        VdsoStart = (ULONG_PTR)Data->VdsoBase;
        VdsoEnd = VdsoStart + Data->VdsoSize;
    }
    TmLinuxSignalUnlockProcessData();
    if (Data == NULL)
    {
        ExFreePoolWithTag(Lines, TM_MM_TAG);
        return 0;
    }

    KeStackAttachProcess(&Process->Pcb, &ApcState);
    if (ImageEnd > ImageStart)
    {
        TmMmAddNtRange(Lines, &Count, ImageStart, ImageEnd, ExePath);
    }
    if (InterpEnd > InterpStart)
    {
        TmMmAddNtRange(Lines, &Count, InterpStart, InterpEnd, InterpPath);
    }
    if (StackEnd > StackStart)
    {
        TmMmAddNtRange(Lines, &Count, StackStart, StackEnd, "[stack]");
    }
    if (VdsoEnd > VdsoStart)
    {
        TmMmAddNtRange(Lines, &Count, VdsoStart, VdsoEnd, "[vdso]");
    }
    KeUnstackDetachProcess(&ApcState);

    if (Mm != NULL)
    {
        KeAcquireGuardedMutex(&Mm->Lock);
        for (Entry = Mm->Vmas.Flink; Entry != &Mm->Vmas; Entry = Entry->Flink)
        {
            PTM_VMA Vma = CONTAINING_RECORD(Entry, TM_VMA, Range.Link);

            TmMmAddLine(Lines, &Count, Vma->Range.Start, Vma->Range.End, Vma->Prot,
                        (BOOLEAN)((Vma->Flags & TM_MAP_TYPE) != TM_MAP_PRIVATE), Vma->Offset,
                        Vma->InodeNumber, Vma->Name);
        }
        KeReleaseGuardedMutex(&Mm->Lock);
        TmLinuxMmRelease(Mm);
    }

    for (i = 0; i < Count; i++)
    {
        CHAR Line[200];
        int n;

        /* Neighbours that only differ in where they start are one line */
        while (i + 1 < Count && Lines[i + 1].Start == Lines[i].End &&
               strcmp(Lines[i + 1].Perms, Lines[i].Perms) == 0 &&
               strcmp(Lines[i + 1].Name, Lines[i].Name) == 0 &&
               Lines[i + 1].InodeNumber == Lines[i].InodeNumber &&
               (Lines[i].Name[0] == '\0' || Lines[i].Name[0] == '[' ||
                Lines[i + 1].Offset == Lines[i].Offset + (Lines[i].End - Lines[i].Start)))
        {
            Lines[i + 1].Start = Lines[i].Start;
            Lines[i + 1].Offset = Lines[i].Offset;
            i++;
        }
        n = _snprintf(Line, sizeof(Line), "%I64x-%I64x %s %08I64x %s %I64u%s%s\n",
                      (ULONG64)Lines[i].Start, (ULONG64)Lines[i].End, Lines[i].Perms,
                      (Lines[i].Name[0] == '/') ? Lines[i].Offset : 0ULL,
                      Lines[i].InodeNumber != 0 ? "00:01" : "00:00", Lines[i].InodeNumber,
                      Lines[i].Name[0] != '\0' ? "                          " : "",
                      Lines[i].Name);
        if (n <= 0 || n >= (int)sizeof(Line) || Length + (ULONG)n > Size)
        {
            break;
        }
        RtlCopyMemory(Text + Length, Line, (ULONG)n);
        Length += (ULONG)n;
    }
    ExFreePoolWithTag(Lines, TM_MM_TAG);
    return Length;
}
