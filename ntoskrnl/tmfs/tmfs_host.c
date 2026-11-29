/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmfs/tmfs_host.c
 * PURPOSE:         TMFS: the NT drives in the tree, as /Devices/Storage/<label>
 *                  (Layout E), with /mnt/<letter> links to them
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/host-drives.md. In short:
 *   - a drive's folders and files are TMFS entries marked Host. Looking up
 *     a name in a Host directory asks the drive (case-insensitively; the
 *     entry gets the name's real case), so the cache follows changes made
 *     from Windows; opening a Host directory lists the drive again;
 *   - a Host file's data is read into memory when it is first opened,
 *     written back when a writer's last reference closes (and on fsync),
 *     and dropped when nobody has it open. So exec, mmap, sendfile and
 *     the rest work as for any TMFS file. Files larger than
 *     TMFS_HOST_MAX_FILE give STATUS_FILE_TOO_LARGE (-EFBIG);
 *   - creating, removing and renaming in a Host directory is done on the
 *     drive first; what the drive cannot hold (symbolic and hard links,
 *     device nodes, FIFOs, sockets, modes, owners, extended attributes) is
 *     refused by the Linux personality (TmfsIsHost).
 * The NT path of an entry is made from the names up to its drive's root,
 * so a renamed folder needs no fix-ups.
 */

#include "tmfs.h"
#define NDEBUG
#include <debug.h>

#define TMFS_HOST_TAG       'oHmT'
#define TMFS_HOST_MAX_FILE  (256ULL * 1024 * 1024)
#define TMFS_HOST_PATH_MAX  4096    /* WCHARs */
#define TMFS_HOST_LIST_SIZE 65536
#define TMFS_HOST_RESCAN    (10LL * 10000000LL)  /* drives looked for again after 10 s */

static KEVENT TmfsHostLock;         /* signaled: free; loads and write-backs */
static BOOLEAN TmfsHostReady;
static ULONG TmfsHostListGeneration;
static LONG64 TmfsHostLastScan;
static PTMFS_DENTRY TmfsHostStorage; /* /Devices/Storage */
static PTMFS_DENTRY TmfsHostMnt;     /* /mnt */
static ULONG TmfsHostLetters;        /* bit n: drive 'A' + n has its folder */

static
VOID
TmfsHostAcquire(VOID)
{
    KeEnterCriticalRegion();
    KeWaitForSingleObject(&TmfsHostLock, Executive, KernelMode, FALSE, NULL);
}

static
VOID
TmfsHostRelease(VOID)
{
    KeSetEvent(&TmfsHostLock, IO_NO_INCREMENT, FALSE);
    KeLeaveCriticalRegion();
}

BOOLEAN
TmfsIsHost(
    _In_opt_ PTMFS_DENTRY Dentry)
{
    return (BOOLEAN)(Dentry != NULL && Dentry->Inode != NULL && Dentry->Inode->Host);
}

/* Seconds relative to boot (TMFS's inode times) for an NT time */
static
ULONG
TmfsHostTime(
    _In_ LARGE_INTEGER NtTime)
{
    LARGE_INTEGER Now;
    LONG64 BootUnix, Unix;

    KeQuerySystemTime(&Now);
    BootUnix = (LONG64)(((ULONG64)Now.QuadPart - KeQueryInterruptTime()) / 10000000ULL);
    Unix = NtTime.QuadPart / 10000000LL;
    return (ULONG)(LONG)max(min(Unix - BootUnix, 2147483647LL), -2147483647LL - 1);
}

static
VOID
TmfsHostSetAttributes(
    _Inout_ PTMFS_INODE Inode,
    _In_ ULONG Attributes,
    _In_ LARGE_INTEGER LastAccess,
    _In_ LARGE_INTEGER LastWrite,
    _In_ LARGE_INTEGER Change,
    _In_ LARGE_INTEGER EndOfFile)
{
    ExAcquireFastMutex(&Inode->Lock);
    /* As vfat shows a drive: 0755, read-only files without write bits */
    Inode->Mode = (Attributes & FILE_ATTRIBUTE_READONLY) && !(Attributes & FILE_ATTRIBUTE_DIRECTORY) ? 0555 : 0755;
    Inode->Atime = TmfsHostTime(LastAccess);
    Inode->Mtime = TmfsHostTime(LastWrite);
    Inode->Ctime = TmfsHostTime(Change.QuadPart != 0 ? Change : LastWrite);
    /* An open file's size is the cache's (it may have been written) */
    if (Inode->FileType == TMFS_FILE_REGULAR && Inode->HostOpens == 0 && EndOfFile.QuadPart >= 0)
    {
        Inode->Size = (ULONG)min((ULONG64)EndOfFile.QuadPart, 0xFFFFFFFFULL);
        Inode->HostSize = (ULONG64)EndOfFile.QuadPart;
    }
    ExReleaseFastMutex(&Inode->Lock);
}

/* The NT path of a Host entry: its drive root's path, then the names */
static
NTSTATUS
TmfsHostPath(
    _In_ PTMFS_DENTRY Dentry,
    _In_opt_ PCSTR ExtraName,
    _In_ ULONG ExtraLength,
    _Out_ PUNICODE_STRING Path)
{
    PTMFS_DENTRY Names[256];
    PTMFS_DENTRY Walk = Dentry;
    ULONG Count = 0, Used, i;
    PWCHAR Buffer;
    NTSTATUS Status;

    while (Walk != NULL && Walk->Inode != NULL && Walk->Inode->HostRootPath == NULL)
    {
        if (!Walk->Inode->Host || Count == RTL_NUMBER_OF(Names))
        {
            return STATUS_OBJECT_PATH_NOT_FOUND;
        }
        Names[Count++] = Walk;
        Walk = Walk->Parent;
    }
    if (Walk == NULL || Walk->Inode == NULL)
    {
        return STATUS_OBJECT_PATH_NOT_FOUND;
    }
    Buffer = ExAllocatePoolWithTag(PagedPool, TMFS_HOST_PATH_MAX * sizeof(WCHAR), TMFS_HOST_TAG);
    if (Buffer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Used = (ULONG)wcslen(Walk->Inode->HostRootPath);     /* "\??\C:" (no backslash) */
    RtlCopyMemory(Buffer, Walk->Inode->HostRootPath, Used * sizeof(WCHAR));
    for (i = Count + 1; i-- > 0;)
    {
        PCSTR Name = (i == 0) ? ExtraName : NULL;
        ULONG Length = (i == 0) ? ExtraLength : 0;
        ULONG Bytes = 0;

        if (i > 0)
        {
            Name = Names[i - 1]->Name;
            Length = Names[i - 1]->NameLength;
        }
        if (Name == NULL)
        {
            continue;
        }
        if (Used + 2 >= TMFS_HOST_PATH_MAX)
        {
            ExFreePoolWithTag(Buffer, TMFS_HOST_TAG);
            return STATUS_NAME_TOO_LONG;
        }
        Buffer[Used++] = L'\\';
        Status = RtlUTF8ToUnicodeN(Buffer + Used, (TMFS_HOST_PATH_MAX - Used - 1) * sizeof(WCHAR), &Bytes,
                                   Name, Length);
        if (!NT_SUCCESS(Status))
        {
            ExFreePoolWithTag(Buffer, TMFS_HOST_TAG);
            return STATUS_OBJECT_NAME_INVALID;
        }
        Used += Bytes / sizeof(WCHAR);
    }
    if (Count == 0 && ExtraName == NULL)
    {
        Buffer[Used++] = L'\\';     /* the root itself: "\??\C:\" */
    }
    Buffer[Used] = 0;
    Path->Buffer = Buffer;
    Path->Length = (USHORT)(Used * sizeof(WCHAR));
    Path->MaximumLength = (USHORT)((Used + 1) * sizeof(WCHAR));
    return STATUS_SUCCESS;
}

static
VOID
TmfsHostFreePath(
    _In_ PUNICODE_STRING Path)
{
    if (Path->Buffer != NULL)
    {
        ExFreePoolWithTag(Path->Buffer, TMFS_HOST_TAG);
        Path->Buffer = NULL;
    }
}

NTSTATUS
TmfsHostNtPath(
    _In_ PTMFS_DENTRY Dentry,
    _Out_ PUNICODE_STRING Path)
{
    NTSTATUS Status;

    Path->Buffer = NULL;
    Path->Length = Path->MaximumLength = 0;
    if (!TmfsIsHost(Dentry))
    {
        return STATUS_OBJECT_PATH_NOT_FOUND;
    }
    TmfsHostAcquire();
    Status = TmfsHostPath(Dentry, NULL, 0, Path);
    TmfsHostRelease();
    return Status;
}

VOID
TmfsHostNtPathFree(
    _Inout_ PUNICODE_STRING Path)
{
    TmfsHostFreePath(Path);
}

static
NTSTATUS
TmfsHostOpenPath(
    _In_ PUNICODE_STRING Path,
    _In_ ACCESS_MASK Access,
    _In_ ULONG Disposition,
    _In_ ULONG Options,
    _Out_ PHANDLE Handle)
{
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK IoStatus;

    InitializeObjectAttributes(&Attributes, Path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    return ZwCreateFile(Handle, Access | SYNCHRONIZE, &Attributes, &IoStatus, NULL, FILE_ATTRIBUTE_NORMAL,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, Disposition,
                        Options | FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_FOR_BACKUP_INTENT, NULL, 0);
}

/* Names no NT file system can hold: such a name is simply not there */
static
BOOLEAN
TmfsHostNameValid(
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
        UCHAR c = (UCHAR)Name[i];

        if (c < 32 || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' ||
            c == '>' || c == '|')
        {
            return FALSE;
        }
    }
    return TRUE;
}

/* A cache entry for a name the drive has. The result is referenced. */
static
PTMFS_DENTRY
TmfsHostCacheEntry(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCSTR Name,
    _In_ ULONG Length,
    _In_ ULONG Attributes,
    _In_ LARGE_INTEGER LastAccess,
    _In_ LARGE_INTEGER LastWrite,
    _In_ LARGE_INTEGER Change,
    _In_ LARGE_INTEGER EndOfFile)
{
    BOOLEAN Directory = (Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    PTMFS_DENTRY Dentry = TmfsLookupCachedDentry(Parent, (PCHAR)Name, Length);
    PTMFS_INODE Inode;

    if (Dentry != NULL &&
        (Dentry->Inode->FileType == TMFS_FILE_DIRECTORY) != Directory)
    {
        /* Replaced on the drive by the other kind: forget the old entry */
        TmfsRemoveDentry(Parent, Dentry);
        TmfsDereferenceDentry(Dentry);
        Dentry = NULL;
    }
    if (Dentry == NULL)
    {
        Inode = TmfsCreateInode(TmfsGlobalSuperblock, Directory ? TMFS_FILE_DIRECTORY : TMFS_FILE_REGULAR, 0755);
        if (Inode == NULL)
        {
            return NULL;
        }
        Inode->Host = TRUE;
        Dentry = TmfsCreateDentry((PCHAR)Name, Length, Inode, Parent);
        TmfsDereferenceInode(Inode);
        if (Dentry == NULL)
        {
            return NULL;
        }
        if (!NT_SUCCESS(TmfsAddDentry(Parent, Dentry)))
        {
            /* Another thread added it first */
            TmfsDestroyDentry(Dentry);
            Dentry = TmfsLookupCachedDentry(Parent, (PCHAR)Name, Length);
            if (Dentry == NULL)
            {
                return NULL;
            }
        }
    }
    TmfsHostSetAttributes(Dentry->Inode, Attributes, LastAccess, LastWrite, Change, EndOfFile);
    return Dentry;
}

/* Names in the drive's form (UTF-16) to UTF-8; FALSE if it does not fit */
static
BOOLEAN
TmfsHostUtf8(
    _In_reads_(Chars) PCWCH Name,
    _In_ ULONG Chars,
    _Out_writes_(256) PCHAR Utf8,
    _Out_ PULONG Length)
{
    ULONG Bytes = 0;

    if (!NT_SUCCESS(RtlUnicodeToUTF8N(Utf8, 255, &Bytes, Name, Chars * sizeof(WCHAR))) || Bytes == 0)
    {
        return FALSE;
    }
    Utf8[Bytes] = '\0';
    *Length = Bytes;
    return TRUE;
}

/*
 * Lookup of a name in a Host directory (TmfsLookupDentry, after the cache
 * was asked). The drive is asked every time, so changes made from Windows
 * show. Returns the entry (with the name's real case) referenced, or NULL.
 */
PTMFS_DENTRY
TmfsHostLookup(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCSTR Name,
    _In_ ULONG Length)
{
    UNICODE_STRING Path = { 0 }, Pattern, Found;
    OBJECT_ATTRIBUTES Attributes;
    FILE_NETWORK_OPEN_INFORMATION Exists;
    WCHAR Wide[256];
    ULONG Bytes = 0, Chars;
    HANDLE Directory;
    IO_STATUS_BLOCK IoStatus;
    PFILE_DIRECTORY_INFORMATION Info, Entry;
    PTMFS_DENTRY Result = NULL;
    BOOLEAN Restart = TRUE;
    CHAR Real[256];
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !TmfsHostNameValid(Name, Length) ||
        Parent->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        return NULL;
    }
    if (!NT_SUCCESS(RtlUTF8ToUnicodeN(Wide, sizeof(Wide) - sizeof(WCHAR), &Bytes, Name, Length)))
    {
        return NULL;
    }
    Pattern.Buffer = Wide;
    Pattern.Length = Pattern.MaximumLength = (USHORT)Bytes;

    /* Is it there? (the full path: reliable on every file system) */
    if (!NT_SUCCESS(TmfsHostPath(Parent, Name, Length, &Path)))
    {
        return NULL;
    }
    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwQueryFullAttributesFile(&Attributes, &Exists);
    TmfsHostFreePath(&Path);
    if (!NT_SUCCESS(Status))
    {
        /* Gone from the drive: gone from the cache */
        PTMFS_DENTRY Stale = TmfsLookupCachedDentry(Parent, (PCHAR)Name, Length);

        if (Stale != NULL)
        {
            if (Stale->MountCount == 0)
            {
                TmfsRemoveDentry(Parent, Stale);
            }
            TmfsDereferenceDentry(Stale);
        }
        return NULL;
    }

    /* Its name with the real case: from the directory, checked, since a
     * file system may not honour the name filter */
    RtlCopyMemory(Real, Name, Length);
    Real[Length] = '\0';
    Bytes = Length;
    if (NT_SUCCESS(TmfsHostPath(Parent, NULL, 0, &Path)))
    {
        Status = TmfsHostOpenPath(&Path, FILE_LIST_DIRECTORY, FILE_OPEN, FILE_DIRECTORY_FILE, &Directory);
        TmfsHostFreePath(&Path);
        Info = NT_SUCCESS(Status) ? ExAllocatePoolWithTag(PagedPool, TMFS_HOST_LIST_SIZE, TMFS_HOST_TAG) : NULL;
        if (Info != NULL)
        {
            BOOLEAN Done = FALSE;

            while (!Done && NT_SUCCESS(ZwQueryDirectoryFile(Directory, NULL, NULL, NULL, &IoStatus, Info,
                                                            TMFS_HOST_LIST_SIZE, FileDirectoryInformation, FALSE,
                                                            &Pattern, Restart)))
            {
                Restart = FALSE;
                for (Entry = Info; ; Entry = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)Entry + Entry->NextEntryOffset))
                {
                    Found.Buffer = Entry->FileName;
                    Found.Length = Found.MaximumLength = (USHORT)Entry->FileNameLength;
                    if (RtlEqualUnicodeString(&Found, &Pattern, TRUE))
                    {
                        Chars = Entry->FileNameLength / sizeof(WCHAR);
                        if (!TmfsHostUtf8(Entry->FileName, Chars, Real, &Bytes))
                        {
                            RtlCopyMemory(Real, Name, Length);
                            Real[Length] = '\0';
                            Bytes = Length;
                        }
                        Done = TRUE;
                        break;
                    }
                    if (Entry->NextEntryOffset == 0)
                    {
                        break;
                    }
                }
            }
            ExFreePoolWithTag(Info, TMFS_HOST_TAG);
        }
        if (NT_SUCCESS(Status))
        {
            ZwClose(Directory);
        }
    }
    Result = TmfsHostCacheEntry(Parent, Real, Bytes, Exists.FileAttributes, Exists.LastAccessTime,
                                Exists.LastWriteTime, Exists.ChangeTime, Exists.EndOfFile);
    return Result;
}

