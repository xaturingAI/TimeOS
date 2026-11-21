/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmfs/tmfs_store.c
 * PURPOSE:         Persistent store of the Linux root: saves the in-memory
 *                  TMFS tree to a folder named TimeOS-Linux on a disk and
 *                  loads it at the next boot.
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/linux-persistent-root.md. In short:
 *   TimeOS-Linux\index.a, index.b  the tree (names, types, modes, owners,
 *                                  times, symlink targets, hard links); two
 *                                  slots written in turn, each with a
 *                                  sequence number and checksums, so a crash
 *                                  while one is written leaves the other.
 *   TimeOS-Linux\data\XX\<id>      one file per saved regular file's data.
 *                                  Changed data always goes to a new id; the
 *                                  old one is deleted only after the index
 *                                  that no longer names it is on disk.
 * The store is used only when that folder exists: creating it is how a
 * disk is chosen. Without it, nothing is written anywhere.
 */

#include "tmfs.h"
#define NDEBUG
#include <debug.h>

#ifdef ENABLE_TM_PERSIST

#define TM_STORE_TAG                'StmT'
#define TM_STORE_FOLDER             L"TimeOS-Linux"
#define TM_STORE_MAX_DISKS          16
#define TM_STORE_MAX_PARTITIONS     16
#define TM_STORE_INTERVAL           (-5LL * 10000000LL)  /* 5 s */
#define TM_STORE_CHUNK              (1024 * 1024)
#define TM_STORE_MAX_ENTRIES        4000000
#define TM_STORE_MAX_INDEX          (512UL * 1024 * 1024)
#define TM_STORE_MAX_DEPTH          128
#define TM_STORE_NONE               0xFFFFFFFFUL
#define TM_STORE_VERSION            1

#define TM_S_IFMT                   0170000
#define TM_S_IFSOCK                 0140000
#define TM_S_IFLNK                  0120000
#define TM_S_IFREG                  0100000
#define TM_S_IFDIR                  0040000
#define TM_S_IFIFO                  0010000
#define TM_S_IFCHR                  0020000
#define TM_S_IFBLK                  0060000

/* On disk, little-endian. */
typedef struct _TM_STORE_HEADER
{
    CHAR Magic[8];          /* "TMLXIDX1" */
    ULONG Version;
    ULONG HeaderSize;
    ULONG64 Sequence;       /* higher wins; 0 is never written */
    ULONG64 NextBlob;
    ULONG EntryCount;
    ULONG BodySize;         /* bytes of entries after the header */
    ULONG BodyCrc;
    ULONG HeaderCrc;        /* of the header with this field 0 */
    ULONG64 Reserved[2];
} TM_STORE_HEADER, *PTM_STORE_HEADER;
C_ASSERT(sizeof(TM_STORE_HEADER) == 64);

/* One name in the tree, in pre-order (a directory before what it holds),
 * followed by the name and, for a symbolic link, its target; padded to 8. */
typedef struct _TM_STORE_ENTRY
{
    ULONG RecordSize;
    ULONG Parent;           /* index of the parent directory's entry; TM_STORE_NONE: the root */
    ULONG Mode;             /* Linux st_mode: type and permissions */
    ULONG Uid;
    ULONG Gid;
    ULONG LinkTo;           /* hard link: index of the inode's first entry; else TM_STORE_NONE */
    ULONG64 Size;
    ULONG64 Blob;           /* regular file data; 0: empty */
    LONG64 Atime;           /* Unix time */
    LONG64 Mtime;
    LONG64 Ctime;
    USHORT NameLength;
    USHORT ExtraLength;     /* symbolic link target */
    ULONG Reserved;
} TM_STORE_ENTRY, *PTM_STORE_ENTRY;
C_ASSERT(sizeof(TM_STORE_ENTRY) == 72);

static const CHAR TmStoreMagic[8] = { 'T', 'M', 'L', 'X', 'I', 'D', 'X', '1' };

/* Top-level names that are made at every boot or are not files: never saved. */
static const PCSTR TmStoreSkipTop[] = { "proc", "sys", "dev", "run", "tmp", "Devices", "System" };

typedef struct _TM_STORE_BUFFER
{
    PUCHAR Data;
    ULONG Size;
    ULONG Capacity;
} TM_STORE_BUFFER, *PTM_STORE_BUFFER;

/* A regular file met by a save, with a reference on its inode. */
typedef struct _TM_STORE_WORK
{
    PTMFS_INODE Inode;
    ULONG EntryOffset;      /* of its entry in the index buffer */
    BOOLEAN Rewrite;        /* data to be written to a new blob */
    ULONG64 Blob;           /* blob named by the new index */
} TM_STORE_WORK, *PTM_STORE_WORK;

typedef struct _TM_STORE_SAVE
{
    TM_STORE_BUFFER Index;  /* header space, then the entries */
    PTM_STORE_WORK Work;
    ULONG WorkCount;
    ULONG WorkCapacity;
    ULONG EntryCount;
    ULONG Walk;
    LONG64 BootTime;
    NTSTATUS Status;
} TM_STORE_SAVE, *PTM_STORE_SAVE;

static KEVENT TmStoreLock;              /* signaled: free */
static BOOLEAN TmStoreActive;
static HANDLE TmStoreDirectory;
static HANDLE TmStoreData;
static WCHAR TmStorePath[96];
static ULONG64 TmStoreSequence;
static ULONG64 TmStoreNextBlob = 1;
static ULONG TmStoreLastCrc;
static ULONG TmStoreLastSize;
static ULONG TmStoreLastCount;
static PULONG64 TmStoreBlobs;           /* blobs named by the index on disk, sorted */
static ULONG TmStoreBlobCount;
static ULONG TmStoreSubdirs[256 / 32];  /* data\XX known to exist */
static ULONG TmStoreWalkCounter;
static BOOLEAN TmStoreCleanPending;
static BOOLEAN TmStoreErrorLogged;
static KEVENT TmStoreStopEvent;
static PVOID TmStoreThreadObject;

static
LONG64
TmStoreBootTime(VOID)
{
    LARGE_INTEGER Now;

    KeQuerySystemTime(&Now);
    return (LONG64)(((ULONG64)Now.QuadPart - KeQueryInterruptTime()) / 10000000ULL) - 11644473600LL;
}

static
ULONG
TmStoreRelativeTime(
    _In_ LONG64 Unix,
    _In_ LONG64 BootTime)
{
    LONG64 Relative = Unix - BootTime;

    /* Not MAXLONG/MINLONG: the SDK's MINLONG is 0x80000000, unsigned, which
     * compares as +2^31 against a LONG64 */
    if (Relative > 2147483647LL)
    {
        Relative = 2147483647LL;
    }
    else if (Relative < -2147483647LL - 1)
    {
        Relative = -2147483647LL - 1;
    }
    return (ULONG)(LONG)Relative;
}

static
VOID
TmStoreAcquire(VOID)
{
    KeEnterCriticalRegion();
    KeWaitForSingleObject(&TmStoreLock, Executive, KernelMode, FALSE, NULL);
}

static
VOID
TmStoreRelease(VOID)
{
    KeSetEvent(&TmStoreLock, IO_NO_INCREMENT, FALSE);
    KeLeaveCriticalRegion();
}

