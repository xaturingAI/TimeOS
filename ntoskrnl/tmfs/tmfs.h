/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmfs/tmfs.h
 * PURPOSE:         TimeOS In-Memory Filesystem (tmpfs-style) for Linux personality
 * PROGRAMMER:      TimeOS contributors
 */

#ifndef _TMFS_H_
#define _TMFS_H_

#include <ntoskrnl.h>

/* Filesystem magic number */
#define TMFS_MAGIC 0x544D4653  /* "TMFS" */

/* Forward declarations */
typedef struct _TMFS_SUPERBLOCK TMFS_SUPERBLOCK, *PTMFS_SUPERBLOCK;
typedef struct _TMFS_INODE TMFS_INODE, *PTMFS_INODE;
typedef struct _TMFS_DENTRY TMFS_DENTRY, *PTMFS_DENTRY;
typedef struct _TMFS_FILE TMFS_FILE, *PTMFS_FILE;

/* File types */
typedef enum _TMFS_FILE_TYPE {
    TMFS_FILE_REGULAR = 0,
    TMFS_FILE_DIRECTORY = 1,
    TMFS_FILE_SYMLINK = 2,
    TMFS_FILE_CHARDEV = 3,
    TMFS_FILE_BLOCKDEV = 4,
    TMFS_FILE_FIFO = 5,
    TMFS_FILE_SOCKET = 6
} TMFS_FILE_TYPE;

/* Device types for special device files */
typedef enum _TMFS_DEV_TYPE {
    TMFS_DEV_NULL = 0,
    TMFS_DEV_ZERO = 1,
    TMFS_DEV_URANDOM = 2,
    TMFS_DEV_TTY = 3,
    TMFS_DEV_PTMX = 4,      /* PTY master multiplexer */
    TMFS_DEV_PTS = 5,       /* PTY slave */
    TMFS_DEV_TMINIT = 6,    /* /dev/tminit: TimeOS init control (tmabi_init.c) */
    TMFS_DEV_DYNLINK = 7,
    TMFS_DEV_NODRIVER = 8,  /* made by mknod for a device number with no driver: open gives -ENXIO */
    TMFS_DEV_DISK = 9,      /* /dev/sdX[N]: an NT disk or partition (tmfs_disk.c) */
    TMFS_DEV_EVDEV = 10,    /* /dev/input/eventN (tmabi_linux_input.c) */
    TMFS_DEV_DRM = 11,      /* /dev/dri/card0 (tmabi_linux_drm.c) */
    TMFS_DEV_VT = 12        /* /dev/tty0../dev/tty63 (tmabi_linux_vt.c) */
} TMFS_DEV_TYPE;

#define TMFS_DEV_GENERATED  0x80
/* Regular files of /sys (tmfs_sysfs.c): a device's uevent file (writes
 * are events, TmfsUeventWriteHook) and /sys/kernel/uevent_seqnum
 * (rewritten on open through TmfsOpenRefreshHook) */
#define TMFS_DEV_SYS_UEVENT ((TMFS_DEV_TYPE)0x6F)
#define TMFS_DEV_SYS_SEQNUM ((TMFS_DEV_TYPE)0x6E)

/* PTY (Pseudo-Terminal) structures */

/* Termios structure - POSIX terminal I/O */
typedef struct _TERMIO {
    ULONG c_iflag;  /* Input mode flags */
    ULONG c_oflag;  /* Output mode flags */
    ULONG c_cflag;  /* Control mode flags */
    ULONG c_lflag;  /* Local mode flags */
    UCHAR c_cc[32]; /* Control characters */
} TERMIO, *PTERMIO;

/* Input mode flags (c_iflag) */
#define IGNBRK  0000001  /* Ignore BREAK condition */
#define BRKINT  0000002  /* Map BREAK to SIGINT */
#define IGNPAR  0000004  /* Ignore parity errors */
#define PARMRK  0000010  /* Mark parity errors */
#define INPCK   0000020  /* Enable input parity check */
#define ISTRIP  0000040  /* Strip character to 7 bits */
#define INLCR   0000100  /* Map NL to CR on input */
#define IGNCR   0000200  /* Ignore CR */
#define ICRNL   0000400  /* Map CR to NL on input */
#define IUCLC   0001000  /* Map upper to lower case */
#define IXON    0002000  /* Enable start/stop output control */
#define IXANY   0004000  /* Any character restarts output */
#define IXOFF   0010000  /* Enable start/stop input control */
#define IMAXBEL 0020000  /* Ring bell when input queue full */
#define IUTF8   0040000  /* Input is UTF-8 */

/* Output mode flags (c_oflag) */
#define OPOST   0000001  /* Post-process output */
#define OLCUC   0000002  /* Map lower to upper case */
#define ONLCR   0000004  /* Map NL to CR-NL on output */
#define OCRNL   0000010  /* Map CR to NL on output */
#define ONOCR   0000020  /* No CR output at column 0 */
#define ONLRET  0000040  /* NL performs CR function */
#define OFILL   0000100  /* Use fill characters for delay */
#define OFDEL   0000200  /* Fill is DEL, else NUL */
#define NLDLY   0000400  /* NL delay mask */
#define NL0     0000000  /* NL delay type 0 */
#define NL1     0000400  /* NL delay type 1 */
#define CRDLY   0003000  /* CR delay mask */
#define CR0     0000000  /* CR delay type 0 */
#define CR1     0001000  /* CR delay type 1 */
#define CR2     0002000  /* CR delay type 2 */
#define CR3     0003000  /* CR delay type 3 */
#define TABDLY  0014000  /* Horizontal tab delay mask */
#define TAB0    0000000  /* Horizontal tab delay type 0 */
#define TAB1    0004000  /* Horizontal tab delay type 1 */
#define TAB2    0010000  /* Horizontal tab delay type 2 */
#define TAB3    0014000  /* Expand tabs to spaces */
#define BSDLY   0020000  /* Backspace delay mask */
#define BS0     0000000  /* Backspace delay type 0 */
#define BS1     0020000  /* Backspace delay type 1 */
#define VTDLY   0040000  /* Vertical tab delay mask */
#define VT0     0000000  /* Vertical tab delay type 0 */
#define VT1     0040000  /* Vertical tab delay type 1 */
#define FFDLY   0100000  /* Form feed delay mask */
#define FF0     0000000  /* Form feed delay type 0 */
#define FF1     0100000  /* Form feed delay type 1 */