/* Opening a Host directory (readdir): list the drive again */
VOID
TmfsHostSyncDirectory(
    _In_ PTMFS_DENTRY Directory)
{
    UNICODE_STRING Path = { 0 };
    HANDLE Handle;
    IO_STATUS_BLOCK IoStatus;
    PFILE_DIRECTORY_INFORMATION Listing;
    BOOLEAN Restart = TRUE;
    ULONG Generation;
    PLIST_ENTRY Link;
    NTSTATUS Status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !TmfsIsHost(Directory) ||
        Directory->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        return;
    }
    if (!NT_SUCCESS(TmfsHostPath(Directory, NULL, 0, &Path)))
    {
        return;
    }
    Status = TmfsHostOpenPath(&Path, FILE_LIST_DIRECTORY, FILE_OPEN, FILE_DIRECTORY_FILE, &Handle);
    TmfsHostFreePath(&Path);
    if (!NT_SUCCESS(Status))
    {
        return;
    }
    Listing = ExAllocatePoolWithTag(PagedPool, TMFS_HOST_LIST_SIZE, TMFS_HOST_TAG);
    if (Listing == NULL)
    {
        ZwClose(Handle);
        return;
    }
    TmfsHostAcquire();
    Generation = ++TmfsHostListGeneration;
    while (NT_SUCCESS(ZwQueryDirectoryFile(Handle, NULL, NULL, NULL, &IoStatus, Listing, TMFS_HOST_LIST_SIZE,
                                           FileDirectoryInformation, FALSE, NULL, Restart)))
    {
        PFILE_DIRECTORY_INFORMATION Entry = Listing;

        Restart = FALSE;
        for (;;)
        {
            CHAR Name[256];
            ULONG Length;
            ULONG Chars = Entry->FileNameLength / sizeof(WCHAR);

            if (!(Chars == 1 && Entry->FileName[0] == L'.') &&
                !(Chars == 2 && Entry->FileName[0] == L'.' && Entry->FileName[1] == L'.') &&
                TmfsHostUtf8(Entry->FileName, Chars, Name, &Length))
            {
                PTMFS_DENTRY Child = TmfsHostCacheEntry(Directory, Name, Length, Entry->FileAttributes,
                                                        Entry->LastAccessTime, Entry->LastWriteTime,
                                                        Entry->ChangeTime, Entry->EndOfFile);

                if (Child != NULL)
                {
                    Child->Inode->HostSeen = Generation;
                    TmfsDereferenceDentry(Child);
                }
            }
            if (Entry->NextEntryOffset == 0)
            {
                break;
            }
            Entry = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)Entry + Entry->NextEntryOffset);
        }
    }
    ExFreePoolWithTag(Listing, TMFS_HOST_TAG);
    ZwClose(Handle);

    /* Entries the drive no longer has (deleted from Windows) */
    for (;;)
    {
        PTMFS_DENTRY Stale = NULL;

        ExAcquireFastMutex(&Directory->Lock);
        for (Link = Directory->Children.Flink; Link != &Directory->Children; Link = Link->Flink)
        {
            PTMFS_DENTRY Child = CONTAINING_RECORD(Link, TMFS_DENTRY, Sibling);

            if (Child->Inode->Host && Child->Inode->HostSeen != Generation && Child->MountCount == 0)
            {
                Stale = TmfsReferenceDentry(Child);
                break;
            }
        }
        ExReleaseFastMutex(&Directory->Lock);
        if (Stale == NULL)
        {
            break;
        }
        TmfsRemoveDentry(Directory, Stale);
        TmfsDereferenceDentry(Stale);
    }
    TmfsHostRelease();
}

