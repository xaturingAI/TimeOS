/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_shm.c
 * PURPOSE:         Linux personality: System V shared memory (shmget,
 *                  shmat, shmdt, shmctl), used by PostgreSQL, X11's MIT-SHM
 *                  (Xorg, Xwayland and their clients) and older daemons
 * PROGRAMMER:      TimeOS contributors
 *
 * A segment is a hidden memory file (as memfd_create makes) of the asked
 * size. shmat maps it with the normal mmap(MAP_SHARED) code, so the pages
 * are shared with every other attachment, survive fork in the child and show
 * in /proc/<pid>/maps. A list of attachments (process, address, segment)
 * gives shm_nattch and shmdt; fork copies a process's attachments, execve
 * and exit drop them. A removed segment (IPC_RMID) goes when its last
 * attachment does.
 *
 * Written from the shmget(2), shmat(2), shmctl(2) and sysvipc(7) manual
 * pages; layouts (struct ipc64_perm, shmid64_ds, shminfo64, shm_info) from
 * the x86-64 UAPI headers asm-generic/ipcbuf.h and asm-generic/shmbuf.h,
 * values only (docs/THIRD_PARTY.md). Checked by tests/linux-abi/l31_shm.c
 * on Linux 7.3 and TimeOS.
 *
 * Differences: every process is root (permissions are recorded, not
 * checked); unmapping an attachment with munmap instead of shmdt leaves it
 * counted until exit; SHM_LOCK/SHM_UNLOCK are -EINVAL; SHM_HUGETLB -EINVAL.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_ENOENT       2
#define TM_EBADF        9
#define TM_ENOMEM       12
#define TM_EACCES       13
#define TM_EFAULT       14
#define TM_EEXIST       17
#define TM_EINVAL       22
#define TM_ENOSPC       28
#define TM_EIDRM        43

#define TM_IPC_PRIVATE  0
#define TM_IPC_CREAT    01000
#define TM_IPC_EXCL     02000
#define TM_IPC_RMID     0
#define TM_IPC_SET      1
#define TM_IPC_STAT     2
#define TM_IPC_INFO     3
#define TM_SHM_LOCK     11
#define TM_SHM_UNLOCK   12
#define TM_SHM_STAT     13
#define TM_SHM_INFO     14
#define TM_SHM_STAT_ANY 15
#define TM_SHM_HUGETLB  04000
#define TM_SHM_RDONLY   010000
#define TM_SHM_RND      020000
#define TM_SHM_REMAP    040000
#define TM_SHM_EXEC     0100000
#define TM_SHM_DEST     01000   /* mode bit: removed, waiting for the last detach */

#define TM_SHMMNI       4096
#define TM_SHMMAX       0xFFFFF000ULL   /* TMFS file size limit */
#define TM_SHMLBA       4096
#define TM_SEQ_MULTIPLIER 32768
#define TM_SHM_TAG      'mSmT'

#define TM_PROT_READ    1
#define TM_PROT_WRITE   2
#define TM_PROT_EXEC    4
#define TM_MAP_SHARED   0x01
#define TM_MAP_FIXED    0x10

typedef struct _TM_SHM
{
    ULONG Key;
    ULONG Seq;
    ULONG64 Size;
    PTMFS_DENTRY Dentry;    /* the hidden memory file */
    ULONG Mode;             /* low 9 bits permissions, TM_SHM_DEST */
    ULONG Uid, Gid, Cuid, Cgid;
    ULONG Cpid, Lpid;
    ULONG Nattch;
    LONG64 Atime, Dtime, Ctime;
} TM_SHM, *PTM_SHM;

typedef struct _TM_SHM_ATTACH
{
    LIST_ENTRY Link;
    ULONG Pid;
    ULONG_PTR Address;
    ULONG Index;
} TM_SHM_ATTACH, *PTM_SHM_ATTACH;

static FAST_MUTEX TmShmLock;
static PTM_SHM TmShm[TM_SHMMNI];
static ULONG TmShmSeq;
static LIST_ENTRY TmShmAttaches;

VOID
NTAPI
TmLinuxShmInitialize(VOID)
{
    ExInitializeFastMutex(&TmShmLock);
    InitializeListHead(&TmShmAttaches);
}