/* Control mode flags (c_cflag) */
#define CSIZE   0000060  /* Character size mask */
#define CS5     0000000  /* 5 bits */
#define CS6     0000020  /* 6 bits */
#define CS7     0000040  /* 7 bits */
#define CS8     0000060  /* 8 bits */
#define CSTOPB  0000100  /* Send 2 stop bits */
#define CREAD   0000200  /* Enable receiver */
#define PARENB  0000400  /* Parity enable */
#define PARODD  0001000  /* Odd parity */
#define HUPCL   0002000  /* Hang up on last close */
#define CLOCAL  0004000  /* Ignore modem status lines */
#define CBAUD   0010017  /* Baud speed mask */
#define CBAUDEX 0010000  /* Extra baud speed mask */
#define B0      0000000  /* Hang up */
#define B50     0000001  /* 50 baud */
#define B75     0000002  /* 75 baud */
#define B110    0000003  /* 110 baud */
#define B134    0000004  /* 134.5 baud */
#define B150    0000005  /* 150 baud */
#define B200    0000006  /* 200 baud */
#define B300    0000007  /* 300 baud */
#define B600    0000010  /* 600 baud */
#define B1200   0000011  /* 1200 baud */
#define B1800   0000012  /* 1800 baud */
#define B2400   0000013  /* 2400 baud */
#define B4800   0000014  /* 4800 baud */
#define B9600   0000015  /* 9600 baud */
#define B19200  0000016  /* 19200 baud */
#define B38400  0000017  /* 38400 baud */
#define B57600  0010001  /* 57600 baud */
#define B115200 0010002  /* 115200 baud */
#define B230400 0010003  /* 230400 baud */
#define B460800 0010004  /* 460800 baud */
#define B500000 0010005  /* 500000 baud */
#define B576000 0010006  /* 576000 baud */
#define B921600 0010007  /* 921600 baud */
#define B1000000 0010010 /* 1000000 baud */
#define B1152000 0010011 /* 1152000 baud */
#define B1500000 0010012 /* 1500000 baud */
#define B2000000 0010013 /* 2000000 baud */
#define B2500000 0010014 /* 2500000 baud */
#define B3000000 0010015 /* 3000000 baud */
#define B3500000 0010016 /* 3500000 baud */
#define B4000000 0010017 /* 4000000 baud */

/* Local mode flags (c_lflag) */
#define ISIG    0000001  /* Enable signals */
#define ICANON  0000002  /* Canonical mode */
#define XCASE   0000004  /* Canonical upper/lower presentation */
#define ECHO    0000010  /* Echo input */
#define ECHOE   0000020  /* Echo erase character as BS-SP-BS */
#define ECHOK   0000040  /* Echo NL after line kill */
#define ECHONL  0000100  /* Echo NL even if ECHO is off */
#define NOFLSH  0000200  /* Disable flush after interrupt */
#define TOSTOP  0000400  /* Send SIGTTOU for background output */
#define ECHOCTL 0001000  /* Echo control characters as ^X */
#define ECHOPRT 0002000  /* Visual erase mode for hardcopy */
#define ECHOKE  0004000  /* BS-SP-BS entire line on line kill */
#define FLUSHO  0010000  /* Output being flushed */
#define PENDIN  0040000  /* Retype pending input */
#define IEXTEN  0100000  /* Enable extended input processing */

/* Control character indices */
#define VINTR    0  /* Interrupt (^C) */
#define VQUIT    1  /* Quit (^\) */
#define VERASE   2  /* Erase (DEL) */
#define VKILL    3  /* Kill (^U) */
#define VEOF     4  /* EOF (^D) */
#define VTIME    5  /* Timeout (deciseconds) */
#define VMIN     6  /* Minimum characters */
#define VSWTC    7  /* Switch */
#define VSTART   8  /* Start (^Q) */
#define VSTOP    9  /* Stop (^S) */
#define VSUSP   10  /* Suspend (^Z) */
#define VEOL    11  /* EOL */
#define VREPRINT 12 /* Reprint (^R) */
#define VDISCARD 13 /* Discard (^O) */
#define VWERASE 14  /* Word erase (^W) */
#define VLNEXT  15  /* Literal next (^V) */
#define VEOL2   16  /* EOL2 */

/* Default terminal settings */
#define TERMIOS_DEFAULT_IFLAG (ICRNL | IXON)
#define TERMIOS_DEFAULT_OFLAG (OPOST | ONLCR)
#define TERMIOS_DEFAULT_CFLAG (CS8 | CREAD | CLOCAL)
#define TERMIOS_DEFAULT_LFLAG (ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE | IEXTEN)

