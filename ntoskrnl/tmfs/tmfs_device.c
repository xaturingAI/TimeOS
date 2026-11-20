/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmfs/tmfs_device.c
 * PURPOSE:         TimeOS In-Memory Filesystem - control device for user mode
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <reactos/drivers/tmfs_ioctl.h>
#include "tmfs.h"
#define NDEBUG
#include <debug.h>

static ULONG
TmfsMapEntryType(
    _In_ TMFS_FILE_TYPE FileType)
{
    switch (FileType)
    {
        case TMFS_FILE_DIRECTORY:
            return TMFS_ENTRY_DIRECTORY;
        case TMFS_FILE_REGULAR:
            return TMFS_ENTRY_FILE;
        case TMFS_FILE_SYMLINK:
            return TMFS_ENTRY_SYMLINK;
        case TMFS_FILE_CHARDEV:
        case TMFS_FILE_BLOCKDEV:
        case TMFS_FILE_FIFO:
        case TMFS_FILE_SOCKET:
            return TMFS_ENTRY_DEVICE;
        default:
            return TMFS_ENTRY_OTHER;
    }
}

static VOID
TmfsCopyName(
    _In_ PCHAR Name,
    _In_ ULONG NameLength,
    _Out_writes_(TMFS_MAX_NAME) PWCHAR Buffer)
{
    ULONG i;

    if (NameLength >= TMFS_MAX_NAME)
    {
        NameLength = TMFS_MAX_NAME - 1;
    }

    for (i = 0; i < NameLength; i++)
    {
        Buffer[i] = (WCHAR)(UCHAR)Name[i];
    }
    Buffer[i] = UNICODE_NULL;
}

static VOID
TmfsFillEntry(
    _In_ PTMFS_DENTRY Dentry,
    _Out_ PTMFS_ENTRY_INFO Info)
{
    RtlZeroMemory(Info, sizeof(*Info));
    TmfsCopyName(Dentry->Name, Dentry->NameLength, Info->Name);

    if (Dentry->Inode == NULL)
    {
        Info->Type = TMFS_ENTRY_OTHER;
        return;
    }

    Info->Type = TmfsMapEntryType(Dentry->Inode->FileType);
    Info->Mode = Dentry->Inode->Mode;
    Info->Size = Dentry->Inode->Size;
    Info->InodeNumber = Dentry->Inode->InodeNumber;

    if (Dentry->Inode->FileType == TMFS_FILE_SYMLINK &&
        Dentry->Inode->SymlinkTarget != NULL)
    {
        Info->LinkTargetLength = (ULONG)strlen(Dentry->Inode->SymlinkTarget);
    }
}

static NTSTATUS
TmfsLookupRequestPath(
    _In_ PCWSTR Path,
    _Out_ PTMFS_DENTRY *Dentry)
{
    UNICODE_STRING PathString;
    PTMFS_SUPERBLOCK Superblock;
    SIZE_T Length = 0;

    while (Length < TMFS_MAX_PATH && Path[Length] != UNICODE_NULL)
    {
        Length++;
    }

    if (Length >= TMFS_MAX_PATH)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Superblock = TmfsGetSuperblock();
    if (Superblock == NULL || Superblock->Root == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }

    PathString.Buffer = (PWSTR)Path;
    PathString.Length = (USHORT)(Length * sizeof(WCHAR));
    PathString.MaximumLength = PathString.Length;

    return TmfsLookupPath(Superblock->Root, &PathString, Dentry);
}

static NTSTATUS
TmfsQueryChildren(
    _Inout_ PTMFS_QUERY_CHILDREN Request)
{
    PTMFS_DENTRY Dentry;
    PLIST_ENTRY Entry;
    NTSTATUS Status;
    ULONG Total = 0;
    ULONG Returned = 0;
    ULONG MaxEntries;

    Status = TmfsLookupRequestPath(Request->Path, &Dentry);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    if (Dentry->Inode == NULL ||
        Dentry->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        TmfsDereferenceDentry(Dentry);
        return STATUS_NOT_A_DIRECTORY;
    }

    MaxEntries = Request->MaxEntries;
    if (MaxEntries > TMFS_MAX_CHILDREN)
    {
        MaxEntries = TMFS_MAX_CHILDREN;
    }

    ExAcquireFastMutex(&Dentry->Lock);

    for (Entry = Dentry->Children.Flink;
         Entry != &Dentry->Children;
         Entry = Entry->Flink)
    {
        PTMFS_DENTRY Child = CONTAINING_RECORD(Entry, TMFS_DENTRY, Sibling);

        if (Total >= Request->StartIndex && Returned < MaxEntries)
        {
            TmfsFillEntry(Child, &Request->Entries[Returned]);
            Returned++;
        }
        Total++;
    }

    ExReleaseFastMutex(&Dentry->Lock);
    TmfsDereferenceDentry(Dentry);

    Request->TotalEntries = Total;
    Request->ReturnedEntries = Returned;
    return STATUS_SUCCESS;
}