/* Read a Host file's data into the inode (first opener) */
static
NTSTATUS
TmfsHostLoad(
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_INODE Inode = Dentry->Inode;
    UNICODE_STRING Path = { 0 };
    FILE_STANDARD_INFORMATION Info;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset;
    HANDLE Handle;
    PUCHAR Data;
    ULONG Size;
    NTSTATUS Status;

    Status = TmfsHostPath(Dentry, NULL, 0, &Path);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Status = TmfsHostOpenPath(&Path, FILE_READ_DATA, FILE_OPEN, FILE_NON_DIRECTORY_FILE, &Handle);
    TmfsHostFreePath(&Path);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Status = ZwQueryInformationFile(Handle, &IoStatus, &Info, sizeof(Info), FileStandardInformation);
    if (NT_SUCCESS(Status) && (ULONG64)Info.EndOfFile.QuadPart > TMFS_HOST_MAX_FILE)
    {
        Status = STATUS_FILE_TOO_LARGE;
    }
    if (!NT_SUCCESS(Status))
    {
        ZwClose(Handle);
        return Status;
    }
    Size = Info.EndOfFile.LowPart;
    Data = ExAllocatePoolWithTag(NonPagedPool, Size + 1, 'DfmT');
    if (Data == NULL)
    {
        ZwClose(Handle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Offset.QuadPart = 0;
    Status = (Size == 0) ? STATUS_SUCCESS :
             ZwReadFile(Handle, NULL, NULL, NULL, &IoStatus, Data, Size, &Offset, NULL);
    ZwClose(Handle);
    if (NT_SUCCESS(Status) && Size != 0 && IoStatus.Information != Size)
    {
        Status = STATUS_END_OF_FILE;
    }
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Data, 'DfmT');
        return Status;
    }
    ExAcquireFastMutex(&Inode->Lock);
    if (Inode->Data != NULL && Inode->Section == NULL)
    {
        ExFreePoolWithTag(Inode->Data, 'DfmT');
    }
    Inode->Data = Data;
    Inode->Size = Size;
    Inode->DataSize = Size;
    Inode->DataCapacity = Size + 1;
    Inode->StoreDirty = FALSE;
    Inode->HostSize = Size;
    ExReleaseFastMutex(&Inode->Lock);
    return STATUS_SUCCESS;
}

