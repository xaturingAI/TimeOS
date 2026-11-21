/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmfs/tmfs_sysfs.c
 * PURPOSE:         TMFS: the device tree of /sys (/sys/devices with uevent
 *                  files, and the /sys/class, /sys/block and /sys/dev links
 *                  into it)
 * PROGRAMMER:      TimeOS contributors
 *
 * Layout as on Linux (sysfs ABI documents sysfs-devices, sysfs-dev,
 * sysfs-class, and /sys of a Linux 7.3 machine): each device is a folder
 * under /sys/devices holding "uevent" (its properties, one KEY=value per
 * line), "dev" (major:minor) and "subsystem", a link to /sys/class/<name>.
 * /sys/class/<subsystem>/<device> and /sys/dev/{block,char}/<major>:<minor>
 * are links to the folder. Writing to "uevent" sends a device event; that is
 * done by the Linux personality through TmfsUeventWriteHook
 * (docs/design/linux-netlink.md).
 */

#include "tmfs.h"
#define NDEBUG
#include <debug.h>

#define TMFS_SYSFS_TAG  'sSmT'

PTMFS_ATTR_WRITE_HOOK TmfsUeventWriteHook;

static
PTMFS_DENTRY
TmfsSysRoot(VOID)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();

    if (Superblock == NULL || Superblock->Root == NULL)
    {
        return NULL;
    }
    return TmfsLookupCachedDentry(Superblock->Root, "sys", 3);
}