static
BOOLEAN
TmStoreReserve(
    _Inout_ PTM_STORE_BUFFER Buffer,
    _In_ ULONG More)
{
    PUCHAR Data;
    ULONG Capacity;

    if (Buffer->Size + More <= Buffer->Capacity)
    {
        return TRUE;
    }
    if (More > TM_STORE_MAX_INDEX || Buffer->Size + More > TM_STORE_MAX_INDEX)
    {
        return FALSE;
    }
    Capacity = max(Buffer->Capacity, 64 * 1024);
    while (Capacity < Buffer->Size + More)
    {
        Capacity *= 2;
    }
    Data = ExAllocatePoolWithTag(PagedPool, Capacity, TM_STORE_TAG);
    if (Data == NULL)
    {
        return FALSE;
    }
    if (Buffer->Data != NULL)
    {
        RtlCopyMemory(Data, Buffer->Data, Buffer->Size);
        ExFreePoolWithTag(Buffer->Data, TM_STORE_TAG);
    }
    Buffer->Data = Data;
    Buffer->Capacity = Capacity;
    return TRUE;
}

static
BOOLEAN
TmStoreHasBlob(
    _In_ ULONG64 Blob)
{
    ULONG Low = 0, High = TmStoreBlobCount;

    while (Low < High)
    {
        ULONG Middle = Low + (High - Low) / 2;

        if (TmStoreBlobs[Middle] == Blob)
        {
            return TRUE;
        }
        if (TmStoreBlobs[Middle] < Blob)
        {
            Low = Middle + 1;
        }
        else
        {
            High = Middle;
        }
    }
    return FALSE;
}

static
VOID
TmStoreSortBlobs(
    _Inout_updates_(Count) PULONG64 Blobs,
    _In_ ULONG Count)
{
    ULONG Gap, i, j;

    /* Shell sort: no recursion on the kernel stack */
    for (Gap = Count / 2; Gap > 0; Gap /= 2)
    {
        for (i = Gap; i < Count; i++)
        {
            ULONG64 Value = Blobs[i];

            for (j = i; j >= Gap && Blobs[j - Gap] > Value; j -= Gap)
            {
                Blobs[j] = Blobs[j - Gap];
            }
            Blobs[j] = Value;
        }
    }
}

/* data\XX\<16 hex digits>, relative to the data folder */
static
VOID
TmStoreBlobName(
    _In_ ULONG64 Blob,
    _Out_writes_(24) PWCHAR Name,
    _Out_ PUNICODE_STRING String)
{
    _snwprintf(Name, 24, L"%02x\\%08lx%08lx", (ULONG)(Blob & 0xFF), (ULONG)(Blob >> 32), (ULONG)Blob);
    Name[23] = L'\0';
    RtlInitUnicodeString(String, Name);
}

static
NTSTATUS
TmStoreOpen(
    _In_ HANDLE Root,
    _In_ PUNICODE_STRING Name,
    _In_ ACCESS_MASK Access,
    _In_ ULONG Disposition,
    _In_ ULONG Options,
    _Out_ PHANDLE Handle)
{
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK IoStatus;

    InitializeObjectAttributes(&Attributes, Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, Root, NULL);
    return ZwCreateFile(Handle, Access | SYNCHRONIZE, &Attributes, &IoStatus, NULL, FILE_ATTRIBUTE_NORMAL,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, Disposition,
                        Options | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
}

static
NTSTATUS
TmStoreEnsureSubdir(
    _In_ ULONG64 Blob)
{
    ULONG Index = (ULONG)(Blob & 0xFF);
    WCHAR Name[4];
    UNICODE_STRING String;
    HANDLE Handle;
    NTSTATUS Status;

    if (TmStoreSubdirs[Index / 32] & (1UL << (Index % 32)))
    {
        return STATUS_SUCCESS;
    }
    _snwprintf(Name, 4, L"%02x", Index);
    Name[3] = L'\0';
    RtlInitUnicodeString(&String, Name);
    Status = TmStoreOpen(TmStoreData, &String, FILE_LIST_DIRECTORY, FILE_OPEN_IF, FILE_DIRECTORY_FILE, &Handle);
    if (NT_SUCCESS(Status))
    {
        ZwClose(Handle);
        TmStoreSubdirs[Index / 32] |= 1UL << (Index % 32);
    }
    return Status;
}

static
VOID
TmStoreDeleteBlob(
    _In_ ULONG64 Blob)
{
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING String;
    WCHAR Name[24];

    TmStoreBlobName(Blob, Name, &String);
    InitializeObjectAttributes(&Attributes, &String, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, TmStoreData, NULL);
    ZwDeleteFile(&Attributes);
}

/*
 * Write the data of one regular file to a new blob. The file is copied in
 * chunks under its lock (no I/O is done under the lock). If it changes
 * meanwhile, the write that changes it marks it dirty again, so the next
 * save writes it once more. *Size is what was written.
 */
static
NTSTATUS
TmStoreWriteBlob(
    _In_ PTMFS_INODE Inode,
    _In_ ULONG64 Blob,
    _Out_ PULONG64 Size)
{
    UNICODE_STRING String;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset;
    WCHAR Name[24];
    HANDLE Handle;
    PUCHAR Chunk;
    NTSTATUS Status;

    *Size = 0;
    Status = TmStoreEnsureSubdir(Blob);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Chunk = ExAllocatePoolWithTag(PagedPool, TM_STORE_CHUNK, TM_STORE_TAG);
    if (Chunk == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    TmStoreBlobName(Blob, Name, &String);
    Status = TmStoreOpen(TmStoreData, &String, FILE_WRITE_DATA, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE, &Handle);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Chunk, TM_STORE_TAG);
        return Status;
    }
    Offset.QuadPart = 0;
    for (;;)
    {
        ULONG Length = 0;

        ExAcquireFastMutex(&Inode->Lock);
        if ((ULONG64)Offset.QuadPart < Inode->Size && Inode->Data != NULL)
        {
            Length = (ULONG)min((ULONG64)TM_STORE_CHUNK, Inode->Size - (ULONG64)Offset.QuadPart);
            RtlCopyMemory(Chunk, (PUCHAR)Inode->Data + Offset.QuadPart, Length);
        }
        ExReleaseFastMutex(&Inode->Lock);
        if (Length == 0)
        {
            break;
        }
        Status = ZwWriteFile(Handle, NULL, NULL, NULL, &IoStatus, Chunk, Length, &Offset, NULL);
        if (NT_SUCCESS(Status) && IoStatus.Information != Length)
        {
            Status = STATUS_DISK_FULL;
        }
        if (!NT_SUCCESS(Status))
        {
            break;
        }
        Offset.QuadPart += Length;
    }
    if (NT_SUCCESS(Status))
    {
        Status = ZwFlushBuffersFile(Handle, &IoStatus);
    }
    ZwClose(Handle);
    ExFreePoolWithTag(Chunk, TM_STORE_TAG);
    if (!NT_SUCCESS(Status))
    {
        TmStoreDeleteBlob(Blob);
        return Status;
    }
    *Size = (ULONG64)Offset.QuadPart;
    return STATUS_SUCCESS;
}