static
LONG64
TmShmNow(VOID)
{
    LARGE_INTEGER Now;

    KeQuerySystemTime(&Now);
    return Now.QuadPart / 10000000LL - 11644473600LL;
}

static
ULONG
TmShmId(
    _In_ ULONG Index)
{
    return TmShm[Index]->Seq * TM_SEQ_MULTIPLIER + Index;
}

/* Lock held. The segment of an id, or NULL (-EINVAL; a stale id too) */
static
PTM_SHM
TmShmFind(
    _In_ LONG Id,
    _Out_ PULONG Index)
{
    ULONG i = (ULONG)Id % TM_SEQ_MULTIPLIER;

    if (Id < 0 || i >= TM_SHMMNI || TmShm[i] == NULL || TmShmId(i) != (ULONG)Id)
    {
        return NULL;
    }
    *Index = i;
    return TmShm[i];
}

/* Lock held. A removed segment with no attachment left leaves the table;
 * the caller frees it with TmShmFree after releasing the lock (freeing the
 * file may unmap memory, which is not done under a fast mutex). */
static
PTM_SHM
TmShmMaybeFree(
    _In_ ULONG Index)
{
    PTM_SHM Shm = TmShm[Index];

    if (Shm != NULL && (Shm->Mode & TM_SHM_DEST) && Shm->Nattch == 0)
    {
        TmShm[Index] = NULL;
        return Shm;
    }
    return NULL;
}

static
VOID
TmShmFree(
    _In_opt_ PTM_SHM Shm)
{
    if (Shm != NULL)
    {
        TmfsDereferenceDentry(Shm->Dentry);
        ExFreePoolWithTag(Shm, TM_SHM_TAG);
    }
}

static
PTMFS_DENTRY
TmShmMakeFile(
    _In_ ULONG Key,
    _In_ ULONG64 Size)
{
    PTMFS_INODE Inode;
    PTMFS_DENTRY Dentry;
    PTMFS_FILE File;
    CHAR Name[24];
    ULONG Length;

    Inode = TmfsCreateInode(TmfsGetSuperblock(), TMFS_FILE_REGULAR, 0600);
    if (Inode == NULL)
    {
        return NULL;
    }
    Inode->Memfd = TRUE;            /* not saved, not linkable */
    Inode->Nlink = 0;
    /* /proc/<pid>/maps names it as Linux does: "/SYSV<key> (deleted)" */
    Length = (ULONG)_snprintf(Name, sizeof(Name), "SYSV%08lx", Key);
    Dentry = TmfsCreateDentry(Name, Length, Inode, NULL);
    TmfsDereferenceInode(Inode);
    if (Dentry == NULL)
    {
        return NULL;
    }
    if (!NT_SUCCESS(TmfsOpenFile(Dentry, 2, &File)))
    {
        TmfsDereferenceDentry(Dentry);
        return NULL;
    }
    if (!NT_SUCCESS(TmfsTruncateFile(File, Size)))
    {
        TmfsCloseFile(File);
        TmfsDereferenceDentry(Dentry);
        return NULL;
    }
    TmfsCloseFile(File);
    return Dentry;
}