/* Write a Host file's data back to the drive (lock held) */
static
NTSTATUS
TmfsHostWriteBack(
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_INODE Inode = Dentry->Inode;
    UNICODE_STRING Path = { 0 };
    FILE_END_OF_FILE_INFORMATION End;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset;
    HANDLE Handle;
    PUCHAR Chunk;
    NTSTATUS Status;

    Status = TmfsHostPath(Dentry, NULL, 0, &Path);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Status = TmfsHostOpenPath(&Path, FILE_WRITE_DATA, FILE_OPEN_IF, FILE_NON_DIRECTORY_FILE, &Handle);
    TmfsHostFreePath(&Path);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Chunk = ExAllocatePoolWithTag(PagedPool, 65536, TMFS_HOST_TAG);
    if (Chunk == NULL)
    {
        ZwClose(Handle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    /* Marked clean first: a write while this runs marks it dirty again */
    Inode->StoreDirty = FALSE;
    Offset.QuadPart = 0;
    for (;;)
    {
        ULONG Length = 0;

        ExAcquireFastMutex(&Inode->Lock);
        if ((ULONG64)Offset.QuadPart < Inode->Size && Inode->Data != NULL)
        {
            Length = (ULONG)min(65536ULL, Inode->Size - (ULONG64)Offset.QuadPart);
            RtlCopyMemory(Chunk, (PUCHAR)Inode->Data + Offset.QuadPart, Length);
        }
        ExReleaseFastMutex(&Inode->Lock);
        if (Length == 0)
        {
            break;
        }
        Status = ZwWriteFile(Handle, NULL, NULL, NULL, &IoStatus, Chunk, Length, &Offset, NULL);
        if (!NT_SUCCESS(Status))
        {
            break;
        }
        Offset.QuadPart += Length;
    }
    if (NT_SUCCESS(Status))
    {
        End.EndOfFile = Offset;
        Status = ZwSetInformationFile(Handle, &IoStatus, &End, sizeof(End), FileEndOfFileInformation);
    }
    if (NT_SUCCESS(Status))
    {
        Status = ZwFlushBuffersFile(Handle, &IoStatus);
    }
    ZwClose(Handle);
    ExFreePoolWithTag(Chunk, TMFS_HOST_TAG);
    if (!NT_SUCCESS(Status))
    {
        Inode->StoreDirty = TRUE;
        DPRINT1("TMFS host: writing '%s' back failed: 0x%lx\n", Dentry->Name, Status);
    }
    return Status;
}

/* TmfsOpenFile of a Host regular file */
NTSTATUS
TmfsHostOpen(
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_INODE Inode = Dentry->Inode;
    NTSTATUS Status = STATUS_SUCCESS;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }
    TmfsHostAcquire();
    if (Inode->HostOpens == 0)
    {
        Status = TmfsHostLoad(Dentry);
    }
    if (NT_SUCCESS(Status))
    {
        Inode->HostOpens++;
    }
    TmfsHostRelease();
    return Status;
}

/* fsync of a Host file, or a writer's last close */
NTSTATUS
TmfsHostSync(
    _In_ PTMFS_DENTRY Dentry)
{
    NTSTATUS Status = STATUS_SUCCESS;

    if (!TmfsIsHost(Dentry) || Dentry->Inode->FileType != TMFS_FILE_REGULAR)
    {
        return STATUS_SUCCESS;
    }
    TmfsHostAcquire();
    if (Dentry->Inode->StoreDirty && Dentry->Parent != NULL)
    {
        Status = TmfsHostWriteBack(Dentry);
    }
    TmfsHostRelease();
    return Status;
}

/* TmfsCloseFile of a Host regular file: write back, drop the data with the last opener */
VOID
TmfsHostClose(
    _In_ PTMFS_FILE File)
{
    PTMFS_INODE Inode = File->Inode;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return;
    }
    TmfsHostAcquire();
    if (Inode->StoreDirty && File->Dentry != NULL && File->Dentry->Parent != NULL)
    {
        TmfsHostWriteBack(File->Dentry);
    }
    if (Inode->HostOpens != 0 && --Inode->HostOpens == 0)
    {
        ExAcquireFastMutex(&Inode->Lock);
        if (Inode->Section == NULL && Inode->Data != NULL && !Inode->StoreDirty)
        {
            ExFreePoolWithTag(Inode->Data, 'DfmT');
            Inode->Data = NULL;
            Inode->DataSize = 0;
            Inode->DataCapacity = 0;
        }
        ExReleaseFastMutex(&Inode->Lock);
    }
    TmfsHostRelease();
}