static NTSTATUS
TmfsQueryEntry(
    _Inout_ PTMFS_QUERY_ENTRY Request)
{
    PTMFS_DENTRY Dentry;
    NTSTATUS Status;

    Status = TmfsLookupRequestPath(Request->Path, &Dentry);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    TmfsFillEntry(Dentry, &Request->Entry);
    TmfsDereferenceDentry(Dentry);
    return STATUS_SUCCESS;
}

static NTSTATUS
TmfsReadPath(
    _Inout_ PTMFS_READ_FILE Request)
{
    PTMFS_DENTRY Dentry;
    PTMFS_FILE File;
    NTSTATUS Status;
    ULONG Length;
    ULONG64 NewOffset;

    Status = TmfsLookupRequestPath(Request->Path, &Dentry);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    if (Dentry->Inode == NULL ||
        Dentry->Inode->FileType != TMFS_FILE_REGULAR)
    {
        TmfsDereferenceDentry(Dentry);
        return STATUS_INVALID_PARAMETER;
    }

    Length = Request->Length;
    if (Length > TMFS_MAX_READ)
    {
        Length = TMFS_MAX_READ;
    }

    Request->BytesRead = 0;

    Status = TmfsOpenFile(Dentry, 0, &File);
    if (NT_SUCCESS(Status))
    {
        Status = TmfsSeekFile(File, Request->Offset, 0, &NewOffset);
        if (NT_SUCCESS(Status))
        {
            Status = TmfsReadFile(File, Request->Data, Length, &Request->BytesRead);
        }
        TmfsCloseFile(File);
    }

    TmfsDereferenceDentry(Dentry);
    return Status;
}

#ifdef ENABLE_TM_LINUX_ABI
/* ntoskrnl/tmabi/tmabi_linux_tty.c: the terminal behind a front-end handle */
NTSTATUS TmLinuxTtyMasterCreate(_Outptr_ PVOID *Terminal);
VOID TmLinuxTtyMasterClose(_In_ PVOID Terminal);
NTSTATUS TmLinuxTtyMasterWrite(_In_ PVOID Terminal, _In_reads_bytes_(Length) const UCHAR *Bytes,
                               _In_ ULONG Length);
NTSTATUS TmLinuxTtyMasterRead(_In_ PVOID Terminal, _Out_writes_bytes_(Length) PUCHAR Buffer,
                              _In_ ULONG Length, _In_ ULONG TimeoutMs, _Out_ PULONG Done);
NTSTATUS TmLinuxTtyMasterSetSize(_In_ PVOID Terminal, _In_ USHORT Rows, _In_ USHORT Columns);
#endif

static NTSTATUS NTAPI
TmfsDispatchCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);

    UNREFERENCED_PARAMETER(DeviceObject);

#ifdef ENABLE_TM_LINUX_ABI
    /* The last handle of a terminal front end is gone: hang up */
    if (Stack->MajorFunction == IRP_MJ_CLOSE && Stack->FileObject != NULL &&
        Stack->FileObject->FsContext != NULL)
    {
        TmLinuxTtyMasterClose(Stack->FileObject->FsContext);
        Stack->FileObject->FsContext = NULL;
    }
#else
    UNREFERENCED_PARAMETER(Stack);
#endif

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = FILE_OPENED;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
TmfsDispatchDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG Code = Stack->Parameters.DeviceIoControl.IoControlCode;
    ULONG InputLength = Stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG OutputLength = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS Status;
    ULONG Information = 0;

    UNREFERENCED_PARAMETER(DeviceObject);

    switch (Code)
    {
        case IOCTL_TMFS_QUERY_VERSION:
            if (Buffer == NULL ||
                InputLength < sizeof(TMFS_VERSION_INFO) ||
                OutputLength < sizeof(TMFS_VERSION_INFO))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }

            ((PTMFS_VERSION_INFO)Buffer)->Major = TMFS_IOCTL_VERSION;
            ((PTMFS_VERSION_INFO)Buffer)->Minor = 0;
            ((PTMFS_VERSION_INFO)Buffer)->LayoutVersion = TMFS_LAYOUT_VERSION;
            ((PTMFS_VERSION_INFO)Buffer)->Flags = 0;
            Information = sizeof(TMFS_VERSION_INFO);
            Status = STATUS_SUCCESS;
            break;

        case IOCTL_TMFS_QUERY_CHILDREN:
            if (Buffer == NULL ||
                InputLength < sizeof(TMFS_QUERY_CHILDREN) ||
                OutputLength < sizeof(TMFS_QUERY_CHILDREN))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }

            Status = TmfsQueryChildren((PTMFS_QUERY_CHILDREN)Buffer);
            Information = sizeof(TMFS_QUERY_CHILDREN);
            break;

        case IOCTL_TMFS_QUERY_ENTRY:
            if (Buffer == NULL ||
                InputLength < sizeof(TMFS_QUERY_ENTRY) ||
                OutputLength < sizeof(TMFS_QUERY_ENTRY))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }

            Status = TmfsQueryEntry((PTMFS_QUERY_ENTRY)Buffer);
            Information = sizeof(TMFS_QUERY_ENTRY);
            break;

        case IOCTL_TMFS_READ_FILE:
            if (Buffer == NULL ||
                InputLength < sizeof(TMFS_READ_FILE) ||
                OutputLength < sizeof(TMFS_READ_FILE))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }

            Status = TmfsReadPath((PTMFS_READ_FILE)Buffer);
            Information = sizeof(TMFS_READ_FILE);
            break;

