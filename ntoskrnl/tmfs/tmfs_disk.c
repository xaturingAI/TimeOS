/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmfs/tmfs_disk.c
 * PURPOSE:         TMFS: the NT disks as Linux block devices, /dev/sdX and
 *                  /dev/sdXN, with /proc/partitions and /sys/block
 * PROGRAMMER:      TimeOS contributors
 *
 * At boot every \Device\HarddiskN becomes /dev/sd<a+N> (block device 8:N*16)
 * and each of its partitions /dev/sd<a+N><M> (8:N*16+M), as Linux numbers
 * SCSI/SATA disks. Reads go to \Device\HarddiskN\PartitionM (0: the whole
 * disk) through a sector-aligned buffer. The devices are read-only for now:
 * opening one for writing gives -EACCES, as for a read-only device, since
 * nothing checks permissions yet and a raw write would go under the file
 * system NT has mounted on the disk. Written from the Linux block device
 * documentation (devices.txt, proc(5) /proc/partitions, sysfs-block);
 * checked by tests/disks/run.sh against busybox fdisk, blockdev and dd.
 */

#include "tmfs.h"
#include <ntdddisk.h>
#define NDEBUG
#include <debug.h>

#define TMFS_DISK_TAG       'kDmT'
#define TMFS_DISK_MAX       16      /* sda to sdp: minors 0 to 255 */
#define TMFS_DISK_PARTS     15
#define TMFS_DISK_SECTOR    512
#define TMFS_DISK_CHUNK     (1024 * 1024)

typedef struct _TMFS_DISK_PART
{
    ULONG Number;           /* 0: the whole disk */
    ULONG64 Start;          /* bytes */
    ULONG64 Length;         /* bytes */
} TMFS_DISK_PART;

typedef struct _TMFS_DISK
{
    BOOLEAN Present;
    ULONG SectorSize;
    ULONG Cylinders, Heads, SectorsPerTrack;
    ULONG PartCount;
    TMFS_DISK_PART Parts[TMFS_DISK_PARTS + 1];
} TMFS_DISK;

static TMFS_DISK TmfsDisks[TMFS_DISK_MAX];