/* Create a file or directory on the drive (before the cache entry) */
NTSTATUS
TmfsHostCreate(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCSTR Name,
    _In_ ULONG Length,
    _In_ BOOLEAN Directory)
{
    UNICODE_STRING Path = { 0 };
    HANDLE Handle;
    NTSTATUS Status;

    if (!TmfsHostNameValid(Name, Length))
    {
        return STATUS_OBJECT_NAME_INVALID;
    }
    Status = TmfsHostPath(Parent, Name, Length, &Path);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Status = TmfsHostOpenPath(&Path, Directory ? FILE_LIST_DIRECTORY : FILE_WRITE_DATA, FILE_CREATE,
                              Directory ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE, &Handle);
    TmfsHostFreePath(&Path);
    if (NT_SUCCESS(Status))
    {
        ZwClose(Handle);
    }
    return Status;
}

/* Delete a file or (empty) directory on the drive */
NTSTATUS
TmfsHostRemove(
    _In_ PTMFS_DENTRY Child)
{
    UNICODE_STRING Path = { 0 };
    FILE_DISPOSITION_INFORMATION Disposition = { TRUE };
    IO_STATUS_BLOCK IoStatus;
    HANDLE Handle;
    BOOLEAN Directory = (Child->Inode->FileType == TMFS_FILE_DIRECTORY);
    NTSTATUS Status;

    Status = TmfsHostPath(Child, NULL, 0, &Path);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Status = TmfsHostOpenPath(&Path, DELETE, FILE_OPEN, Directory ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE,
                              &Handle);
    TmfsHostFreePath(&Path);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Status = ZwSetInformationFile(Handle, &IoStatus, &Disposition, sizeof(Disposition),
                                  FileDispositionInformation);
    ZwClose(Handle);
    return Status;
}

