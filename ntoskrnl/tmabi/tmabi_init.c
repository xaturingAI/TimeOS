/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_init.c
 * PURPOSE:         TimeOS init: seed the Dinit service directory, put the
 *                  staged Linux programs in the in-memory root, start Dinit
 *                  as a Linux-personality process at boot, and let Dinit
 *                  order the start of the NT session (/dev/tminit)
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/dinit-init.md
 *
 * The start code runs once, on the Phase 1 initialization thread, in the
 * System process. The /dev/tminit handlers run in the calling Linux process.
 * Nothing in this file is fatal to the boot: every failure is logged and the
 * NT session is started with or without Dinit.
 */

#include <ntoskrnl.h>
#include "tmfs/tmfs.h"
#include "tmabi/tmcpio_core.h"

#define NDEBUG
#include <debug.h>

typedef struct _TM_INIT_SERVICE_FILE
{
    PCSTR Name;
    PCSTR Text;
} TM_INIT_SERVICE_FILE;

#include <reactos/tm_dinit_services.h>

VOID
NTAPI
TmLinuxInetSeedEtc(VOID);

/* Staging location in the boot image, see boot/tminit/CMakeLists.txt */
#define TM_INIT_STAGE_NT_PATH       L"\\SystemRoot\\TimeOS\\linux"
#define TM_INIT_DINIT_NT_PATH       TM_INIT_STAGE_NT_PATH L"\\sbin\\dinit"

/*
 * --system: act as the system service manager although the NT process id is
 * not 1 (control socket at the system path, system service directories).
 * The service directory is given explicitly so the seeded one is the only one.
 */
#define TM_INIT_DINIT_COMMAND_LINE  L"dinit --system --services-dir /etc/dinit.d"

#define TM_INIT_TAG                 'iImT'

/* Staged Linux programs, copied into the in-memory root at boot */
#define TM_INIT_MAX_PROGRAM_SIZE    (64 * 1024 * 1024)

/* TM_INIT_MODE=DINIT: how long Dinit gets to ask for the NT session before
 * the kernel starts it anyway */
#define TM_INIT_NT_SESSION_WAIT_SECONDS 30

/*
 * NT session state, reported by /dev/tminit as "nt-session <state>\n".
 * "exited" is reported instead of "running" once the process has ended.
 */
#define TM_NT_SESSION_IDLE          0   /* not started, nobody asked */
#define TM_NT_SESSION_REQUESTED     1   /* Dinit asked, the kernel is starting it */
#define TM_NT_SESSION_RUNNING       2   /* smss.exe was created */

static KEVENT TmInitNtSessionRequest;
static BOOLEAN TmInitStateReady;
static LONG TmInitNtSessionState = TM_NT_SESSION_IDLE;
static PEPROCESS TmInitNtSessionProcess;
static BOOLEAN TmInitDinitStarted;
BOOLEAN TmInitNoGuiBoot;

static
VOID
TmInitPrepareState(VOID)
{
    if (!TmInitStateReady)
    {
        KeInitializeEvent(&TmInitNtSessionRequest, NotificationEvent, FALSE);
        TmInitStateReady = TRUE;
    }
}

NTSYSAPI
NTSTATUS
NTAPI
ZwCreateUserProcess(
    _Out_ PHANDLE ProcessHandle,
    _Out_ PHANDLE ThreadHandle,
    _In_ ACCESS_MASK ProcessDesiredAccess,
    _In_ ACCESS_MASK ThreadDesiredAccess,
    _In_opt_ POBJECT_ATTRIBUTES ProcessObjectAttributes,
    _In_opt_ POBJECT_ATTRIBUTES ThreadObjectAttributes,
    _In_ ULONG ProcessFlags,
    _In_ ULONG ThreadFlags,
    _In_opt_ PRTL_USER_PROCESS_PARAMETERS ProcessParameters,
    _Inout_ PPS_CREATE_INFO CreateInfo,
    _In_opt_ PPS_ATTRIBUTE_LIST AttributeList);

static
VOID
TmInitLinkSystemRoot(VOID)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGlobalSuperblock;
    PCWSTR Root = SharedUserData->NtSystemRoot;
    PTMFS_DENTRY System = NULL;
    CHAR Target[128];
    ULONG i, Used;

    if (Superblock == NULL || Superblock->Root == NULL || Root[0] == 0 || Root[1] != L':')
    {
        return;
    }
    Used = (ULONG)_snprintf(Target, sizeof(Target), "/mnt/%c", (CHAR)(Root[0] | 0x20));
    for (i = 2; Root[i] != 0 && Used + 1 < sizeof(Target); i++)
    {
        Target[Used++] = (Root[i] == L'\\') ? '/' : (CHAR)Root[i];
    }
    Target[Used] = 0;
    if (!NT_SUCCESS(TmfsLookupPathAnsi(Superblock->Root, "/System", 0, &System)) &&
        !NT_SUCCESS(TmfsCreateDirectory(Superblock->Root, "System", 6, 0755, &System)))
    {
        return;
    }
    TmfsSysLink(System, "NT", Target);
    TmfsDereferenceDentry(System);
    DPRINT1("TMINIT: /System/NT -> %s\n", Target);
}