typedef struct _TMFS_PTY_PAIR {
    ULONG PtyIndex;              /* PTY number (0, 1, 2, ...) */
    PTMFS_FILE MasterFile;       /* Master side (/dev/ptmx) */
    PTMFS_FILE SlaveFile;        /* Slave side (/dev/pts/N) */
    
    /* Terminal line discipline state */
    TERMIO Termios;              /* Terminal I/O settings */
    
    /* Line discipline buffers */
    PUCHAR CanonicalBuffer;      /* Canonical mode input buffer */
    ULONG CanonicalBufferPos;    /* Current position in canonical buffer */
    ULONG CanonicalBufferSize;   /* Size of canonical buffer */
    
    /* Input buffer for slave side */
    PVOID InputBuffer;
    ULONG InputBufferSize;
    ULONG InputBufferPos;
    ULONG InputBufferWritePos;   /* Write position for circular buffer */
    
    /* Output buffer for master side */
    PVOID OutputBuffer;
    ULONG OutputBufferSize;
    ULONG OutputBufferPos;
    ULONG OutputBufferWritePos;  /* Write position for circular buffer */
    
    /* Flow control state */
    BOOLEAN InputStopped;        /* Input is stopped (XOFF received) */
    BOOLEAN OutputStopped;       /* Output is stopped (XOFF sent) */
    
    /* Window size */
    USHORT WindowRows;
    USHORT WindowCols;
    
    /* Process group for job control */
    ULONG ProcessGroupId;
    ULONG SessionId;
    
    /* Synchronization */
    FAST_MUTEX Lock;
    KEVENT InputEvent;           /* Signaled when input available */
    KEVENT OutputEvent;          /* Signaled when output available */
    
    LIST_ENTRY ListEntry;        /* Link in global PTY list */
} TMFS_PTY_PAIR, *PTMFS_PTY_PAIR;

/* Inode structure */
struct _TMFS_INODE {
    ULONG InodeNumber;
    TMFS_FILE_TYPE FileType;
    ULONG Mode;           /* POSIX mode (permissions) */
    ULONG Uid;
    ULONG Gid;
    ULONG Nlink;
    ULONG Size;
    ULONG Atime;          /* Access time */
    ULONG Mtime;          /* Modification time */
    ULONG Ctime;          /* Change time */
    
    /* For regular files: data buffer */
    PVOID Data;
    ULONG DataSize;
    ULONG DataCapacity;
    PVOID Section;
    ULONG Seals;
    BOOLEAN Memfd;
    BOOLEAN Linkable;

    /* Extended attributes (tmfs_xattr.c) */
    PVOID Xattrs;
    ULONG XattrBytes;

    /* Persistent store (tmfs_store.c). StoreBlob: the blob on disk that holds
     * this regular file's data as of the last save (0: none). StoreDirty: the
     * data changed since. StoreSkip: the file holds content of the boot image
     * (TimeOS's own programs and services), which is not saved: it is copied
     * again at every boot, so it always matches the kernel. */
    ULONG64 StoreBlob;
    BOOLEAN StoreDirty;
    BOOLEAN StoreSkip;
    /* Used by a save while it walks the tree (under the store lock): the
     * walk that last met this inode, and its index entry then, so a second
     * name of the same inode is saved as a hard link. */
    ULONG StoreWalk;
    ULONG StoreEntry;

    /* NT drives (tmfs_host.c): Host marks an entry of a drive;
     * HostRootPath ("\??\X:") the folder that is a drive's root;
     * HostDrives /mnt and /Devices/Storage (a miss looks for new drives);
     * HostSeen the last directory listing that saw it; HostOpens how many
     * open files hold its data; HostSize its size on the drive. */
    BOOLEAN Host;
    BOOLEAN HostDrives;
    PWCHAR HostRootPath;
    ULONG HostSeen;
    LONG HostOpens;
    ULONG64 HostSize;
    
    /* For device files */
    TMFS_DEV_TYPE DevType;
    /* Device number of a node made by mknod (Linux st_rdev encoding); 0 for
     * the nodes TMFS makes itself */
    ULONG64 Rdev;
    
    /* For symlinks */
    PCHAR SymlinkTarget;
    
    /* Reference count */
    LONG RefCount;
    
    /* Lock for synchronization */
    FAST_MUTEX Lock;
    
    /* Link in superblock's inode list */
    LIST_ENTRY ListEntry;
    
    /* Back-reference to superblock */
    PTMFS_SUPERBLOCK Superblock;
};

#define TMFS_SEAL_SEAL          0x0001
#define TMFS_SEAL_SHRINK        0x0002
#define TMFS_SEAL_GROW          0x0004
#define TMFS_SEAL_WRITE         0x0008
#define TMFS_SEAL_FUTURE_WRITE  0x0010
#define TMFS_STATUS_SEALED      STATUS_MEDIA_WRITE_PROTECTED
#define TMFS_STATUS_INTERRUPTED STATUS_CANCELLED

/* Directory entry structure */
struct _TMFS_DENTRY {
    PCHAR Name;
    ULONG NameLength;
    PTMFS_INODE Inode;
    PTMFS_DENTRY Parent;
    
    /* For directories: list of children */
    LIST_ENTRY Children;
    LIST_ENTRY Sibling;    /* Link in parent's children list */

    /* Order in which names were added to directories, filesystem-wide.
     * A directory listing remembers the last one it returned, so entries
     * removed or added between two getdents calls do not upset it. */
    ULONG64 Sequence;
    
    /* Reference count */
    LONG RefCount;

    LONG MountCount;
    
    /* Lock for synchronization */
    FAST_MUTEX Lock;
};

/* Superblock structure */
struct _TMFS_SUPERBLOCK {
    ULONG Magic;
    ULONG BlockSize;
    ULONG MaxInodes;
    ULONG NextInodeNumber;
    PTMFS_DENTRY Root;
    