/* Rename on the drive; both places must be on one drive (else -EXDEV) */
NTSTATUS
TmfsHostRename(
    _In_ PTMFS_DENTRY Child,
    _In_ PTMFS_DENTRY NewParent,
    _In_ PCSTR NewName,
    _In_ ULONG NewLength)
{
    UNICODE_STRING From = { 0 }, To = { 0 };
    PFILE_RENAME_INFORMATION Rename;
    IO_STATUS_BLOCK IoStatus;
    HANDLE Handle;
    NTSTATUS Status;

    if (!TmfsIsHost(NewParent))
    {
        return STATUS_NOT_SAME_DEVICE;
    }
    if (!TmfsHostNameValid(NewName, NewLength))
    {
        return STATUS_OBJECT_NAME_INVALID;
    }
    Status = TmfsHostPath(Child, NULL, 0, &From);
    if (NT_SUCCESS(Status))
    {
        Status = TmfsHostPath(NewParent, NewName, NewLength, &To);
    }
    if (!NT_SUCCESS(Status))
    {
        TmfsHostFreePath(&From);
        return Status;
    }
    Rename = ExAllocatePoolWithTag(PagedPool, sizeof(FILE_RENAME_INFORMATION) + To.Length, TMFS_HOST_TAG);
    if (Rename == NULL)
    {
        TmfsHostFreePath(&From);
        TmfsHostFreePath(&To);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Status = TmfsHostOpenPath(&From, DELETE, FILE_OPEN, 0, &Handle);
    if (NT_SUCCESS(Status))
    {
        RtlZeroMemory(Rename, sizeof(FILE_RENAME_INFORMATION));
        Rename->ReplaceIfExists = TRUE;
        Rename->FileNameLength = To.Length;
        RtlCopyMemory(Rename->FileName, To.Buffer, To.Length);
        Status = ZwSetInformationFile(Handle, &IoStatus, Rename, sizeof(FILE_RENAME_INFORMATION) + To.Length,
                                      FileRenameInformation);
        ZwClose(Handle);
    }
    ExFreePoolWithTag(Rename, TMFS_HOST_TAG);
    TmfsHostFreePath(&From);
    TmfsHostFreePath(&To);
    return Status;
}

/* utimensat on a Host entry: the drive's times (Unix seconds; -1: leave) */
NTSTATUS
TmfsHostSetTimes(
    _In_ PTMFS_DENTRY Dentry,
    _In_ LONG64 AccessUnix,
    _In_ LONG64 WriteUnix)
{
    UNICODE_STRING Path = { 0 };
    FILE_BASIC_INFORMATION Basic;
    IO_STATUS_BLOCK IoStatus;
    HANDLE Handle;
    NTSTATUS Status;

    Status = TmfsHostPath(Dentry, NULL, 0, &Path);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Status = TmfsHostOpenPath(&Path, FILE_WRITE_ATTRIBUTES, FILE_OPEN, 0, &Handle);
    TmfsHostFreePath(&Path);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    RtlZeroMemory(&Basic, sizeof(Basic));       /* 0: unchanged */
    if (AccessUnix != -1)
    {
        Basic.LastAccessTime.QuadPart = (AccessUnix + 11644473600LL) * 10000000LL;
    }
    if (WriteUnix != -1)
    {
        Basic.LastWriteTime.QuadPart = (WriteUnix + 11644473600LL) * 10000000LL;
    }
    Status = ZwSetInformationFile(Handle, &IoStatus, &Basic, sizeof(Basic), FileBasicInformation);
    ZwClose(Handle);
    return Status;
}

/* ------------------------------------------------------------- drives */

static
PTMFS_DENTRY
TmfsHostDirectory(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCSTR Name)
{
    PTMFS_DENTRY Dentry = TmfsLookupCachedDentry(Parent, (PCHAR)Name, (ULONG)strlen(Name));

    if (Dentry == NULL && !NT_SUCCESS(TmfsCreateDirectory(Parent, (PCHAR)Name, (ULONG)strlen(Name), 0755, &Dentry)))
    {
        return NULL;
    }
    return Dentry;
}

/* A folder name for a drive: its label, else "Drive-X"; "/" not allowed */
static
VOID
TmfsHostDriveName(
    _In_ WCHAR Letter,
    _In_ HANDLE Root,
    _Out_writes_(64) PCHAR Name)
{
    UCHAR Buffer[sizeof(FILE_FS_VOLUME_INFORMATION) + 64 * sizeof(WCHAR)];
    PFILE_FS_VOLUME_INFORMATION Volume = (PVOID)Buffer;
    IO_STATUS_BLOCK IoStatus;
    ULONG Length = 0, i;

    if (NT_SUCCESS(ZwQueryVolumeInformationFile(Root, &IoStatus, Volume, sizeof(Buffer), FileFsVolumeInformation)) &&
        Volume->VolumeLabelLength != 0 &&
        TmfsHostUtf8(Volume->VolumeLabel, min(Volume->VolumeLabelLength / sizeof(WCHAR), 60UL), Name, &Length))
    {
        for (i = 0; i < Length; i++)
        {
            if (Name[i] == '/' || (UCHAR)Name[i] < 32)
            {
                Name[i] = '-';
            }
        }
        /* Trailing blanks of FAT labels */
        while (Length > 0 && Name[Length - 1] == ' ')
        {
            Name[--Length] = '\0';
        }
        if (Length != 0)
        {
            return;
        }
    }
    _snprintf(Name, 64, "Drive-%c", (CHAR)Letter);
}

/*
 * Make /Devices/Storage/<name> for every drive letter that has a file
 * system, and /mnt/<letter> links to them. Done at boot and again (at most
 * every TMFS_HOST_RESCAN) when a name is not found in /mnt or
 * /Devices/Storage, so drives that come later appear too.
 */
VOID
TmfsHostScanDrives(VOID)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMFS_DENTRY Devices;
    WCHAR Letter;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Superblock == NULL || Superblock->Root == NULL)
    {
        return;
    }
    if (!TmfsHostReady)
    {
        KeInitializeEvent(&TmfsHostLock, SynchronizationEvent, TRUE);
        TmfsHostReady = TRUE;
    }
    TmfsHostLastScan = (LONG64)KeQueryInterruptTime();
    if (TmfsHostStorage == NULL)
    {
        Devices = TmfsLookupCachedDentry(Superblock->Root, "Devices", 7);
        if (Devices != NULL)
        {
            TmfsHostStorage = TmfsHostDirectory(Devices, "Storage");
            TmfsDereferenceDentry(Devices);
        }
        TmfsHostMnt = TmfsHostDirectory(Superblock->Root, "mnt");
        if (TmfsHostStorage == NULL || TmfsHostMnt == NULL)
        {
            return;
        }
        TmfsHostStorage->Inode->HostDrives = TRUE;
        TmfsHostMnt->Inode->HostDrives = TRUE;
    }
    for (Letter = L'A'; Letter <= L'Z'; Letter++)
    {
        WCHAR RootText[8] = { L'\\', L'?', L'?', L'\\', Letter, L':', L'\\', 0 };
        CHAR Name[64], LinkName[2] = { (CHAR)(Letter - L'A' + 'a'), 0 }, Target[96];
        UNICODE_STRING RootPath;
        HANDLE Root;
        PTMFS_DENTRY Drive, Link;
        PTMFS_INODE Inode;
        PWCHAR RootCopy;

        if (TmfsHostLetters & (1UL << (Letter - L'A')))
        {
            continue;       /* already there */
        }
        RtlInitUnicodeString(&RootPath, RootText);
        if (!NT_SUCCESS(TmfsHostOpenPath(&RootPath, FILE_LIST_DIRECTORY, FILE_OPEN, FILE_DIRECTORY_FILE, &Root)))
        {
            continue;       /* no drive, or no medium */
        }
        TmfsHostDriveName(Letter, Root, Name);
        ZwClose(Root);
        Drive = TmfsLookupCachedDentry(TmfsHostStorage, Name, (ULONG)strlen(Name));
        if (Drive != NULL)
        {
            /* Two drives with one label: the second gets its letter */
            TmfsDereferenceDentry(Drive);
            _snprintf(Name + strlen(Name), 64 - strlen(Name), "-%c", (CHAR)Letter);
        }
        RootCopy = ExAllocatePoolWithTag(NonPagedPool, sizeof(RootText), TMFS_HOST_TAG);
        if (RootCopy == NULL || !NT_SUCCESS(TmfsCreateDirectory(TmfsHostStorage, Name, (ULONG)strlen(Name), 0755,
                                                                 &Drive)))
        {
            if (RootCopy != NULL) ExFreePoolWithTag(RootCopy, TMFS_HOST_TAG);
            continue;
        }
        RtlCopyMemory(RootCopy, RootText, sizeof(RootText));
        RootCopy[6] = 0;    /* "\??\X:": names are added with a backslash */
        Drive->Inode->HostRootPath = RootCopy;
        Drive->Inode->Host = TRUE;
        TmfsDereferenceDentry(Drive);
        TmfsHostLetters |= 1UL << (Letter - L'A');

        /* /mnt/x -> /Devices/Storage/<name>, made at every boot (a saved
         * one from an earlier boot is replaced; this one is not saved) */
        Link = TmfsLookupCachedDentry(TmfsHostMnt, LinkName, 1);
        if (Link != NULL)
        {
            if (Link->Inode->FileType == TMFS_FILE_SYMLINK)
            {
                TmfsUnlinkFile(TmfsHostMnt, Link);
            }
            TmfsDereferenceDentry(Link);
        }
        _snprintf(Target, sizeof(Target), "/Devices/Storage/%s", Name);
        Inode = TmfsCreateInode(Superblock, TMFS_FILE_SYMLINK, 0777);
        if (Inode != NULL)
        {
            SIZE_T Length = strlen(Target);

            Inode->StoreSkip = TRUE;
            Inode->Data = ExAllocatePoolWithTag(NonPagedPool, Length + 1, 'DfmT');
            if (Inode->Data != NULL)
            {
                RtlCopyMemory(Inode->Data, Target, Length + 1);
                Inode->Size = (ULONG)Length;
                Link = TmfsCreateDentry(LinkName, 1, Inode, TmfsHostMnt);
                if (Link != NULL && !NT_SUCCESS(TmfsAddDentry(TmfsHostMnt, Link)))
                {
                    TmfsDestroyDentry(Link);
                    Link = NULL;
                }
                if (Link != NULL)
                {
                    TmfsDereferenceDentry(Link);
                }
            }
            TmfsDereferenceInode(Inode);
        }
        DPRINT1("TMFS host: drive %c: is /Devices/Storage/%s (/mnt/%s)\n", (CHAR)Letter, Name, LinkName);
    }
}