static
BOOLEAN
TmStoreAddWork(
    _Inout_ PTM_STORE_SAVE Save,
    _In_ PTMFS_INODE Inode,
    _In_ ULONG EntryOffset,
    _In_ BOOLEAN Rewrite,
    _In_ ULONG64 Blob)
{
    if (Save->WorkCount == Save->WorkCapacity)
    {
        ULONG Capacity = max(Save->WorkCapacity * 2, 1024);
        PTM_STORE_WORK Work = ExAllocatePoolWithTag(PagedPool, Capacity * sizeof(TM_STORE_WORK), TM_STORE_TAG);

        if (Work == NULL)
        {
            return FALSE;
        }
        if (Save->Work != NULL)
        {
            RtlCopyMemory(Work, Save->Work, Save->WorkCount * sizeof(TM_STORE_WORK));
            ExFreePoolWithTag(Save->Work, TM_STORE_TAG);
        }
        Save->Work = Work;
        Save->WorkCapacity = Capacity;
    }
    Save->Work[Save->WorkCount].Inode = TmfsReferenceInode(Inode);
    Save->Work[Save->WorkCount].EntryOffset = EntryOffset;
    Save->Work[Save->WorkCount].Rewrite = Rewrite;
    Save->Work[Save->WorkCount].Blob = Blob;
    Save->WorkCount++;
    return TRUE;
}

/*
 * Add the entry for one name. Returns its index, or TM_STORE_NONE when the
 * name is not saved (or on error, with Save->Status set).
 */
static
ULONG
TmStoreAddEntry(
    _Inout_ PTM_STORE_SAVE Save,
    _In_ PTMFS_DENTRY Dentry,
    _In_ ULONG Parent)
{
    PTMFS_INODE Inode = Dentry->Inode;
    TM_STORE_ENTRY Entry;
    PCSTR Extra = NULL;
    ULONG Record, Offset, Index;
    BOOLEAN Rewrite = FALSE, NewInode = FALSE;

    if (Inode == NULL || Dentry->NameLength == 0 || Dentry->NameLength > 255 ||
        Save->EntryCount >= TM_STORE_MAX_ENTRIES)
    {
        return TM_STORE_NONE;
    }
    /* Made at every boot and not changed since (TmfsStoreMarkBootContent,
     * /mnt/<letter> links of tmfs_host.c) */
    if (Inode->FileType != TMFS_FILE_REGULAR && Inode->StoreSkip)
    {
        return TM_STORE_NONE;
    }
    RtlZeroMemory(&Entry, sizeof(Entry));
    Entry.Parent = Parent;
    Entry.LinkTo = TM_STORE_NONE;
    Index = Save->EntryCount;

    switch (Inode->FileType)
    {
        case TMFS_FILE_DIRECTORY:
            Entry.Mode = TM_S_IFDIR;
            break;
        case TMFS_FILE_SYMLINK:
            if (Inode->Data == NULL)
            {
                return TM_STORE_NONE;
            }
            Extra = (PCSTR)Inode->Data;
            Entry.ExtraLength = (USHORT)min(Inode->Size, 4095);
            Entry.Mode = TM_S_IFLNK;
            break;
        case TMFS_FILE_FIFO:
            Entry.Mode = TM_S_IFIFO;
            break;
        case TMFS_FILE_SOCKET:
            Entry.Mode = TM_S_IFSOCK;
            break;
        case TMFS_FILE_REGULAR:
            /* Generated files (/proc style, DevType != 0) and memfds are not data */
            if (Inode->DevType != 0 || Inode->Memfd)
            {
                return TM_STORE_NONE;
            }
            Entry.Mode = TM_S_IFREG;
            if (Inode->StoreWalk == Save->Walk)
            {
                Entry.LinkTo = Inode->StoreEntry;
                break;
            }
            ExAcquireFastMutex(&Inode->Lock);
            if (Inode->StoreSkip && !Inode->StoreDirty)
            {
                ExReleaseFastMutex(&Inode->Lock);
                return TM_STORE_NONE;
            }
            Inode->StoreSkip = FALSE;
            Entry.Size = Inode->Size;
            if (Inode->StoreDirty || Inode->Section != NULL ||
                (Inode->StoreBlob != 0 && !TmStoreHasBlob(Inode->StoreBlob)) ||
                (Inode->StoreBlob == 0 && Inode->Size != 0))
            {
                Rewrite = TRUE;
                Inode->StoreDirty = FALSE;
            }
            else
            {
                Entry.Blob = Inode->StoreBlob;
            }
            Inode->StoreWalk = Save->Walk;
            Inode->StoreEntry = Index;
            ExReleaseFastMutex(&Inode->Lock);
            NewInode = TRUE;
            break;
        case TMFS_FILE_CHARDEV:
        case TMFS_FILE_BLOCKDEV:
            /* Nodes made by mknod (a chroot's /dev, for example) are kept,
             * with their number in Size; TMFS's own (/dev) are made at boot */
            if (Inode->Rdev == 0)
            {
                return TM_STORE_NONE;
            }
            Entry.Mode = (Inode->FileType == TMFS_FILE_CHARDEV) ? TM_S_IFCHR : TM_S_IFBLK;
            Entry.Size = Inode->Rdev;
            break;
        default:
            return TM_STORE_NONE;
    }

    Entry.Mode |= Inode->Mode & 07777;
    Entry.Uid = Inode->Uid;
    Entry.Gid = Inode->Gid;
    Entry.Atime = Save->BootTime + (LONG)Inode->Atime;
    Entry.Mtime = Save->BootTime + (LONG)Inode->Mtime;
    Entry.Ctime = Save->BootTime + (LONG)Inode->Ctime;
    Entry.NameLength = (USHORT)Dentry->NameLength;
    Record = (sizeof(Entry) + Entry.NameLength + Entry.ExtraLength + 7) & ~7UL;
    Entry.RecordSize = Record;

    if (!TmStoreReserve(&Save->Index, Record))
    {
        if (Rewrite)
        {
            Inode->StoreDirty = TRUE;
        }
        Save->Status = STATUS_INSUFFICIENT_RESOURCES;
        return TM_STORE_NONE;
    }
    Offset = Save->Index.Size;
    RtlZeroMemory(Save->Index.Data + Offset, Record);
    RtlCopyMemory(Save->Index.Data + Offset, &Entry, sizeof(Entry));
    RtlCopyMemory(Save->Index.Data + Offset + sizeof(Entry), Dentry->Name, Entry.NameLength);
    if (Entry.ExtraLength != 0)
    {
        RtlCopyMemory(Save->Index.Data + Offset + sizeof(Entry) + Entry.NameLength, Extra, Entry.ExtraLength);
    }
    if (NewInode && !TmStoreAddWork(Save, Inode, Offset, Rewrite, Entry.Blob))
    {
        if (Rewrite)
        {
            Inode->StoreDirty = TRUE;
        }
        Save->Status = STATUS_INSUFFICIENT_RESOURCES;
        return TM_STORE_NONE;
    }
    Save->Index.Size += Record;
    Save->EntryCount++;
    return Index;
}

static
BOOLEAN
TmStoreSkipName(
    _In_ PTMFS_DENTRY Dentry)
{
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(TmStoreSkipTop); i++)
    {
        if (Dentry->NameLength == strlen(TmStoreSkipTop[i]) &&
            RtlCompareMemory(Dentry->Name, TmStoreSkipTop[i], Dentry->NameLength) == Dentry->NameLength)
        {
            return TRUE;
        }
    }
    return FALSE;
}