    /* Global inode list */
    LIST_ENTRY InodeList;
    LONG InodeCount;
    
    /* Lock for synchronization */
    FAST_MUTEX Lock;
};

/* File structure (open file description) */
struct _TMFS_FILE {
    PTMFS_INODE Inode;
    PTMFS_DENTRY Dentry;
    ULONG Flags;          /* O_RDONLY, O_WRONLY, O_RDWR, etc. */
    ULONG64 Offset;       /* Current file offset */
    
    /* For directories: Sequence of the last entry a listing returned
     * (DirCurrent is no longer used: it pointed into the list and dangled
     * when that entry was removed) */
    PLIST_ENTRY DirCurrent;
    ULONG64 DirSequence;
    
    /* For pipes */
    BOOLEAN IsPipeReadEnd;
    BOOLEAN IsPipeWriteEnd;
    PVOID PipeBuffer;
    
    /* For PTY devices */
    BOOLEAN IsPtyMaster;
    BOOLEAN IsPtySlave;
    PVOID PtyContext;     /* Points to TMFS_PTY_PAIR */

    /* For objects owned by an ABI personality (epoll, timerfd, signalfd,
     * sockets). TMFS only stores them and calls SpecialClose when the last
     * reference goes away. SpecialType 0 means an ordinary file. */
    ULONG SpecialType;
    PVOID SpecialContext;
    VOID (*SpecialClose)(struct _TMFS_FILE *File);
    
    /* Reference count */
    LONG RefCount;
};

/* Pipe operations */
NTSTATUS TmfsCreatePipe(
    _Out_ PTMFS_FILE *ReadFile,
    _Out_ PTMFS_FILE *WriteFile,
    _In_ ULONG Flags);

NTSTATUS TmfsReadPipe(
    _In_ PTMFS_FILE File,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead);

NTSTATUS TmfsPipeSize(
    _In_ PTMFS_FILE File,
    _In_ ULONG NewSize,
    _Out_ PULONG Size);

NTSTATUS TmfsWritePipe(
    _In_ PTMFS_FILE File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesWritten);

ULONG TmfsPipePollEvents(
    _In_ PTMFS_FILE File);

#define TMFS_PIPE_PEEK      0x1
#define TMFS_PIPE_NONBLOCK  0x2

NTSTATUS TmfsReadPipeEx(
    _In_ PTMFS_FILE File,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _In_ ULONG Options,
    _Out_ PULONG BytesRead);

NTSTATUS TmfsWritePipeEx(
    _In_ PTMFS_FILE File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _In_ ULONG Options,
    _Out_ PULONG BytesWritten);

VOID TmfsPipeDiscard(
    _In_ PTMFS_FILE File,
    _In_ ULONG Count);

NTSTATUS TmfsPipeToPipe(
    _In_ PTMFS_FILE In,
    _In_ PTMFS_FILE Out,
    _In_ ULONG Length,
    _In_ ULONG Options,
    _Out_ PULONG Moved);

VOID TmfsClosePipeEnd(
    _In_ PTMFS_FILE File);

NTSTATUS TmfsOpenFifo(
    _Inout_ PTMFS_FILE File,
    _In_ ULONG Flags);

/* NT drives as /Devices/Storage/<label> and /mnt/<letter> (tmfs_host.c) */
BOOLEAN TmfsIsHost(_In_opt_ PTMFS_DENTRY Dentry);
extern VOID (*TmfsConsoleTap)(_In_reads_bytes_(Length) PVOID Buffer, _In_ ULONG Length);
NTSTATUS TmfsHostNtPath(_In_ PTMFS_DENTRY Dentry, _Out_ PUNICODE_STRING Path);
VOID TmfsHostNtPathFree(_Inout_ PUNICODE_STRING Path);
PTMFS_DENTRY TmfsLookupCachedDentry(_In_ PTMFS_DENTRY Parent, _In_ PCHAR Name, _In_ ULONG NameLength);
PTMFS_DENTRY TmfsHostLookup(_In_ PTMFS_DENTRY Parent, _In_ PCSTR Name, _In_ ULONG Length);
VOID TmfsHostSyncDirectory(_In_ PTMFS_DENTRY Directory);
NTSTATUS TmfsHostOpen(_In_ PTMFS_DENTRY Dentry);
VOID TmfsHostClose(_In_ PTMFS_FILE File);
NTSTATUS TmfsHostSync(_In_ PTMFS_DENTRY Dentry);
NTSTATUS TmfsHostCreate(_In_ PTMFS_DENTRY Parent, _In_ PCSTR Name, _In_ ULONG Length, _In_ BOOLEAN Directory);
NTSTATUS TmfsHostRemove(_In_ PTMFS_DENTRY Child);
NTSTATUS TmfsHostRename(_In_ PTMFS_DENTRY Child, _In_ PTMFS_DENTRY NewParent, _In_ PCSTR NewName,
                        _In_ ULONG NewLength);
NTSTATUS TmfsHostSetTimes(_In_ PTMFS_DENTRY Dentry, _In_ LONG64 AccessUnix, _In_ LONG64 WriteUnix);
VOID TmfsHostScanDrives(VOID);
VOID TmfsHostMissedDrive(VOID);
ULONG TmfsHostFsMagic(_In_ PTMFS_DENTRY Dentry);

/* Device type for a Linux device number (st_rdev encoding), as mknod makes it */
TMFS_DEV_TYPE TmfsDevTypeFromRdev(
    _In_ ULONG64 Rdev);

/* Filesystem globals */
extern PTMFS_SUPERBLOCK TmfsGlobalSuperblock;