LONG_PTR
TmLinuxSysShmget(
    _In_ LONG Key,
    _In_ ULONG64 Size,
    _In_ ULONG Flags)
{
    PTM_SHM Shm;
    PTMFS_DENTRY Dentry;
    ULONG i, Free = TM_SHMMNI;
    ULONG Pid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();

    if (Flags & TM_SHM_HUGETLB)
    {
        return -TM_EINVAL;
    }
    ExAcquireFastMutex(&TmShmLock);
    if (Key != TM_IPC_PRIVATE)
    {
        for (i = 0; i < TM_SHMMNI; i++)
        {
            Shm = TmShm[i];
            if (Shm != NULL && Shm->Key == (ULONG)Key && !(Shm->Mode & TM_SHM_DEST))
            {
                LONG_PTR Result;

                if ((Flags & TM_IPC_CREAT) && (Flags & TM_IPC_EXCL))
                {
                    Result = -TM_EEXIST;
                }
                else if (Size > Shm->Size)
                {
                    Result = -TM_EINVAL;
                }
                else
                {
                    Result = (LONG_PTR)TmShmId(i);
                }
                ExReleaseFastMutex(&TmShmLock);
                return Result;
            }
        }
        if (!(Flags & TM_IPC_CREAT))
        {
            ExReleaseFastMutex(&TmShmLock);
            return -TM_ENOENT;
        }
    }
    if (Size == 0 || Size > TM_SHMMAX)
    {
        ExReleaseFastMutex(&TmShmLock);
        return -TM_EINVAL;
    }
    for (i = 0; i < TM_SHMMNI; i++)
    {
        if (TmShm[i] == NULL)
        {
            Free = i;
            break;
        }
    }
    if (Free == TM_SHMMNI)
    {
        ExReleaseFastMutex(&TmShmLock);
        return -TM_ENOSPC;
    }
    ExReleaseFastMutex(&TmShmLock);

    /* The file is made without the lock (it takes TMFS locks) */
    Dentry = TmShmMakeFile((ULONG)Key, Size);
    Shm = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_SHM), TM_SHM_TAG);
    if (Dentry == NULL || Shm == NULL)
    {
        if (Dentry != NULL) TmfsDereferenceDentry(Dentry);
        if (Shm != NULL) ExFreePoolWithTag(Shm, TM_SHM_TAG);
        return -TM_ENOMEM;
    }
    RtlZeroMemory(Shm, sizeof(*Shm));
    Shm->Key = (ULONG)Key;
    Shm->Size = Size;
    Shm->Dentry = Dentry;
    Shm->Mode = Flags & 0777;
    Shm->Cpid = Pid;
    Shm->Ctime = TmShmNow();

    ExAcquireFastMutex(&TmShmLock);
    /* Another process may have taken the slot or made the key meanwhile */
    if (Key != TM_IPC_PRIVATE)
    {
        for (i = 0; i < TM_SHMMNI; i++)
        {
            if (TmShm[i] != NULL && TmShm[i]->Key == (ULONG)Key && !(TmShm[i]->Mode & TM_SHM_DEST))
            {
                LONG_PTR Result = (Flags & TM_IPC_EXCL) ? -TM_EEXIST :
                                  (Size > TmShm[i]->Size) ? -TM_EINVAL : (LONG_PTR)TmShmId(i);

                ExReleaseFastMutex(&TmShmLock);
                TmfsDereferenceDentry(Dentry);
                ExFreePoolWithTag(Shm, TM_SHM_TAG);
                return Result;
            }
        }
    }
    for (i = 0; i < TM_SHMMNI && TmShm[i] != NULL; i++)
    {
    }
    if (i == TM_SHMMNI)
    {
        ExReleaseFastMutex(&TmShmLock);
        TmfsDereferenceDentry(Dentry);
        ExFreePoolWithTag(Shm, TM_SHM_TAG);
        return -TM_ENOSPC;
    }
    Shm->Seq = TmShmSeq++ % (0x7FFFFFFF / TM_SEQ_MULTIPLIER);
    TmShm[i] = Shm;
    ExReleaseFastMutex(&TmShmLock);
    return (LONG_PTR)(Shm->Seq * TM_SEQ_MULTIPLIER + i);
}