/*
 * TmInitSeedServiceDirectory
 *
 * Create /etc/dinit.d in the in-memory root and write the service
 * descriptions that were compiled in from boot/tminit/dinit.d.
 */
static
NTSTATUS
TmInitSeedServiceDirectory(VOID)
{
    UNICODE_STRING EtcPath = RTL_CONSTANT_STRING(L"/etc");
    PTMFS_SUPERBLOCK Superblock = TmfsGlobalSuperblock;
    PTMFS_DENTRY EtcDir, ServiceDir, FileDentry;
    PTMFS_FILE File;
    NTSTATUS Status;
    ULONG i, Written, Length, Seeded = 0;

    if (Superblock == NULL || Superblock->Root == NULL)
    {
        return STATUS_DEVICE_NOT_READY;
    }

    Status = TmfsLookupPath(Superblock->Root, &EtcPath, &EtcDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMINIT: /etc not found in TMFS: 0x%lx\n", Status);
        return Status;
    }

    Status = TmfsCreateDirectory(EtcDir, "dinit.d", 7, 0755, &ServiceDir);
    TmfsDereferenceDentry(EtcDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMINIT: cannot create /etc/dinit.d: 0x%lx\n", Status);
        return Status;
    }

    for (i = 0; i < RTL_NUMBER_OF(TmInitServiceFiles); i++)
    {
        PCSTR Name = TmInitServiceFiles[i].Name;
        PCSTR Text = TmInitServiceFiles[i].Text;

        Status = TmfsCreateFile(ServiceDir, (PCHAR)Name, (ULONG)strlen(Name), 0644, &FileDentry);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMINIT: cannot create /etc/dinit.d/%s: 0x%lx\n", Name, Status);
            break;
        }

        Status = TmfsOpenFile(FileDentry, 1 /* O_WRONLY */, &File);
        if (NT_SUCCESS(Status))
        {
            Length = (ULONG)strlen(Text);
            Written = 0;
            Status = TmfsWriteFile(File, (PVOID)Text, Length, &Written);
            if (NT_SUCCESS(Status) && Written != Length)
            {
                Status = STATUS_DISK_FULL;
            }
            TmfsCloseFile(File);
        }
        if (NT_SUCCESS(Status))
        {
            TmfsStoreMarkBootContent(FileDentry);
        }
        TmfsDereferenceDentry(FileDentry);

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMINIT: cannot write /etc/dinit.d/%s: 0x%lx\n", Name, Status);
            break;
        }
        Seeded++;
    }

    TmfsDereferenceDentry(ServiceDir);

    DPRINT1("TMINIT: seeded /etc/dinit.d with %lu of %lu service files\n",
            Seeded, (ULONG)RTL_NUMBER_OF(TmInitServiceFiles));
    return Status;
}

/*
 * TmInitCopyProgram
 *
 * Copy one file from an open NT directory into a TMFS directory, mode 0755.
 */