/* Persistent store of the Linux root (tmfs_store.c, docs/design/linux-persistent-root.md) */
#define TMFS_STORE_LOADED       0   /* a saved root was loaded */
#define TMFS_STORE_EMPTY        1   /* a store exists but holds no saved root yet */
#define TMFS_STORE_NONE         2   /* no store: the root lives in memory only */
ULONG TmfsStoreLoad(VOID);
VOID TmfsStoreStart(VOID);
NTSTATUS TmfsStoreFlush(VOID);
VOID TmfsStoreShutdown(VOID);
VOID TmfsStoreMarkBootContent(_In_ PTMFS_DENTRY Dentry);

/* Initialization/Cleanup */
NTSTATUS TmfsInitialize(VOID);
VOID TmfsCleanup(VOID);

/* Superblock operations */
PTMFS_SUPERBLOCK TmfsGetSuperblock(VOID);

/* tmfs_disk.c: NT disks as /dev/sdX[N] block devices */
VOID TmfsDiskScan(VOID);
ULONG64 TmfsDiskSize(_In_ PTMFS_INODE Inode);
ULONG TmfsDiskSectorSize(_In_ PTMFS_INODE Inode);
BOOLEAN TmfsDiskGeometry(_In_ PTMFS_INODE Inode, _Out_ PULONG Heads, _Out_ PULONG Sectors, _Out_ PULONG Cylinders,
                         _Out_ PULONG64 StartSector);
NTSTATUS TmfsDiskOpenCheck(_In_ PTMFS_INODE Inode, _In_ ULONG Flags);
NTSTATUS TmfsDiskRead(_In_ PTMFS_FILE File, _Out_writes_bytes_(Length) PVOID Buffer, _In_ ULONG Length,
                      _Out_ PULONG Done);
typedef NTSTATUS (NTAPI *PTMFS_ATTR_WRITE_HOOK)(_In_ PTMFS_FILE File, _In_reads_bytes_(Length) PVOID Buffer,
                                               _In_ ULONG Length, _Out_ PULONG Written);
extern PTMFS_ATTR_WRITE_HOOK TmfsUeventWriteHook;
PTMFS_DENTRY TmfsSysDirectory(_In_ PTMFS_DENTRY Parent, _In_ PCSTR Name);
PTMFS_DENTRY TmfsSysPath(_In_ PCSTR Path);
VOID TmfsSysTextFile(_In_ PTMFS_DENTRY Directory, _In_ PCSTR Name, _In_ PCSTR Text, _In_ ULONG Mode,
                     _In_ TMFS_DEV_TYPE Kind);
VOID TmfsSysLink(_In_ PTMFS_DENTRY Directory, _In_ PCSTR Name, _In_ PCSTR Target);
PTMFS_DENTRY TmfsSysDevice(_In_ PCSTR DevPath, _In_ PCSTR Subsystem, _In_ ULONG Major, _In_ ULONG Minor,
                           _In_ BOOLEAN Block, _In_ PCSTR Uevent);
VOID TmfsSysScan(VOID);
ULONG TmfsDiskPartitionsText(_Out_writes_(Size) PCHAR Text, _In_ ULONG Size);

/* Inode operations */
PTMFS_INODE TmfsCreateInode(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ TMFS_FILE_TYPE FileType,
    _In_ ULONG Mode);

VOID TmfsDestroyInode(
    _In_ PTMFS_INODE Inode);

PTMFS_INODE TmfsReferenceInode(
    _In_ PTMFS_INODE Inode);

VOID TmfsDereferenceInode(
    _In_ PTMFS_INODE Inode);

/* Dentry operations */
PTMFS_DENTRY TmfsCreateDentry(
    _In_ PCHAR Name,
    _In_ ULONG NameLength,
    _In_ PTMFS_INODE Inode,
    _In_opt_ PTMFS_DENTRY Parent);

VOID TmfsDestroyDentry(
    _In_ PTMFS_DENTRY Dentry);

PTMFS_DENTRY TmfsLookupDentry(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCHAR Name,
    _In_ ULONG NameLength);

NTSTATUS TmfsAddDentry(
    _In_ PTMFS_DENTRY Parent,
    _In_ PTMFS_DENTRY Child);

NTSTATUS TmfsRemoveDentry(
    _In_ PTMFS_DENTRY Parent,
    _In_ PTMFS_DENTRY Child);

PTMFS_DENTRY TmfsReferenceDentry(
    _In_ PTMFS_DENTRY Dentry);

VOID TmfsDereferenceDentry(
    _In_ PTMFS_DENTRY Dentry);

NTSTATUS TmfsCreateFile(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCHAR Name,
    _In_ ULONG NameLength,
    _In_ ULONG Mode,
    _Out_ PTMFS_DENTRY *NewDentry);

/* File operations */
NTSTATUS TmfsOpenFile(
    _In_ PTMFS_DENTRY Dentry,
    _In_ ULONG Flags,
    _Out_ PTMFS_FILE *File);

VOID TmfsCloseFile(
    _In_ PTMFS_FILE File);

VOID TmfsReferenceFile(
    _In_ PTMFS_FILE File);

NTSTATUS TmfsFdTableCreate(_Out_ PVOID *Table);
PTMFS_FILE TmfsFdTableGetFile(_In_opt_ PVOID Table, _In_ ULONG Fd);
ULONG TmfsFdTableCapacity(_In_opt_ PVOID Table);

/* Most descriptors a table can grow to (Linux /proc/sys/fs/nr_open) */
#define TMFS_FD_NR_OPEN 65536
/* The current process's limit on descriptor numbers (RLIMIT_NOFILE soft
 * limit), set by the Linux personality; without it, TMFS_FD_NR_OPEN */