LONG_PTR
TmLinuxSysShmat(
    _In_ LONG Id,
    _In_ ULONG_PTR Address,
    _In_ ULONG Flags)
{
    PTM_SHM Shm;
    PTMFS_DENTRY Dentry;
    PTMFS_FILE File;
    PTM_SHM_ATTACH Attach;
    ULONG Index, Fd, Prot, MapFlags = TM_MAP_SHARED;
    ULONG64 Size;
    LONG_PTR Result;

    if (Address != 0)
    {
        if (Address & (TM_SHMLBA - 1))
        {
            if (!(Flags & TM_SHM_RND))
            {
                return -TM_EINVAL;
            }
            Address &= ~(ULONG_PTR)(TM_SHMLBA - 1);
        }
        MapFlags |= TM_MAP_FIXED;
        /* Without SHM_REMAP an attachment may not replace a mapping */
        if (!(Flags & TM_SHM_REMAP))
        {
            MapFlags = TM_MAP_SHARED | 0x100000;     /* MAP_FIXED_NOREPLACE */
        }
    }
    else if (Flags & TM_SHM_REMAP)
    {
        return -TM_EINVAL;
    }

    ExAcquireFastMutex(&TmShmLock);
    Shm = TmShmFind(Id, &Index);
    if (Shm == NULL)
    {
        ExReleaseFastMutex(&TmShmLock);
        return -TM_EINVAL;
    }
    Dentry = TmfsReferenceDentry(Shm->Dentry);
    Size = Shm->Size;
    Shm->Nattch++;      /* held while mapping, so IPC_RMID cannot free it */
    ExReleaseFastMutex(&TmShmLock);

    Prot = TM_PROT_READ | ((Flags & TM_SHM_RDONLY) ? 0 : TM_PROT_WRITE) | ((Flags & TM_SHM_EXEC) ? TM_PROT_EXEC : 0);
    Result = -TM_ENOMEM;
    Attach = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_SHM_ATTACH), TM_SHM_TAG);
    if (Attach != NULL && NT_SUCCESS(TmfsOpenFile(Dentry, (Flags & TM_SHM_RDONLY) ? 0 : 2, &File)))
    {
        if (NT_SUCCESS(TmfsAllocateFd(File, 0, &Fd)))
        {
            Result = TmLinuxSysMmap(Address, (SIZE_T)Size, Prot, MapFlags, (LONG)Fd, 0);
            if (Result == -17 /* EEXIST from MAP_FIXED_NOREPLACE */)
            {
                Result = -TM_EINVAL;
            }
            TmfsFreeFd(Fd);
        }
        else
        {
            TmfsCloseFile(File);
            Result = -24;   /* EMFILE */
        }
    }
    TmfsDereferenceDentry(Dentry);

    ExAcquireFastMutex(&TmShmLock);
    if (Result < 0)
    {
        PTM_SHM Gone;

        Shm->Nattch--;
        Gone = TmShmMaybeFree(Index);
        ExReleaseFastMutex(&TmShmLock);
        TmShmFree(Gone);
        if (Attach != NULL) ExFreePoolWithTag(Attach, TM_SHM_TAG);
        return Result;
    }
    Shm->Lpid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
    Shm->Atime = TmShmNow();
    Attach->Pid = Shm->Lpid;
    Attach->Address = (ULONG_PTR)Result;
    Attach->Index = Index;
    InsertTailList(&TmShmAttaches, &Attach->Link);
    ExReleaseFastMutex(&TmShmLock);
    return Result;
}

LONG_PTR
TmLinuxSysShmdt(
    _In_ ULONG_PTR Address)
{
    ULONG Pid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
    PLIST_ENTRY Entry;
    PTM_SHM_ATTACH Found = NULL;
    ULONG64 Size = 0;
    PTM_SHM Gone = NULL;

    if (Address & (TM_SHMLBA - 1))
    {
        return -TM_EINVAL;
    }
    ExAcquireFastMutex(&TmShmLock);
    for (Entry = TmShmAttaches.Flink; Entry != &TmShmAttaches; Entry = Entry->Flink)
    {
        PTM_SHM_ATTACH Attach = CONTAINING_RECORD(Entry, TM_SHM_ATTACH, Link);

        if (Attach->Pid == Pid && Attach->Address == Address)
        {
            Found = Attach;
            RemoveEntryList(&Attach->Link);
            break;
        }
    }
    if (Found == NULL)
    {
        ExReleaseFastMutex(&TmShmLock);
        return -TM_EINVAL;
    }
    if (TmShm[Found->Index] != NULL)
    {
        PTM_SHM Shm = TmShm[Found->Index];

        Size = Shm->Size;
        Shm->Nattch--;
        Shm->Lpid = Pid;
        Shm->Dtime = TmShmNow();
        Gone = TmShmMaybeFree(Found->Index);
    }
    ExReleaseFastMutex(&TmShmLock);
    ExFreePoolWithTag(Found, TM_SHM_TAG);
    if (Size != 0)
    {
        TmLinuxSysMunmap(Address, (SIZE_T)Size);
    }
    TmShmFree(Gone);
    return 0;
}