/* Parent/Name, made if missing; referenced */
PTMFS_DENTRY
TmfsSysDirectory(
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

/* /sys/<Path> ("a/b/c"), every folder made if missing; referenced */
PTMFS_DENTRY
TmfsSysPath(
    _In_ PCSTR Path)
{
    PTMFS_DENTRY Current = TmfsSysRoot(), Next;
    CHAR Name[64];
    PCSTR p = Path;

    while (Current != NULL && *p != '\0')
    {
        SIZE_T Length = 0;

        while (p[Length] != '\0' && p[Length] != '/')
        {
            Length++;
        }
        if (Length != 0 && Length < sizeof(Name))
        {
            RtlCopyMemory(Name, p, Length);
            Name[Length] = '\0';
            Next = TmfsSysDirectory(Current, Name);
            TmfsDereferenceDentry(Current);
            Current = Next;
        }
        p += Length;
        if (*p == '/')
        {
            p++;
        }
    }
    return Current;
}

/* A file with Text in Directory, contents fixed at boot */
VOID
TmfsSysTextFile(
    _In_ PTMFS_DENTRY Directory,
    _In_ PCSTR Name,
    _In_ PCSTR Text,
    _In_ ULONG Mode,
    _In_ TMFS_DEV_TYPE Kind)
{
    PTMFS_DENTRY Dentry;
    PTMFS_FILE File;
    ULONG Written;

    if (NT_SUCCESS(TmfsCreateFile(Directory, (PCHAR)Name, (ULONG)strlen(Name), Mode, &Dentry)))
    {
        if (NT_SUCCESS(TmfsOpenFile(Dentry, 1, &File)))
        {
            TmfsWriteFile(File, (PVOID)Text, (ULONG)strlen(Text), &Written);
            TmfsCloseFile(File);
        }
        /* set after the contents are in: a uevent file's writes are events */
        Dentry->Inode->DevType = Kind;
        TmfsDereferenceDentry(Dentry);
    }
}

VOID
TmfsSysLink(
    _In_ PTMFS_DENTRY Directory,
    _In_ PCSTR Name,
    _In_ PCSTR Target)
{
    PTMFS_INODE Inode;
    PTMFS_DENTRY Dentry;
    SIZE_T Length = strlen(Target);

    if ((Dentry = TmfsLookupCachedDentry(Directory, (PCHAR)Name, (ULONG)strlen(Name))) != NULL)
    {
        TmfsDereferenceDentry(Dentry);
        return;
    }
    Inode = TmfsCreateInode(TmfsGetSuperblock(), TMFS_FILE_SYMLINK, 0777);
    if (Inode == NULL)
    {
        return;
    }
    Inode->Data = ExAllocatePoolWithTag(NonPagedPool, Length + 1, 'DfmT');
    if (Inode->Data != NULL)
    {
        RtlCopyMemory(Inode->Data, Target, Length + 1);
        Inode->Size = (ULONG)Length;
        Dentry = TmfsCreateDentry((PCHAR)Name, (ULONG)strlen(Name), Inode, Directory);
        if (Dentry != NULL && !NT_SUCCESS(TmfsAddDentry(Directory, Dentry)))
        {
            TmfsDestroyDentry(Dentry);
            Dentry = NULL;
        }
        if (Dentry != NULL)
        {
            TmfsDereferenceDentry(Dentry);
        }
    }
    TmfsDereferenceInode(Inode);
}

/* "../" once per folder in Path ("devices/virtual/mem/null" gives 4) */
static
VOID
TmfsSysUp(
    _Out_writes_(Size) PCHAR Buffer,
    _In_ SIZE_T Size,
    _In_ PCSTR Path)
{
    SIZE_T Used = 0;
    PCSTR p;

    Buffer[0] = '\0';
    for (p = Path; ; p++)
    {
        if (*p == '/' || *p == '\0')
        {
            if (Used + 3 < Size)
            {
                RtlCopyMemory(Buffer + Used, "../", 3);
                Used += 3;
                Buffer[Used] = '\0';
            }
            if (*p == '\0')
            {
                break;
            }
        }
    }
}

/*
 * A device: /sys/<DevPath> ("devices/virtual/mem/null") with uevent, dev and
 * subsystem; /sys/class/<Subsystem>/<Name> and, when Major is not 0,
 * /sys/dev/<block|char>/<Major>:<Minor> lead to it. Uevent is the text of
 * the uevent file (MAJOR, MINOR, DEVNAME... lines). Returns the device's
 * folder, referenced, for more attributes, or NULL.
 */
PTMFS_DENTRY
TmfsSysDevice(
    _In_ PCSTR DevPath,
    _In_ PCSTR Subsystem,
    _In_ ULONG Major,
    _In_ ULONG Minor,
    _In_ BOOLEAN Block,
    _In_ PCSTR Uevent)
{
    PTMFS_DENTRY Device, Class, Links;
    CHAR Up[64], Text[192], Name[32];
    PCSTR Last = strrchr(DevPath, '/');

    Device = TmfsSysPath(DevPath);
    if (Device == NULL)
    {
        return NULL;
    }
    Last = (Last != NULL) ? Last + 1 : DevPath;
    TmfsSysTextFile(Device, "uevent", Uevent, 0644, TMFS_DEV_SYS_UEVENT);
    if (Major != 0)
    {
        _snprintf(Text, sizeof(Text), "%lu:%lu\n", Major, Minor);
        TmfsSysTextFile(Device, "dev", Text, 0444, 0);
    }
    TmfsSysUp(Up, sizeof(Up), DevPath);
    _snprintf(Text, sizeof(Text), "%sclass/%s", Up, Subsystem);
    TmfsSysLink(Device, "subsystem", Text);

    _snprintf(Text, sizeof(Text), "class/%s", Subsystem);
    if ((Class = TmfsSysPath(Text)) != NULL)
    {
        _snprintf(Text, sizeof(Text), "../../%s", DevPath);
        TmfsSysLink(Class, Last, Text);
        TmfsDereferenceDentry(Class);
    }
    if (Major != 0 && (Links = TmfsSysPath(Block ? "dev/block" : "dev/char")) != NULL)
    {
        _snprintf(Name, sizeof(Name), "%lu:%lu", Major, Minor);
        _snprintf(Text, sizeof(Text), "../../%s", DevPath);
        TmfsSysLink(Links, Name, Text);
        TmfsDereferenceDentry(Links);
    }
    return Device;
}

/*
 * At boot: the memory and terminal character devices TMFS has in /dev, and
 * /sys/kernel/uevent_seqnum (kept up to date by the Linux personality).
 */
VOID
TmfsSysScan(VOID)
{
    static const struct { PCSTR Name; ULONG Minor; } Mem[] =
    {
        { "null", 3 }, { "zero", 5 }, { "random", 8 }, { "urandom", 9 },
    };
    PTMFS_DENTRY Device, Kernel;
    CHAR Path[64], Uevent[96];
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(Mem); i++)
    {
        _snprintf(Path, sizeof(Path), "devices/virtual/mem/%s", Mem[i].Name);
        _snprintf(Uevent, sizeof(Uevent), "MAJOR=1\nMINOR=%lu\nDEVNAME=%s\nDEVMODE=0666\n", Mem[i].Minor, Mem[i].Name);
        if ((Device = TmfsSysDevice(Path, "mem", 1, Mem[i].Minor, FALSE, Uevent)) != NULL)
        {
            TmfsDereferenceDentry(Device);
        }
    }
    if ((Device = TmfsSysDevice("devices/virtual/tty/tty", "tty", 5, 0, FALSE,
                                "MAJOR=5\nMINOR=0\nDEVNAME=tty\nDEVMODE=0666\n")) != NULL)
    {
        TmfsDereferenceDentry(Device);
    }
    if ((Device = TmfsSysDevice("devices/virtual/tty/ptmx", "tty", 5, 2, FALSE,
                                "MAJOR=5\nMINOR=2\nDEVNAME=ptmx\nDEVMODE=0666\n")) != NULL)
    {
        TmfsDereferenceDentry(Device);
    }
    if ((Kernel = TmfsSysPath("kernel")) != NULL)
    {
        PTMFS_DENTRY Seqnum;

        /* room for any number; the personality rewrites it on open */
        TmfsSysTextFile(Kernel, "uevent_seqnum", "0\n                              ", 0444, TMFS_DEV_SYS_SEQNUM);
        if ((Seqnum = TmfsLookupCachedDentry(Kernel, "uevent_seqnum", 13)) != NULL)
        {
            ExAcquireFastMutex(&Seqnum->Inode->Lock);
            Seqnum->Inode->Size = 2;
            Seqnum->Inode->DataSize = 2;
            ExReleaseFastMutex(&Seqnum->Inode->Lock);
            TmfsDereferenceDentry(Seqnum);
        }
        /* no helper program is ever run: read-only, empty */
        TmfsSysTextFile(Kernel, "uevent_helper", "\n", 0444, 0);
        TmfsDereferenceDentry(Kernel);
    }
}