static
VOID
TmStoreWalkDirectory(
    _Inout_ PTM_STORE_SAVE Save,
    _In_ PTMFS_DENTRY Directory,
    _In_ ULONG DirectoryIndex,
    _In_ ULONG Depth)
{
    PTMFS_DENTRY *Children;
    PLIST_ENTRY Link;
    ULONG Count = 0, i;

    /* Take references on the children under the directory's lock, then work
     * on them without it. */
    ExAcquireFastMutex(&Directory->Lock);
    for (Link = Directory->Children.Flink; Link != &Directory->Children; Link = Link->Flink)
    {
        Count++;
    }
    if (Count == 0)
    {
        ExReleaseFastMutex(&Directory->Lock);
        return;
    }
    Children = ExAllocatePoolWithTag(PagedPool, Count * sizeof(PTMFS_DENTRY), TM_STORE_TAG);
    if (Children == NULL)
    {
        ExReleaseFastMutex(&Directory->Lock);
        Save->Status = STATUS_INSUFFICIENT_RESOURCES;
        return;
    }
    i = 0;
    for (Link = Directory->Children.Flink; Link != &Directory->Children; Link = Link->Flink)
    {
        Children[i++] = TmfsReferenceDentry(CONTAINING_RECORD(Link, TMFS_DENTRY, Sibling));
    }
    ExReleaseFastMutex(&Directory->Lock);

    for (i = 0; i < Count; i++)
    {
        PTMFS_DENTRY Child = Children[i];
        ULONG Index;

        if (NT_SUCCESS(Save->Status) && !(Depth == 0 && TmStoreSkipName(Child)))
        {
            Index = TmStoreAddEntry(Save, Child, DirectoryIndex);
            if (Index != TM_STORE_NONE && Child->Inode->FileType == TMFS_FILE_DIRECTORY)
            {
                if (Depth + 1 < TM_STORE_MAX_DEPTH)
                {
                    TmStoreWalkDirectory(Save, Child, Index, Depth + 1);
                }
                else
                {
                    DPRINT1("TMFS store: '%s' is too deep, its contents are not saved\n", Child->Name);
                }
            }
        }
        TmfsDereferenceDentry(Child);
    }
    ExFreePoolWithTag(Children, TM_STORE_TAG);
}

static
NTSTATUS
TmStoreWriteIndex(
    _In_ PTM_STORE_SAVE Save,
    _In_ ULONG64 Sequence,
    _In_ ULONG BodyCrc)
{
    PTM_STORE_HEADER Header = (PTM_STORE_HEADER)Save->Index.Data;
    UNICODE_STRING Name;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset;
    HANDLE Handle;
    NTSTATUS Status;

    RtlZeroMemory(Header, sizeof(*Header));
    RtlCopyMemory(Header->Magic, TmStoreMagic, sizeof(TmStoreMagic));
    Header->Version = TM_STORE_VERSION;
    Header->HeaderSize = sizeof(*Header);
    Header->Sequence = Sequence;
    Header->NextBlob = TmStoreNextBlob;
    Header->EntryCount = Save->EntryCount;
    Header->BodySize = Save->Index.Size - sizeof(*Header);
    Header->BodyCrc = BodyCrc;
    Header->HeaderCrc = RtlComputeCrc32(0, (PUCHAR)Header, sizeof(*Header));

    RtlInitUnicodeString(&Name, (Sequence & 1) ? L"index.b" : L"index.a");
    Status = TmStoreOpen(TmStoreDirectory, &Name, FILE_WRITE_DATA, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE,
                         &Handle);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Offset.QuadPart = 0;
    Status = ZwWriteFile(Handle, NULL, NULL, NULL, &IoStatus, Save->Index.Data, Save->Index.Size, &Offset, NULL);
    if (NT_SUCCESS(Status) && IoStatus.Information != Save->Index.Size)
    {
        Status = STATUS_DISK_FULL;
    }
    if (NT_SUCCESS(Status))
    {
        Status = ZwFlushBuffersFile(Handle, &IoStatus);
    }
    ZwClose(Handle);
    return Status;
}

static
VOID
TmStoreFreeSave(
    _Inout_ PTM_STORE_SAVE Save,
    _In_ BOOLEAN Failed)
{
    ULONG i;

    for (i = 0; i < Save->WorkCount; i++)
    {
        if (Failed && Save->Work[i].Rewrite)
        {
            /* Not saved: try again next time */
            Save->Work[i].Inode->StoreDirty = TRUE;
        }
        TmfsDereferenceInode(Save->Work[i].Inode);
    }
    if (Save->Work != NULL)
    {
        ExFreePoolWithTag(Save->Work, TM_STORE_TAG);
    }
    if (Save->Index.Data != NULL)
    {
        ExFreePoolWithTag(Save->Index.Data, TM_STORE_TAG);
    }
}

static
NTSTATUS
TmStoreSaveLocked(VOID)
{
    TM_STORE_SAVE Save;
    PULONG64 Blobs = NULL;
    ULONG BlobCount = 0, Crc, i, j;
    BOOLEAN AnyRewrite = FALSE;
    NTSTATUS Status;

    RtlZeroMemory(&Save, sizeof(Save));
    Save.Status = STATUS_SUCCESS;
    Save.BootTime = TmStoreBootTime();
    Save.Walk = ++TmStoreWalkCounter;
    if (Save.Walk == 0)
    {
        Save.Walk = ++TmStoreWalkCounter;
    }
    if (!TmStoreReserve(&Save.Index, sizeof(TM_STORE_HEADER)))
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Save.Index.Size = sizeof(TM_STORE_HEADER);

    TmStoreWalkDirectory(&Save, TmfsGlobalSuperblock->Root, TM_STORE_NONE, 0);
    if (!NT_SUCCESS(Save.Status))
    {
        Status = Save.Status;
        TmStoreFreeSave(&Save, TRUE);
        return Status;
    }

    for (i = 0; i < Save.WorkCount; i++)
    {
        AnyRewrite |= Save.Work[i].Rewrite;
    }
    Crc = RtlComputeCrc32(0, Save.Index.Data + sizeof(TM_STORE_HEADER), Save.Index.Size - sizeof(TM_STORE_HEADER));
    if (!AnyRewrite && TmStoreSequence != 0 && Crc == TmStoreLastCrc && Save.Index.Size == TmStoreLastSize &&
        Save.EntryCount == TmStoreLastCount)
    {
        TmStoreFreeSave(&Save, FALSE);
        return STATUS_SUCCESS;
    }

    /* New data first, each to a new blob */
    Status = STATUS_SUCCESS;
    for (i = 0; i < Save.WorkCount && NT_SUCCESS(Status); i++)
    {
        PTM_STORE_WORK Work = &Save.Work[i];
        PTM_STORE_ENTRY Entry = (PTM_STORE_ENTRY)(Save.Index.Data + Work->EntryOffset);
        ULONG64 Written = 0;

        if (!Work->Rewrite)
        {
            continue;
        }
        Work->Blob = 0;
        if (Entry->Size != 0)
        {
            Work->Blob = TmStoreNextBlob++;
            Status = TmStoreWriteBlob(Work->Inode, Work->Blob, &Written);
            if (NT_SUCCESS(Status) && Written == 0)
            {
                TmStoreDeleteBlob(Work->Blob);
                Work->Blob = 0;
            }
        }
        Entry->Size = Written;
        Entry->Blob = Work->Blob;
    }
    if (!NT_SUCCESS(Status))
    {
        /* The blobs written so far are named by no index: delete them */
        for (j = 0; j < i; j++)
        {
            if (Save.Work[j].Rewrite && Save.Work[j].Blob != 0)
            {
                TmStoreDeleteBlob(Save.Work[j].Blob);
            }
        }
        TmStoreFreeSave(&Save, TRUE);
        return Status;
    }

    /* Then the index: once it is on disk, it is the saved root */
    Crc = RtlComputeCrc32(0, Save.Index.Data + sizeof(TM_STORE_HEADER), Save.Index.Size - sizeof(TM_STORE_HEADER));
    Status = TmStoreWriteIndex(&Save, TmStoreSequence + 1, Crc);
    if (!NT_SUCCESS(Status))
    {
        for (i = 0; i < Save.WorkCount; i++)
        {
            if (Save.Work[i].Rewrite && Save.Work[i].Blob != 0)
            {
                TmStoreDeleteBlob(Save.Work[i].Blob);
            }
        }
        TmStoreFreeSave(&Save, TRUE);
        return Status;
    }
    TmStoreSequence++;
    TmStoreLastCrc = Crc;
    TmStoreLastSize = Save.Index.Size;
    TmStoreLastCount = Save.EntryCount;

    /* Blobs the new index names; those of the old one it does not name are
     * no longer needed. */
    if (Save.WorkCount != 0)
    {
        Blobs = ExAllocatePoolWithTag(PagedPool, Save.WorkCount * sizeof(ULONG64), TM_STORE_TAG);
    }
    for (i = 0; i < Save.WorkCount; i++)
    {
        PTM_STORE_WORK Work = &Save.Work[i];

        if (Work->Rewrite)
        {
            ExAcquireFastMutex(&Work->Inode->Lock);
            Work->Inode->StoreBlob = Work->Blob;
            ExReleaseFastMutex(&Work->Inode->Lock);
        }
        if (Blobs != NULL && Work->Blob != 0)
        {
            Blobs[BlobCount++] = Work->Blob;
        }
    }
    if (Blobs != NULL || Save.WorkCount == 0)
    {
        TmStoreSortBlobs(Blobs, BlobCount);
        for (i = 0, j = 0; i < TmStoreBlobCount; i++)
        {
            while (j < BlobCount && Blobs[j] < TmStoreBlobs[i])
            {
                j++;
            }
            if (j == BlobCount || Blobs[j] != TmStoreBlobs[i])
            {
                TmStoreDeleteBlob(TmStoreBlobs[i]);
            }
        }
        if (TmStoreBlobs != NULL)
        {
            ExFreePoolWithTag(TmStoreBlobs, TM_STORE_TAG);
        }
        TmStoreBlobs = Blobs;
        TmStoreBlobCount = BlobCount;
    }
    else
    {
        /* No memory for the list: keep the old blobs (only space is lost)
         * and remove them at the next boot's clean-up. */
        TmStoreCleanPending = TRUE;
    }
    DPRINT1("TMFS store: saved %lu names (index %I64u, %lu bytes)\n", Save.EntryCount, TmStoreSequence,
            Save.Index.Size);
    TmStoreFreeSave(&Save, FALSE);
    return STATUS_SUCCESS;
}