/* fork: the child has the parent's attachments (same addresses) */
VOID
TmLinuxShmFork(
    _In_ ULONG ParentPid,
    _In_ ULONG ChildPid)
{
    PLIST_ENTRY Entry;

    ExAcquireFastMutex(&TmShmLock);
    for (Entry = TmShmAttaches.Flink; Entry != &TmShmAttaches; Entry = Entry->Flink)
    {
        PTM_SHM_ATTACH Attach = CONTAINING_RECORD(Entry, TM_SHM_ATTACH, Link);
        PTM_SHM_ATTACH Copy;

        if (Attach->Pid != ParentPid || TmShm[Attach->Index] == NULL)
        {
            continue;
        }
        Copy = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_SHM_ATTACH), TM_SHM_TAG);
        if (Copy == NULL)
        {
            continue;
        }
        *Copy = *Attach;
        Copy->Pid = ChildPid;
        /* After the parent's entry: the walk does not meet it again */
        InsertHeadList(&Attach->Link, &Copy->Link);
        Entry = &Copy->Link;
        TmShm[Attach->Index]->Nattch++;
    }
    ExReleaseFastMutex(&TmShmLock);
}

/* execve and exit: the process's attachments are gone with its memory */
VOID
TmLinuxShmDetachAll(
    _In_ ULONG Pid)
{
    PLIST_ENTRY Entry, Next;
    PTM_SHM Gone[16];
    ULONG Count = 0, i;

    if (TmShmAttaches.Flink == NULL)
    {
        return;     /* not initialized */
    }
    ExAcquireFastMutex(&TmShmLock);
    for (Entry = TmShmAttaches.Flink; Entry != &TmShmAttaches; Entry = Next)
    {
        PTM_SHM_ATTACH Attach = CONTAINING_RECORD(Entry, TM_SHM_ATTACH, Link);

        Next = Entry->Flink;
        if (Attach->Pid != Pid)
        {
            continue;
        }
        RemoveEntryList(&Attach->Link);
        if (TmShm[Attach->Index] != NULL)
        {
            TmShm[Attach->Index]->Nattch--;
            TmShm[Attach->Index]->Dtime = TmShmNow();
            if (Count < RTL_NUMBER_OF(Gone) && (Gone[Count] = TmShmMaybeFree(Attach->Index)) != NULL)
            {
                Count++;
            }
        }
        ExFreePoolWithTag(Attach, TM_SHM_TAG);
    }
    ExReleaseFastMutex(&TmShmLock);
    for (i = 0; i < Count; i++)
    {
        TmShmFree(Gone[i]);
    }
}

/* struct shmid64_ds, x86-64: ipc64_perm (48 bytes), then the rest (112) */
static
VOID
TmShmFillDs(
    _In_ PTM_SHM Shm,
    _Out_writes_bytes_(112) PUCHAR Ds)
{
    ULONG64 Nattch = Shm->Nattch;
    LONG Cpid = (LONG)Shm->Cpid, Lpid = (LONG)Shm->Lpid;
    USHORT Seq = (USHORT)Shm->Seq;
    ULONG Mode = Shm->Mode & (0777 | TM_SHM_DEST);

    RtlZeroMemory(Ds, 112);
    RtlCopyMemory(Ds + 0, &Shm->Key, 4);
    RtlCopyMemory(Ds + 4, &Shm->Uid, 4);
    RtlCopyMemory(Ds + 8, &Shm->Gid, 4);
    RtlCopyMemory(Ds + 12, &Shm->Cuid, 4);
    RtlCopyMemory(Ds + 16, &Shm->Cgid, 4);
    RtlCopyMemory(Ds + 20, &Mode, 4);
    RtlCopyMemory(Ds + 24, &Seq, 2);
    RtlCopyMemory(Ds + 48, &Shm->Size, 8);
    RtlCopyMemory(Ds + 56, &Shm->Atime, 8);
    RtlCopyMemory(Ds + 64, &Shm->Dtime, 8);
    RtlCopyMemory(Ds + 72, &Shm->Ctime, 8);
    RtlCopyMemory(Ds + 80, &Cpid, 4);
    RtlCopyMemory(Ds + 84, &Lpid, 4);
    RtlCopyMemory(Ds + 88, &Nattch, 8);
}

