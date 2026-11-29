/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmfs/tmfs_dev.c
 * PURPOSE:         TimeOS In-Memory Filesystem - Device Node Operations
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
#include <internal/tmabi.h>
#define NDEBUG
#include <debug.h>

/*
 * TmfsCreateDeviceNode
 * 
 * Create a special device file in the filesystem.
 */
NTSTATUS
TmfsCreateDeviceNode(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY Parent,
    _In_ PCHAR Name,
    _In_ TMFS_DEV_TYPE DevType,
    _In_ ULONG Mode)
{
    PTMFS_INODE NewInode;
    PTMFS_DENTRY NewDentry;
    NTSTATUS Status;
    
    if (Superblock == NULL || Parent == NULL || Name == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Create inode for device */
    NewInode = TmfsCreateInode(Superblock, TMFS_FILE_CHARDEV, Mode);
    if (NewInode == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Set device type */
    NewInode->DevType = DevType;
    
    /* Create dentry */
    NewDentry = TmfsCreateDentry(
        Name,
        (ULONG)strlen(Name),
        NewInode,
        Parent
    );
    
    if (NewDentry == NULL)
    {
        TmfsDereferenceInode(NewInode);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Add to parent directory */
    Status = TmfsAddDentry(Parent, NewDentry);
    if (!NT_SUCCESS(Status))
    {
        TmfsDestroyDentry(NewDentry);
        TmfsDereferenceInode(NewInode);
        return Status;
    }
    
    DPRINT1("TMFS: Created device node '%s' (type=%d)\n", Name, DevType);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsDevTypeFromRdev
 *
 * The device behind a Linux character device number, for a node made by
 * mknod. st_rdev encoding (glibc makedev): minor bits 0-7 and 20-31, major
 * bits 8-19 and 32-43. Numbers from Linux's devices.txt: 1:3 null, 1:5 zero,
 * 1:8 random, 1:9 urandom, 5:0 tty, 5:1 console, 5:2 ptmx. Anything else has
 * no driver here (open gives -ENXIO, as on Linux).
 */
VOID (*TmfsConsoleTap)(_In_reads_bytes_(Length) PVOID Buffer, _In_ ULONG Length);

TMFS_DEV_TYPE
TmfsDevTypeFromRdev(
    _In_ ULONG64 Rdev)
{
    ULONG Major = (ULONG)(((Rdev >> 8) & 0xfff) | ((Rdev >> 32) & ~0xfffULL));
    ULONG Minor = (ULONG)((Rdev & 0xff) | ((Rdev >> 12) & ~0xffULL));

    if (Major == 1 && Minor == 3) return TMFS_DEV_NULL;
    if (Major == 1 && Minor == 5) return TMFS_DEV_ZERO;
    if (Major == 1 && (Minor == 8 || Minor == 9)) return TMFS_DEV_URANDOM;
    if (Major == 5 && (Minor == 0 || Minor == 1)) return TMFS_DEV_TTY;
    if (Major == 5 && Minor == 2) return TMFS_DEV_PTMX;
#ifdef ENABLE_TM_LINUX_INPUT
    if (Major == 13 && Minor >= 64 && Minor < 64 + 32) return TMFS_DEV_EVDEV;
#endif
#ifdef ENABLE_TM_LINUX_DRM
    if (Major == 226 && Minor == 0) return TMFS_DEV_DRM;
    if (Major == 4 && Minor < 64) return TMFS_DEV_VT;
#endif
    return TMFS_DEV_NODRIVER;
}

/*
 * TmfsReadDevice
 * 
 * Read from a device file.
 */
NTSTATUS
TmfsReadDevice(
    _In_ PTMFS_FILE File,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead)
{
    ULONG i;
    PUCHAR WritePtr;
    
    if (File == NULL || Buffer == NULL || BytesRead == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    *BytesRead = 0;
    WritePtr = (PUCHAR)Buffer;
    
    /* Check device type */
    switch (File->Inode->DevType)
    {
        case TMFS_DEV_NULL:
            /* /Devices/Hardware/null: always return EOF */
            *BytesRead = 0;
            return STATUS_END_OF_FILE;
            
        case TMFS_DEV_ZERO:
            /* /Devices/Hardware/zero: return zeros */
            RtlZeroMemory(Buffer, Length);
            *BytesRead = Length;
            return STATUS_SUCCESS;
            
        case TMFS_DEV_URANDOM:
            {
                UCHAR Chunk[256];

                for (i = 0; i < Length; i += sizeof(Chunk))
                {
                    ULONG Part = min(Length - i, (ULONG)sizeof(Chunk));

                    TmRandomBytes(Chunk, Part);
                    RtlCopyMemory(WritePtr + i, Chunk, Part);
                }
                RtlSecureZeroMemory(Chunk, sizeof(Chunk));
            }
            *BytesRead = Length;
            return STATUS_SUCCESS;
            
        case TMFS_DEV_TTY:
            /* /Devices/Hardware/tty: simple echo terminal */
            /* For now, just return what was written (echo mode) */
            /* In a real implementation, this would read from keyboard buffer */
            *BytesRead = 0;
            return STATUS_END_OF_FILE;
            
        case TMFS_DEV_PTMX:
            /* /dev/ptmx: PTY master multiplexer */
            /* Reading from ptmx returns data from slave */
            if (File->IsPtyMaster)
            {
                return TmfsReadPty(File, Buffer, Length, BytesRead);
            }
            *BytesRead = 0;
            return STATUS_END_OF_FILE;
            
        case TMFS_DEV_PTS:
            /* /dev/pts/N: PTY slave */
            if (File->IsPtySlave)
            {
                return TmfsReadPty(File, Buffer, Length, BytesRead);
            }
            *BytesRead = 0;
            return STATUS_END_OF_FILE;

#ifdef ENABLE_TM_DINIT
        case TMFS_DEV_TMINIT:
            return TmInitDeviceRead(Buffer, Length, BytesRead);
#endif
            
        default:
            DPRINT1("TMFS: Unknown device type %d\n", File->Inode->DevType);
            return STATUS_INVALID_PARAMETER;
    }
}

/*
 * TmfsWriteDevice
 * 
 * Write to a device file.
 */
NTSTATUS
TmfsWriteDevice(
    _In_ PTMFS_FILE File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesWritten)
{
    if (File == NULL || Buffer == NULL || BytesWritten == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    *BytesWritten = 0;
    
    /* Check device type */
    switch (File->Inode->DevType)
    {
        case TMFS_DEV_NULL:
            /* /Devices/Hardware/null: accept and discard all data */
            *BytesWritten = Length;
            return STATUS_SUCCESS;
            
        case TMFS_DEV_ZERO:
            /* /Devices/Hardware/zero: accept and discard all data */
            *BytesWritten = Length;
            return STATUS_SUCCESS;
            
        case TMFS_DEV_URANDOM:
            {
                UCHAR Chunk[256];
                ULONG Done;

                for (Done = 0; Done < Length; Done += sizeof(Chunk))
                {
                    ULONG Part = min(Length - Done, (ULONG)sizeof(Chunk));

                    RtlCopyMemory(Chunk, (PUCHAR)Buffer + Done, Part);
                    TmRandomAddData(Chunk, Part);
                }
                RtlSecureZeroMemory(Chunk, sizeof(Chunk));
            }
            *BytesWritten = Length;
            return STATUS_SUCCESS;
            
        case TMFS_DEV_TTY:
            /* /Devices/Hardware/tty: echo to console */
            /* Write to debug output for now */
            {
                ULONG Done;

                if (TmfsConsoleTap != NULL)
                {
                    TmfsConsoleTap(Buffer, Length);
                }
                for (Done = 0; Done < Length; Done += 256)
                {
                    ULONG Chunk = min(256UL, Length - Done);
                    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                               "[TTY] %.*s\n", Chunk, (PUCHAR)Buffer + Done);
                }
            }
            *BytesWritten = Length;
            return STATUS_SUCCESS;
            
        case TMFS_DEV_PTMX:
            /* /dev/ptmx: PTY master multiplexer */
            /* Writing to ptmx sends data to slave */
            if (File->IsPtyMaster)
            {
                return TmfsWritePty(File, Buffer, Length, BytesWritten);
            }
            *BytesWritten = Length;
            return STATUS_SUCCESS;
            
        case TMFS_DEV_PTS:
            /* /dev/pts/N: PTY slave */
            if (File->IsPtySlave)
            {
                return TmfsWritePty(File, Buffer, Length, BytesWritten);
            }
            *BytesWritten = Length;
            return STATUS_SUCCESS;

#ifdef ENABLE_TM_DINIT
        case TMFS_DEV_TMINIT:
            return TmInitDeviceWrite(Buffer, Length, BytesWritten);
#endif
            
        default:
            DPRINT1("TMFS: Unknown device type %d\n", File->Inode->DevType);
            return STATUS_INVALID_PARAMETER;
    }
}

/*
 * TmfsCreateDevDirectory
 * 
 * Create the /Devices/Hardware directory with standard device nodes.
 * In Layout E, hardware devices live under /Devices/Hardware instead of /dev.
 * Linux personality view will synthesize /dev from this directory.
 */
NTSTATUS
TmfsCreateDevDirectory(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY DevicesDir)
{
    PTMFS_DENTRY HardwareDir;
    PTMFS_DENTRY TempDir;
    NTSTATUS Status;
    
    DPRINT1("TMFS: Creating /Devices/Hardware directory\n");
    
    /* Create /Devices/Hardware directory */
    Status = TmfsCreateDirectory(
        DevicesDir,
        "Hardware",
        8,
        0755,
        &HardwareDir
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Devices/Hardware directory: 0x%lx\n", Status);
        return Status;
    }

    /* /Devices/Hardware/{input,graphics,audio,processes,sockets} */
    {
        static const struct { PCSTR Name; ULONG Length; } Categories[] =
        {
            { "input", 5 },
            { "graphics", 8 },
            { "audio", 5 },
            { "processes", 9 },
            { "sockets", 7 }
        };
        ULONG i;

        for (i = 0; i < RTL_NUMBER_OF(Categories); i++)
        {
            Status = TmfsCreateDirectory(
                HardwareDir,
                (PCHAR)Categories[i].Name,
                Categories[i].Length,
                0755,
                &TempDir);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("TMFS: Failed to create /Devices/Hardware/%s: 0x%lx\n",
                        Categories[i].Name, Status);
                TmfsDereferenceDentry(HardwareDir);
                return Status;
            }
            TmfsDereferenceDentry(TempDir);
        }
    }
    
    /* Create device nodes */
    
    /* Create /Devices/Hardware/null */
    Status = TmfsCreateDeviceNode(
        Superblock,
        HardwareDir,
        "null",
        TMFS_DEV_NULL,
        0666
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Devices/Hardware/null: 0x%lx\n", Status);
        TmfsDereferenceDentry(HardwareDir);
        return Status;
    }
    
    /* Create /Devices/Hardware/zero */
    Status = TmfsCreateDeviceNode(
        Superblock,
        HardwareDir,
        "zero",
        TMFS_DEV_ZERO,
        0666
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Devices/Hardware/zero: 0x%lx\n", Status);
        TmfsDereferenceDentry(HardwareDir);
        return Status;
    }
    
    /* Create /Devices/Hardware/urandom */
    Status = TmfsCreateDeviceNode(
        Superblock,
        HardwareDir,
        "urandom",
        TMFS_DEV_URANDOM,
        0444
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Devices/Hardware/urandom: 0x%lx\n", Status);
        TmfsDereferenceDentry(HardwareDir);
        return Status;
    }
    
    /* Create /Devices/Hardware/tty */
    Status = TmfsCreateDeviceNode(
        Superblock,
        HardwareDir,
        "tty",
        TMFS_DEV_TTY,
        0666
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Devices/Hardware/tty: 0x%lx\n", Status);
        TmfsDereferenceDentry(HardwareDir);
        return Status;
    }
    
    DPRINT1("TMFS: /Devices/Hardware directory created with device nodes\n");
    
    TmfsDereferenceDentry(HardwareDir);
    
    return STATUS_SUCCESS;
}

/*
 * TmfsCreateLinuxLibraryPaths
 * 
 * Create standard Linux library paths for glibc support.
 * This creates /lib, /lib64, /usr/lib, /usr/lib64 directories.
 */
NTSTATUS
TmfsCreateLinuxLibraryPaths(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY Root)
{
    PTMFS_DENTRY TempDir;
    NTSTATUS Status;
    
    DPRINT1("TMFS: Creating Linux library paths\n");
    
    /* Create /lib directory */
    Status = TmfsCreateDirectory(Root, "lib", 3, 0755, &TempDir);
    if (NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(TempDir);
    }
    
    /* Create /lib64 directory */
    Status = TmfsCreateDirectory(Root, "lib64", 5, 0755, &TempDir);
    if (NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(TempDir);
    }
    
    /* Create /usr directory (if not exists) */
    Status = TmfsCreateDirectory(Root, "usr", 3, 0755, &TempDir);
    if (NT_SUCCESS(Status))
    {
        /* Create /usr/lib */
        PTMFS_DENTRY UsrDir = TempDir;
        Status = TmfsCreateDirectory(UsrDir, "lib", 3, 0755, &TempDir);
        if (NT_SUCCESS(Status))
        {
            TmfsDereferenceDentry(TempDir);
        }
        
        /* Create /usr/lib64 */
        Status = TmfsCreateDirectory(UsrDir, "lib64", 5, 0755, &TempDir);
        if (NT_SUCCESS(Status))
        {
            TmfsDereferenceDentry(TempDir);
        }
        
        TmfsDereferenceDentry(UsrDir);
    }
    
    DPRINT1("TMFS: Linux library paths created successfully\n");
    
    return STATUS_SUCCESS;
}

/*
 * TmfsCreateLinuxRuntimeDirectories
 * 
 * Create Linux FHS runtime directories needed by busybox and other
 * Linux programs. These are temporary placeholders until the personality
 * view composition system is implemented.
 * 
 * Creates: /bin, /sbin, /etc, /home, /tmp, /var, /proc, /sys, /run,
 *          /opt, /root, /dev (symlink to /Devices/Hardware)
 */

static
VOID
TmfsDevAddLink(
    _In_ PTMFS_DENTRY Directory,
    _In_ PCSTR Name,
    _In_ PCSTR Target)
{
    SIZE_T Length = strlen(Target);
    PTMFS_INODE Inode;
    PTMFS_DENTRY Dentry;

    Inode = TmfsCreateInode(TmfsGlobalSuperblock, TMFS_FILE_SYMLINK, 0777);
    if (Inode == NULL)
    {
        return;
    }
    Inode->Data = ExAllocatePoolWithTag(NonPagedPool, Length + 1, 'DfmT');
    if (Inode->Data == NULL)
    {
        TmfsDestroyInode(Inode);
        return;
    }
    RtlCopyMemory(Inode->Data, Target, Length + 1);
    Inode->Size = (ULONG)Length;
    Dentry = TmfsCreateDentry((PCHAR)Name, (ULONG)strlen(Name), Inode, Directory);
    if (Dentry == NULL)
    {
        TmfsDestroyInode(Inode);
        return;
    }
    if (!NT_SUCCESS(TmfsAddDentry(Directory, Dentry)))
    {
        TmfsDestroyDentry(Dentry);
        return;
    }
    TmfsDereferenceDentry(Dentry);
    TmfsDereferenceInode(Inode);
}

NTSTATUS
TmfsCreateLinuxRuntimeDirectories(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY Root)
{
    PTMFS_DENTRY TempDir;
    NTSTATUS Status;
    
    DPRINT1("TMFS: Creating Linux runtime directories\n");
    
    /* Core binary directories */
    Status = TmfsCreateDirectory(Root, "bin", 3, 0755, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    Status = TmfsCreateDirectory(Root, "sbin", 4, 0755, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    /* /etc - system configuration */
    Status = TmfsCreateDirectory(Root, "etc", 3, 0755, &TempDir);
    if (NT_SUCCESS(Status))
    {
        PTMFS_DENTRY EtcDir = TempDir;
        
        /* Create /etc/passwd */
        {
            PTMFS_DENTRY PasswdDentry;
            Status = TmfsCreateFile(EtcDir, "passwd", 6, 0644, &PasswdDentry);
            if (NT_SUCCESS(Status))
            {
                PTMFS_FILE PasswdFile;
                Status = TmfsOpenFile(PasswdDentry, 1 /* O_WRONLY */, &PasswdFile);
                if (NT_SUCCESS(Status))
                {
                    const char PasswdContent[] = 
                        "root:x:0:0:root:/root:/bin/bash\n"
                        "nobody:x:65534:65534:nobody:/nonexistent:/usr/sbin/nologin\n";
                    ULONG Written;
                    TmfsWriteFile(PasswdFile, (PVOID)PasswdContent, 
                                  sizeof(PasswdContent) - 1, &Written);
                    TmfsCloseFile(PasswdFile);
                }
                TmfsDereferenceDentry(PasswdDentry);
            }
        }
        
        /* Create /etc/group */
        {
            PTMFS_DENTRY GroupDentry;
            Status = TmfsCreateFile(EtcDir, "group", 5, 0644, &GroupDentry);
            if (NT_SUCCESS(Status))
            {
                PTMFS_FILE GroupFile;
                Status = TmfsOpenFile(GroupDentry, 1 /* O_WRONLY */, &GroupFile);
                if (NT_SUCCESS(Status))
                {
                    const char GroupContent[] = 
                        "root:x:0:\n"
                        "nogroup:x:65534:\n";
                    ULONG Written;
                    TmfsWriteFile(GroupFile, (PVOID)GroupContent, 
                                  sizeof(GroupContent) - 1, &Written);
                    TmfsCloseFile(GroupFile);
                }
                TmfsDereferenceDentry(GroupDentry);
            }
        }
        
        /* Create /etc/shells */
        {
            PTMFS_DENTRY ShellsDentry;
            Status = TmfsCreateFile(EtcDir, "shells", 6, 0644, &ShellsDentry);
            if (NT_SUCCESS(Status))
            {
                PTMFS_FILE ShellsFile;
                Status = TmfsOpenFile(ShellsDentry, 1 /* O_WRONLY */, &ShellsFile);
                if (NT_SUCCESS(Status))
                {
                    const char ShellsContent[] = "/bin/sh\n/bin/bash\n";
                    ULONG Written;
                    TmfsWriteFile(ShellsFile, (PVOID)ShellsContent, 
                                  sizeof(ShellsContent) - 1, &Written);
                    TmfsCloseFile(ShellsFile);
                }
                TmfsDereferenceDentry(ShellsDentry);
            }
        }
        
        /* Create /etc/os-release */
        {
            PTMFS_DENTRY OsReleaseDentry;
            Status = TmfsCreateFile(EtcDir, "os-release", 10, 0644, &OsReleaseDentry);
            if (NT_SUCCESS(Status))
            {
                PTMFS_FILE OsReleaseFile;
                Status = TmfsOpenFile(OsReleaseDentry, 1 /* O_WRONLY */, &OsReleaseFile);
                if (NT_SUCCESS(Status))
                {
                    const char OsReleaseContent[] = 
                        "NAME=\"TimeOS\"\n"
                        "ID=timeos\n"
                        "VERSION=\"1.0\"\n"
                        "PRETTY_NAME=\"TimeOS 1.0\"\n"
                        "HOME_URL=\"https://timeos.org\"\n";
                    ULONG Written;
                    TmfsWriteFile(OsReleaseFile, (PVOID)OsReleaseContent, 
                                  sizeof(OsReleaseContent) - 1, &Written);
                    TmfsCloseFile(OsReleaseFile);
                }
                TmfsDereferenceDentry(OsReleaseDentry);
            }
        }
        
        TmfsDereferenceDentry(EtcDir);
    }
    
    /* /dev - device files (compatibility directory for Linux programs)
     * The canonical devices live in /Devices/Hardware, but many programs
     * expect /dev. Create it with the same device nodes.
     */
    Status = TmfsCreateDirectory(Root, "dev", 3, 0755, &TempDir);
    if (NT_SUCCESS(Status))
    {
        PTMFS_DENTRY DevDir = TempDir;
        
        /* Create device nodes in /dev */
        TmfsCreateDeviceNode(Superblock, DevDir, "null", TMFS_DEV_NULL, 0666);
        TmfsCreateDeviceNode(Superblock, DevDir, "zero", TMFS_DEV_ZERO, 0666);
        TmfsCreateDeviceNode(Superblock, DevDir, "urandom", TMFS_DEV_URANDOM, 0444);
        TmfsCreateDeviceNode(Superblock, DevDir, "random", TMFS_DEV_URANDOM, 0444);
        TmfsCreateDeviceNode(Superblock, DevDir, "tty", TMFS_DEV_TTY, 0666);
        TmfsCreateDeviceNode(Superblock, DevDir, "console", TMFS_DEV_TTY, 0600);
        TmfsCreateDeviceNode(Superblock, DevDir, "ptmx", TMFS_DEV_PTMX, 0666);
#ifdef ENABLE_TM_DINIT
        /* TimeOS init control: Dinit's nt-session service (tm-ntsession) */
        TmfsCreateDeviceNode(Superblock, DevDir, "tminit", TMFS_DEV_TMINIT, 0600);
#endif
        
        /* Create /dev/pts directory for pseudo-terminals */
        PTMFS_DENTRY PtsDir;
        Status = TmfsCreateDirectory(DevDir, "pts", 3, 0755, &PtsDir);
        if (NT_SUCCESS(Status)) TmfsDereferenceDentry(PtsDir);
        
        /* Create /dev/shm directory for shared memory */
        PTMFS_DENTRY ShmDir;
        Status = TmfsCreateDirectory(DevDir, "shm", 3, 01777, &ShmDir);
        if (NT_SUCCESS(Status)) TmfsDereferenceDentry(ShmDir);
        TmfsDevAddLink(DevDir, "fd", "/proc/self/fd");
        TmfsDevAddLink(DevDir, "stdin", "/proc/self/fd/0");
        TmfsDevAddLink(DevDir, "stdout", "/proc/self/fd/1");
        TmfsDevAddLink(DevDir, "stderr", "/proc/self/fd/2");
        
        TmfsDereferenceDentry(DevDir);
    }
    
    /* /home - user home directories */
    Status = TmfsCreateDirectory(Root, "home", 4, 0755, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    /* /root - root user home directory */
    Status = TmfsCreateDirectory(Root, "root", 4, 0700, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    /* /tmp - temporary files (world-writable with sticky bit) */
    Status = TmfsCreateDirectory(Root, "tmp", 3, 01777, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    /* /var - variable data */
    Status = TmfsCreateDirectory(Root, "var", 3, 0755, &TempDir);
    if (NT_SUCCESS(Status))
    {
        PTMFS_DENTRY VarDir = TempDir;
        
        /* /var/log */
        Status = TmfsCreateDirectory(VarDir, "log", 3, 0755, &TempDir);
        if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
        
        /* /var/run - runtime data (symlinked to /run) */
        Status = TmfsCreateDirectory(VarDir, "run", 3, 0755, &TempDir);
        if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
        
        /* /var/tmp */
        Status = TmfsCreateDirectory(VarDir, "tmp", 3, 01777, &TempDir);
        if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
        
        /* /var/cache */
        Status = TmfsCreateDirectory(VarDir, "cache", 5, 0755, &TempDir);
        if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
        
        /* /var/spool */
        Status = TmfsCreateDirectory(VarDir, "spool", 5, 0755, &TempDir);
        if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
        
        TmfsDereferenceDentry(VarDir);
    }
    
    /* /proc - process information (synthesized pseudo-filesystem) */
    Status = TmfsCreateDirectory(Root, "proc", 4, 0555, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    /* /sys - system information (synthesized pseudo-filesystem) */
    Status = TmfsCreateDirectory(Root, "sys", 3, 0555, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    /* /run - runtime data */
    Status = TmfsCreateDirectory(Root, "run", 3, 0755, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    /* /opt - optional software */
    Status = TmfsCreateDirectory(Root, "opt", 3, 0755, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    /* /mnt - mount points */
    Status = TmfsCreateDirectory(Root, "mnt", 3, 0755, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    /* /media - removable media mount points */
    Status = TmfsCreateDirectory(Root, "media", 5, 0755, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    /* /srv - service data */
    Status = TmfsCreateDirectory(Root, "srv", 3, 0755, &TempDir);
    if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
    
    /* /usr subdirectories. /usr itself usually exists already:
     * TmfsCreateLinuxLibraryPaths runs first and makes it for /usr/lib. */
    Status = TmfsCreateDirectory(Root, "usr", 3, 0755, &TempDir);
    if (!NT_SUCCESS(Status))
    {
        UNICODE_STRING UsrPath = RTL_CONSTANT_STRING(L"/usr");
        Status = TmfsLookupPath(Root, &UsrPath, &TempDir);
    }
    if (NT_SUCCESS(Status))
    {
        PTMFS_DENTRY UsrDir = TempDir;
        
        /* /usr/bin */
        Status = TmfsCreateDirectory(UsrDir, "bin", 3, 0755, &TempDir);
        if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
        
        /* /usr/sbin */
        Status = TmfsCreateDirectory(UsrDir, "sbin", 4, 0755, &TempDir);
        if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
        
        /* /usr/share */
        Status = TmfsCreateDirectory(UsrDir, "share", 5, 0755, &TempDir);
        if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
        
        /* /usr/local */
        Status = TmfsCreateDirectory(UsrDir, "local", 5, 0755, &TempDir);
        if (NT_SUCCESS(Status))
        {
            PTMFS_DENTRY LocalDir = TempDir;
            
            Status = TmfsCreateDirectory(LocalDir, "bin", 3, 0755, &TempDir);
            if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
            
            Status = TmfsCreateDirectory(LocalDir, "lib", 3, 0755, &TempDir);
            if (NT_SUCCESS(Status)) TmfsDereferenceDentry(TempDir);
            
            TmfsDereferenceDentry(LocalDir);
        }
        
        TmfsDereferenceDentry(UsrDir);
    }
    
    DPRINT1("TMFS: Linux runtime directories created successfully\n");
    
    return STATUS_SUCCESS;
}

/*
 * TmfsCreateTextFile
 * 
 * Create a regular file and fill it with a NUL-terminated text string.
 */
static NTSTATUS
TmfsCreateTextFile(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCHAR Name,
    _In_ ULONG Mode,
    _In_ PCSTR Text)
{
    PTMFS_DENTRY Dentry;
    PTMFS_FILE File;
    NTSTATUS Status;
    ULONG Written;
    ULONG Length;

    Length = (ULONG)strlen(Text);

    Status = TmfsCreateFile(Parent, Name, (ULONG)strlen(Name), Mode, &Dentry);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = TmfsOpenFile(Dentry, 1, &File);
    if (NT_SUCCESS(Status))
    {
        Status = TmfsWriteFile(File, (PVOID)Text, Length, &Written);
        TmfsCloseFile(File);
    }

    TmfsDereferenceDentry(Dentry);
    return Status;
}

/*
 * TmfsCreateStandardDirectories
 * 
 * Create standard directory structure for TimeOS Layout E.
 * Five places: System, Software, Settings, Users, Devices
 */
NTSTATUS
TmfsCreateStandardDirectories(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY Root)
{
    NTSTATUS Status;
    PTMFS_DENTRY TempDir;
    PTMFS_DENTRY SystemDir, SoftwareDir, SettingsDir, UsersDir, DevicesDir;
    
    DPRINT1("TMFS: Creating TimeOS Layout E directory structure\n");
    
    /* Create /System - sealed OS image (read-only) */
    Status = TmfsCreateDirectory(Root, "System", 6, 0555, &SystemDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /System: 0x%lx\n", Status);
        return Status;
    }
    
    /* Create /System/Generations - each OS generation */
    Status = TmfsCreateDirectory(SystemDir, "Generations", 11, 0555, &TempDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /System/Generations: 0x%lx\n", Status);
        TmfsDereferenceDentry(SystemDir);
        return Status;
    }
    
    /* Create /System/History - read-only snapshots */
    Status = TmfsCreateDirectory(SystemDir, "History", 7, 0555, &TempDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /System/History: 0x%lx\n", Status);
        TmfsDereferenceDentry(SystemDir);
        return Status;
    }
    TmfsDereferenceDentry(TempDir);

    Status = TmfsCreateTextFile(SystemDir, "README", 0444,
        "TimeOS sealed system image.\n"
        "Read-only. Snapshots are kept in History.\n");
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /System/README: 0x%lx\n", Status);
        TmfsDereferenceDentry(SystemDir);
        return Status;
    }
    
    TmfsDereferenceDentry(SystemDir);
    
    /* Create /Software - package store */
    Status = TmfsCreateDirectory(Root, "Software", 8, 0555, &SoftwareDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Software: 0x%lx\n", Status);
        return Status;
    }

    Status = TmfsCreateTextFile(SoftwareDir, "README", 0444,
        "Installed software.\n"
        "One folder per program and version; the folder tree is the package database.\n"
        "Read-only. Installs and removals go through the package manager.\n");
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Software/README: 0x%lx\n", Status);
        TmfsDereferenceDentry(SoftwareDir);
        return Status;
    }
    TmfsDereferenceDentry(SoftwareDir);
    
    /* Create /Settings - system-wide configuration */
    Status = TmfsCreateDirectory(Root, "Settings", 8, 0755, &SettingsDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Settings: 0x%lx\n", Status);
        return Status;
    }
    
    /* Create /Settings/System - OS settings */
    Status = TmfsCreateDirectory(SettingsDir, "System", 6, 0755, &TempDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Settings/System: 0x%lx\n", Status);
        TmfsDereferenceDentry(SettingsDir);
        return Status;
    }
    TmfsDereferenceDentry(TempDir);

    Status = TmfsCreateTextFile(SettingsDir, "README", 0444,
        "System-wide program settings.\n"
        "Safe to reset: resetting loses preferences only.\n"
        "System-layer writes require elevation.\n");
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Settings/README: 0x%lx\n", Status);
        TmfsDereferenceDentry(SettingsDir);
        return Status;
    }
    TmfsDereferenceDentry(SettingsDir);
    
    /* Create /Users - user directories */
    Status = TmfsCreateDirectory(Root, "Users", 5, 0755, &UsersDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Users: 0x%lx\n", Status);
        return Status;
    }

    Status = TmfsCreateTextFile(UsersDir, "README", 0444,
        "User home folders.\n"
        "These are the user's own files and are never auto-deleted.\n"
        "Cache is safe to delete at any time, nothing is lost.\n"
        "Settings are safe to reset, loses preferences only.\n"
        "Data is user work: deleting it loses work. Never auto-delete.\n");
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Users/README: 0x%lx\n", Status);
        TmfsDereferenceDentry(UsersDir);
        return Status;
    }
    TmfsDereferenceDentry(UsersDir);
    
    /* Create /Devices - storage and hardware */
    Status = TmfsCreateDirectory(Root, "Devices", 7, 0755, &DevicesDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Devices: 0x%lx\n", Status);
        return Status;
    }
    
    /* Create /Devices/Storage - disks, USB, network shares */
    Status = TmfsCreateDirectory(DevicesDir, "Storage", 7, 0755, &TempDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Devices/Storage: 0x%lx\n", Status);
        TmfsDereferenceDentry(DevicesDir);
        return Status;
    }
    TmfsDereferenceDentry(TempDir);

    Status = TmfsCreateTextFile(DevicesDir, "README", 0444,
        "Disks and hardware.\n"
        "Storage holds disks, USB and network shares, named rather than lettered.\n"
        "Hardware holds input, graphics, audio, processes and sockets.\n"
        "Hardware entries are ephemeral and are not snapshotted.\n");
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Devices/README: 0x%lx\n", Status);
        TmfsDereferenceDentry(DevicesDir);
        return Status;
    }
    
    /* Create /Devices/Hardware - input, graphics, audio, etc. */
    Status = TmfsCreateDevDirectory(Superblock, DevicesDir);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to create /Devices/Hardware: 0x%lx\n", Status);
        TmfsDereferenceDentry(DevicesDir);
        return Status;
    }
    TmfsDereferenceDentry(DevicesDir);
    
    /* Create Linux library paths for glibc support (/lib, /lib64, /usr/lib, /usr/lib64) */
    Status = TmfsCreateLinuxLibraryPaths(Superblock, Root);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Warning: Failed to create Linux library paths: 0x%lx\n", Status);
        /* Non-fatal - continue anyway */
    }
    
    /* Create Linux FHS runtime directories for busybox compatibility.
     * These will eventually be replaced by the personality's synthesized
     * FHS view, but for Phase 2 they need to exist at the root.
     */
    Status = TmfsCreateLinuxRuntimeDirectories(Superblock, Root);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Warning: Failed to create Linux runtime dirs: 0x%lx\n", Status);
        /* Non-fatal - continue anyway */
    }
    
    DPRINT1("TMFS: TimeOS File S System directory structure created successfully?\n");
    
    return STATUS_SUCCESS;
}