/* Delete blob files that no index names (left by a crash during a save). */
static
VOID
TmStoreCleanOrphans(VOID)
{
    PFILE_DIRECTORY_INFORMATION Listing;
    ULONG Sub, Removed = 0;

    Listing = ExAllocatePoolWithTag(PagedPool, 8192, TM_STORE_TAG);
    if (Listing == NULL)
    {
        return;
    }
    for (Sub = 0; Sub < 256; Sub++)
    {
        WCHAR Name[4];
        UNICODE_STRING String;
        IO_STATUS_BLOCK IoStatus;
        HANDLE Directory;
        BOOLEAN Restart = TRUE;

        _snwprintf(Name, 4, L"%02x", Sub);
        Name[3] = L'\0';
        RtlInitUnicodeString(&String, Name);
        if (!NT_SUCCESS(TmStoreOpen(TmStoreData, &String, FILE_LIST_DIRECTORY, FILE_OPEN, FILE_DIRECTORY_FILE,
                                    &Directory)))
        {
            continue;
        }
        TmStoreSubdirs[Sub / 32] |= 1UL << (Sub % 32);
        while (NT_SUCCESS(ZwQueryDirectoryFile(Directory, NULL, NULL, NULL, &IoStatus, Listing, 8192,
                                               FileDirectoryInformation, FALSE, NULL, Restart)))
        {
            PFILE_DIRECTORY_INFORMATION Entry = Listing;

            Restart = FALSE;
            for (;;)
            {
                ULONG Chars = Entry->FileNameLength / sizeof(WCHAR), k;
                ULONG64 Blob = 0;
                BOOLEAN Valid = (Chars == 16) && !(Entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY);

                for (k = 0; Valid && k < 16; k++)
                {
                    WCHAR c = Entry->FileName[k];

                    if (c >= L'0' && c <= L'9')
                        Blob = (Blob << 4) | (ULONG)(c - L'0');
                    else if (c >= L'a' && c <= L'f')
                        Blob = (Blob << 4) | (ULONG)(c - L'a' + 10);
                    else if (c >= L'A' && c <= L'F')
                        Blob = (Blob << 4) | (ULONG)(c - L'A' + 10);
                    else
                        Valid = FALSE;
                }
                if (Valid && (Blob & 0xFF) == Sub && !TmStoreHasBlob(Blob))
                {
                    TmStoreDeleteBlob(Blob);
                    Removed++;
                }
                if (Entry->NextEntryOffset == 0)
                {
                    break;
                }
                Entry = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)Entry + Entry->NextEntryOffset);
            }
        }
        ZwClose(Directory);
    }
    ExFreePoolWithTag(Listing, TM_STORE_TAG);
    if (Removed != 0)
    {
        DPRINT1("TMFS store: removed %lu data files no index names\n", Removed);
    }
}

/* ---- Loading ---------------------------------------------------------- */

static
NTSTATUS
TmStoreReadFile(
    _In_ HANDLE Root,
    _In_ PUNICODE_STRING Name,
    _In_ POOL_TYPE Pool,
    _In_ ULONG64 MaximumSize,
    _Outptr_result_bytebuffer_(*Size) PVOID *Data,
    _Out_ PULONG Size)
{
    FILE_STANDARD_INFORMATION Info;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset;
    HANDLE Handle;
    PVOID Buffer;
    NTSTATUS Status;

    *Data = NULL;
    *Size = 0;
    Status = TmStoreOpen(Root, Name, FILE_READ_DATA, FILE_OPEN, FILE_NON_DIRECTORY_FILE, &Handle);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Status = ZwQueryInformationFile(Handle, &IoStatus, &Info, sizeof(Info), FileStandardInformation);
    if (NT_SUCCESS(Status) && (Info.EndOfFile.QuadPart <= 0 || (ULONG64)Info.EndOfFile.QuadPart > MaximumSize))
    {
        Status = STATUS_FILE_CORRUPT_ERROR;
    }
    if (!NT_SUCCESS(Status))
    {
        ZwClose(Handle);
        return Status;
    }
    Buffer = ExAllocatePoolWithTag(Pool, Info.EndOfFile.LowPart + 1, (Pool == NonPagedPool) ? 'DfmT' : TM_STORE_TAG);
    if (Buffer == NULL)
    {
        ZwClose(Handle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Offset.QuadPart = 0;
    Status = ZwReadFile(Handle, NULL, NULL, NULL, &IoStatus, Buffer, Info.EndOfFile.LowPart, &Offset, NULL);
    ZwClose(Handle);
    if (NT_SUCCESS(Status) && IoStatus.Information != Info.EndOfFile.LowPart)
    {
        Status = STATUS_END_OF_FILE;
    }
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Buffer, (Pool == NonPagedPool) ? 'DfmT' : TM_STORE_TAG);
        return Status;
    }
    ((PUCHAR)Buffer)[Info.EndOfFile.LowPart] = 0;
    *Data = Buffer;
    *Size = Info.EndOfFile.LowPart;
    return STATUS_SUCCESS;
}