/* A name was not found in /mnt or /Devices/Storage: maybe a new drive */
VOID
TmfsHostMissedDrive(VOID)
{
    if ((LONG64)KeQueryInterruptTime() - TmfsHostLastScan >= TMFS_HOST_RESCAN)
    {
        TmfsHostScanDrives();
    }
}

/* For statfs: the file system of a Host entry's drive */
ULONG
TmfsHostFsMagic(
    _In_ PTMFS_DENTRY Dentry)
{
    UCHAR Buffer[sizeof(FILE_FS_ATTRIBUTE_INFORMATION) + 32 * sizeof(WCHAR)];
    PFILE_FS_ATTRIBUTE_INFORMATION Attributes = (PVOID)Buffer;
    UNICODE_STRING Path = { 0 };
    IO_STATUS_BLOCK IoStatus;
    HANDLE Handle;
    ULONG Magic = 0x4d44;   /* MSDOS_SUPER_MAGIC (FAT) */

    if (!NT_SUCCESS(TmfsHostPath(Dentry, NULL, 0, &Path)))
    {
        return Magic;
    }
    if (NT_SUCCESS(TmfsHostOpenPath(&Path, FILE_READ_ATTRIBUTES, FILE_OPEN, 0, &Handle)))
    {
        if (NT_SUCCESS(ZwQueryVolumeInformationFile(Handle, &IoStatus, Attributes, sizeof(Buffer),
                                                    FileFsAttributeInformation)))
        {
            ULONG Chars = Attributes->FileSystemNameLength / sizeof(WCHAR);

            if (Chars == 4 && _wcsnicmp(Attributes->FileSystemName, L"NTFS", 4) == 0)
            {
                Magic = 0x5346544e;     /* NTFS_SB_MAGIC */
            }
            else if (Chars == 5 && _wcsnicmp(Attributes->FileSystemName, L"exFAT", 5) == 0)
            {
                Magic = 0x2011BAB0;     /* EXFAT_SUPER_MAGIC */
            }
            else if (Chars == 4 && _wcsnicmp(Attributes->FileSystemName, L"CDFS", 4) == 0)
            {
                Magic = 0x9660;         /* ISOFS_SUPER_MAGIC */
            }
            else if (Chars == 3 && _wcsnicmp(Attributes->FileSystemName, L"UDF", 3) == 0)
            {
                Magic = 0x15013346;     /* UDF_SUPER_MAGIC */
            }
        }
        ZwClose(Handle);
    }
    TmfsHostFreePath(&Path);
    return Magic;
}