typedef ULONG (NTAPI *PTMFS_FD_LIMIT_HOOK)(VOID);
extern PTMFS_FD_LIMIT_HOOK TmfsFdLimitHook;
NTSTATUS TmfsFdTableClone(_In_ PVOID Source, _Out_ PVOID *Table);
VOID TmfsFdTableDestroy(_In_opt_ PVOID Table);
VOID TmfsFdTableCloseOnExec(_In_opt_ PVOID Table);
NTSTATUS TmfsFdTableInstall(_In_ PVOID Table, _In_ PTMFS_FILE File, _In_ ULONG Fd);
NTSTATUS TmfsInitializeFdTable(VOID);
NTSTATUS TmfsAllocateFd(_In_ PTMFS_FILE File, _In_ ULONG Flags, _Out_ PULONG Fd);
NTSTATUS TmfsAllocateFdFrom(_In_ PTMFS_FILE File, _In_ ULONG Flags,
                            _In_ ULONG MinFd, _Out_ PULONG Fd);
NTSTATUS TmfsAllocateFdAt(_In_ PTMFS_FILE File, _In_ ULONG Flags,
                          _In_ ULONG DesiredFd, _Out_ PULONG Fd);
NTSTATUS TmfsFreeFd(_In_ ULONG Fd);
PTMFS_FILE TmfsGetFileFromFd(_In_ ULONG Fd);
NTSTATUS TmfsGetFdFlags(_In_ ULONG Fd, _Out_ PULONG Flags);
NTSTATUS TmfsSetFdFlags(_In_ ULONG Fd, _In_ ULONG Flags);
NTSTATUS TmfsCopyFdTable(_In_ PEPROCESS ChildProcess);
VOID TmfsCleanupFdTable(VOID);

NTSTATUS TmfsReadFile(
    _In_ PTMFS_FILE File,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead);

NTSTATUS TmfsWriteFile(
    _In_ PTMFS_FILE File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesWritten);

NTSTATUS TmfsSeekFile(
    _In_ PTMFS_FILE File,
    _In_ LONG64 Offset,
    _In_ ULONG Origin,
    _Out_ PULONG64 NewOffset);

/* Directory operations */
NTSTATUS TmfsOpenDirectory(
    _In_ PTMFS_DENTRY Dentry,
    _Out_ PTMFS_FILE *DirFile);

NTSTATUS TmfsReadDirectory(
    _In_ PTMFS_FILE DirFile,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead);

NTSTATUS TmfsCreateDirectory(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCHAR Name,
    _In_ ULONG NameLength,
    _In_ ULONG Mode,
    _Out_ PTMFS_DENTRY *NewDentry);

NTSTATUS TmfsRemoveDirectory(
    _In_ PTMFS_DENTRY Parent,
    _In_ PTMFS_DENTRY Child);

/* Inode operations */
NTSTATUS TmfsUnlinkFile(
    _In_ PTMFS_DENTRY Parent,
    _In_ PTMFS_DENTRY Child);

NTSTATUS TmfsRenameFile(
    _In_ PTMFS_DENTRY OldParent,
    _In_ PTMFS_DENTRY OldChild,
    _In_ PTMFS_DENTRY NewParent,
    _In_ PCHAR NewName,
    _In_ ULONG NewNameLength);

NTSTATUS TmfsExchangeEntries(
    _In_ PTMFS_DENTRY ParentA,
    _In_ PTMFS_DENTRY A,
    _In_ PTMFS_DENTRY ParentB,
    _In_ PTMFS_DENTRY B);

NTSTATUS TmfsSetMode(
    _In_ PTMFS_INODE Inode,
    _In_ ULONG Mode);

NTSTATUS TmfsSetOwner(
    _In_ PTMFS_INODE Inode,
    _In_ ULONG Uid,
    _In_ ULONG Gid);

NTSTATUS TmfsTruncateFile(
    _In_ PTMFS_FILE File,
    _In_ ULONG64 NewSize);

NTSTATUS NTAPI MmTmExtendSection(_In_ PVOID SectionObject, _In_ ULONG64 NewSize);

NTSTATUS TmfsReserveLocked(
    _Inout_ PTMFS_INODE Inode,
    _In_ ULONG64 Capacity);

NTSTATUS TmfsGetFileSection(
    _Inout_ PTMFS_INODE Inode,
    _In_ ULONG64 MinimumCapacity,
    _Out_ PVOID *Section);

/* Device file operations */
NTSTATUS TmfsCreateDeviceNode(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY Parent,
    _In_ PCHAR Name,
    _In_ TMFS_DEV_TYPE DevType,
    _In_ ULONG Mode);

NTSTATUS TmfsReadDevice(
    _In_ PTMFS_FILE File,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead);

NTSTATUS TmfsWriteDevice(
    _In_ PTMFS_FILE File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesWritten);

/* PTY (Pseudo-Terminal) operations */
NTSTATUS TmfsCreatePtyPair(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY PtsDir,
    _Out_ PTMFS_PTY_PAIR *PtyPair);

NTSTATUS TmfsOpenPtyMaster(
    _In_ PTMFS_FILE MasterFile,
    _Out_ PTMFS_PTY_PAIR *PtyPair);

NTSTATUS TmfsOpenPtySlave(
    _In_ PTMFS_FILE SlaveFile,
    _Out_ PTMFS_PTY_PAIR *PtyPair);

NTSTATUS TmfsReadPty(
    _In_ PTMFS_FILE File,
    _Out_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead);