/* Read one index slot and check it; returns its sequence, 0 if unusable. */
static
ULONG64
TmStoreReadIndex(
    _In_ PCWSTR SlotName,
    _Outptr_result_maybenull_ PUCHAR *Index,
    _Out_ PULONG IndexSize)
{
    PTM_STORE_HEADER Header;
    TM_STORE_HEADER Copy;
    UNICODE_STRING Name;
    PVOID Data;
    ULONG Size;

    *Index = NULL;
    *IndexSize = 0;
    RtlInitUnicodeString(&Name, SlotName);
    if (!NT_SUCCESS(TmStoreReadFile(TmStoreDirectory, &Name, PagedPool, TM_STORE_MAX_INDEX, &Data, &Size)))
    {
        return 0;
    }
    Header = Data;
    if (Size < sizeof(*Header) || RtlCompareMemory(Header->Magic, TmStoreMagic, 8) != 8 ||
        Header->Version != TM_STORE_VERSION || Header->HeaderSize != sizeof(*Header) ||
        Header->BodySize != Size - sizeof(*Header) || Header->Sequence == 0 ||
        Header->EntryCount > TM_STORE_MAX_ENTRIES)
    {
        DPRINT1("TMFS store: %S is not a valid index\n", SlotName);
        ExFreePoolWithTag(Data, TM_STORE_TAG);
        return 0;
    }
    Copy = *Header;
    Copy.HeaderCrc = 0;
    if (RtlComputeCrc32(0, (PUCHAR)&Copy, sizeof(Copy)) != Header->HeaderCrc ||
        RtlComputeCrc32(0, (PUCHAR)Data + sizeof(*Header), Header->BodySize) != Header->BodyCrc)
    {
        DPRINT1("TMFS store: %S is damaged (checksum), not used\n", SlotName);
        ExFreePoolWithTag(Data, TM_STORE_TAG);
        return 0;
    }
    *Index = Data;
    *IndexSize = Size;
    return Header->Sequence;
}

/* Remove a name met at load time that the saved root replaces. */
static
BOOLEAN
TmStoreRemoveExisting(
    _In_ PTMFS_DENTRY Parent,
    _In_ PTMFS_DENTRY Existing)
{
    NTSTATUS Status;

    if (Existing->Inode->FileType == TMFS_FILE_DIRECTORY)
    {
        Status = TmfsRemoveDirectory(Parent, Existing);
    }
    else
    {
        Status = TmfsUnlinkFile(Parent, Existing);
    }
    return NT_SUCCESS(Status);
}

static
VOID
TmStoreSetAttributes(
    _In_ PTMFS_INODE Inode,
    _In_ PTM_STORE_ENTRY Entry,
    _In_ LONG64 BootTime)
{
    ExAcquireFastMutex(&Inode->Lock);
    Inode->Mode = Entry->Mode & 07777;
    Inode->Uid = Entry->Uid;
    Inode->Gid = Entry->Gid;
    Inode->Atime = TmStoreRelativeTime(Entry->Atime, BootTime);
    Inode->Mtime = TmStoreRelativeTime(Entry->Mtime, BootTime);
    Inode->Ctime = TmStoreRelativeTime(Entry->Ctime, BootTime);
    Inode->StoreDirty = FALSE;
    Inode->StoreSkip = FALSE;
    ExReleaseFastMutex(&Inode->Lock);
}

static
NTSTATUS
TmStoreLoadData(
    _In_ PTMFS_INODE Inode,
    _In_ PTM_STORE_ENTRY Entry)
{
    UNICODE_STRING String;
    WCHAR Name[24];
    PVOID Data;
    ULONG Size;
    NTSTATUS Status;

    if (Entry->Size == 0 || Entry->Blob == 0)
    {
        return STATUS_SUCCESS;
    }
    if (Entry->Size > 0xFFFFF000ULL)
    {
        return STATUS_FILE_TOO_LARGE;
    }
    TmStoreBlobName(Entry->Blob, Name, &String);
    Status = TmStoreReadFile(TmStoreData, &String, NonPagedPool, Entry->Size, &Data, &Size);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    if (Size != Entry->Size)
    {
        ExFreePoolWithTag(Data, 'DfmT');
        return STATUS_FILE_CORRUPT_ERROR;
    }
    ExAcquireFastMutex(&Inode->Lock);
    Inode->Data = Data;
    Inode->Size = Size;
    Inode->DataSize = Size;
    Inode->DataCapacity = Size + 1;
    Inode->StoreBlob = Entry->Blob;
    ExReleaseFastMutex(&Inode->Lock);
    return STATUS_SUCCESS;
}

static
PTMFS_INODE
TmStoreMakeLink(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCHAR Name,
    _In_ ULONG NameLength,
    _In_ PCSTR Target,
    _In_ ULONG TargetLength)
{
    PTMFS_INODE Inode = TmfsCreateInode(TmfsGlobalSuperblock, TMFS_FILE_SYMLINK, 0777);
    PTMFS_DENTRY Dentry;

    if (Inode == NULL)
    {
        return NULL;
    }
    Inode->Data = ExAllocatePoolWithTag(NonPagedPool, TargetLength + 1, 'DfmT');
    if (Inode->Data == NULL)
    {
        TmfsDereferenceInode(Inode);
        return NULL;
    }
    RtlCopyMemory(Inode->Data, Target, TargetLength);
    ((PCHAR)Inode->Data)[TargetLength] = '\0';
    Inode->Size = TargetLength;
    Dentry = TmfsCreateDentry(Name, NameLength, Inode, Parent);
    if (Dentry == NULL || !NT_SUCCESS(TmfsAddDentry(Parent, Dentry)))
    {
        if (Dentry != NULL)
        {
            TmfsDestroyDentry(Dentry);
        }
        TmfsDereferenceInode(Inode);
        return NULL;
    }
    TmfsDereferenceDentry(Dentry);
    return Inode;   /* the caller's reference */
}

static
BOOLEAN
TmStoreValidName(
    _In_ PCSTR Name,
    _In_ ULONG Length)
{
    ULONG i;

    if (Length == 0 || Length > 255 || (Length == 1 && Name[0] == '.') ||
        (Length == 2 && Name[0] == '.' && Name[1] == '.'))
    {
        return FALSE;
    }
    for (i = 0; i < Length; i++)
    {
        if (Name[i] == '/' || Name[i] == '\0')
        {
            return FALSE;
        }
    }
    return TRUE;
}