static
NTSTATUS
TmInitCopyProgram(
    _In_ HANDLE NtDirectory,
    _In_ PUNICODE_STRING NtName,
    _In_ PTMFS_DENTRY LinuxDirectory,
    _In_ PCSTR LinuxName)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    FILE_STANDARD_INFORMATION Info;
    HANDLE FileHandle;
    PTMFS_DENTRY Dentry;
    PTMFS_FILE File;
    PVOID Buffer;
    ULONG Size, Written = 0;
    NTSTATUS Status;

    InitializeObjectAttributes(&ObjectAttributes,
                               NtName,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NtDirectory,
                               NULL);
    Status = ZwOpenFile(&FileHandle,
                        FILE_READ_DATA | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatus,
                        FILE_SHARE_READ,
                        FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = ZwQueryInformationFile(FileHandle, &IoStatus, &Info, sizeof(Info),
                                    FileStandardInformation);
    if (NT_SUCCESS(Status) &&
        (Info.EndOfFile.QuadPart <= 0 || Info.EndOfFile.QuadPart > TM_INIT_MAX_PROGRAM_SIZE))
    {
        Status = STATUS_FILE_TOO_LARGE;
    }
    if (!NT_SUCCESS(Status))
    {
        ZwClose(FileHandle);
        return Status;
    }
    Size = Info.EndOfFile.LowPart;

    Buffer = ExAllocatePoolWithTag(PagedPool, Size, TM_INIT_TAG);
    if (Buffer == NULL)
    {
        ZwClose(FileHandle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = ZwReadFile(FileHandle, NULL, NULL, NULL, &IoStatus, Buffer, Size, NULL, NULL);
    ZwClose(FileHandle);
    if (NT_SUCCESS(Status) && IoStatus.Information != Size)
    {
        Status = STATUS_END_OF_FILE;
    }

    if (NT_SUCCESS(Status))
    {
        Status = TmfsCreateFile(LinuxDirectory, (PCHAR)LinuxName, (ULONG)strlen(LinuxName),
                                0755, &Dentry);
    }
    if (NT_SUCCESS(Status))
    {
        Status = TmfsOpenFile(Dentry, 1 /* O_WRONLY */, &File);
        if (NT_SUCCESS(Status))
        {
            /* One write: the file data is allocated once, at its final size */
            Status = TmfsWriteFile(File, Buffer, Size, &Written);
            if (NT_SUCCESS(Status) && Written != Size)
            {
                Status = STATUS_DISK_FULL;
            }
            TmfsCloseFile(File);
        }
        if (NT_SUCCESS(Status))
        {
            /* Part of the boot image: copied again at every boot, not saved */
            TmfsStoreMarkBootContent(Dentry);
        }
        TmfsDereferenceDentry(Dentry);
    }

    ExFreePoolWithTag(Buffer, TM_INIT_TAG);
    return Status;
}

/*
 * TmInitCopyPrograms
 *
 * Copy every file of one staged directory of the boot image into a directory
 * of the in-memory root, so that execve can find it. This is "copy at boot"
 * from docs/design/dinit-init.md section 6: it is replaced by a read-only
 * view of the software store once that exists on disk.
 */
static
VOID
TmInitCopyPrograms(
    _In_ PCWSTR NtDirectoryPath,
    _In_ PCWSTR LinuxDirectoryPath)
{
    UNICODE_STRING NtPath, LinuxPath;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    HANDLE DirectoryHandle;
    PTMFS_DENTRY LinuxDirectory;
    PFILE_DIRECTORY_INFORMATION Entry;
    PVOID Buffer;
    const ULONG BufferSize = 4096;
    BOOLEAN Restart = TRUE;
    ULONG Copied = 0, Failed = 0;
    NTSTATUS Status;

    if (TmfsGlobalSuperblock == NULL || TmfsGlobalSuperblock->Root == NULL)
    {
        return;
    }

    RtlInitUnicodeString(&LinuxPath, LinuxDirectoryPath);
    Status = TmfsLookupPath(TmfsGlobalSuperblock->Root, &LinuxPath, &LinuxDirectory);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMINIT: %S not found in the in-memory root: 0x%lx\n", LinuxDirectoryPath, Status);
        return;
    }

    RtlInitUnicodeString(&NtPath, NtDirectoryPath);
    InitializeObjectAttributes(&ObjectAttributes,
                               &NtPath,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL,
                               NULL);
    Status = ZwOpenFile(&DirectoryHandle,
                        FILE_LIST_DIRECTORY | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatus,
                        FILE_SHARE_READ,
                        FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMINIT: cannot open '%S': 0x%lx\n", NtDirectoryPath, Status);
        TmfsDereferenceDentry(LinuxDirectory);
        return;
    }

    Buffer = ExAllocatePoolWithTag(PagedPool, BufferSize, TM_INIT_TAG);
    if (Buffer == NULL)
    {
        ZwClose(DirectoryHandle);
        TmfsDereferenceDentry(LinuxDirectory);
        return;
    }

    for (;;)
    {
        Status = ZwQueryDirectoryFile(DirectoryHandle, NULL, NULL, NULL, &IoStatus,
                                      Buffer, BufferSize, FileDirectoryInformation,
                                      FALSE, NULL, Restart);
        Restart = FALSE;
        if (!NT_SUCCESS(Status))
        {
            break;      /* STATUS_NO_MORE_FILES ends the listing */
        }

        for (Entry = Buffer; ; Entry = (PVOID)((PUCHAR)Entry + Entry->NextEntryOffset))
        {
            UNICODE_STRING Name;
            CHAR LinuxName[64];
            ULONG i, Chars = Entry->FileNameLength / sizeof(WCHAR);
            BOOLEAN Usable = !(Entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                             Chars != 0 && Chars < sizeof(LinuxName);

            /* Program names are plain ASCII; anything else is not ours */
            for (i = 0; Usable && i < Chars; i++)
            {
                WCHAR c = Entry->FileName[i];
                if (c <= L' ' || c > L'~' || c == L'/')
                {
                    Usable = FALSE;
                }
                LinuxName[i] = (CHAR)c;
            }
            if (Usable)
            {
                LinuxName[Chars] = '\0';
                Name.Buffer = Entry->FileName;
                Name.Length = Name.MaximumLength = (USHORT)Entry->FileNameLength;
                Status = TmInitCopyProgram(DirectoryHandle, &Name, LinuxDirectory, LinuxName);
                if (NT_SUCCESS(Status))
                {
                    Copied++;
                }
                else
                {
                    DPRINT1("TMINIT: cannot copy '%S\\%wZ' to %S: 0x%lx\n",
                            NtDirectoryPath, &Name, LinuxDirectoryPath, Status);
                    Failed++;
                }
            }
            if (Entry->NextEntryOffset == 0)
            {
                break;
            }
        }
    }

    ExFreePoolWithTag(Buffer, TM_INIT_TAG);
    ZwClose(DirectoryHandle);
    TmfsDereferenceDentry(LinuxDirectory);

    DPRINT1("TMINIT: copied %lu programs from '%S' to %S (%lu failed)\n",
            Copied, NtDirectoryPath, LinuxDirectoryPath, Failed);
}

#ifdef ENABLE_TM_LINUXBASE_ARCHIVES
#define TM_INIT_MAX_ARCHIVE_SIZE    (256 * 1024 * 1024)

typedef struct _TM_INIT_UNPACK
{
    PTMFS_DENTRY Root;
    ULONG Files, Directories, Links, Skipped;
} TM_INIT_UNPACK, *PTM_INIT_UNPACK;

static
PTMFS_DENTRY
TmInitUnpackParent(
    _In_ PTMFS_DENTRY Root,
    _In_ PCSTR Path,
    _In_ ULONG Length,
    _Out_ PCSTR *Leaf,
    _Out_ PULONG LeafLength)
{
    PTMFS_DENTRY Current = Root;
    ULONG Start = 0, i;

    for (i = 0; i <= Length; i++)
    {
        PTMFS_DENTRY Child, Created;
        ULONG Part;

        if (i < Length && Path[i] != '/')
        {
            continue;
        }
        Part = i - Start;
        if (Part == 0 || (Part == 1 && Path[Start] == '.') ||
            (Part == 2 && Path[Start] == '.' && Path[Start + 1] == '.'))
        {
            return NULL;
        }
        if (i == Length)
        {
            *Leaf = Path + Start;
            *LeafLength = Part;
            return Current;
        }
        Child = TmfsLookupDentry(Current, (PCHAR)Path + Start, Part);
        if (Child != NULL)
        {
            TmfsDereferenceDentry(Child);
        }
        else
        {
            if (!NT_SUCCESS(TmfsCreateDirectory(Current, (PCHAR)Path + Start, Part, 0755, &Created)))
            {
                return NULL;
            }
            TmfsDereferenceDentry(Created);
            Child = Created;
        }
        if (Child->Inode == NULL || Child->Inode->FileType != TMFS_FILE_DIRECTORY)
        {
            return NULL;
        }
        Current = Child;
        Start = i + 1;
    }
    return NULL;
}

static
int
TmInitUnpackEntry(
    _In_ void *Context,
    _In_ const TM_CPIO_ENTRY *Entry)
{
    PTM_INIT_UNPACK Unpack = Context;
    PCSTR Name = Entry->Name, Leaf;
    ULONG Length = Entry->NameLength, LeafLength, Mode = Entry->Mode & 07777;
    PTMFS_DENTRY Parent, Existing, Dentry;
    NTSTATUS Status = STATUS_SUCCESS;

    while (Length >= 2 && Name[0] == '.' && Name[1] == '/')
    {
        Name += 2;
        Length -= 2;
    }
    while (Length != 0 && Name[0] == '/')
    {
        Name++;
        Length--;
    }
    if (Length == 0 || (Length == 1 && Name[0] == '.'))
    {
        return 0;
    }
    Parent = TmInitUnpackParent(Unpack->Root, Name, Length, &Leaf, &LeafLength);
    if (Parent == NULL)
    {
        Unpack->Skipped++;
        return 0;
    }
    Existing = TmfsLookupDentry(Parent, (PCHAR)Leaf, LeafLength);
    if (Existing != NULL)
    {
        TmfsDereferenceDentry(Existing);
    }

    switch (Entry->Mode & 0170000)
    {
        case 0040000:
            if (Existing == NULL)
            {
                Status = TmfsCreateDirectory(Parent, (PCHAR)Leaf, LeafLength, Mode, &Dentry);
                if (NT_SUCCESS(Status))
                {
                    TmfsDereferenceDentry(Dentry);
                    Unpack->Directories++;
                }
            }
            else if (Existing->Inode == NULL || Existing->Inode->FileType != TMFS_FILE_DIRECTORY)
            {
                Status = STATUS_OBJECT_NAME_COLLISION;
            }
            break;

        case 0100000:
            Status = (Existing != NULL) ? STATUS_OBJECT_NAME_COLLISION
                                        : TmfsCreateFile(Parent, (PCHAR)Leaf, LeafLength, Mode, &Dentry);
            if (NT_SUCCESS(Status))
            {
                PTMFS_FILE File;
                ULONG Written = 0;

                if (Entry->DataSize != 0)
                {
                    Status = TmfsOpenFile(Dentry, 1, &File);
                    if (NT_SUCCESS(Status))
                    {
                        Status = TmfsWriteFile(File, (PVOID)Entry->Data, (ULONG)Entry->DataSize, &Written);
                        if (NT_SUCCESS(Status) && Written != Entry->DataSize)
                        {
                            Status = STATUS_DISK_FULL;
                        }
                        TmfsCloseFile(File);
                    }
                }
                TmfsDereferenceDentry(Dentry);
                if (NT_SUCCESS(Status))
                {
                    Unpack->Files++;
                }
            }
            break;

        case 0120000:
        {
            PTMFS_INODE Inode;

            if (Existing != NULL || Entry->DataSize == 0 || Entry->DataSize > 4095)
            {
                Status = STATUS_OBJECT_NAME_COLLISION;
                break;
            }
            Inode = TmfsCreateInode(TmfsGlobalSuperblock, TMFS_FILE_SYMLINK, 0777);
            if (Inode == NULL)
            {
                Status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            Inode->Data = ExAllocatePoolWithTag(NonPagedPool, Entry->DataSize + 1, 'DfmT');
            if (Inode->Data == NULL)
            {
                TmfsDestroyInode(Inode);
                Status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            RtlCopyMemory(Inode->Data, Entry->Data, Entry->DataSize);
            ((PCHAR)Inode->Data)[Entry->DataSize] = '\0';
            Inode->Size = (ULONG)Entry->DataSize;
            Dentry = TmfsCreateDentry((PCHAR)Leaf, LeafLength, Inode, Parent);
            if (Dentry == NULL)
            {
                TmfsDestroyInode(Inode);
                Status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            Status = TmfsAddDentry(Parent, Dentry);
            if (!NT_SUCCESS(Status))
            {
                TmfsDestroyDentry(Dentry);
                break;
            }
            TmfsDereferenceDentry(Dentry);
            TmfsDereferenceInode(Inode);
            Unpack->Links++;
            break;
        }

        default:
            Status = STATUS_NOT_SUPPORTED;
            break;
    }
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMINIT: archive entry '%.*s' not unpacked: 0x%lx\n", (int)Length, Name, Status);
        Unpack->Skipped++;
    }
    return 0;
}

static
VOID
TmInitUnpackArchives(
    _In_ PCWSTR NtDirectoryPath)
{
    UNICODE_STRING NtPath;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    HANDLE DirectoryHandle;
    PFILE_DIRECTORY_INFORMATION Entry;
    PVOID Listing;
    BOOLEAN Restart = TRUE;
    NTSTATUS Status;

    if (TmfsGlobalSuperblock == NULL || TmfsGlobalSuperblock->Root == NULL)
    {
        return;
    }
    RtlInitUnicodeString(&NtPath, NtDirectoryPath);
    InitializeObjectAttributes(&ObjectAttributes, &NtPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwOpenFile(&DirectoryHandle, FILE_LIST_DIRECTORY | SYNCHRONIZE, &ObjectAttributes, &IoStatus,
                        FILE_SHARE_READ, FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMINIT: no package archives in '%S': 0x%lx\n", NtDirectoryPath, Status);
        return;
    }
    Listing = ExAllocatePoolWithTag(PagedPool, 4096, TM_INIT_TAG);
    if (Listing == NULL)
    {
        ZwClose(DirectoryHandle);
        return;
    }
    for (;;)
    {
        Status = ZwQueryDirectoryFile(DirectoryHandle, NULL, NULL, NULL, &IoStatus, Listing, 4096,
                                      FileDirectoryInformation, FALSE, NULL, Restart);
        Restart = FALSE;
        if (!NT_SUCCESS(Status))
        {
            break;
        }
        for (Entry = Listing; ; Entry = (PVOID)((PUCHAR)Entry + Entry->NextEntryOffset))
        {
            ULONG Chars = Entry->FileNameLength / sizeof(WCHAR);

            if (!(Entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && Chars > 5 &&
                _wcsnicmp(Entry->FileName + Chars - 5, L".cpio", 5) == 0)
            {
                UNICODE_STRING Name;
                OBJECT_ATTRIBUTES FileAttributes;
                FILE_STANDARD_INFORMATION Info;
                HANDLE FileHandle;
                PVOID Data = NULL;
                TM_INIT_UNPACK Unpack;
                int Walk = -1;

                Name.Buffer = Entry->FileName;
                Name.Length = Name.MaximumLength = (USHORT)Entry->FileNameLength;
                InitializeObjectAttributes(&FileAttributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                                           DirectoryHandle, NULL);
                Status = ZwOpenFile(&FileHandle, FILE_READ_DATA | SYNCHRONIZE, &FileAttributes, &IoStatus,
                                    FILE_SHARE_READ, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
                if (NT_SUCCESS(Status))
                {
                    Status = ZwQueryInformationFile(FileHandle, &IoStatus, &Info, sizeof(Info),
                                                    FileStandardInformation);
                    if (NT_SUCCESS(Status) &&
                        (Info.EndOfFile.QuadPart <= 0 || Info.EndOfFile.QuadPart > TM_INIT_MAX_ARCHIVE_SIZE))
                    {
                        Status = STATUS_FILE_TOO_LARGE;
                    }
                    if (NT_SUCCESS(Status))
                    {
                        Data = ExAllocatePoolWithTag(PagedPool, Info.EndOfFile.LowPart, TM_INIT_TAG);
                        Status = (Data == NULL) ? STATUS_INSUFFICIENT_RESOURCES :
                                 ZwReadFile(FileHandle, NULL, NULL, NULL, &IoStatus, Data,
                                            Info.EndOfFile.LowPart, NULL, NULL);
                        if (NT_SUCCESS(Status) && IoStatus.Information != Info.EndOfFile.LowPart)
                        {
                            Status = STATUS_END_OF_FILE;
                        }
                    }
                    ZwClose(FileHandle);
                }
                if (NT_SUCCESS(Status))
                {
                    RtlZeroMemory(&Unpack, sizeof(Unpack));
                    Unpack.Root = TmfsGlobalSuperblock->Root;
                    Walk = TmCpioWalk(Data, Info.EndOfFile.LowPart, TmInitUnpackEntry, &Unpack);
                    DPRINT1("TMINIT: unpacked '%wZ': %lu files, %lu directories, %lu links, %lu skipped%s\n",
                            &Name, Unpack.Files, Unpack.Directories, Unpack.Links, Unpack.Skipped,
                            (Walk == TM_CPIO_OK) ? "" : " (the archive is damaged)");
                }
                else
                {
                    DPRINT1("TMINIT: cannot read package archive '%wZ': 0x%lx\n", &Name, Status);
                }
                if (Data != NULL)
                {
                    ExFreePoolWithTag(Data, TM_INIT_TAG);
                }
            }
            if (Entry->NextEntryOffset == 0)
            {
                break;
            }
        }
    }
    ExFreePoolWithTag(Listing, TM_INIT_TAG);
    ZwClose(DirectoryHandle);
}
#endif

#if defined(TM_INIT_MODE_COMPANION) || defined(TM_INIT_MODE_DINIT)
/*
 * TmInitStartDinit
 *
 * Create the Dinit process. The image is an ELF file, so NtCreateUserProcess
 * hands it to the Linux personality loader.
 */
static
NTSTATUS
TmInitStartDinit(VOID)
{
    static const WCHAR ImagePath[] = TM_INIT_DINIT_NT_PATH;
    static const WCHAR CommandLine[] = TM_INIT_DINIT_COMMAND_LINE;
    const USHORT ImageLength = sizeof(ImagePath) - sizeof(WCHAR);
    const USHORT CommandLength = sizeof(CommandLine) - sizeof(WCHAR);
    PRTL_USER_PROCESS_PARAMETERS Params;
    PS_CREATE_INFO CreateInfo;
    PS_ATTRIBUTE_LIST AttributeList;
    HANDLE ProcessHandle = NULL, ThreadHandle = NULL;
    SIZE_T Size;
    PWSTR p;
    NTSTATUS Status;

    /* One block: the parameter structure, then the two strings */
    Size = sizeof(*Params) + sizeof(ImagePath) + sizeof(CommandLine);
    Params = ExAllocatePoolWithTag(PagedPool, Size, TM_INIT_TAG);
    if (Params == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Params, Size);

    Params->MaximumLength = (ULONG)Size;
    Params->Length = (ULONG)Size;
    Params->Flags = RTL_USER_PROCESS_PARAMETERS_NORMALIZED;

    p = (PWSTR)(Params + 1);
    RtlCopyMemory(p, ImagePath, sizeof(ImagePath));
    Params->ImagePathName.Buffer = p;
    Params->ImagePathName.Length = ImageLength;
    Params->ImagePathName.MaximumLength = sizeof(ImagePath);

    p = (PWSTR)((PUCHAR)p + sizeof(ImagePath));
    RtlCopyMemory(p, CommandLine, sizeof(CommandLine));
    Params->CommandLine.Buffer = p;
    Params->CommandLine.Length = CommandLength;
    Params->CommandLine.MaximumLength = sizeof(CommandLine);

    RtlZeroMemory(&CreateInfo, sizeof(CreateInfo));
    CreateInfo.Size = sizeof(CreateInfo);
    CreateInfo.State = PsCreateInitialState;

    RtlZeroMemory(&AttributeList, sizeof(AttributeList));
    AttributeList.TotalLength = sizeof(AttributeList);
    AttributeList.Attributes[0].Attribute = PS_ATTRIBUTE_IMAGE_NAME;
    AttributeList.Attributes[0].Size = ImageLength;
    AttributeList.Attributes[0].ValuePtr = (PVOID)ImagePath;

    Status = ZwCreateUserProcess(&ProcessHandle,
                                 &ThreadHandle,
                                 PROCESS_ALL_ACCESS,
                                 THREAD_ALL_ACCESS,
                                 NULL,
                                 NULL,
                                 0,
                                 0,
                                 Params,
                                 &CreateInfo,
                                 &AttributeList);

    ExFreePoolWithTag(Params, TM_INIT_TAG);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMINIT: could not start Dinit from '%S': 0x%lx (create state %lu)\n",
                ImagePath, Status, (ULONG)CreateInfo.State);
        return Status;
    }

    DPRINT1("TMINIT: Dinit started from '%S' as '%S'\n", ImagePath, CommandLine);

    /* On success the caller owns the image file handle */
    if (CreateInfo.State == PsCreateSuccess && CreateInfo.SuccessState.FileHandle != NULL)
    {
        ZwClose(CreateInfo.SuccessState.FileHandle);
    }
    if (ThreadHandle != NULL) ZwClose(ThreadHandle);
    if (ProcessHandle != NULL)
    {
        PEPROCESS DinitProcess;

        /* Dinit is the init process: kill(-1, ...) leaves it alone */
        if (NT_SUCCESS(ObReferenceObjectByHandle(ProcessHandle, 0, PsProcessType, KernelMode,
                                                 (PVOID *)&DinitProcess, NULL)))
        {
            TmLinuxSetInitProcessId(DinitProcess->UniqueProcessId);
            ObDereferenceObject(DinitProcess);
        }
        ZwClose(ProcessHandle);
    }

    return STATUS_SUCCESS;
}
#endif /* TM_INIT_MODE_COMPANION || TM_INIT_MODE_DINIT */

/*
 * TmInitStartServiceManager
 *
 * Seed /etc/dinit.d, put the staged programs in /usr/sbin and /usr/bin, and
 * start Dinit unless the init mode is NT.
 *
 * TM_INIT_MODE=COMPANION: called right after the NT session manager process
 * has been created.
 * TM_INIT_MODE=DINIT: called before it; Dinit is the first user process.
 */
VOID
NTAPI
TmInitStartServiceManager(VOID)
{
    NTSTATUS Status;
    ULONG StoreState;

    TmInitPrepareState();

    Status = TmInitSeedServiceDirectory();
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMINIT: service directory not ready (0x%lx), Dinit not started\n", Status);
        return;
    }

    /* A root saved on disk (docs/design/linux-persistent-root.md) comes
     * first. The programs below are TimeOS's own, copied at every boot so
     * they match this kernel (they are not saved). The LinuxBase packages
     * are unpacked only when no saved root exists: once one does, it holds
     * them, and a package the user removed stays removed. */
    StoreState = TmfsStoreLoad();
    /* NT drives as /Devices/Storage/<label>, /mnt/<letter> (tmfs_host.c) */
    TmfsHostScanDrives();
    TmInitLinkSystemRoot();
    /* NT disks as /dev/sdX[N], /sys/block (tmfs_disk.c) */
    TmfsDiskScan();
    TmfsSysScan();
#ifdef ENABLE_TM_LINUX_VT
    TmLinuxVtScan();
#endif
#ifdef ENABLE_TM_LINUX_INPUT
    /* keyboards and mice as /dev/input/eventN (tmabi_linux_input.c) */
    TmLinuxInputScan();
#endif
#ifdef ENABLE_TM_LINUX_DRM
    /* the firmware frame buffer as /dev/dri/card0 (tmabi_linux_drm.c) */
    TmLinuxDrmScan();
#endif

    TmInitCopyPrograms(TM_INIT_STAGE_NT_PATH L"\\sbin", L"/usr/sbin");
    TmInitCopyPrograms(TM_INIT_STAGE_NT_PATH L"\\bin", L"/usr/bin");
#ifdef ENABLE_TM_BUSYBOX
    /* busybox supplied by the builder (TM_BUSYBOX_BINARY). The applet links
     * are made by the busybox-install service. */
    TmInitCopyPrograms(TM_INIT_STAGE_NT_PATH L"\\rootbin", L"/bin");
#endif
#ifdef ENABLE_TM_MUSL_LOADER
    TmInitCopyPrograms(TM_INIT_STAGE_NT_PATH L"\\rootlib", L"/lib");
#endif
#ifdef ENABLE_TM_LINUXBASE_ARCHIVES
    if (StoreState != TMFS_STORE_LOADED)
    {
        TmInitUnpackArchives(TM_INIT_STAGE_NT_PATH L"\\packages");
    }
#endif
    (VOID)StoreState;
    TmLinuxInetSeedEtc();
    TmfsStoreStart();

#if defined(TM_INIT_MODE_COMPANION) || defined(TM_INIT_MODE_DINIT)
    Status = TmInitStartDinit();
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMINIT: boot continues with the NT session manager only\n");
        return;
    }
    TmInitDinitStarted = TRUE;
#else
    DPRINT1("TMINIT: init mode NT, Dinit is installed but not started\n");
#endif
}

/*
 * TmInitWaitForNtSessionRequest
 *
 * TM_INIT_MODE=DINIT only. Dinit runs first and its "nt-session" service
 * asks for the NT session through /dev/tminit. Wait for that request. If it
 * does not come (Dinit did not start, or is stuck), return anyway so that
 * the NT session is started and the machine still boots.
 */
VOID
NTAPI
TmInitWaitForNtSessionRequest(VOID)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    TmInitPrepareState();

    if (!TmInitDinitStarted)
    {
        DPRINT1("TMINIT: Dinit is not running; the kernel starts the NT session itself\n");
        return;
    }

    Timeout.QuadPart = Int32x32To64(TM_INIT_NT_SESSION_WAIT_SECONDS, -10000000);
    Status = KeWaitForSingleObject(&TmInitNtSessionRequest, Executive, KernelMode, FALSE, &Timeout);
    if (Status == STATUS_SUCCESS)
    {
        DPRINT1("TMINIT: Dinit asked for the NT session; starting the session manager\n");
    }
    else
    {
        DPRINT1("TMINIT: Dinit did not ask for the NT session within %lu seconds; "
                "starting it anyway\n", (ULONG)TM_INIT_NT_SESSION_WAIT_SECONDS);
    }
}

/*
 * TmInitNtSessionStarted
 *
 * Called by Phase 1 initialization in every init mode once the session
 * manager process exists. Keeps a reference so /dev/tminit can tell when it
 * has ended.
 */
VOID
NTAPI
TmInitNtSessionStarted(
    _In_ HANDLE ProcessHandle)
{
    PEPROCESS Process;
    NTSTATUS Status;

    TmInitPrepareState();

    Status = ObReferenceObjectByHandle(ProcessHandle, SYNCHRONIZE, PsProcessType, KernelMode,
                                       (PVOID *)&Process, NULL);
    if (NT_SUCCESS(Status))
    {
        TmInitNtSessionProcess = Process;
    }
    InterlockedExchange(&TmInitNtSessionState, TM_NT_SESSION_RUNNING);
}

/*
 * TmInitDeviceRead
 *
 * read() on /dev/tminit: one line with the state of the NT session. The file
 * position is ignored; every read returns the whole line.
 */
NTSTATUS
NTAPI
TmInitDeviceRead(
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead)
{
    PCSTR Line;
    ULONG LineLength;
    LARGE_INTEGER Zero;

    switch (InterlockedCompareExchange(&TmInitNtSessionState, 0, 0))
    {
        case TM_NT_SESSION_REQUESTED:
            Line = "nt-session requested\n";
            break;

        case TM_NT_SESSION_RUNNING:
            Line = "nt-session running\n";
            Zero.QuadPart = 0;
            if (TmInitNtSessionProcess != NULL &&
                KeWaitForSingleObject(TmInitNtSessionProcess, Executive, KernelMode,
                                      FALSE, &Zero) == STATUS_SUCCESS)
            {
                Line = "nt-session exited\n";
            }
            break;

        default:
            Line = "nt-session idle\n";
            break;
    }

    LineLength = (ULONG)strlen(Line);
    if (Length < LineLength)
    {
        *BytesRead = 0;
        return STATUS_BUFFER_TOO_SMALL;
    }
    RtlCopyMemory(Buffer, Line, LineLength);
    *BytesRead = LineLength;
    return STATUS_SUCCESS;
}

/*
 * TmInitDeviceWrite
 *
 * write() on /dev/tminit: one command per write.
 *   "nt-session start"  ask the kernel to start the NT session manager.
 *   "boot-text off"     the boot is far enough: give the screen from the boot
 *                       text (no boot animation) to the NT desktop.
 *                       Succeeds without doing anything if it was already
 *                       requested or is running.
 * Anything else is refused with STATUS_INVALID_PARAMETER (-EINVAL).
 */
NTSTATUS
NTAPI
TmInitDeviceWrite(
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesWritten)
{
    static const CHAR Start[] = "nt-session start";
    static const CHAR BootTextOff[] = "boot-text off";
    CHAR Command[32];
    ULONG CommandLength = Length;

    *BytesWritten = 0;
    if (Length == 0 || Length >= sizeof(Command))
    {
        return STATUS_INVALID_PARAMETER;
    }
    RtlCopyMemory(Command, Buffer, Length);
    while (CommandLength != 0 &&
           (Command[CommandLength - 1] == '\n' || Command[CommandLength - 1] == ' '))
    {
        CommandLength--;
    }

    if (CommandLength == sizeof(BootTextOff) - 1 &&
        RtlCompareMemory(Command, BootTextOff, CommandLength) == CommandLength)
    {
#if defined(ENABLE_TM_LINUX_VT) && defined(ENABLE_TM_LINUX_DRM)
        TmLinuxVtBootTextEnd();
#endif
        *BytesWritten = Length;
        return STATUS_SUCCESS;
    }
    if (CommandLength != sizeof(Start) - 1 ||
        RtlCompareMemory(Command, Start, CommandLength) != CommandLength)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (!TmInitStateReady)
    {
        return STATUS_DEVICE_NOT_READY;
    }

    if (InterlockedCompareExchange(&TmInitNtSessionState,
                                   TM_NT_SESSION_REQUESTED,
                                   TM_NT_SESSION_IDLE) == TM_NT_SESSION_IDLE)
    {
        KeSetEvent(&TmInitNtSessionRequest, IO_NO_INCREMENT, FALSE);
    }
    *BytesWritten = Length;
    return STATUS_SUCCESS;
}