NTSTATUS TmfsWritePty(
    _In_ PTMFS_FILE File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesWritten);

VOID TmfsClosePty(
    _In_ PTMFS_FILE File);

NTSTATUS TmfsPtyIoctl(
    _In_ PTMFS_FILE File,
    _In_ ULONG Request,
    _In_ PVOID Argp,
    _Out_ PULONG Result);

/* Directory structure creation */
NTSTATUS
NTAPI
TmfsRegisterDevice(VOID);

NTSTATUS TmfsCreateProcFilesystem(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY Root);

NTSTATUS TmfsCreateProcPidDirectory(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY ProcDir,
    _In_ PEPROCESS Process);

NTSTATUS TmfsCreateDevDirectory(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY DevicesDir);

NTSTATUS TmfsCreateLinuxLibraryPaths(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY Root);

NTSTATUS TmfsCreateLinuxRuntimeDirectories(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY Root);

NTSTATUS TmfsCreateStandardDirectories(
    _In_ PTMFS_SUPERBLOCK Superblock,
    _In_ PTMFS_DENTRY Root);

/* Path resolution */
/* Called when a regular file whose inode has a non-zero DevType is opened,
 * so its owner can bring the content up to date (/proc/<pid>/stat). */
typedef VOID (NTAPI *PTMFS_OPEN_REFRESH_HOOK)(_In_ PTMFS_DENTRY Dentry);
extern PTMFS_OPEN_REFRESH_HOOK TmfsOpenRefreshHook;
PTMFS_INODE TmfsFindInode(_In_ ULONG64 InodeNumber);

#define TMFS_XATTR_CREATE   1
#define TMFS_XATTR_REPLACE  2
NTSTATUS TmfsXattrSet(_In_ PTMFS_INODE Inode, _In_ PCSTR Name, _In_reads_bytes_(ValueSize) PVOID Value,
                      _In_ ULONG ValueSize, _In_ ULONG Flags);
NTSTATUS TmfsXattrGet(_In_ PTMFS_INODE Inode, _In_ PCSTR Name, _Out_writes_bytes_opt_(Size) PVOID Buffer,
                      _In_ ULONG Size, _Out_ PULONG ValueSize);
NTSTATUS TmfsXattrList(_In_ PTMFS_INODE Inode, _Out_writes_bytes_opt_(Size) PCHAR Buffer, _In_ ULONG Size,
                       _Out_ PULONG Needed);
NTSTATUS TmfsXattrRemove(_In_ PTMFS_INODE Inode, _In_ PCSTR Name);
VOID TmfsXattrFreeAll(_In_ PTMFS_INODE Inode);
typedef VOID (NTAPI *PTMFS_FD_RELEASE_HOOK)(_In_ PVOID Table, _In_ PTMFS_FILE File);
typedef VOID (NTAPI *PTMFS_FILE_FINAL_HOOK)(_In_ PTMFS_FILE File);
extern PTMFS_FD_RELEASE_HOOK TmfsFdReleaseHook;
extern PTMFS_FILE_FINAL_HOOK TmfsFileFinalHook;
extern PTMFS_FILE_FINAL_HOOK TmfsNotifyCloseHook;
/* Called at the last close of a file that was opened for writing on a
 * generated /proc file (DevType != 0), e.g. /proc/sys/kernel/hostname */
extern PTMFS_FILE_FINAL_HOOK TmfsGeneratedWriteHook;

#define TMFS_LOOKUP_NOFOLLOW    0x00000001  /* do not follow a symbolic link as the last component */

#define TMNS_PATH_MAX               256
#define TMNS_PROPAGATION_PRIVATE    0
#define TMNS_PROPAGATION_SHARED     1
#define TMNS_PROPAGATION_SLAVE      2
#define TMNS_PROPAGATION_UNBINDABLE 3

typedef struct _TMNS_MOUNT
{
    LIST_ENTRY Entry;
    ULONG Id;
    ULONG ParentId;
    PTMFS_DENTRY MountPoint;
    PTMFS_DENTRY Root;
    BOOLEAN ListingOnly;
    ULONG Flags;
    ULONG Propagation;
    CHAR Path[TMNS_PATH_MAX];
    CHAR FsRoot[128];
    CHAR FsType[16];
    CHAR Source[64];
    CHAR Options[96];
    CHAR SuperOptions[64];
} TMNS_MOUNT, *PTMNS_MOUNT;

typedef struct _TMNS_NAMESPACE
{
    LONG RefCount;
    FAST_MUTEX Lock;
    LIST_ENTRY Mounts;
    PTMFS_DENTRY Root;
} TMNS_NAMESPACE, *PTMNS_NAMESPACE;

typedef struct _TMNS_MOUNT_INFO
{
    PCSTR FsType;
    PCSTR Source;
    PCSTR Options;
    PCSTR SuperOptions;
    ULONG Flags;
} TMNS_MOUNT_INFO, *PTMNS_MOUNT_INFO;
typedef const TMNS_MOUNT_INFO *PCTMNS_MOUNT_INFO;

typedef struct _TMFS_MOUNT_CONTEXT
{
    PTMFS_DENTRY MountPoint;
    PTMFS_DENTRY Root;
} TMFS_MOUNT_CONTEXT, *PTMFS_MOUNT_CONTEXT;
typedef const TMFS_MOUNT_CONTEXT *PCTMFS_MOUNT_CONTEXT;

typedef BOOLEAN (NTAPI *PTMFS_DYNLINK_HOOK)(_In_ PTMFS_DENTRY Link, _Out_writes_(Size) PCHAR Target,
                                            _In_ ULONG Size);