static
NTSTATUS
TmStoreApply(
    _In_ PUCHAR Index,
    _In_ ULONG IndexSize)
{
    PTM_STORE_HEADER Header = (PTM_STORE_HEADER)Index;
    PTMFS_DENTRY *Directories = NULL;
    PTMFS_INODE *Inodes = NULL;
    PULONG64 Blobs = NULL;
    ULONG Count = Header->EntryCount, Offset = sizeof(*Header), i;
    ULONG Loaded = 0, Skipped = 0, BlobCount = 0;
    LONG64 BootTime = TmStoreBootTime();
    ULONG64 MaxBlob = 0;
    PTMFS_DENTRY Root = TmfsGlobalSuperblock->Root;

    if (Count != 0)
    {
        Directories = ExAllocatePoolWithTag(PagedPool, Count * sizeof(PVOID), TM_STORE_TAG);
        Inodes = ExAllocatePoolWithTag(PagedPool, Count * sizeof(PVOID), TM_STORE_TAG);
        Blobs = ExAllocatePoolWithTag(PagedPool, Count * sizeof(ULONG64), TM_STORE_TAG);
        if (Directories == NULL || Inodes == NULL || Blobs == NULL)
        {
            if (Directories != NULL) ExFreePoolWithTag(Directories, TM_STORE_TAG);
            if (Inodes != NULL) ExFreePoolWithTag(Inodes, TM_STORE_TAG);
            if (Blobs != NULL) ExFreePoolWithTag(Blobs, TM_STORE_TAG);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(Directories, Count * sizeof(PVOID));
        RtlZeroMemory(Inodes, Count * sizeof(PVOID));
    }

    for (i = 0; i < Count; i++)
    {
        PTM_STORE_ENTRY Entry;
        PTMFS_DENTRY Parent, Existing, Dentry;
        PCHAR Name;
        PTMFS_INODE Inode = NULL;
        ULONG Type;

        if (IndexSize - Offset < sizeof(TM_STORE_ENTRY))
        {
            break;
        }
        Entry = (PTM_STORE_ENTRY)(Index + Offset);
        if (Entry->RecordSize < sizeof(*Entry) + Entry->NameLength + Entry->ExtraLength ||
            Entry->RecordSize > IndexSize - Offset || (Entry->RecordSize & 7) != 0)
        {
            DPRINT1("TMFS store: bad entry %lu, the rest of the index is ignored\n", i);
            break;
        }
        Offset += Entry->RecordSize;
        Name = (PCHAR)(Entry + 1);
        Type = Entry->Mode & TM_S_IFMT;

        if (Entry->Parent == TM_STORE_NONE)
        {
            Parent = Root;
        }
        else
        {
            Parent = (Entry->Parent < i) ? Directories[Entry->Parent] : NULL;
        }
        if (Parent == NULL || !TmStoreValidName(Name, Entry->NameLength))
        {
            Skipped++;
            continue;
        }
        if (Entry->Blob != 0)
        {
            Blobs[BlobCount++] = Entry->Blob;
            MaxBlob = max(MaxBlob, Entry->Blob);
        }

        Existing = TmfsLookupDentry(Parent, Name, Entry->NameLength);
        if (Existing != NULL && Type == TM_S_IFDIR && Existing->Inode->FileType == TMFS_FILE_DIRECTORY)
        {
            TmStoreSetAttributes(Existing->Inode, Entry, BootTime);
            Directories[i] = Existing;
            Loaded++;
            continue;
        }
        if (Existing != NULL)
        {
            BOOLEAN Removed = TmStoreRemoveExisting(Parent, Existing);

            TmfsDereferenceDentry(Existing);
            if (!Removed)
            {
                DPRINT1("TMFS store: '%.*s' exists and cannot be replaced\n", Entry->NameLength, Name);
                Skipped++;
                continue;
            }
        }

        switch (Type)
        {
            case TM_S_IFDIR:
                if (NT_SUCCESS(TmfsCreateDirectory(Parent, Name, Entry->NameLength, Entry->Mode & 07777, &Dentry)))
                {
                    TmStoreSetAttributes(Dentry->Inode, Entry, BootTime);
                    Directories[i] = Dentry;
                    Loaded++;
                }
                else
                {
                    Skipped++;
                }
                continue;

            case TM_S_IFREG:
                if (Entry->LinkTo != TM_STORE_NONE)
                {
                    PTMFS_INODE Target = (Entry->LinkTo < i) ? Inodes[Entry->LinkTo] : NULL;

                    Dentry = (Target != NULL) ? TmfsCreateDentry(Name, Entry->NameLength, Target, Parent) : NULL;
                    if (Dentry != NULL && NT_SUCCESS(TmfsAddDentry(Parent, Dentry)))
                    {
                        Target->Nlink++;
                        TmfsDereferenceDentry(Dentry);
                        Loaded++;
                    }
                    else
                    {
                        if (Dentry != NULL)
                        {
                            TmfsDestroyDentry(Dentry);
                        }
                        Skipped++;
                    }
                    continue;
                }
                /* Fall through */
            case TM_S_IFIFO:
            case TM_S_IFSOCK:
            case TM_S_IFCHR:
            case TM_S_IFBLK:
                if (!NT_SUCCESS(TmfsCreateFile(Parent, Name, Entry->NameLength, Entry->Mode & 07777, &Dentry)))
                {
                    Skipped++;
                    continue;
                }
                Inode = TmfsReferenceInode(Dentry->Inode);
                TmfsDereferenceDentry(Dentry);
                if (Type == TM_S_IFIFO)
                {
                    Inode->FileType = TMFS_FILE_FIFO;
                }
                else if (Type == TM_S_IFSOCK)
                {
                    Inode->FileType = TMFS_FILE_SOCKET;
                }
                else if (Type == TM_S_IFCHR || Type == TM_S_IFBLK)
                {
                    Inode->FileType = (Type == TM_S_IFCHR) ? TMFS_FILE_CHARDEV : TMFS_FILE_BLOCKDEV;
                    Inode->Rdev = Entry->Size;
                    Inode->DevType = (Type == TM_S_IFCHR) ? TmfsDevTypeFromRdev(Entry->Size) : TMFS_DEV_NODRIVER;
                }
                else if (Type == TM_S_IFREG)
                {
                    NTSTATUS Status = TmStoreLoadData(Inode, Entry);

                    if (!NT_SUCCESS(Status))
                    {
                        /* Keep the name, empty, and say so: better than losing it */
                        DPRINT1("TMFS store: data of '%.*s' not loaded (0x%lx), the file is empty\n",
                                Entry->NameLength, Name, Status);
                    }
                }
                break;

            case TM_S_IFLNK:
                if (Entry->ExtraLength == 0 || Entry->ExtraLength > 4095)
                {
                    Skipped++;
                    continue;
                }
                Inode = TmStoreMakeLink(Parent, Name, Entry->NameLength, Name + Entry->NameLength,
                                        Entry->ExtraLength);
                if (Inode == NULL)
                {
                    Skipped++;
                    continue;
                }
                break;

            default:
                Skipped++;
                continue;
        }
        TmStoreSetAttributes(Inode, Entry, BootTime);
        Inodes[i] = Inode;     /* keeps the reference until the end */
        Loaded++;
    }

    for (i = 0; i < Count; i++)
    {
        if (Directories[i] != NULL)
        {
            TmfsDereferenceDentry(Directories[i]);
        }
        if (Inodes[i] != NULL)
        {
            TmfsDereferenceInode(Inodes[i]);
        }
    }
    if (Directories != NULL)
    {
        ExFreePoolWithTag(Directories, TM_STORE_TAG);
        ExFreePoolWithTag(Inodes, TM_STORE_TAG);
    }

    TmStoreSortBlobs(Blobs, BlobCount);
    TmStoreBlobs = Blobs;
    TmStoreBlobCount = BlobCount;
    TmStoreNextBlob = max(Header->NextBlob, MaxBlob + 1);
    TmStoreSequence = Header->Sequence;
    DPRINT1("TMFS store: loaded %lu names from index %I64u (%lu skipped)\n", Loaded, Header->Sequence, Skipped);
    return STATUS_SUCCESS;
}

/* Find the store folder on a partition: \Device\HarddiskN\PartitionM\TimeOS-Linux */
static
BOOLEAN
TmStoreFind(VOID)
{
    ULONG Disk, Partition;

    for (Disk = 0; Disk < TM_STORE_MAX_DISKS; Disk++)
    {
        for (Partition = 1; Partition < TM_STORE_MAX_PARTITIONS; Partition++)
        {
            UNICODE_STRING Path;
            NTSTATUS Status;

            _snwprintf(TmStorePath, RTL_NUMBER_OF(TmStorePath) - 1, L"\\Device\\Harddisk%lu\\Partition%lu\\%s",
                       Disk, Partition, TM_STORE_FOLDER);
            TmStorePath[RTL_NUMBER_OF(TmStorePath) - 1] = L'\0';
            RtlInitUnicodeString(&Path, TmStorePath);
            Status = TmStoreOpen(NULL, &Path, FILE_LIST_DIRECTORY | FILE_TRAVERSE, FILE_OPEN, FILE_DIRECTORY_FILE,
                                 &TmStoreDirectory);
            if (NT_SUCCESS(Status))
            {
                return TRUE;
            }
            if (Status == STATUS_OBJECT_PATH_NOT_FOUND && Partition == 1)
            {
                /* Most likely no such disk */
                continue;
            }
        }
    }
    TmStorePath[0] = L'\0';
    return FALSE;
}

ULONG
TmfsStoreLoad(VOID)
{
    UNICODE_STRING DataName = RTL_CONSTANT_STRING(L"data");
    PUCHAR IndexA, IndexB, Index;
    ULONG SizeA, SizeB, Size;
    ULONG64 SequenceA, SequenceB;
    NTSTATUS Status;

    KeInitializeEvent(&TmStoreLock, SynchronizationEvent, TRUE);
    KeInitializeEvent(&TmStoreStopEvent, NotificationEvent, FALSE);
    if (TmfsGlobalSuperblock == NULL || TmfsGlobalSuperblock->Root == NULL)
    {
        return TMFS_STORE_NONE;
    }
    if (!TmStoreFind())
    {
        DPRINT1("TMFS store: no disk has a %S folder; the Linux root is kept in memory only\n", TM_STORE_FOLDER);
        return TMFS_STORE_NONE;
    }
    Status = TmStoreOpen(TmStoreDirectory, &DataName, FILE_LIST_DIRECTORY | FILE_TRAVERSE, FILE_OPEN_IF,
                         FILE_DIRECTORY_FILE, &TmStoreData);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS store: %S\\data cannot be opened (0x%lx); not used\n", TmStorePath, Status);
        ZwClose(TmStoreDirectory);
        TmStoreDirectory = NULL;
        return TMFS_STORE_NONE;
    }
    TmStoreActive = TRUE;

    SequenceA = TmStoreReadIndex(L"index.a", &IndexA, &SizeA);
    SequenceB = TmStoreReadIndex(L"index.b", &IndexB, &SizeB);
    Index = (SequenceA >= SequenceB) ? IndexA : IndexB;
    Size = (SequenceA >= SequenceB) ? SizeA : SizeB;
    if (Index == NULL)
    {
        DPRINT1("TMFS store: using %S; it holds no saved root yet\n", TmStorePath);
        TmStoreCleanPending = TRUE;
        return TMFS_STORE_EMPTY;
    }
    DPRINT1("TMFS store: using %S\n", TmStorePath);
    TmStoreAcquire();
    Status = TmStoreApply(Index, Size);
    TmStoreCleanPending = TRUE;
    TmStoreRelease();
    if (IndexA != NULL)
    {
        ExFreePoolWithTag(IndexA, TM_STORE_TAG);
    }
    if (IndexB != NULL)
    {
        ExFreePoolWithTag(IndexB, TM_STORE_TAG);
    }
    return NT_SUCCESS(Status) ? TMFS_STORE_LOADED : TMFS_STORE_EMPTY;
}