static
NTSTATUS
TmfsDiskOpen(
    _In_ ULONG Disk,
    _In_ ULONG Partition,
    _In_ ACCESS_MASK Access,
    _Out_ PHANDLE Handle)
{
    WCHAR Path[64];
    UNICODE_STRING String;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK IoStatus;

    _snwprintf(Path, RTL_NUMBER_OF(Path) - 1, L"\\Device\\Harddisk%lu\\Partition%lu", Disk, Partition);
    Path[RTL_NUMBER_OF(Path) - 1] = 0;
    RtlInitUnicodeString(&String, Path);
    InitializeObjectAttributes(&Attributes, &String, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    return ZwOpenFile(Handle, Access | SYNCHRONIZE, &Attributes, &IoStatus,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_SYNCHRONOUS_IO_NONALERT);
}

/* Read what the disk is: size, geometry, partitions */
static
BOOLEAN
TmfsDiskProbe(
    _In_ ULONG Disk,
    _Out_ TMFS_DISK *Info)
{
    IO_STATUS_BLOCK IoStatus;
    GET_LENGTH_INFORMATION Length;
    DISK_GEOMETRY Geometry;
    PDRIVE_LAYOUT_INFORMATION_EX Layout;
    ULONG LayoutSize = sizeof(DRIVE_LAYOUT_INFORMATION_EX) + 64 * sizeof(PARTITION_INFORMATION_EX), i;
    HANDLE Handle;

    RtlZeroMemory(Info, sizeof(*Info));
    if (!NT_SUCCESS(TmfsDiskOpen(Disk, 0, FILE_READ_ATTRIBUTES, &Handle)))
    {
        return FALSE;
    }
    if (!NT_SUCCESS(ZwDeviceIoControlFile(Handle, NULL, NULL, NULL, &IoStatus, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0,
                                          &Length, sizeof(Length))))
    {
        ZwClose(Handle);
        return FALSE;
    }
    Info->Present = TRUE;
    Info->SectorSize = TMFS_DISK_SECTOR;
    if (NT_SUCCESS(ZwDeviceIoControlFile(Handle, NULL, NULL, NULL, &IoStatus, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0,
                                         &Geometry, sizeof(Geometry))))
    {
        Info->SectorSize = Geometry.BytesPerSector ? Geometry.BytesPerSector : TMFS_DISK_SECTOR;
        Info->Cylinders = (ULONG)min(Geometry.Cylinders.QuadPart, 0xFFFFLL);
        Info->Heads = Geometry.TracksPerCylinder;
        Info->SectorsPerTrack = Geometry.SectorsPerTrack;
    }
    Info->Parts[0].Number = 0;
    Info->Parts[0].Start = 0;
    Info->Parts[0].Length = (ULONG64)Length.Length.QuadPart;
    Info->PartCount = 1;

    Layout = ExAllocatePoolWithTag(PagedPool, LayoutSize, TMFS_DISK_TAG);
    if (Layout != NULL)
    {
        if (NT_SUCCESS(ZwDeviceIoControlFile(Handle, NULL, NULL, NULL, &IoStatus, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL,
                                             0, Layout, LayoutSize)))
        {
            for (i = 0; i < Layout->PartitionCount && Info->PartCount <= TMFS_DISK_PARTS; i++)
            {
                PPARTITION_INFORMATION_EX Part = &Layout->PartitionEntry[i];

                /* Empty MBR slots and extended containers' gaps have no number */
                if (Part->PartitionNumber == 0 || Part->PartitionNumber > TMFS_DISK_PARTS ||
                    Part->PartitionLength.QuadPart == 0)
                {
                    continue;
                }
                Info->Parts[Info->PartCount].Number = Part->PartitionNumber;
                Info->Parts[Info->PartCount].Start = (ULONG64)Part->StartingOffset.QuadPart;
                Info->Parts[Info->PartCount].Length = (ULONG64)Part->PartitionLength.QuadPart;
                Info->PartCount++;
            }
        }
        ExFreePoolWithTag(Layout, TMFS_DISK_TAG);
    }
    ZwClose(Handle);
    return TRUE;
}

static
VOID
TmfsDiskName(
    _In_ ULONG Disk,
    _In_ ULONG Number,
    _Out_writes_(16) PCHAR Name)
{
    if (Number == 0)
    {
        _snprintf(Name, 16, "sd%c", (CHAR)('a' + Disk));
    }
    else
    {
        _snprintf(Name, 16, "sd%c%lu", (CHAR)('a' + Disk), Number);
    }
    Name[15] = '\0';
}

/* The NT disk and partition of a block device inode; FALSE if not a disk */
static
BOOLEAN
TmfsDiskOf(
    _In_ PTMFS_INODE Inode,
    _Out_ PULONG Disk,
    _Out_ PULONG Partition,
    _Out_ PULONG64 Length)
{
    ULONG Minor = (ULONG)(Inode->Rdev & 0xFF);
    ULONG i;

    if (Inode->FileType != TMFS_FILE_BLOCKDEV || Inode->DevType != TMFS_DEV_DISK)
    {
        return FALSE;
    }
    *Disk = Minor / 16;
    *Partition = Minor % 16;
    if (*Disk >= TMFS_DISK_MAX || !TmfsDisks[*Disk].Present)
    {
        return FALSE;
    }
    for (i = 0; i < TmfsDisks[*Disk].PartCount; i++)
    {
        if (TmfsDisks[*Disk].Parts[i].Number == *Partition)
        {
            *Length = TmfsDisks[*Disk].Parts[i].Length;
            return TRUE;
        }
    }
    return FALSE;
}

/* Size in bytes of a disk block device (lseek SEEK_END, BLKGETSIZE64) */
ULONG64
TmfsDiskSize(
    _In_ PTMFS_INODE Inode)
{
    ULONG Disk, Partition;
    ULONG64 Length;

    return TmfsDiskOf(Inode, &Disk, &Partition, &Length) ? Length : 0;
}

ULONG
TmfsDiskSectorSize(
    _In_ PTMFS_INODE Inode)
{
    ULONG Disk, Partition;
    ULONG64 Length;

    return TmfsDiskOf(Inode, &Disk, &Partition, &Length) ? TmfsDisks[Disk].SectorSize : TMFS_DISK_SECTOR;
}

/* Geometry for HDIO_GETGEO: heads, sectors, cylinders, start sector */
BOOLEAN
TmfsDiskGeometry(
    _In_ PTMFS_INODE Inode,
    _Out_ PULONG Heads,
    _Out_ PULONG Sectors,
    _Out_ PULONG Cylinders,
    _Out_ PULONG64 StartSector)
{
    ULONG Disk, Partition, i;
    ULONG64 Length;

    if (!TmfsDiskOf(Inode, &Disk, &Partition, &Length))
    {
        return FALSE;
    }
    *Heads = TmfsDisks[Disk].Heads ? TmfsDisks[Disk].Heads : 255;
    *Sectors = TmfsDisks[Disk].SectorsPerTrack ? TmfsDisks[Disk].SectorsPerTrack : 63;
    *Cylinders = TmfsDisks[Disk].Cylinders;
    *StartSector = 0;
    for (i = 0; i < TmfsDisks[Disk].PartCount; i++)
    {
        if (TmfsDisks[Disk].Parts[i].Number == Partition)
        {
            *StartSector = TmfsDisks[Disk].Parts[i].Start / TmfsDisks[Disk].SectorSize;
        }
    }
    return TRUE;
}

/* Opening a disk block device: read-only (see the top of the file) */
NTSTATUS
TmfsDiskOpenCheck(
    _In_ PTMFS_INODE Inode,
    _In_ ULONG Flags)
{
    ULONG Disk, Partition;
    ULONG64 Length;

    if (!TmfsDiskOf(Inode, &Disk, &Partition, &Length))
    {
        return STATUS_NO_SUCH_DEVICE;
    }
    return ((Flags & 3) != 0) ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

/* read() at File->Offset, through a sector-aligned buffer */
NTSTATUS
TmfsDiskRead(
    _In_ PTMFS_FILE File,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG Done)
{
    ULONG Disk, Partition, Sector;
    ULONG64 Size, Start, End, Aligned;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset;
    HANDLE Handle;
    PUCHAR Bounce;
    ULONG Count;
    NTSTATUS Status;

    *Done = 0;
    if (!TmfsDiskOf(File->Inode, &Disk, &Partition, &Size))
    {
        return STATUS_NO_SUCH_DEVICE;
    }
    if (File->Offset >= Size || Length == 0)
    {
        return STATUS_END_OF_FILE;
    }
    Sector = TmfsDisks[Disk].SectorSize;
    Length = (ULONG)min((ULONG64)Length, min(Size - File->Offset, (ULONG64)TMFS_DISK_CHUNK));
    Start = File->Offset - (File->Offset % Sector);
    End = File->Offset + Length;
    Aligned = ((End + Sector - 1) / Sector) * Sector;
    Count = (ULONG)(Aligned - Start);
    Bounce = ExAllocatePoolWithTag(NonPagedPool, Count, TMFS_DISK_TAG);
    if (Bounce == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Status = TmfsDiskOpen(Disk, Partition, FILE_READ_DATA, &Handle);
    if (NT_SUCCESS(Status))
    {
        Offset.QuadPart = (LONGLONG)Start;
        Status = ZwReadFile(Handle, NULL, NULL, NULL, &IoStatus, Bounce, Count, &Offset, NULL);
        ZwClose(Handle);
    }
    if (NT_SUCCESS(Status))
    {
        ULONG Got = (ULONG)min(IoStatus.Information, (ULONG_PTR)Count);
        ULONG Skip = (ULONG)(File->Offset - Start);

        Count = (Got > Skip) ? min(Got - Skip, Length) : 0;
        __try
        {
            RtlCopyMemory(Buffer, Bounce + Skip, Count);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            Status = STATUS_ACCESS_VIOLATION;
            Count = 0;
        }
        *Done = Count;
        File->Offset += Count;
    }
    ExFreePoolWithTag(Bounce, TMFS_DISK_TAG);
    return Status;
}

/* /proc/partitions, as Linux prints it */
ULONG
TmfsDiskPartitionsText(
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    ULONG Used, Disk, i;
    CHAR Name[16];

    Used = (ULONG)_snprintf(Text, Size, "major minor  #blocks  name\n\n");
    for (Disk = 0; Disk < TMFS_DISK_MAX; Disk++)
    {
        if (!TmfsDisks[Disk].Present)
        {
            continue;
        }
        for (i = 0; i < TmfsDisks[Disk].PartCount && Used < Size; i++)
        {
            TmfsDiskName(Disk, TmfsDisks[Disk].Parts[i].Number, Name);
            Used += (ULONG)_snprintf(Text + Used, Size - Used, "%4d  %7lu %10I64u %s\n", 8,
                                     Disk * 16 + TmfsDisks[Disk].Parts[i].Number,
                                     TmfsDisks[Disk].Parts[i].Length / 1024, Name);
        }
    }
    return min(Used, Size);
}

/*
 * At boot: find the disks, make /dev/sdX[N] and their /sys devices
 * (/sys/devices/virtual/block/sdX[/sdXN], linked from /sys/block,
 * /sys/class/block and /sys/dev/block; tmfs_sysfs.c). /proc/partitions is
 * made by the Linux personality from TmfsDiskPartitionsText.
 */
VOID
TmfsDiskScan(VOID)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMFS_DENTRY Root, Dev, Block;
    ULONG Disk, i;

    if (Superblock == NULL || (Root = Superblock->Root) == NULL)
    {
        return;
    }
    Dev = TmfsLookupCachedDentry(Root, "dev", 3);
    Block = TmfsSysPath("block");
    for (Disk = 0; Disk < TMFS_DISK_MAX; Disk++)
    {
        PTMFS_DENTRY DiskDir = NULL;
        CHAR DiskName[16], DiskPath[64], Text[96];

        if (!TmfsDiskProbe(Disk, &TmfsDisks[Disk]))
        {
            continue;
        }
        TmfsDiskName(Disk, 0, DiskName);
        _snprintf(DiskPath, sizeof(DiskPath), "devices/virtual/block/%s", DiskName);
        _snprintf(Text, sizeof(Text), "MAJOR=8\nMINOR=%lu\nDEVNAME=%s\nDEVTYPE=disk\n", Disk * 16, DiskName);
        DiskDir = TmfsSysDevice(DiskPath, "block", 8, Disk * 16, TRUE, Text);
        if (DiskDir != NULL)
        {
            PTMFS_DENTRY Queue = TmfsSysDirectory(DiskDir, "queue");

            _snprintf(Text, sizeof(Text), "%I64u\n", TmfsDisks[Disk].Parts[0].Length / 512);
            TmfsSysTextFile(DiskDir, "size", Text, 0444, 0);
            TmfsSysTextFile(DiskDir, "ro", "1\n", 0444, 0);
            TmfsSysTextFile(DiskDir, "removable", "0\n", 0444, 0);
            if (Queue != NULL)
            {
                _snprintf(Text, sizeof(Text), "%lu\n", TmfsDisks[Disk].SectorSize);
                TmfsSysTextFile(Queue, "logical_block_size", Text, 0444, 0);
                TmfsSysTextFile(Queue, "physical_block_size", Text, 0444, 0);
                TmfsSysTextFile(Queue, "rotational", "0\n", 0444, 0);
                TmfsDereferenceDentry(Queue);
            }
            if (Block != NULL)
            {
                _snprintf(Text, sizeof(Text), "../%s", DiskPath);
                TmfsSysLink(Block, DiskName, Text);
            }
        }
        for (i = 0; i < TmfsDisks[Disk].PartCount; i++)
        {
            ULONG Number = TmfsDisks[Disk].Parts[i].Number;
            ULONG Minor = Disk * 16 + Number;
            CHAR Name[16], Path[96];
            PTMFS_DENTRY Node, PartDir;

            TmfsDiskName(Disk, Number, Name);
            /* /dev/sdXN: block device 8:minor, 0660 root:disk as udev makes it */
            if (Dev != NULL && NT_SUCCESS(TmfsCreateFile(Dev, Name, (ULONG)strlen(Name), 0660, &Node)))
            {
                Node->Inode->FileType = TMFS_FILE_BLOCKDEV;
                Node->Inode->DevType = TMFS_DEV_DISK;
                Node->Inode->Rdev = (8 << 8) | (Minor & 0xFF);
                Node->Inode->Gid = 6;   /* disk */
                TmfsDereferenceDentry(Node);
            }
            if (Number == 0)
            {
                continue;
            }
            _snprintf(Path, sizeof(Path), "%s/%s", DiskPath, Name);
            _snprintf(Text, sizeof(Text), "MAJOR=8\nMINOR=%lu\nDEVNAME=%s\nDEVTYPE=partition\nPARTN=%lu\n",
                      Minor, Name, Number);
            PartDir = TmfsSysDevice(Path, "block", 8, Minor, TRUE, Text);
            if (PartDir != NULL)
            {
                _snprintf(Text, sizeof(Text), "%I64u\n", TmfsDisks[Disk].Parts[i].Length / 512);
                TmfsSysTextFile(PartDir, "size", Text, 0444, 0);
                _snprintf(Text, sizeof(Text), "%I64u\n", TmfsDisks[Disk].Parts[i].Start / 512);
                TmfsSysTextFile(PartDir, "start", Text, 0444, 0);
                _snprintf(Text, sizeof(Text), "%lu\n", Number);
                TmfsSysTextFile(PartDir, "partition", Text, 0444, 0);
                TmfsSysTextFile(PartDir, "ro", "1\n", 0444, 0);
                TmfsDereferenceDentry(PartDir);
            }
        }
        if (DiskDir != NULL)
        {
            TmfsDereferenceDentry(DiskDir);
        }
        DPRINT1("TMFS disk: Harddisk%lu is /dev/%s (%lu partitions)\n", Disk, DiskName,
                TmfsDisks[Disk].PartCount - 1);
    }
    if (Block != NULL) TmfsDereferenceDentry(Block);
    if (Dev != NULL) TmfsDereferenceDentry(Dev);
}