extern PTMFS_DYNLINK_HOOK TmfsDynamicLinkHook;
BOOLEAN TmfsLinkTarget(_In_ PTMFS_DENTRY Link, _Out_writes_(Size) PCHAR Target, _In_ ULONG Size);
VOID TmfsReleaseMountContext(_Inout_ PTMFS_MOUNT_CONTEXT Context);
VOID TmfsCopyMountContext(_Out_ PTMFS_MOUNT_CONTEXT To, _In_opt_ PCTMFS_MOUNT_CONTEXT From);
NTSTATUS TmfsLookupPathAnsiEx(_In_ PTMFS_DENTRY Base, _In_opt_ PCTMFS_MOUNT_CONTEXT BaseContext, _In_ PCSTR Path,
                              _In_ ULONG Flags, _Out_ PTMFS_DENTRY *Dentry,
                              _Out_opt_ PTMFS_MOUNT_CONTEXT Context);

typedef VOID (NTAPI *PTMFS_VIEW_HOOK)(_Outptr_result_maybenull_ PTMNS_NAMESPACE *Ns,
                                      _Outptr_result_maybenull_ PTMFS_DENTRY *Root);
extern PTMFS_VIEW_HOOK TmfsViewHook;

VOID TmNsInitialize(VOID);
PTMNS_NAMESPACE TmNsInitial(VOID);
VOID TmNsReference(_In_ PTMNS_NAMESPACE Ns);
VOID TmNsRelease(_In_opt_ PTMNS_NAMESPACE Ns);
NTSTATUS TmNsCopy(_In_ PTMNS_NAMESPACE Source, _Out_ PTMNS_NAMESPACE *Copy);
PTMFS_DENTRY TmNsCross(_In_opt_ PTMNS_NAMESPACE Ns, _In_ PTMFS_DENTRY Dentry,
                       _Out_opt_ PTMFS_DENTRY *CrossedFrom);
PTMFS_DENTRY TmNsViewParent(_In_opt_ PTMNS_NAMESPACE Ns, _In_ PTMFS_DENTRY ViewRoot, _In_ PTMFS_DENTRY Dentry);
BOOLEAN TmNsDentryPath(_In_opt_ PTMNS_NAMESPACE Ns, _In_ PTMFS_DENTRY ViewRoot, _In_ PTMFS_DENTRY Dentry,
                       _Out_writes_(Size) PCHAR Path, _In_ ULONG Size);
BOOLEAN TmNsContextPath(_In_opt_ PTMNS_NAMESPACE Ns, _In_ PTMFS_DENTRY ViewRoot,
                        _In_opt_ PCTMFS_MOUNT_CONTEXT Context, _In_ PTMFS_DENTRY Dentry,
                        _Out_writes_(Size) PCHAR Path, _In_ ULONG Size);
NTSTATUS TmNsAdd(_Inout_ PTMNS_NAMESPACE Ns, _In_ PTMFS_DENTRY MountPoint, _In_ PCSTR TargetPath,
                 _In_ PTMFS_DENTRY Root, _In_opt_ PCSTR SourcePath, _In_ BOOLEAN Recursive,
                 _In_ PCTMNS_MOUNT_INFO Info);
PTMFS_DENTRY TmNsCreateDetachedDirectory(_In_ ULONG Mode);
BOOLEAN TmNsIsMountPath(_In_ PTMNS_NAMESPACE Ns, _In_ PCSTR NsPath);
NTSTATUS TmNsSetPropagation(_Inout_ PTMNS_NAMESPACE Ns, _In_ PCSTR NsPath, _In_ ULONG Propagation,
                            _In_ BOOLEAN Recursive);
NTSTATUS TmNsMove(_Inout_ PTMNS_NAMESPACE Ns, _In_ PCSTR FromPath, _In_ PTMFS_DENTRY NewMountPoint,
                  _In_ PCSTR ToPath);
NTSTATUS TmNsRemove(_Inout_ PTMNS_NAMESPACE Ns, _In_ PCSTR NsPath, _In_ BOOLEAN Detach);
NTSTATUS TmNsPivotRoot(_Inout_ PTMNS_NAMESPACE Ns, _In_ PTMFS_DENTRY NewRoot, _In_ PCSTR NewPath,
                       _In_ PTMFS_DENTRY PutOld, _In_ PCSTR OldPath);
ULONG TmNsFormat(_In_ PTMNS_NAMESPACE Ns, _In_ PTMFS_DENTRY ViewRoot, _In_ BOOLEAN Mountinfo,
                 _Out_writes_(Size) PCHAR Text, _In_ ULONG Size);

NTSTATUS TmfsLookupPathAnsi(
    _In_ PTMFS_DENTRY Base,
    _In_ PCSTR Path,
    _In_ ULONG Flags,
    _Out_ PTMFS_DENTRY *Dentry);

NTSTATUS TmfsLookupPath(
    _In_ PTMFS_DENTRY Root,
    _In_ PUNICODE_STRING Path,
    _Out_ PTMFS_DENTRY *Dentry);

NTSTATUS TmfsCreatePath(
    _In_ PTMFS_DENTRY Root,
    _In_ PUNICODE_STRING Path,
    _In_ TMFS_FILE_TYPE FileType,
    _In_ ULONG Mode,
    _Out_ PTMFS_DENTRY *Dentry);

/* Helper functions */
NTSTATUS TmfsUnicodeToAnsi(
    _In_ PUNICODE_STRING Unicode,
    _Out_ PCHAR *Ansi,
    _Out_ PULONG AnsiLength);

VOID TmfsFreeAnsi(
    _In_ PCHAR Ansi);

#endif /* _TMFS_H_ */