NTSTATUS
TmfsStoreFlush(VOID)
{
    NTSTATUS Status;

    if (!TmStoreActive)
    {
        return STATUS_SUCCESS;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }
    TmStoreAcquire();
    if (!TmStoreActive)
    {
        TmStoreRelease();
        return STATUS_SUCCESS;
    }
    if (TmStoreCleanPending)
    {
        TmStoreCleanPending = FALSE;
        TmStoreCleanOrphans();
    }
    Status = TmStoreSaveLocked();
    TmStoreRelease();
    if (!NT_SUCCESS(Status) && !TmStoreErrorLogged)
    {
        TmStoreErrorLogged = TRUE;
        DPRINT1("TMFS store: saving to %S failed: 0x%lx (logged once)\n", TmStorePath, Status);
    }
    return Status;
}

static
VOID
NTAPI
TmStoreThread(
    _In_ PVOID Context)
{
    LARGE_INTEGER Interval;

    UNREFERENCED_PARAMETER(Context);
    Interval.QuadPart = TM_STORE_INTERVAL;
    while (KeWaitForSingleObject(&TmStoreStopEvent, Executive, KernelMode, FALSE, &Interval) == STATUS_TIMEOUT)
    {
        TmfsStoreFlush();
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

VOID
TmfsStoreStart(VOID)
{
    HANDLE Thread;
    NTSTATUS Status;

    if (!TmStoreActive || TmStoreThreadObject != NULL)
    {
        return;
    }
    Status = PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, TmStoreThread, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS store: no writer thread (0x%lx); saved only by sync and at shutdown\n", Status);
        return;
    }
    ObReferenceObjectByHandle(Thread, SYNCHRONIZE, PsThreadType, KernelMode, &TmStoreThreadObject, NULL);
    ZwClose(Thread);
}

/* NT shutdown: save a last time, then stop writing. */
VOID
TmfsStoreShutdown(VOID)
{
    NTSTATUS Status;

    if (!TmStoreActive)
    {
        return;
    }
    KeSetEvent(&TmStoreStopEvent, IO_NO_INCREMENT, FALSE);
    Status = TmfsStoreFlush();
    DPRINT1("TMFS store: saved at shutdown: 0x%lx\n", Status);
    TmStoreAcquire();
    TmStoreActive = FALSE;
    TmStoreRelease();
}

#else /* !ENABLE_TM_PERSIST */

ULONG TmfsStoreLoad(VOID) { return TMFS_STORE_NONE; }
VOID TmfsStoreStart(VOID) { }
NTSTATUS TmfsStoreFlush(VOID) { return STATUS_SUCCESS; }
VOID TmfsStoreShutdown(VOID) { }

#endif /* ENABLE_TM_PERSIST */

/* Content of the boot image (copied at every boot): not saved unless changed. */
VOID
TmfsStoreMarkBootContent(
    _In_ PTMFS_DENTRY Dentry)
{
    if (Dentry != NULL && Dentry->Inode != NULL)
    {
        ExAcquireFastMutex(&Dentry->Inode->Lock);
        Dentry->Inode->StoreSkip = TRUE;
        Dentry->Inode->StoreDirty = FALSE;
        ExReleaseFastMutex(&Dentry->Inode->Lock);
    }
}