#ifdef ENABLE_TM_LINUX_ABI
        case IOCTL_TMFS_TTY_OPEN:
            if (Stack->FileObject == NULL)
            {
                Status = STATUS_INVALID_PARAMETER;
            }
            else if (Stack->FileObject->FsContext != NULL)
            {
                Status = STATUS_OBJECT_NAME_COLLISION;  /* one terminal per handle */
            }
            else
            {
                Status = TmLinuxTtyMasterCreate(&Stack->FileObject->FsContext);
            }
            break;

        case IOCTL_TMFS_TTY_WRITE:
        case IOCTL_TMFS_TTY_READ:
        {
            PTMFS_TTY_IO Io = Buffer;

            if (Buffer == NULL || InputLength < sizeof(TMFS_TTY_IO) ||
                (Code == IOCTL_TMFS_TTY_READ && OutputLength < sizeof(TMFS_TTY_IO)))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            if (Stack->FileObject == NULL || Stack->FileObject->FsContext == NULL)
            {
                Status = STATUS_INVALID_DEVICE_STATE;   /* no IOCTL_TMFS_TTY_OPEN yet */
                break;
            }
            if (Code == IOCTL_TMFS_TTY_WRITE)
            {
                if (Io->Length > TMFS_TTY_MAX_IO)
                {
                    Status = STATUS_INVALID_PARAMETER;
                    break;
                }
                Status = TmLinuxTtyMasterWrite(Stack->FileObject->FsContext, Io->Data, Io->Length);
            }
            else
            {
                ULONG Timeout = (Io->TimeoutMs > 10000) ? 10000 : Io->TimeoutMs;

                Status = TmLinuxTtyMasterRead(Stack->FileObject->FsContext, Io->Data,
                                              TMFS_TTY_MAX_IO, Timeout, &Io->Length);
                Information = sizeof(TMFS_TTY_IO);
            }
            break;
        }

        case IOCTL_TMFS_TTY_SET_SIZE:
            if (Buffer == NULL || InputLength < sizeof(TMFS_TTY_SIZE))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            if (Stack->FileObject == NULL || Stack->FileObject->FsContext == NULL)
            {
                Status = STATUS_INVALID_DEVICE_STATE;
                break;
            }
            Status = TmLinuxTtyMasterSetSize(Stack->FileObject->FsContext,
                                             ((PTMFS_TTY_SIZE)Buffer)->Rows,
                                             ((PTMFS_TTY_SIZE)Buffer)->Columns);
            break;
#endif

        default:
            DPRINT1("TMFS: Unsupported IOCTL 0x%lx\n", Code);
            Status = STATUS_INVALID_DEVICE_REQUEST;
            break;
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

/* System shutdown: save the Linux root a last time (tmfs_store.c). */
static NTSTATUS NTAPI
TmfsDispatchShutdown(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);

    TmfsStoreShutdown();
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI
TmfsDriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    UNICODE_STRING DeviceName;
    UNICODE_STRING SymbolicLink;
    PDEVICE_OBJECT DeviceObject;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(RegistryPath);

    DriverObject->MajorFunction[IRP_MJ_CREATE] = TmfsDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = TmfsDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = TmfsDispatchDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_SHUTDOWN] = TmfsDispatchShutdown;

    RtlInitUnicodeString(&DeviceName, TMFS_DEVICE_PATH);

    Status = IoCreateDevice(DriverObject,
                            0,
                            &DeviceName,
                            FILE_DEVICE_UNKNOWN,
                            0,
                            FALSE,
                            &DeviceObject);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create control device: 0x%lx\n", Status);
        return Status;
    }

    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;

    /* Called before the file systems shut down, so the store can still write */
    Status = IoRegisterShutdownNotification(DeviceObject);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: no shutdown notification (0x%lx); the root is saved only by sync\n", Status);
    }

    RtlInitUnicodeString(&SymbolicLink, TMFS_DEVICE_SYMLINK);

    Status = IoCreateSymbolicLink(&SymbolicLink, &DeviceName);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create control device symlink: 0x%lx\n", Status);
        IoDeleteDevice(DeviceObject);
        return Status;
    }

    DPRINT1("TMFS: Control device ready at %wZ\n", &SymbolicLink);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
TmfsRegisterDevice(VOID)
{
    UNICODE_STRING DriverName;

    RtlInitUnicodeString(&DriverName, L"\\Driver\\TmFs");
    return IoCreateDriver(&DriverName, TmfsDriverEntry);
}