LONG_PTR
TmLinuxSysShmctl(
    _In_ LONG Id,
    _In_ LONG Command,
    _In_opt_ PVOID UserBuffer)
{
    UCHAR Ds[112];
    PTM_SHM Shm;
    ULONG Index, i, Highest = 0, Used = 0;
    ULONG64 Total = 0;
    LONG_PTR Result = 0;

    Command &= ~0x100;      /* IPC_64 */
    switch (Command)
    {
        case TM_IPC_INFO:
        {
            ULONG64 Info[9] = { TM_SHMMAX, 1, TM_SHMMNI, TM_SHMMNI, TM_SHMMAX / PAGE_SIZE, 0, 0, 0, 0 };

            ExAcquireFastMutex(&TmShmLock);
            for (i = 0; i < TM_SHMMNI; i++)
            {
                if (TmShm[i] != NULL) Highest = i;
            }
            ExReleaseFastMutex(&TmShmLock);
            Result = TmLinuxCopyToUser(UserBuffer, Info, sizeof(Info), 8);
            return (Result == 0) ? (LONG_PTR)Highest : Result;
        }

        case TM_SHM_INFO:
        {
            ULONG64 Info[6];

            ExAcquireFastMutex(&TmShmLock);
            for (i = 0; i < TM_SHMMNI; i++)
            {
                if (TmShm[i] != NULL)
                {
                    Highest = i;
                    Used++;
                    Total += (TmShm[i]->Size + PAGE_SIZE - 1) / PAGE_SIZE;
                }
            }
            ExReleaseFastMutex(&TmShmLock);
            /* used_ids (int, padded), shm_tot, shm_rss, shm_swp, swap_attempts, swap_successes */
            Info[0] = Used;
            Info[1] = Total;
            Info[2] = Total;
            Info[3] = Info[4] = Info[5] = 0;
            Result = TmLinuxCopyToUser(UserBuffer, Info, sizeof(Info), 8);
            return (Result == 0) ? (LONG_PTR)Highest : Result;
        }

        case TM_SHM_STAT:
        case TM_SHM_STAT_ANY:
            /* Id is an index here; the result is the segment's id */
            ExAcquireFastMutex(&TmShmLock);
            if (Id < 0 || Id >= TM_SHMMNI || TmShm[Id] == NULL)
            {
                ExReleaseFastMutex(&TmShmLock);
                return -TM_EINVAL;
            }
            TmShmFillDs(TmShm[Id], Ds);
            Result = (LONG_PTR)TmShmId((ULONG)Id);
            ExReleaseFastMutex(&TmShmLock);
            {
                LONG_PTR Copy = TmLinuxCopyToUser(UserBuffer, Ds, sizeof(Ds), 8);
                return (Copy == 0) ? Result : Copy;
            }

        case TM_IPC_STAT:
            ExAcquireFastMutex(&TmShmLock);
            Shm = TmShmFind(Id, &Index);
            if (Shm != NULL)
            {
                TmShmFillDs(Shm, Ds);
            }
            ExReleaseFastMutex(&TmShmLock);
            if (Shm == NULL)
            {
                return -TM_EINVAL;
            }
            return TmLinuxCopyToUser(UserBuffer, Ds, sizeof(Ds), 8);

        case TM_IPC_SET:
        {
            ULONG Uid, Gid, Mode;

            if (TmLinuxCopyFromUser(Ds, UserBuffer, 48, 8) != 0)
            {
                return -TM_EFAULT;
            }
            RtlCopyMemory(&Uid, Ds + 4, 4);
            RtlCopyMemory(&Gid, Ds + 8, 4);
            RtlCopyMemory(&Mode, Ds + 20, 4);
            ExAcquireFastMutex(&TmShmLock);
            Shm = TmShmFind(Id, &Index);
            if (Shm != NULL)
            {
                Shm->Uid = Uid;
                Shm->Gid = Gid;
                Shm->Mode = (Shm->Mode & ~0777UL) | (Mode & 0777);
                Shm->Ctime = TmShmNow();
            }
            ExReleaseFastMutex(&TmShmLock);
            return (Shm != NULL) ? 0 : -TM_EINVAL;
        }

        case TM_IPC_RMID:
            ExAcquireFastMutex(&TmShmLock);
            Shm = TmShmFind(Id, &Index);
            if (Shm != NULL)
            {
                PTM_SHM Gone;

                /* No new shmget finds it; it goes with its last attachment */
                Shm->Mode |= TM_SHM_DEST;
                Shm->Key = TM_IPC_PRIVATE;
                Gone = TmShmMaybeFree(Index);
                ExReleaseFastMutex(&TmShmLock);
                TmShmFree(Gone);
                return 0;
            }
            ExReleaseFastMutex(&TmShmLock);
            return -TM_EINVAL;

        case TM_SHM_LOCK:
        case TM_SHM_UNLOCK:
        default:
            return -TM_EINVAL;
    }
}
