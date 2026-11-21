/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_socket.c
 * PURPOSE:         Linux personality AF_UNIX sockets: stream, datagram and
 *                  seqpacket sockets, socketpair, sendmsg/recvmsg with
 *                  SCM_RIGHTS and SCM_CREDENTIALS, shutdown, socket names,
 *                  abstract and autobound addresses, socket options
 * PROGRAMMER:      TimeOS contributors
 *
 * Written from the Linux man pages (unix(7), socket(7), socketpair(2),
 * sendmsg(2), recvmsg(2), cmsg(3), shutdown(2), getsockopt(2)), the UAPI
 * constants listed in docs/THIRD_PARTY.md and behaviour observed on Linux
 * with tests/linux-abi/l16_unix.c. No Linux source was used.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EPERM            1
#define TM_ENOENT           2
#define TM_ESRCH            3
#define TM_EINTR            4
#define TM_EBADF            9
#define TM_EAGAIN           11
#define TM_ENOMEM           12
#define TM_EFAULT           14
#define TM_ENOTDIR          20
#define TM_EINVAL           22
#define TM_EMFILE           24
#define TM_ENOTTY           25
#define TM_EPIPE            32
#define TM_EDOM             33
#define TM_ENOTSOCK         88
#define TM_EMSGSIZE         90
#define TM_EPROTOTYPE       91
#define TM_ENOPROTOOPT      92
#define TM_EPROTONOSUPPORT  93
#define TM_ESOCKTNOSUPPORT  94
#define TM_EOPNOTSUPP       95
#define TM_EAFNOSUPPORT     97
#define TM_EADDRINUSE       98
#define TM_ENOBUFS          105
#define TM_EISCONN          106
#define TM_ENOTCONN         107
#define TM_ECONNREFUSED     111

#define TM_O_NONBLOCK       0x800
#define TM_O_CLOEXEC        0x80000

#define TM_POLLIN           0x0001
#define TM_POLLOUT          0x0004
#define TM_POLLHUP          0x0010
#define TM_POLLRDHUP        0x2000

#define TM_AF_UNSPEC        0
#define TM_AF_UNIX          1
#define TM_SOCK_STREAM      1
#define TM_SOCK_DGRAM       2
#define TM_SOCK_RAW         3
#define TM_SOCK_SEQPACKET   5
#define TM_SOCK_TYPE_MASK   0xF

#define TM_SOL_SOCKET       1
#define TM_SO_REUSEADDR     2
#define TM_SO_TYPE          3
#define TM_SO_ERROR         4
#define TM_SO_BROADCAST     6
#define TM_SO_SNDBUF        7
#define TM_SO_RCVBUF        8
#define TM_SO_KEEPALIVE     9
#define TM_SO_OOBINLINE     10
#define TM_SO_PRIORITY      12
#define TM_SO_LINGER        13
#define TM_SO_PASSCRED      16
#define TM_SO_PEERCRED      17
#define TM_SO_RCVLOWAT      18
#define TM_SO_SNDLOWAT      19
#define TM_SO_RCVTIMEO_OLD  20
#define TM_SO_SNDTIMEO_OLD  21
#define TM_SO_ACCEPTCONN    30
#define TM_SO_SNDBUFFORCE   32
#define TM_SO_RCVBUFFORCE   33
#define TM_SO_PASSSEC       34
#define TM_SO_PROTOCOL      38
#define TM_SO_DOMAIN        39
#define TM_SO_PEEK_OFF      42
#define TM_SO_RCVTIMEO_NEW  66
#define TM_SO_SNDTIMEO_NEW  67

#define TM_SCM_RIGHTS       1
#define TM_SCM_CREDENTIALS  2
#define TM_SCM_MAX_FD       253

#define TM_MSG_OOB          0x1
#define TM_MSG_PEEK         0x2
#define TM_MSG_CTRUNC       0x8
#define TM_MSG_TRUNC        0x20
#define TM_MSG_DONTWAIT     0x40
#define TM_MSG_WAITALL      0x100
#define TM_MSG_NOSIGNAL     0x4000
#define TM_MSG_CMSG_CLOEXEC 0x40000000

#define TM_FIONREAD         0x541B
#define TM_TIOCOUTQ         0x5411

#define TM_UNIX_ADDR_MAX        112
#define TM_UNIX_QUEUE_LIMIT     212992
#define TM_UNIX_DGRAM_QLEN      512
#define TM_UNIX_DGRAM_MAX       (212992 - 32)
#define TM_UNIX_CHUNK           65536
#define TM_UNIX_MIN_CAPACITY    4096
#define TM_UNIX_RECV_BUFFER     262144
#define TM_UNIX_MAX_BACKLOG     4096
#define TM_UNIX_MIN_SNDBUF      4608
#define TM_UNIX_MIN_RCVBUF      2304
#define TM_UNIX_OPTMEM_MAX      20480
#define TM_UNIX_IOV_MAX         1024
#define TM_UNIX_RW_MAX          0x7FFFF000ULL
#define TM_UNIX_OVERFLOW_ID     65534

#define TM_UNIX_TAG         'xUmT'
#define TM_UNIX_MSG_TAG     'mUmT'

typedef struct _TM_UNIX_ADDRESS
{
    ULONG Length;
    UCHAR Data[TM_UNIX_ADDR_MAX];
} TM_UNIX_ADDRESS, *PTM_UNIX_ADDRESS;

typedef struct _TM_UNIX_CRED
{
    ULONG Pid;
    ULONG Uid;
    ULONG Gid;
} TM_UNIX_CRED, *PTM_UNIX_CRED;

typedef struct _TM_UNIX_MESSAGE
{
    LIST_ENTRY Entry;
    ULONG Length;
    ULONG Capacity;
    ULONG Offset;
    ULONG FileCount;
    PTMFS_FILE *Files;
    TM_UNIX_CRED Cred;
    TM_UNIX_ADDRESS From;
    UCHAR Data[ANYSIZE_ARRAY];
} TM_UNIX_MESSAGE, *PTM_UNIX_MESSAGE;

typedef enum _TM_UNIX_STATE
{
    TmUnixIdle = 0,
    TmUnixListening,
    TmUnixConnected
} TM_UNIX_STATE;

typedef struct _TM_UNIX_SOCKET
{
    LONG RefCount;
    ULONG Type;
    TM_UNIX_STATE State;
    BOOLEAN Closed;
    BOOLEAN ShutRead;
    BOOLEAN ShutWrite;
    BOOLEAN PassCred;
    BOOLEAN PassSec;
    BOOLEAN InBoundList;
    TM_UNIX_ADDRESS Address;
    PTMFS_INODE BoundInode;
    LIST_ENTRY BoundEntry;
    LIST_ENTRY AcceptQueue;
    LIST_ENTRY AcceptEntry;
    ULONG Backlog;
    ULONG Pending;
    struct _TM_UNIX_SOCKET *Peer;
    LIST_ENTRY RxQueue;
    ULONG RxBytes;
    ULONG RxCount;
    TM_UNIX_CRED Cred;
    TM_UNIX_CRED PeerCred;
    BOOLEAN HasPeerCred;
    LONG Error;
    ULONG SndBuf;
    ULONG RcvBuf;
    ULONG RcvLowat;
    ULONG64 RcvTimeo;
    ULONG64 SndTimeo;
    LONG64 RcvTimeoValue[2];
    LONG64 SndTimeoValue[2];
    LONG Linger[2];
    LONG Priority;
    BOOLEAN ReuseAddr;
    BOOLEAN KeepAlive;
    BOOLEAN Broadcast;
    BOOLEAN OobInline;
} TM_UNIX_SOCKET, *PTM_UNIX_SOCKET;

typedef struct _TM_UNIX_IOV
{
    ULONG64 (*Iov)[2];
    ULONG Count;
    ULONG Index;
    ULONG64 Offset;
} TM_UNIX_IOV, *PTM_UNIX_IOV;

typedef struct _TM_UNIX_SCM
{
    PTMFS_FILE *Files;
    ULONG FileCount;
    BOOLEAN HasCred;
    TM_UNIX_CRED Cred;
} TM_UNIX_SCM, *PTM_UNIX_SCM;

typedef struct _TM_UNIX_RECEIVED
{
    TM_UNIX_ADDRESS From;
    TM_UNIX_CRED Cred;
    BOOLEAN HasCred;
    PTMFS_FILE *Files;
    ULONG FileCount;
    ULONG MsgFlags;
} TM_UNIX_RECEIVED, *PTM_UNIX_RECEIVED;

static FAST_MUTEX TmUnixLock;
static LIST_ENTRY TmUnixBoundList;
static ULONG TmUnixAutobindNext;
static LONG TmUnixLogged[8];

VOID
TmLinuxSocketInitialize(VOID)
{
    ExInitializeFastMutex(&TmUnixLock);
    InitializeListHead(&TmUnixBoundList);
}

static
VOID
TmUnixLogOnce(
    _In_ ULONG Key,
    _In_ PCSTR What,
    _In_ LONG Value)
{
    if (Key < sizeof(TmUnixLogged) * 8 &&
        !InterlockedBitTestAndSet(&TmUnixLogged[Key / 32], Key % 32))
    {
        DPRINT1("TMABI LINUX: %s (%s, %ld): refused\n", What,
                PsGetCurrentProcess()->ImageFileName, Value);
    }
}

static
VOID
TmUnixCurrentCred(
    _Out_ PTM_UNIX_CRED Cred)
{
    Cred->Pid = HandleToUlong(PsGetCurrentProcess()->UniqueProcessId);
    Cred->Uid = 0;
    Cred->Gid = 0;
}

static
BOOLEAN
TmUnixIsConnectionType(
    _In_ PTM_UNIX_SOCKET Socket)
{
    return Socket->Type == TM_SOCK_STREAM || Socket->Type == TM_SOCK_SEQPACKET;
}

static
PTM_UNIX_SOCKET
TmUnixAllocate(
    _In_ ULONG Type)
{
    PTM_UNIX_SOCKET Socket;

    Socket = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Socket), TM_UNIX_TAG);
    if (Socket == NULL)
    {
        return NULL;
    }
    RtlZeroMemory(Socket, sizeof(*Socket));
    Socket->RefCount = 1;
    Socket->Type = Type;
    Socket->SndBuf = TM_UNIX_QUEUE_LIMIT;
    Socket->RcvBuf = TM_UNIX_QUEUE_LIMIT;
    Socket->RcvLowat = 1;
    InitializeListHead(&Socket->AcceptQueue);
    InitializeListHead(&Socket->RxQueue);
    TmUnixCurrentCred(&Socket->Cred);
    return Socket;
}

static
VOID
TmUnixReference(
    _In_ PTM_UNIX_SOCKET Socket)
{
    InterlockedIncrement(&Socket->RefCount);
}

static
VOID
TmUnixRelease(
    _In_opt_ PTM_UNIX_SOCKET Socket)
{
    if (Socket != NULL && InterlockedDecrement(&Socket->RefCount) == 0)
    {
        ASSERT(IsListEmpty(&Socket->RxQueue));
        ExFreePoolWithTag(Socket, TM_UNIX_TAG);
    }
}

static
PTM_UNIX_MESSAGE
TmUnixMessageAllocate(
    _In_ ULONG Capacity)
{
    PTM_UNIX_MESSAGE Message;
    SIZE_T Size = FIELD_OFFSET(TM_UNIX_MESSAGE, Data) + (Capacity ? Capacity : 1);

    Message = ExAllocatePoolWithTag(PagedPool, Size, TM_UNIX_MSG_TAG);
    if (Message != NULL)
    {
        RtlZeroMemory(Message, FIELD_OFFSET(TM_UNIX_MESSAGE, Data));
        Message->Capacity = Capacity;
    }
    return Message;
}

static
VOID
TmUnixCloseFiles(
    _In_reads_opt_(Count) PTMFS_FILE *Files,
    _In_ ULONG Count)
{
    ULONG i;

    if (Files == NULL)
    {
        return;
    }
    for (i = 0; i < Count; i++)
    {
        if (Files[i] != NULL)
        {
            TmfsCloseFile(Files[i]);
        }
    }
    ExFreePoolWithTag(Files, TM_UNIX_MSG_TAG);
}

static
VOID
TmUnixMessageFree(
    _In_ PTM_UNIX_MESSAGE Message)
{
    TmUnixCloseFiles(Message->Files, Message->FileCount);
    ExFreePoolWithTag(Message, TM_UNIX_MSG_TAG);
}

static
VOID
TmUnixFreeList(
    _Inout_ PLIST_ENTRY List)
{
    while (!IsListEmpty(List))
    {
        TmUnixMessageFree(CONTAINING_RECORD(RemoveHeadList(List), TM_UNIX_MESSAGE, Entry));
    }
}

static
LONG_PTR
TmUnixFromFd(
    _In_ LONG Fd,
    _Out_ PTMFS_FILE *OutFile,
    _Out_ PTM_UNIX_SOCKET *OutSocket)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    *OutFile = NULL;
    *OutSocket = NULL;
    if (File == NULL)
    {
        return -TM_EBADF;
    }
    if (File->SpecialType != TM_SPECIAL_UNIX || File->SpecialContext == NULL)
    {
        return -TM_ENOTSOCK;
    }
    *OutFile = File;
    *OutSocket = File->SpecialContext;
    TmUnixReference(*OutSocket);
    return 0;
}

static
BOOLEAN
TmUnixNonblocking(
    _In_ PTMFS_FILE File,
    _In_ ULONG Flags)
{
    return (File->Flags & TM_O_NONBLOCK) || (Flags & TM_MSG_DONTWAIT);
}

static
ULONG64
TmUnixDeadline(
    _In_ ULONG64 Timeout)
{
    return Timeout ? KeQueryInterruptTime() + Timeout : 0;
}

static
LONG_PTR
TmUnixWait(
    _In_ ULONG64 Deadline)
{
    if (Deadline != 0 && KeQueryInterruptTime() >= Deadline)
    {
        return -TM_EAGAIN;
    }
    if (!TmLinuxEventSleep())
    {
        return Deadline ? -TM_EINTR : -TM_ERESTARTSYS;
    }
    return 0;
}

static
VOID
TmUnixUnnamed(
    _Out_ PTM_UNIX_ADDRESS Address)
{
    RtlZeroMemory(Address, sizeof(*Address));
    Address->Length = 2;
    *(PUSHORT)Address->Data = TM_AF_UNIX;
}

static
LONG_PTR
TmUnixCopyAddress(
    _In_ PVOID UserAddress,
    _In_ ULONG Length,
    _In_ BOOLEAN AllowFamilyOnly,
    _Out_ PTM_UNIX_ADDRESS Address)
{
    ULONG PathLength;

    RtlZeroMemory(Address, sizeof(*Address));
    if (Length < 2 || Length > 110)
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(Address->Data, UserAddress, Length, 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (*(PUSHORT)Address->Data != TM_AF_UNIX)
    {
        return -TM_EINVAL;
    }
    if (Length == 2)
    {
        if (!AllowFamilyOnly)
        {
            return -TM_EINVAL;
        }
        Address->Length = 2;
        return 0;
    }
    if (Address->Data[2] == '\0')
    {
        Address->Length = Length;
        return 0;
    }
    for (PathLength = 0; 2 + PathLength < Length && Address->Data[2 + PathLength] != '\0'; PathLength++)
    {
    }
    Address->Data[2 + PathLength] = '\0';
    Address->Length = 2 + PathLength + 1;
    return 0;
}

static
BOOLEAN
TmUnixIsAbstract(
    _In_ PTM_UNIX_ADDRESS Address)
{
    return Address->Length > 2 && Address->Data[2] == '\0';
}

static
LONG_PTR
TmUnixPutAddress(
    _In_ PVOID UserAddress,
    _In_ PVOID UserLength,
    _In_ PTM_UNIX_ADDRESS Address)
{
    LONG Length;

    if (TmLinuxCopyFromUser(&Length, UserLength, sizeof(Length), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Length < 0)
    {
        return -TM_EINVAL;
    }
    if ((ULONG)Length > Address->Length)
    {
        Length = (LONG)Address->Length;
    }
    if (Length != 0 && TmLinuxCopyToUser(UserAddress, (PVOID)Address->Data, (SIZE_T)Length, 1) != 0)
    {
        return -TM_EFAULT;
    }
    Length = (LONG)Address->Length;
    if (TmLinuxCopyToUser(UserLength, &Length, sizeof(Length), 1) != 0)
    {
        return -TM_EFAULT;
    }
    return 0;
}

static
PTM_UNIX_SOCKET
TmUnixFindBoundLocked(
    _In_ PTM_UNIX_ADDRESS Address,
    _In_opt_ PTMFS_INODE Inode)
{
    PLIST_ENTRY Entry;

    for (Entry = TmUnixBoundList.Flink; Entry != &TmUnixBoundList; Entry = Entry->Flink)
    {
        PTM_UNIX_SOCKET Candidate = CONTAINING_RECORD(Entry, TM_UNIX_SOCKET, BoundEntry);

        if (Inode != NULL)
        {
            if (Candidate->BoundInode == Inode)
            {
                return Candidate;
            }
        }
        else if (Candidate->BoundInode == NULL &&
                 Candidate->Address.Length == Address->Length &&
                 RtlEqualMemory(Candidate->Address.Data, Address->Data, Address->Length))
        {
            return Candidate;
        }
    }
    return NULL;
}

static
VOID
TmUnixAutobindLocked(
    _Inout_ PTM_UNIX_SOCKET Socket)
{
    TM_UNIX_ADDRESS Address;
    ULONG Tries;

    for (Tries = 0; Tries < 0x100000; Tries++)
    {
        ULONG Value = TmUnixAutobindNext++ & 0xFFFFF;

        RtlZeroMemory(&Address, sizeof(Address));
        *(PUSHORT)Address.Data = TM_AF_UNIX;
        _snprintf((PCHAR)Address.Data + 3, 6, "%05lx", Value);
        Address.Length = 8;
        if (TmUnixFindBoundLocked(&Address, NULL) == NULL)
        {
            Socket->Address = Address;
            InsertTailList(&TmUnixBoundList, &Socket->BoundEntry);
            Socket->InBoundList = TRUE;
            return;
        }
    }
}

static
LONG_PTR
TmUnixLookupTarget(
    _In_ PTM_UNIX_ADDRESS Address,
    _Out_ PTM_UNIX_SOCKET *Target)
{
    PTMFS_DENTRY Dentry = NULL;
    PTMFS_INODE Inode = NULL;
    PTM_UNIX_SOCKET Found;
    NTSTATUS Status;

    *Target = NULL;
    if (!TmUnixIsAbstract(Address))
    {
        Status = TmLinuxLookupAt(-100, (PCSTR)Address->Data + 2, 0, &Dentry);
        if (!NT_SUCCESS(Status))
        {
            return TmLinuxErrno(Status);
        }
        Inode = Dentry->Inode;
        if (Inode == NULL || Inode->FileType != TMFS_FILE_SOCKET)
        {
            TmfsDereferenceDentry(Dentry);
            return -TM_ECONNREFUSED;
        }
    }

    ExAcquireFastMutex(&TmUnixLock);
    Found = TmUnixFindBoundLocked(Address, Inode);
    if (Found != NULL)
    {
        TmUnixReference(Found);
    }
    ExReleaseFastMutex(&TmUnixLock);

    if (Dentry != NULL)
    {
        TmfsDereferenceDentry(Dentry);
    }
    if (Found == NULL)
    {
        return -TM_ECONNREFUSED;
    }
    *Target = Found;
    return 0;
}

static
VOID
TmUnixCloseSocket(
    _In_ PTM_UNIX_SOCKET Socket)
{
    LIST_ENTRY Messages, Embryos;
    PTM_UNIX_SOCKET OldPeer;
    PTMFS_INODE BoundInode;

    InitializeListHead(&Messages);
    InitializeListHead(&Embryos);

    ExAcquireFastMutex(&TmUnixLock);
    Socket->Closed = TRUE;
    if (Socket->InBoundList)
    {
        RemoveEntryList(&Socket->BoundEntry);
        Socket->InBoundList = FALSE;
    }
    while (!IsListEmpty(&Socket->AcceptQueue))
    {
        InsertTailList(&Embryos, RemoveHeadList(&Socket->AcceptQueue));
    }
    Socket->Pending = 0;
    OldPeer = Socket->Peer;
    Socket->Peer = NULL;
    if (OldPeer != NULL && TmUnixIsConnectionType(Socket))
    {
        OldPeer->ShutRead = TRUE;
        OldPeer->ShutWrite = TRUE;
    }
    while (!IsListEmpty(&Socket->RxQueue))
    {
        InsertTailList(&Messages, RemoveHeadList(&Socket->RxQueue));
    }
    Socket->RxBytes = 0;
    Socket->RxCount = 0;
    BoundInode = Socket->BoundInode;
    Socket->BoundInode = NULL;
    ExReleaseFastMutex(&TmUnixLock);

    TmUnixFreeList(&Messages);
    while (!IsListEmpty(&Embryos))
    {
        TmUnixCloseSocket(CONTAINING_RECORD(RemoveHeadList(&Embryos), TM_UNIX_SOCKET, AcceptEntry));
    }
    TmUnixRelease(OldPeer);
    if (BoundInode != NULL)
    {
        TmfsDereferenceInode(BoundInode);
    }
    TmUnixRelease(Socket);
}

VOID
TmLinuxUnixFileClosed(
    _In_ PVOID Context)
{
    TmUnixCloseSocket(Context);
}

static
LONG_PTR
TmUnixCheckType(
    _In_ ULONG Type,
    _Out_ PULONG SocketType)
{
    if (Type & ~(TM_SOCK_TYPE_MASK | TM_O_NONBLOCK | TM_O_CLOEXEC))
    {
        return -TM_EINVAL;
    }
    switch (Type & TM_SOCK_TYPE_MASK)
    {
        case TM_SOCK_STREAM:
        case TM_SOCK_DGRAM:
        case TM_SOCK_SEQPACKET:
            *SocketType = Type & TM_SOCK_TYPE_MASK;
            return 0;
        case TM_SOCK_RAW:
            *SocketType = TM_SOCK_DGRAM;
            return 0;
        default:
            TmUnixLogOnce(0, "socket(AF_UNIX) type", (LONG)(Type & TM_SOCK_TYPE_MASK));
            return -TM_ESOCKTNOSUPPORT;
    }
}

static
LONG_PTR
TmUnixCreateFile(
    _In_ PTM_UNIX_SOCKET Socket,
    _In_ ULONG Flags,
    _Out_ PTMFS_FILE *File)
{
    *File = TmLinuxCreateSpecialFile(TM_SPECIAL_UNIX, Socket, Flags, TMFS_FILE_SOCKET);
    if (*File == NULL)
    {
        return -TM_ENOMEM;
    }
    (*File)->Inode->Mode = 0777;
    return 0;
}

LONG_PTR
TmLinuxSysSocket(
    _In_ LONG Family,
    _In_ ULONG Type,
    _In_ LONG Protocol)
{
    PTM_UNIX_SOCKET Socket;
    PTMFS_FILE File;
    ULONG SocketType;
    LONG_PTR Result;

    if (Family == 2 || Family == 10)
    {
        return TmLinuxInetSocket(Family, Type, Protocol);
    }
    if (Family == 16)
    {
        return TmLinuxNetlinkSocket(Type, Protocol);
    }
    if (Family != TM_AF_UNIX)
    {
        TmUnixLogOnce(1, "socket family", Family);
        return -TM_EAFNOSUPPORT;
    }
    Result = TmUnixCheckType(Type, &SocketType);
    if (Result != 0)
    {
        return Result;
    }
    if (Protocol != 0 && Protocol != TM_AF_UNIX)
    {
        return -TM_EPROTONOSUPPORT;
    }

    Socket = TmUnixAllocate(SocketType);
    if (Socket == NULL)
    {
        return -TM_ENOMEM;
    }
    Result = TmUnixCreateFile(Socket, Type, &File);
    if (Result != 0)
    {
        TmUnixRelease(Socket);
        return Result;
    }
    return TmLinuxInstallSpecialFile(File, Type);
}

LONG_PTR
TmLinuxSysSocketpair(
    _In_ LONG Family,
    _In_ ULONG Type,
    _In_ LONG Protocol,
    _Out_ PLONG UserFds)
{
    PTM_UNIX_SOCKET A, B;
    PTMFS_FILE FileA, FileB;
    ULONG SocketType, FdA, FdB;
    LONG Fds[2];
    LONG_PTR Result;

    if (Family == 2 || Family == 10 || Family == 16)
    {
        return -TM_EOPNOTSUPP;
    }
    if (Family != TM_AF_UNIX)
    {
        TmUnixLogOnce(1, "socketpair family", Family);
        return -TM_EAFNOSUPPORT;
    }
    Result = TmUnixCheckType(Type, &SocketType);
    if (Result != 0)
    {
        return Result;
    }
    if (Protocol != 0 && Protocol != TM_AF_UNIX)
    {
        return -TM_EPROTONOSUPPORT;
    }

    A = TmUnixAllocate(SocketType);
    B = TmUnixAllocate(SocketType);
    if (A == NULL || B == NULL)
    {
        TmUnixRelease(A);
        TmUnixRelease(B);
        return -TM_ENOMEM;
    }
    A->State = TmUnixConnected;
    B->State = TmUnixConnected;
    A->Peer = B;
    B->Peer = A;
    TmUnixReference(A);
    TmUnixReference(B);
    A->PeerCred = B->Cred;
    B->PeerCred = A->Cred;
    A->HasPeerCred = TRUE;
    B->HasPeerCred = TRUE;

    if (TmUnixCreateFile(A, Type, &FileA) != 0)
    {
        TmUnixCloseSocket(A);
        TmUnixCloseSocket(B);
        return -TM_ENOMEM;
    }
    if (TmUnixCreateFile(B, Type, &FileB) != 0)
    {
        TmfsCloseFile(FileA);
        TmUnixCloseSocket(B);
        return -TM_ENOMEM;
    }
    if (!NT_SUCCESS(TmfsAllocateFd(FileA, Type & TM_O_CLOEXEC, &FdA)))
    {
        TmfsCloseFile(FileA);
        TmfsCloseFile(FileB);
        return -TM_EMFILE;
    }
    if (!NT_SUCCESS(TmfsAllocateFd(FileB, Type & TM_O_CLOEXEC, &FdB)))
    {
        TmfsFreeFd(FdA);
        TmfsCloseFile(FileB);
        return -TM_EMFILE;
    }
    Fds[0] = (LONG)FdA;
    Fds[1] = (LONG)FdB;
    if (TmLinuxCopyToUser(UserFds, Fds, sizeof(Fds), 1) != 0)
    {
        TmfsFreeFd(FdA);
        TmfsFreeFd(FdB);
        return -TM_EFAULT;
    }
    return 0;
}

static
LONG_PTR
TmUnixBindPath(
    _In_ PTM_UNIX_SOCKET Socket,
    _In_ PTM_UNIX_ADDRESS Address)
{
    CHAR Path[TM_UNIX_ADDR_MAX];
    PCHAR Name, Slash = NULL, p;
    PTMFS_DENTRY Parent, Dentry;
    PTMFS_INODE Inode;
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    ULONG Mode = 0777 & ~(Data != NULL ? Data->Umask : 022);
    NTSTATUS Status;

    RtlCopyMemory(Path, Address->Data + 2, Address->Length - 2);
    for (p = Path; *p != '\0'; p++)
    {
        if (*p == '/')
        {
            Slash = p;
        }
    }
    if (Slash == NULL)
    {
        Name = Path;
        Status = TmLinuxLookupAt(-100, "", 0x1000, &Parent);
    }
    else
    {
        Name = Slash + 1;
        if (Slash == Path)
        {
            Status = TmLinuxLookupAt(-100, "/", 0, &Parent);
        }
        else
        {
            *Slash = '\0';
            Status = TmLinuxLookupAt(-100, Path, 0, &Parent);
        }
    }
    if (!NT_SUCCESS(Status))
    {
        return TmLinuxErrno(Status);
    }
    if (*Name == '\0')
    {
        TmfsDereferenceDentry(Parent);
        return -TM_EADDRINUSE;
    }
    if (Parent->Inode == NULL || Parent->Inode->FileType != TMFS_FILE_DIRECTORY)
    {
        TmfsDereferenceDentry(Parent);
        return -TM_ENOTDIR;
    }

    if (TmfsIsHost(Parent))
    {
        TmfsDereferenceDentry(Parent);
        return -1;  /* -EPERM: an NT drive holds no socket nodes */
    }
    Status = TmfsCreateFile(Parent, Name, (ULONG)strlen(Name), Mode, &Dentry);
    TmfsDereferenceDentry(Parent);
    if (!NT_SUCCESS(Status))
    {
        return (Status == STATUS_OBJECT_NAME_COLLISION) ? -TM_EADDRINUSE : TmLinuxErrno(Status);
    }
    Inode = Dentry->Inode;
    Inode->FileType = TMFS_FILE_SOCKET;
    TmfsReferenceInode(Inode);
    TmfsDereferenceDentry(Dentry);

    ExAcquireFastMutex(&TmUnixLock);
    if (Socket->Address.Length != 0 || Socket->Closed)
    {
        ExReleaseFastMutex(&TmUnixLock);
        TmfsDereferenceInode(Inode);
        return -TM_EINVAL;
    }
    Socket->Address = *Address;
    Socket->BoundInode = Inode;
    InsertTailList(&TmUnixBoundList, &Socket->BoundEntry);
    Socket->InBoundList = TRUE;
    ExReleaseFastMutex(&TmUnixLock);
    return 0;
}

LONG_PTR
TmLinuxSysBind(
    _In_ LONG Fd,
    _In_ PVOID UserAddress,
    _In_ ULONG AddressLength)
{
    PTMFS_FILE File;
    PTM_UNIX_SOCKET Socket;
    TM_UNIX_ADDRESS Address;
    LONG_PTR Result;

    {
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, NULL);

        if (Inet != NULL)
        {
            return TmLinuxInetBind(Inet, UserAddress, AddressLength);
        }
    }
    {
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, NULL);

        if (Netlink != NULL)
        {
            return TmLinuxNetlinkBind(Netlink, UserAddress, AddressLength);
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Socket);
    if (Result != 0)
    {
        return Result;
    }
    Result = TmUnixCopyAddress(UserAddress, AddressLength, TRUE, &Address);
    if (Result != 0)
    {
        TmUnixRelease(Socket);
        return Result;
    }

    ExAcquireFastMutex(&TmUnixLock);
    if (Socket->Address.Length != 0)
    {
        Result = -TM_EINVAL;
    }
    else if (Address.Length == 2)
    {
        TmUnixAutobindLocked(Socket);
        Result = 1;
    }
    else if (TmUnixIsAbstract(&Address))
    {
        if (TmUnixFindBoundLocked(&Address, NULL) != NULL)
        {
            Result = -TM_EADDRINUSE;
        }
        else
        {
            Socket->Address = Address;
            InsertTailList(&TmUnixBoundList, &Socket->BoundEntry);
            Socket->InBoundList = TRUE;
            Result = 1;
        }
    }
    ExReleaseFastMutex(&TmUnixLock);

    if (Result == 0)
    {
        Result = TmUnixBindPath(Socket, &Address);
    }
    TmUnixRelease(Socket);
    return (Result == 1) ? 0 : Result;
}

LONG_PTR
TmLinuxSysListen(
    _In_ LONG Fd,
    _In_ LONG Backlog)
{
    PTMFS_FILE File;
    PTM_UNIX_SOCKET Socket;
    LONG_PTR Result;

    {
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, NULL);

        if (Inet != NULL)
        {
            return TmLinuxInetListen(Inet, Backlog);
        }
    }
    {
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, NULL);

        if (Netlink != NULL)
        {
            return -TM_EOPNOTSUPP;
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Socket);
    if (Result != 0)
    {
        return Result;
    }
    if (!TmUnixIsConnectionType(Socket))
    {
        TmUnixRelease(Socket);
        return -TM_EOPNOTSUPP;
    }
    if ((ULONG)Backlog > TM_UNIX_MAX_BACKLOG)
    {
        Backlog = TM_UNIX_MAX_BACKLOG;
    }

    ExAcquireFastMutex(&TmUnixLock);
    if (Socket->State == TmUnixConnected || Socket->Address.Length == 0)
    {
        Result = -TM_EINVAL;
    }
    else
    {
        Socket->State = TmUnixListening;
        Socket->Backlog = (ULONG)Backlog + 1;
        TmUnixCurrentCred(&Socket->Cred);
    }
    ExReleaseFastMutex(&TmUnixLock);
    TmUnixRelease(Socket);
    return Result;
}

static
LONG_PTR
TmUnixConnectDgram(
    _In_ PTM_UNIX_SOCKET Socket,
    _In_ PVOID UserAddress,
    _In_ ULONG AddressLength)
{
    TM_UNIX_ADDRESS Address;
    PTM_UNIX_SOCKET Target = NULL, Old;
    USHORT Family;
    LONG_PTR Result;

    if (AddressLength >= sizeof(Family))
    {
        if (TmLinuxCopyFromUser(&Family, UserAddress, sizeof(Family), 1) != 0)
        {
            return -TM_EFAULT;
        }
        if (Family == TM_AF_UNSPEC)
        {
            ExAcquireFastMutex(&TmUnixLock);
            Old = Socket->Peer;
            Socket->Peer = NULL;
            Socket->HasPeerCred = FALSE;
            ExReleaseFastMutex(&TmUnixLock);
            TmUnixRelease(Old);
            return 0;
        }
    }

    Result = TmUnixCopyAddress(UserAddress, AddressLength, FALSE, &Address);
    if (Result != 0)
    {
        return Result;
    }
    Result = TmUnixLookupTarget(&Address, &Target);
    if (Result != 0)
    {
        return Result;
    }

    ExAcquireFastMutex(&TmUnixLock);
    if (Target->Type != Socket->Type)
    {
        Result = -TM_EPROTOTYPE;
    }
    else if (Target->Closed)
    {
        Result = -TM_ECONNREFUSED;
    }
    else if (Target->Peer != NULL && Target->Peer != Socket)
    {
        Result = -TM_EPERM;
    }
    else
    {
        if (Socket->PassCred && Socket->Address.Length == 0)
        {
            TmUnixAutobindLocked(Socket);
        }
        Old = Socket->Peer;
        Socket->Peer = Target;
        Socket->PeerCred = Target->Cred;
        Socket->HasPeerCred = TRUE;
        Socket->State = TmUnixConnected;
        Target = Old;
    }
    ExReleaseFastMutex(&TmUnixLock);
    TmUnixRelease(Target);
    return Result;
}

LONG_PTR
TmLinuxSysConnect(
    _In_ LONG Fd,
    _In_ PVOID UserAddress,
    _In_ ULONG AddressLength)
{
    PTMFS_FILE File;
    PTM_UNIX_SOCKET Socket, Target = NULL, Server;
    TM_UNIX_ADDRESS Address;
    ULONG64 Deadline;
    LONG_PTR Result;

    {
        PTMFS_FILE InetFile;
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, &InetFile);

        if (Inet != NULL)
        {
            return TmLinuxInetConnect(InetFile, Inet, UserAddress, AddressLength);
        }
    }
    {
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, NULL);

        if (Netlink != NULL)
        {
            return TmLinuxNetlinkConnect(Netlink, UserAddress, AddressLength);
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Socket);
    if (Result != 0)
    {
        return Result;
    }
    if (Socket->Type == TM_SOCK_DGRAM)
    {
        Result = TmUnixConnectDgram(Socket, UserAddress, AddressLength);
        TmUnixRelease(Socket);
        return Result;
    }

    Result = TmUnixCopyAddress(UserAddress, AddressLength, FALSE, &Address);
    if (Result == 0)
    {
        Result = TmUnixLookupTarget(&Address, &Target);
    }
    if (Result != 0)
    {
        TmUnixRelease(Socket);
        return Result;
    }

    Server = TmUnixAllocate(Socket->Type);
    if (Server == NULL)
    {
        TmUnixRelease(Target);
        TmUnixRelease(Socket);
        return -TM_ENOMEM;
    }

    Deadline = TmUnixDeadline(Socket->SndTimeo);
    for (;;)
    {
        ExAcquireFastMutex(&TmUnixLock);
        if (Socket->State == TmUnixConnected)
        {
            Result = -TM_EISCONN;
        }
        else if (Socket->State == TmUnixListening)
        {
            Result = -TM_EINVAL;
        }
        else if (Target->Type != Socket->Type)
        {
            Result = -TM_EPROTOTYPE;
        }
        else if (Target->Closed || Target->State != TmUnixListening)
        {
            Result = -TM_ECONNREFUSED;
        }
        else if (Target->Pending >= Target->Backlog)
        {
            Result = -TM_EAGAIN;
        }
        else
        {
            if (Socket->PassCred && Socket->Address.Length == 0)
            {
                TmUnixAutobindLocked(Socket);
            }
            Server->State = TmUnixConnected;
            Server->Address = Target->Address;
            Server->PassCred = Target->PassCred;
            Server->Cred = Target->Cred;
            Server->Peer = Socket;
            Server->PeerCred = Socket->Cred;
            Server->HasPeerCred = TRUE;
            TmUnixReference(Socket);
            TmUnixCurrentCred(&Socket->Cred);
            Server->PeerCred = Socket->Cred;
            Socket->State = TmUnixConnected;
            Socket->Peer = Server;
            Socket->PeerCred = Target->Cred;
            Socket->HasPeerCred = TRUE;
            TmUnixReference(Server);
            InsertTailList(&Target->AcceptQueue, &Server->AcceptEntry);
            Target->Pending++;
            Server = NULL;
            Result = 0;
        }
        ExReleaseFastMutex(&TmUnixLock);

        if (Result != -TM_EAGAIN || TmUnixNonblocking(File, 0))
        {
            break;
        }
        Result = TmUnixWait(Deadline);
        if (Result != 0)
        {
            break;
        }
    }

    TmUnixRelease(Server);
    TmUnixRelease(Target);
    TmUnixRelease(Socket);
    return Result;
}

LONG_PTR
TmLinuxSysAccept4(
    _In_ LONG Fd,
    _In_opt_ PVOID UserAddress,
    _In_opt_ PVOID UserAddressLength,
    _In_ ULONG Flags)
{
    PTMFS_FILE File, NewFile;
    PTM_UNIX_SOCKET Listener, Server = NULL;
    TM_UNIX_ADDRESS PeerAddress;
    ULONG64 Deadline;
    LONG_PTR Result;

    {
        PTMFS_FILE InetFile;
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, &InetFile);

        if (Inet != NULL)
        {
            return TmLinuxInetAccept(InetFile, Inet, UserAddress, UserAddressLength, Flags);
        }
    }
    {
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, NULL);

        if (Netlink != NULL)
        {
            return -TM_EOPNOTSUPP;
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Listener);
    if (Result != 0)
    {
        return Result;
    }
    if (Flags & ~(TM_O_NONBLOCK | TM_O_CLOEXEC))
    {
        TmUnixRelease(Listener);
        return -TM_EINVAL;
    }
    if (!TmUnixIsConnectionType(Listener))
    {
        TmUnixRelease(Listener);
        return -TM_EOPNOTSUPP;
    }

    Deadline = TmUnixDeadline(Listener->RcvTimeo);
    for (;;)
    {
        ExAcquireFastMutex(&TmUnixLock);
        if (Listener->State != TmUnixListening)
        {
            Result = -TM_EINVAL;
        }
        else if (!IsListEmpty(&Listener->AcceptQueue))
        {
            Server = CONTAINING_RECORD(RemoveHeadList(&Listener->AcceptQueue), TM_UNIX_SOCKET, AcceptEntry);
            Listener->Pending--;
            if (Server->Peer != NULL && Server->Peer->Address.Length != 0)
            {
                PeerAddress = Server->Peer->Address;
            }
            else
            {
                TmUnixUnnamed(&PeerAddress);
            }
            Result = 0;
        }
        else
        {
            Result = -TM_EAGAIN;
        }
        ExReleaseFastMutex(&TmUnixLock);

        if (Result != -TM_EAGAIN || TmUnixNonblocking(File, 0))
        {
            break;
        }
        Result = TmUnixWait(Deadline);
        if (Result != 0)
        {
            break;
        }
    }
    TmUnixRelease(Listener);
    if (Server == NULL)
    {
        return Result;
    }

    Result = TmUnixCreateFile(Server, Flags, &NewFile);
    if (Result != 0)
    {
        TmUnixCloseSocket(Server);
        return Result;
    }
    Result = TmLinuxInstallSpecialFile(NewFile, Flags);
    if (Result < 0)
    {
        return Result;
    }
    if (UserAddress != NULL && UserAddressLength != NULL &&
        TmUnixPutAddress(UserAddress, UserAddressLength, &PeerAddress) != 0)
    {
        TmfsFreeFd((ULONG)Result);
        return -TM_EFAULT;
    }
    return Result;
}

LONG_PTR
TmLinuxSysGetsockname(
    _In_ LONG Fd,
    _In_ PVOID UserAddress,
    _In_ PVOID UserAddressLength,
    _In_ BOOLEAN Peer)
{
    PTMFS_FILE File;
    PTM_UNIX_SOCKET Socket;
    TM_UNIX_ADDRESS Address;
    LONG_PTR Result;

    {
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, NULL);

        if (Inet != NULL)
        {
            return TmLinuxInetGetName(Inet, UserAddress, UserAddressLength, Peer);
        }
    }
    {
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, NULL);

        if (Netlink != NULL)
        {
            return TmLinuxNetlinkGetName(Netlink, UserAddress, UserAddressLength, Peer);
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Socket);
    if (Result != 0)
    {
        return Result;
    }

    ExAcquireFastMutex(&TmUnixLock);
    if (!Peer)
    {
        Address = Socket->Address;
    }
    else if (Socket->Peer == NULL || (TmUnixIsConnectionType(Socket) && Socket->State != TmUnixConnected))
    {
        Result = -TM_ENOTCONN;
    }
    else
    {
        Address = Socket->Peer->Address;
    }
    ExReleaseFastMutex(&TmUnixLock);
    TmUnixRelease(Socket);

    if (Result != 0)
    {
        return Result;
    }
    if (Address.Length == 0)
    {
        TmUnixUnnamed(&Address);
    }
    return TmUnixPutAddress(UserAddress, UserAddressLength, &Address);
}

LONG_PTR
TmLinuxSysShutdown(
    _In_ LONG Fd,
    _In_ LONG How)
{
    PTMFS_FILE File;
    PTM_UNIX_SOCKET Socket;
    LONG_PTR Result;

    {
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, NULL);

        if (Inet != NULL)
        {
            return TmLinuxInetShutdown(Inet, How);
        }
    }
    {
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, NULL);

        if (Netlink != NULL)
        {
            return -TM_EOPNOTSUPP;
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Socket);
    if (Result != 0)
    {
        return Result;
    }
    if (How < 0 || How > 2)
    {
        TmUnixRelease(Socket);
        return -TM_EINVAL;
    }

    ExAcquireFastMutex(&TmUnixLock);
    if (How != 1)
    {
        Socket->ShutRead = TRUE;
    }
    if (How != 0)
    {
        Socket->ShutWrite = TRUE;
    }
    if (Socket->Peer != NULL && TmUnixIsConnectionType(Socket))
    {
        if (How != 1)
        {
            Socket->Peer->ShutWrite = TRUE;
        }
        if (How != 0)
        {
            Socket->Peer->ShutRead = TRUE;
        }
    }
    ExReleaseFastMutex(&TmUnixLock);
    TmUnixRelease(Socket);
    return 0;
}

static
LONG_PTR
TmUnixIovCopy(
    _Inout_ PTM_UNIX_IOV Cursor,
    _Inout_updates_bytes_(Length) PVOID Kernel,
    _In_ SIZE_T Length,
    _In_ BOOLEAN ToUser)
{
    PUCHAR Buffer = Kernel;

    while (Length != 0)
    {
        ULONG64 Available;
        SIZE_T Chunk;
        PUCHAR User;

        if (Cursor->Index >= Cursor->Count)
        {
            return -TM_EFAULT;
        }
        Available = Cursor->Iov[Cursor->Index][1] - Cursor->Offset;
        if (Available == 0)
        {
            Cursor->Index++;
            Cursor->Offset = 0;
            continue;
        }
        Chunk = (SIZE_T)min((ULONG64)Length, Available);
        User = (PUCHAR)(ULONG_PTR)Cursor->Iov[Cursor->Index][0] + Cursor->Offset;
        if (ToUser ? TmLinuxCopyToUser(User, Buffer, Chunk, 1) != 0
                   : TmLinuxCopyFromUser(Buffer, User, Chunk, 1) != 0)
        {
            return -TM_EFAULT;
        }
        Buffer += Chunk;
        Length -= Chunk;
        Cursor->Offset += Chunk;
    }
    return 0;
}

static
LONG_PTR
TmUnixIovTotal(
    _In_reads_(Count) ULONG64 (*Iov)[2],
    _In_ ULONG Count,
    _Out_ PULONG64 Total)
{
    ULONG64 Sum = 0;
    ULONG i;

    for (i = 0; i < Count; i++)
    {
        if ((LONG64)Iov[i][1] < 0)
        {
            return -TM_EINVAL;
        }
        Sum += Iov[i][1];
        if ((LONG64)Sum < 0)
        {
            return -TM_EINVAL;
        }
    }
    *Total = min(Sum, TM_UNIX_RW_MAX);
    return 0;
}

static
VOID
TmUnixScmRelease(
    _Inout_ PTM_UNIX_SCM Scm)
{
    TmUnixCloseFiles(Scm->Files, Scm->FileCount);
    Scm->Files = NULL;
    Scm->FileCount = 0;
}

static
LONG_PTR
TmUnixParseControl(
    _In_opt_ PVOID UserControl,
    _In_ ULONG64 ControlLength,
    _Out_ PTM_UNIX_SCM Scm)
{
    PUCHAR Control;
    ULONG64 Position = 0;
    LONG_PTR Result = 0;

    RtlZeroMemory(Scm, sizeof(*Scm));
    if (ControlLength < 16)
    {
        return 0;
    }
    if (ControlLength > TM_UNIX_OPTMEM_MAX)
    {
        return -TM_ENOBUFS;
    }
    Control = ExAllocatePoolWithTag(PagedPool, (SIZE_T)ControlLength, TM_UNIX_MSG_TAG);
    if (Control == NULL)
    {
        return -TM_ENOMEM;
    }
    if (TmLinuxCopyFromUser(Control, UserControl, (SIZE_T)ControlLength, 1) != 0)
    {
        ExFreePoolWithTag(Control, TM_UNIX_MSG_TAG);
        return -TM_EFAULT;
    }

    while (Result == 0 && ControlLength - Position >= 16)
    {
        ULONG64 Length = *(PULONG64)(Control + Position);
        LONG Level = *(PLONG)(Control + Position + 8);
        LONG Type = *(PLONG)(Control + Position + 12);
        PUCHAR Data = Control + Position + 16;

        if (Length < 16 || Length > ControlLength - Position)
        {
            Result = -TM_EINVAL;
            break;
        }
        if (Level == TM_SOL_SOCKET && Type == TM_SCM_RIGHTS)
        {
            ULONG Count = (ULONG)((Length - 16) / 4), i;
            PTMFS_FILE *Files;

            if (Count != 0)
            {
                if (Scm->FileCount + Count > TM_SCM_MAX_FD)
                {
                    Result = -TM_EINVAL;
                    break;
                }
                Files = ExAllocatePoolWithTag(PagedPool, (Scm->FileCount + Count) * sizeof(PTMFS_FILE),
                                              TM_UNIX_MSG_TAG);
                if (Files == NULL)
                {
                    Result = -TM_ENOMEM;
                    break;
                }
                if (Scm->Files != NULL)
                {
                    RtlCopyMemory(Files, Scm->Files, Scm->FileCount * sizeof(PTMFS_FILE));
                    ExFreePoolWithTag(Scm->Files, TM_UNIX_MSG_TAG);
                }
                Scm->Files = Files;
                for (i = 0; i < Count; i++)
                {
                    LONG Fd = *(PLONG)(Data + 4 * i);
                    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

                    if (File == NULL)
                    {
                        Result = -TM_EBADF;
                        break;
                    }
                    TmfsReferenceFile(File);
                    Scm->Files[Scm->FileCount++] = File;
                }
            }
        }
        else if (Level == TM_SOL_SOCKET && Type == TM_SCM_CREDENTIALS)
        {
            if (Length != 16 + sizeof(TM_UNIX_CRED))
            {
                Result = -TM_EINVAL;
                break;
            }
            RtlCopyMemory(&Scm->Cred, Data, sizeof(TM_UNIX_CRED));
            Scm->HasCred = TRUE;
        }
        else if (Level == TM_SOL_SOCKET)
        {
            Result = -TM_EINVAL;
            break;
        }
        Position += (Length + 7) & ~7ULL;
    }

    ExFreePoolWithTag(Control, TM_UNIX_MSG_TAG);
    if (Result != 0)
    {
        TmUnixScmRelease(Scm);
    }
    return Result;
}

static
BOOLEAN
TmUnixStreamRoomLocked(
    _In_ PTM_UNIX_SOCKET Target,
    _In_ ULONG Length)
{
    return Target->RxBytes == 0 || Target->RxBytes + Length <= TM_UNIX_QUEUE_LIMIT;
}

static
BOOLEAN
TmUnixMessageRoomLocked(
    _In_ PTM_UNIX_SOCKET Target,
    _In_ ULONG Length)
{
    if (Target->RxCount == 0)
    {
        return TRUE;
    }
    if (Target->Type == TM_SOCK_DGRAM && Target->RxCount >= TM_UNIX_DGRAM_QLEN)
    {
        return FALSE;
    }
    return Target->RxBytes + Length + 256 <= TM_UNIX_QUEUE_LIMIT;
}

static
VOID
TmUnixQueueLocked(
    _In_ PTM_UNIX_SOCKET Target,
    _In_ PTM_UNIX_MESSAGE Message)
{
    InsertTailList(&Target->RxQueue, &Message->Entry);
    Target->RxBytes += Message->Length + ((Target->Type == TM_SOCK_STREAM) ? 0 : 256);
    Target->RxCount++;
}

static
LONG_PTR
TmUnixSendStream(
    _In_ PTMFS_FILE File,
    _In_ PTM_UNIX_SOCKET Socket,
    _Inout_ PTM_UNIX_IOV Cursor,
    _In_ ULONG64 Total,
    _In_ ULONG Flags,
    _Inout_ PTM_UNIX_SCM Scm)
{
    ULONG64 Done = 0, Deadline = TmUnixDeadline(Socket->SndTimeo);
    PTM_UNIX_MESSAGE Message = NULL;
    LONG_PTR Result = 0;
    BOOLEAN Nonblocking = TmUnixNonblocking(File, Flags);

    if (Total == 0)
    {
        ExAcquireFastMutex(&TmUnixLock);
        if (Socket->State != TmUnixConnected)
        {
            Result = -TM_ENOTCONN;
        }
        else if (Socket->ShutWrite || Socket->Peer == NULL || Socket->Peer->Closed || Socket->Peer->ShutRead)
        {
            Result = -TM_EPIPE;
        }
        ExReleaseFastMutex(&TmUnixLock);
        return Result;
    }

    while (Done < Total)
    {
        ULONG Size = (ULONG)min(Total - Done, (ULONG64)TM_UNIX_CHUNK);
        BOOLEAN Queued = FALSE, Appended = FALSE;

        ExAcquireFastMutex(&TmUnixLock);
        if (Socket->State != TmUnixConnected)
        {
            Result = -TM_ENOTCONN;
        }
        else if (Socket->ShutWrite || Socket->Peer == NULL || Socket->Peer->Closed || Socket->Peer->ShutRead)
        {
            Result = -TM_EPIPE;
        }
        else if (Nonblocking && !TmUnixStreamRoomLocked(Socket->Peer, Size))
        {
            ULONG Room = (Socket->Peer->RxBytes < TM_UNIX_QUEUE_LIMIT) ?
                         TM_UNIX_QUEUE_LIMIT - Socket->Peer->RxBytes : 0;

            if (Room == 0)
            {
                Result = -TM_EAGAIN;
            }
            else
            {
                Size = Room;
            }
        }
        ExReleaseFastMutex(&TmUnixLock);
        if (Result != 0)
        {
            break;
        }

        if (Message == NULL)
        {
            Message = TmUnixMessageAllocate(max(Size, TM_UNIX_MIN_CAPACITY));
            if (Message == NULL)
            {
                Result = -TM_ENOMEM;
                break;
            }
        }
        Result = TmUnixIovCopy(Cursor, Message->Data, Size, FALSE);
        if (Result != 0)
        {
            break;
        }
        Message->Length = Size;
        Message->Cred = Scm->HasCred ? Scm->Cred : Socket->Cred;
        if (!Scm->HasCred)
        {
            TmUnixCurrentCred(&Message->Cred);
        }
        if (Scm->FileCount != 0)
        {
            Message->Files = Scm->Files;
            Message->FileCount = Scm->FileCount;
            Scm->Files = NULL;
            Scm->FileCount = 0;
        }

        for (;;)
        {
            ExAcquireFastMutex(&TmUnixLock);
            if (Socket->State != TmUnixConnected)
            {
                Result = -TM_ENOTCONN;
            }
            else if (Socket->ShutWrite || Socket->Peer == NULL || Socket->Peer->Closed || Socket->Peer->ShutRead)
            {
                Result = -TM_EPIPE;
            }
            else if (TmUnixStreamRoomLocked(Socket->Peer, Size))
            {
                PTM_UNIX_SOCKET Peer = Socket->Peer;
                PTM_UNIX_MESSAGE Tail = IsListEmpty(&Peer->RxQueue) ? NULL :
                    CONTAINING_RECORD(Peer->RxQueue.Blink, TM_UNIX_MESSAGE, Entry);

                Message->From = Socket->Address;
                if (Tail != NULL && Tail->FileCount == 0 && Message->FileCount == 0 &&
                    Tail->Cred.Pid == Message->Cred.Pid &&
                    Tail->From.Length == Message->From.Length &&
                    Tail->Capacity - Tail->Length >= Size)
                {
                    RtlCopyMemory(Tail->Data + Tail->Length, Message->Data, Size);
                    Tail->Length += Size;
                    Peer->RxBytes += Size;
                    Appended = TRUE;
                }
                else
                {
                    TmUnixQueueLocked(Peer, Message);
                    Queued = TRUE;
                }
            }
            else
            {
                Result = -TM_EAGAIN;
            }
            ExReleaseFastMutex(&TmUnixLock);

            if (Result != -TM_EAGAIN || Nonblocking)
            {
                break;
            }
            Result = TmUnixWait(Deadline);
            if (Result != 0)
            {
                break;
            }
        }
        if (Result != 0)
        {
            break;
        }
        if (Queued)
        {
            Message = NULL;
        }
        else if (Appended)
        {
            Message->Length = 0;
        }
        Done += Size;
    }

    if (Message != NULL)
    {
        TmUnixMessageFree(Message);
    }
    if (Done != 0)
    {
        return (LONG_PTR)Done;
    }
    return Result;
}

static
LONG_PTR
TmUnixSendMessage(
    _In_ PTMFS_FILE File,
    _In_ PTM_UNIX_SOCKET Socket,
    _Inout_ PTM_UNIX_IOV Cursor,
    _In_ ULONG64 Total,
    _In_ ULONG Flags,
    _Inout_ PTM_UNIX_SCM Scm,
    _In_opt_ PTM_UNIX_ADDRESS Destination)
{
    PTM_UNIX_SOCKET Target = NULL, Dropped = NULL;
    PTM_UNIX_MESSAGE Message;
    ULONG64 Deadline = TmUnixDeadline(Socket->SndTimeo);
    LONG_PTR Result = 0;

    if (Total > TM_UNIX_DGRAM_MAX)
    {
        return -TM_EMSGSIZE;
    }
    if (Socket->Type == TM_SOCK_SEQPACKET)
    {
        Destination = NULL;
    }

    if (Destination != NULL)
    {
        Result = TmUnixLookupTarget(Destination, &Target);
        if (Result != 0)
        {
            return Result;
        }
    }
    else
    {
        ExAcquireFastMutex(&TmUnixLock);
        if (Socket->Type == TM_SOCK_SEQPACKET && Socket->State != TmUnixConnected)
        {
            Result = -TM_ENOTCONN;
        }
        else if (Socket->Peer == NULL)
        {
            Result = (Socket->Type == TM_SOCK_SEQPACKET) ? -TM_EPIPE : -TM_ENOTCONN;
        }
        else
        {
            Target = Socket->Peer;
            TmUnixReference(Target);
        }
        ExReleaseFastMutex(&TmUnixLock);
        if (Result != 0)
        {
            return Result;
        }
    }

    Message = TmUnixMessageAllocate((ULONG)Total);
    if (Message == NULL)
    {
        TmUnixRelease(Target);
        return -TM_ENOMEM;
    }
    Result = TmUnixIovCopy(Cursor, Message->Data, (SIZE_T)Total, FALSE);
    if (Result != 0)
    {
        TmUnixMessageFree(Message);
        TmUnixRelease(Target);
        return Result;
    }
    Message->Length = (ULONG)Total;
    if (Scm->HasCred)
    {
        Message->Cred = Scm->Cred;
    }
    else
    {
        TmUnixCurrentCred(&Message->Cred);
    }
    Message->Files = Scm->Files;
    Message->FileCount = Scm->FileCount;
    Scm->Files = NULL;
    Scm->FileCount = 0;

    for (;;)
    {
        ExAcquireFastMutex(&TmUnixLock);
        if (Socket->ShutWrite)
        {
            Result = -TM_EPIPE;
        }
        else if (Target->Type != Socket->Type)
        {
            Result = -TM_EPROTOTYPE;
        }
        else if (Target->Closed)
        {
            if (Socket->Type == TM_SOCK_SEQPACKET)
            {
                Result = -TM_EPIPE;
            }
            else
            {
                Result = -TM_ECONNREFUSED;
                if (Socket->Peer == Target)
                {
                    Dropped = Socket->Peer;
                    Socket->Peer = NULL;
                    Socket->HasPeerCred = FALSE;
                    Socket->State = TmUnixIdle;
                }
            }
        }
        else if (Target->ShutRead)
        {
            Result = -TM_EPIPE;
        }
        else if (Socket->Type == TM_SOCK_DGRAM && Target->Peer != NULL && Target->Peer != Socket)
        {
            Result = -TM_EPERM;
        }
        else if (TmUnixMessageRoomLocked(Target, Message->Length))
        {
            if (Socket->Type == TM_SOCK_DGRAM && Socket->PassCred && Socket->Address.Length == 0)
            {
                TmUnixAutobindLocked(Socket);
            }
            Message->From = Socket->Address;
            TmUnixQueueLocked(Target, Message);
            Message = NULL;
            Result = (LONG_PTR)Total;
        }
        else
        {
            Result = -TM_EAGAIN;
        }
        ExReleaseFastMutex(&TmUnixLock);

        if (Result != -TM_EAGAIN || TmUnixNonblocking(File, Flags))
        {
            break;
        }
        Result = TmUnixWait(Deadline);
        if (Result != 0)
        {
            break;
        }
    }

    if (Message != NULL)
    {
        TmUnixMessageFree(Message);
    }
    TmUnixRelease(Dropped);
    TmUnixRelease(Target);
    return Result;
}

static
LONG_PTR
TmUnixSend(
    _In_ PTMFS_FILE File,
    _In_ PTM_UNIX_SOCKET Socket,
    _Inout_ PTM_UNIX_IOV Cursor,
    _In_ ULONG Flags,
    _Inout_ PTM_UNIX_SCM Scm,
    _In_opt_ PTM_UNIX_ADDRESS Destination)
{
    ULONG64 Total;
    LONG_PTR Result;

    if (Flags & TM_MSG_OOB)
    {
        TmUnixLogOnce(2, "send(MSG_OOB) on AF_UNIX", (LONG)Flags);
        return -TM_EOPNOTSUPP;
    }
    Result = TmUnixIovTotal(Cursor->Iov, Cursor->Count, &Total);
    if (Result != 0)
    {
        return Result;
    }
    if (Socket->Type == TM_SOCK_STREAM)
    {
        if (Destination != NULL)
        {
            BOOLEAN Connected;

            ExAcquireFastMutex(&TmUnixLock);
            Connected = (Socket->State == TmUnixConnected);
            ExReleaseFastMutex(&TmUnixLock);
            return Connected ? -TM_EISCONN : -TM_EOPNOTSUPP;
        }
        return TmUnixSendStream(File, Socket, Cursor, Total, Flags, Scm);
    }
    return TmUnixSendMessage(File, Socket, Cursor, Total, Flags, Scm, Destination);
}

static
LONG_PTR
TmUnixTakeFiles(
    _In_ PTM_UNIX_MESSAGE Message,
    _In_ BOOLEAN Peek,
    _Inout_ PTM_UNIX_RECEIVED Received)
{
    ULONG i;

    if (Message->FileCount == 0)
    {
        return 0;
    }
    if (!Peek)
    {
        Received->Files = Message->Files;
        Received->FileCount = Message->FileCount;
        Message->Files = NULL;
        Message->FileCount = 0;
        return 0;
    }
    Received->Files = ExAllocatePoolWithTag(PagedPool, Message->FileCount * sizeof(PTMFS_FILE), TM_UNIX_MSG_TAG);
    if (Received->Files == NULL)
    {
        return -TM_ENOMEM;
    }
    for (i = 0; i < Message->FileCount; i++)
    {
        TmfsReferenceFile(Message->Files[i]);
        Received->Files[i] = Message->Files[i];
    }
    Received->FileCount = Message->FileCount;
    return 0;
}

static
LONG_PTR
TmUnixRecvStream(
    _In_ PTMFS_FILE File,
    _In_ PTM_UNIX_SOCKET Socket,
    _Inout_ PTM_UNIX_IOV Cursor,
    _In_ ULONG64 Total,
    _In_ ULONG Flags,
    _Inout_ PTM_UNIX_RECEIVED Received)
{
    BOOLEAN Peek = (Flags & TM_MSG_PEEK) != 0;
    BOOLEAN Nonblocking = TmUnixNonblocking(File, Flags);
    ULONG64 Done = 0, Target, Deadline = TmUnixDeadline(Socket->RcvTimeo);
    PUCHAR Buffer;
    LIST_ENTRY Consumed;
    LONG_PTR Result = 0;
    BOOLEAN First = TRUE, StopAfter = FALSE;

    Target = (Flags & TM_MSG_WAITALL) ? Total : min(Total, (ULONG64)max(Socket->RcvLowat, 1));
    Buffer = ExAllocatePoolWithTag(PagedPool, (SIZE_T)max(min(Total, (ULONG64)TM_UNIX_RECV_BUFFER), 1),
                                   TM_UNIX_MSG_TAG);
    if (Buffer == NULL)
    {
        return -TM_ENOMEM;
    }
    InitializeListHead(&Consumed);

    for (;;)
    {
        ULONG64 Want = min(Total - Done, (ULONG64)TM_UNIX_RECV_BUFFER);
        ULONG64 Copied = 0;
        BOOLEAN Eof = FALSE;
        PLIST_ENTRY Entry;

        ExAcquireFastMutex(&TmUnixLock);
        if (Socket->State == TmUnixListening)
        {
            Result = -TM_EINVAL;
        }
        else if (Socket->State != TmUnixConnected)
        {
            Result = -TM_ENOTCONN;
        }
        else
        {
            Entry = Socket->RxQueue.Flink;
            while (Entry != &Socket->RxQueue && Copied < Want)
            {
                PTM_UNIX_MESSAGE Message = CONTAINING_RECORD(Entry, TM_UNIX_MESSAGE, Entry);
                ULONG Chunk;

                Entry = Entry->Flink;
                if (Socket->PassCred && !First && Message->Cred.Pid != Received->Cred.Pid)
                {
                    StopAfter = TRUE;
                    break;
                }
                if (First)
                {
                    Received->Cred = Message->Cred;
                    Received->HasCred = TRUE;
                    Received->From = Message->From;
                    First = FALSE;
                }
                Chunk = (ULONG)min((ULONG64)(Message->Length - Message->Offset), Want - Copied);
                RtlCopyMemory(Buffer + Copied, Message->Data + Message->Offset, Chunk);
                Copied += Chunk;
                if (Message->FileCount != 0)
                {
                    if (Received->FileCount == 0 && TmUnixTakeFiles(Message, Peek, Received) != 0)
                    {
                        Received->MsgFlags |= TM_MSG_CTRUNC;
                    }
                    StopAfter = TRUE;
                }
                if (!Peek)
                {
                    Message->Offset += Chunk;
                    Socket->RxBytes -= Chunk;
                    if (Message->Offset == Message->Length)
                    {
                        RemoveEntryList(&Message->Entry);
                        Socket->RxCount--;
                        InsertTailList(&Consumed, &Message->Entry);
                    }
                }
                if (StopAfter)
                {
                    break;
                }
            }
            if (Copied == 0 && (Socket->ShutRead || Socket->Closed))
            {
                Eof = TRUE;
            }
        }
        ExReleaseFastMutex(&TmUnixLock);
        TmUnixFreeList(&Consumed);

        if (Result != 0)
        {
            break;
        }
        if (Copied != 0)
        {
            Result = TmUnixIovCopy(Cursor, Buffer, (SIZE_T)Copied, TRUE);
            if (Result != 0)
            {
                break;
            }
            Done += Copied;
        }
        if (Done >= Target || Eof || StopAfter || (Peek && Done != 0))
        {
            break;
        }
        if (Nonblocking)
        {
            Result = -TM_EAGAIN;
            break;
        }
        Result = TmUnixWait(Deadline);
        if (Result != 0)
        {
            break;
        }
    }

    ExFreePoolWithTag(Buffer, TM_UNIX_MSG_TAG);
    if (Done != 0)
    {
        return (LONG_PTR)Done;
    }
    return Result;
}

static
LONG_PTR
TmUnixRecvMessage(
    _In_ PTMFS_FILE File,
    _In_ PTM_UNIX_SOCKET Socket,
    _Inout_ PTM_UNIX_IOV Cursor,
    _In_ ULONG64 Total,
    _In_ ULONG Flags,
    _Inout_ PTM_UNIX_RECEIVED Received)
{
    BOOLEAN Peek = (Flags & TM_MSG_PEEK) != 0;
    ULONG64 Deadline = TmUnixDeadline(Socket->RcvTimeo);
    PTM_UNIX_MESSAGE Message = NULL, Copy = NULL;
    ULONG Length = 0, ToCopy;
    LONG_PTR Result;

    for (;;)
    {
        Result = 0;
        ExAcquireFastMutex(&TmUnixLock);
        if (Socket->Type == TM_SOCK_SEQPACKET && Socket->State != TmUnixConnected)
        {
            Result = -TM_ENOTCONN;
        }
        else if (!IsListEmpty(&Socket->RxQueue))
        {
            Message = CONTAINING_RECORD(Socket->RxQueue.Flink, TM_UNIX_MESSAGE, Entry);
            Length = Message->Length;
            if (Peek)
            {
                ToCopy = (ULONG)min((ULONG64)Length, Total);
                Copy = TmUnixMessageAllocate(ToCopy);
                if (Copy == NULL)
                {
                    Result = -TM_ENOMEM;
                }
                else
                {
                    RtlCopyMemory(Copy->Data, Message->Data, ToCopy);
                    Copy->Length = ToCopy;
                    Copy->Cred = Message->Cred;
                    Copy->From = Message->From;
                    if (TmUnixTakeFiles(Message, TRUE, Received) != 0)
                    {
                        Received->MsgFlags |= TM_MSG_CTRUNC;
                    }
                }
                Message = Copy;
            }
            else
            {
                RemoveEntryList(&Message->Entry);
                Socket->RxCount--;
                Socket->RxBytes -= Message->Length + 256;
                TmUnixTakeFiles(Message, FALSE, Received);
            }
        }
        else if (Socket->ShutRead || (Socket->Type == TM_SOCK_SEQPACKET && Socket->Closed))
        {
            Result = 1;
        }
        else
        {
            Result = -TM_EAGAIN;
        }
        ExReleaseFastMutex(&TmUnixLock);

        if (Result == 1)
        {
            return 0;
        }
        if (Result != -TM_EAGAIN || TmUnixNonblocking(File, Flags))
        {
            break;
        }
        Result = TmUnixWait(Deadline);
        if (Result != 0)
        {
            break;
        }
    }
    if (Result != 0 || Message == NULL)
    {
        return Result;
    }

    ToCopy = (ULONG)min((ULONG64)Message->Length, Total);
    Result = TmUnixIovCopy(Cursor, Message->Data, ToCopy, TRUE);
    Received->Cred = Message->Cred;
    Received->HasCred = TRUE;
    Received->From = Message->From;
    TmUnixMessageFree(Message);
    if (Result != 0)
    {
        return Result;
    }
    if (Length > Total)
    {
        Received->MsgFlags |= TM_MSG_TRUNC;
    }
    return (Flags & TM_MSG_TRUNC) ? (LONG_PTR)Length : (LONG_PTR)ToCopy;
}

static
LONG_PTR
TmUnixRecv(
    _In_ PTMFS_FILE File,
    _In_ PTM_UNIX_SOCKET Socket,
    _Inout_ PTM_UNIX_IOV Cursor,
    _In_ ULONG Flags,
    _Out_ PTM_UNIX_RECEIVED Received)
{
    ULONG64 Total;
    LONG_PTR Result;

    RtlZeroMemory(Received, sizeof(*Received));
    if (Flags & TM_MSG_OOB)
    {
        TmUnixLogOnce(3, "recv(MSG_OOB) on AF_UNIX", (LONG)Flags);
        return -TM_EOPNOTSUPP;
    }
    Result = TmUnixIovTotal(Cursor->Iov, Cursor->Count, &Total);
    if (Result != 0)
    {
        return Result;
    }
    if (Socket->Type == TM_SOCK_STREAM)
    {
        return TmUnixRecvStream(File, Socket, Cursor, Total, Flags, Received);
    }
    return TmUnixRecvMessage(File, Socket, Cursor, Total, Flags, Received);
}

static
VOID
TmUnixReceivedRelease(
    _Inout_ PTM_UNIX_RECEIVED Received)
{
    TmUnixCloseFiles(Received->Files, Received->FileCount);
    Received->Files = NULL;
    Received->FileCount = 0;
}

static
LONG_PTR
TmUnixPutControl(
    _In_ PTM_UNIX_SOCKET Socket,
    _Inout_ PTM_UNIX_RECEIVED Received,
    _In_opt_ PVOID UserControl,
    _In_ ULONG64 ControlLength,
    _In_ ULONG Flags,
    _Out_ PULONG64 Used)
{
    PUCHAR Control = NULL;
    ULONG64 Position = 0, Remaining;
    ULONG Installed = 0, Max, i;
    LONG_PTR Result = 0;

    *Used = 0;
    ControlLength = min(ControlLength, (ULONG64)TM_UNIX_OPTMEM_MAX + 4096);
    if (ControlLength != 0)
    {
        Control = ExAllocatePoolWithTag(PagedPool, (SIZE_T)ControlLength, TM_UNIX_MSG_TAG);
        if (Control == NULL)
        {
            TmUnixReceivedRelease(Received);
            return -TM_ENOMEM;
        }
        RtlZeroMemory(Control, (SIZE_T)ControlLength);
    }

    if (Socket->PassCred && Received->HasCred)
    {
        Remaining = ControlLength - Position;
        if (Remaining < 16)
        {
            Received->MsgFlags |= TM_MSG_CTRUNC;
        }
        else
        {
            UCHAR Cmsg[32];

            RtlZeroMemory(Cmsg, sizeof(Cmsg));
            *(PULONG64)Cmsg = 16 + sizeof(TM_UNIX_CRED);
            *(PLONG)(Cmsg + 8) = TM_SOL_SOCKET;
            *(PLONG)(Cmsg + 12) = TM_SCM_CREDENTIALS;
            RtlCopyMemory(Cmsg + 16, &Received->Cred, sizeof(TM_UNIX_CRED));
            if (Remaining < 16 + sizeof(TM_UNIX_CRED))
            {
                Received->MsgFlags |= TM_MSG_CTRUNC;
            }
            RtlCopyMemory(Control + Position, Cmsg, (SIZE_T)min(Remaining, (ULONG64)(16 + sizeof(TM_UNIX_CRED))));
            Position += min(Remaining, (ULONG64)sizeof(Cmsg));
        }
    }

    if (Received->FileCount != 0)
    {
        Remaining = ControlLength - Position;
        Max = (Remaining > 16) ? (ULONG)((Remaining - 16) / 4) : 0;
        Max = min(Max, Received->FileCount);
        for (i = 0; i < Max; i++)
        {
            ULONG Fd;

            if (!NT_SUCCESS(TmfsAllocateFd(Received->Files[i], (Flags & TM_MSG_CMSG_CLOEXEC) ? TM_O_CLOEXEC : 0, &Fd)))
            {
                break;
            }
            Received->Files[i] = NULL;
            *(PLONG)(Control + Position + 16 + 4 * i) = (LONG)Fd;
            Installed++;
        }
        if (Installed != 0)
        {
            ULONG64 Space = (16 + 4 * (ULONG64)Installed + 7) & ~7ULL;

            *(PULONG64)(Control + Position) = 16 + 4 * (ULONG64)Installed;
            *(PLONG)(Control + Position + 8) = TM_SOL_SOCKET;
            *(PLONG)(Control + Position + 12) = TM_SCM_RIGHTS;
            Position += min(Space, Remaining);
        }
        if (Installed < Received->FileCount)
        {
            Received->MsgFlags |= TM_MSG_CTRUNC;
        }
        TmUnixReceivedRelease(Received);
    }

    if (Position != 0 && TmLinuxCopyToUser(UserControl, Control, (SIZE_T)Position, 1) != 0)
    {
        Result = -TM_EFAULT;
    }
    if (Control != NULL)
    {
        ExFreePoolWithTag(Control, TM_UNIX_MSG_TAG);
    }
    *Used = Position;
    return Result;
}

LONG_PTR
TmLinuxUnixReadWrite(
    _In_ PTMFS_FILE File,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ BOOLEAN IsWrite)
{
    ULONG64 Iov[1][2];

    Iov[0][0] = (ULONG64)(ULONG_PTR)UserBuffer;
    Iov[0][1] = Length;
    return TmLinuxUnixReadvWritev(File, Iov, 1, IsWrite);
}

LONG_PTR
TmLinuxUnixReadvWritev(
    _In_ PTMFS_FILE File,
    _In_reads_(Count) ULONG64 (*Iov)[2],
    _In_ ULONG Count,
    _In_ BOOLEAN IsWrite)
{
    PTM_UNIX_SOCKET Socket = File->SpecialContext;
    TM_UNIX_IOV Cursor;
    LONG_PTR Result;

    if (Socket == NULL)
    {
        return -TM_EBADF;
    }
    RtlZeroMemory(&Cursor, sizeof(Cursor));
    Cursor.Iov = Iov;
    Cursor.Count = Count;
    TmUnixReference(Socket);
    if (IsWrite)
    {
        TM_UNIX_SCM Scm;

        RtlZeroMemory(&Scm, sizeof(Scm));
        Result = TmUnixSend(File, Socket, &Cursor, 0, &Scm, NULL);
        TmUnixScmRelease(&Scm);
    }
    else
    {
        TM_UNIX_RECEIVED Received;

        Result = TmUnixRecv(File, Socket, &Cursor, 0, &Received);
        TmUnixReceivedRelease(&Received);
    }
    TmUnixRelease(Socket);
    return Result;
}

LONG_PTR
TmLinuxSysSendto(
    _In_ LONG Fd,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ ULONG Flags,
    _In_opt_ PVOID UserAddress,
    _In_ LONG AddressLength)
{
    PTMFS_FILE File;
    PTM_UNIX_SOCKET Socket;
    TM_UNIX_ADDRESS Destination;
    TM_UNIX_SCM Scm;
    TM_UNIX_IOV Cursor;
    ULONG64 Iov[1][2];
    LONG_PTR Result;
    BOOLEAN HasDestination = FALSE;

    {
        PTMFS_FILE InetFile;
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, &InetFile);

        if (Inet != NULL)
        {
            return TmLinuxInetSendTo(InetFile, Inet, UserBuffer, Length, Flags, UserAddress,
                                     (ULONG)AddressLength);
        }
    }
    {
        PTMFS_FILE NlFile;
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, &NlFile);

        if (Netlink != NULL)
        {
            return TmLinuxNetlinkSendTo(NlFile, Netlink, UserBuffer, Length, Flags,
                                        (AddressLength != 0) ? UserAddress : NULL, (ULONG)AddressLength);
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Socket);
    if (Result != 0)
    {
        return Result;
    }
    if (UserAddress != NULL && AddressLength != 0)
    {
        if (AddressLength < 0 || AddressLength > 128)
        {
            TmUnixRelease(Socket);
            return -TM_EINVAL;
        }
        Result = TmUnixCopyAddress(UserAddress, (ULONG)AddressLength, FALSE, &Destination);
        if (Result != 0)
        {
            TmUnixRelease(Socket);
            return Result;
        }
        HasDestination = TRUE;
    }

    Iov[0][0] = (ULONG64)(ULONG_PTR)UserBuffer;
    Iov[0][1] = Length;
    RtlZeroMemory(&Cursor, sizeof(Cursor));
    Cursor.Iov = Iov;
    Cursor.Count = 1;
    RtlZeroMemory(&Scm, sizeof(Scm));
    Result = TmUnixSend(File, Socket, &Cursor, Flags, &Scm, HasDestination ? &Destination : NULL);
    TmUnixScmRelease(&Scm);
    TmUnixRelease(Socket);
    return Result;
}

LONG_PTR
TmLinuxSysRecvfrom(
    _In_ LONG Fd,
    _Out_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ ULONG Flags,
    _Out_opt_ PVOID UserAddress,
    _Inout_opt_ PLONG UserAddressLength)
{
    PTMFS_FILE File;
    PTM_UNIX_SOCKET Socket;
    TM_UNIX_RECEIVED Received;
    TM_UNIX_IOV Cursor;
    ULONG64 Iov[1][2];
    LONG_PTR Result;

    {
        PTMFS_FILE InetFile;
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, &InetFile);

        if (Inet != NULL)
        {
            return TmLinuxInetRecvFrom(InetFile, Inet, UserBuffer, Length, Flags, UserAddress,
                                       UserAddressLength, NULL);
        }
    }
    {
        PTMFS_FILE NlFile;
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, &NlFile);

        if (Netlink != NULL)
        {
            return TmLinuxNetlinkRecvFrom(NlFile, Netlink, UserBuffer, Length, Flags, UserAddress,
                                          UserAddressLength);
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Socket);
    if (Result != 0)
    {
        return Result;
    }
    if (UserAddress != NULL && UserAddressLength != NULL)
    {
        LONG AddressLength;

        if (TmLinuxCopyFromUser(&AddressLength, UserAddressLength, sizeof(AddressLength), 1) != 0)
        {
            TmUnixRelease(Socket);
            return -TM_EFAULT;
        }
        if (AddressLength < 0)
        {
            TmUnixRelease(Socket);
            return -TM_EINVAL;
        }
    }

    Iov[0][0] = (ULONG64)(ULONG_PTR)UserBuffer;
    Iov[0][1] = Length;
    RtlZeroMemory(&Cursor, sizeof(Cursor));
    Cursor.Iov = Iov;
    Cursor.Count = 1;
    Result = TmUnixRecv(File, Socket, &Cursor, Flags, &Received);
    TmUnixReceivedRelease(&Received);
    if (Result >= 0 && UserAddress != NULL && UserAddressLength != NULL &&
        TmUnixPutAddress(UserAddress, UserAddressLength, &Received.From) != 0)
    {
        Result = -TM_EFAULT;
    }
    TmUnixRelease(Socket);
    return Result;
}

static
LONG_PTR
TmUnixCopyMsghdr(
    _In_ PVOID UserMsg,
    _Out_writes_bytes_(56) PUCHAR Header,
    _Outptr_result_maybenull_ ULONG64 (**Iov)[2],
    _Out_ PULONG IovCount)
{
    ULONG64 Count;

    *Iov = NULL;
    *IovCount = 0;
    if (TmLinuxCopyFromUser(Header, UserMsg, 56, 1) != 0)
    {
        return -TM_EFAULT;
    }
    Count = *(PULONG64)(Header + 24);
    if (Count > TM_UNIX_IOV_MAX)
    {
        return -TM_EMSGSIZE;
    }
    if (Count == 0)
    {
        return 0;
    }
    *Iov = ExAllocatePoolWithTag(PagedPool, (SIZE_T)Count * 16, TM_UNIX_MSG_TAG);
    if (*Iov == NULL)
    {
        return -TM_ENOMEM;
    }
    if (TmLinuxCopyFromUser(*Iov, *(PVOID *)(Header + 16), (SIZE_T)Count * 16, 1) != 0)
    {
        ExFreePoolWithTag(*Iov, TM_UNIX_MSG_TAG);
        *Iov = NULL;
        return -TM_EFAULT;
    }
    *IovCount = (ULONG)Count;
    return 0;
}

LONG_PTR
TmLinuxSysSendmsg(
    _In_ LONG Fd,
    _In_ PVOID UserMsg,
    _In_ ULONG Flags)
{
    PTMFS_FILE File;
    PTM_UNIX_SOCKET Socket;
    UCHAR Header[56];
    ULONG64 (*Iov)[2];
    ULONG IovCount;
    TM_UNIX_ADDRESS Destination;
    TM_UNIX_SCM Scm;
    TM_UNIX_IOV Cursor;
    ULONG NameLength;
    PVOID Name;
    LONG_PTR Result;
    BOOLEAN HasDestination = FALSE;

    {
        PTMFS_FILE InetFile;
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, &InetFile);

        if (Inet != NULL)
        {
            return TmLinuxInetSendmsg(InetFile, Inet, UserMsg, Flags);
        }
    }
    {
        PTMFS_FILE NlFile;
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, &NlFile);

        if (Netlink != NULL)
        {
            return TmLinuxNetlinkSendmsg(NlFile, Netlink, UserMsg, Flags);
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Socket);
    if (Result != 0)
    {
        return Result;
    }
    Result = TmUnixCopyMsghdr(UserMsg, Header, &Iov, &IovCount);
    if (Result != 0)
    {
        TmUnixRelease(Socket);
        return Result;
    }

    Name = *(PVOID *)Header;
    NameLength = *(PULONG)(Header + 8);
    if (Name != NULL && NameLength != 0)
    {
        Result = (NameLength > 128) ? -TM_EINVAL :
                 TmUnixCopyAddress(Name, NameLength, FALSE, &Destination);
        HasDestination = (Result == 0);
    }
    if (Result == 0)
    {
        Result = TmUnixParseControl(*(PVOID *)(Header + 32), *(PULONG64)(Header + 40), &Scm);
        if (Result == 0)
        {
            if (Scm.HasCred)
            {
                TM_UNIX_CRED Own;

                TmUnixCurrentCred(&Own);
                if (Scm.Cred.Pid != Own.Pid && Own.Uid != 0)
                {
                    Result = -TM_EPERM;
                }
            }
            if (Result == 0)
            {
                RtlZeroMemory(&Cursor, sizeof(Cursor));
                Cursor.Iov = Iov;
                Cursor.Count = IovCount;
                Result = TmUnixSend(File, Socket, &Cursor, Flags, &Scm, HasDestination ? &Destination : NULL);
            }
            TmUnixScmRelease(&Scm);
        }
    }

    if (Iov != NULL)
    {
        ExFreePoolWithTag(Iov, TM_UNIX_MSG_TAG);
    }
    TmUnixRelease(Socket);
    return Result;
}

LONG_PTR
TmLinuxSysRecvmsg(
    _In_ LONG Fd,
    _Inout_ PVOID UserMsg,
    _In_ ULONG Flags)
{
    PTMFS_FILE File;
    PTM_UNIX_SOCKET Socket;
    UCHAR Header[56];
    ULONG64 (*Iov)[2];
    ULONG IovCount;
    TM_UNIX_RECEIVED Received;
    TM_UNIX_IOV Cursor;
    ULONG64 Used;
    LONG_PTR Result, Put;

    {
        PTMFS_FILE InetFile;
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, &InetFile);

        if (Inet != NULL)
        {
            return TmLinuxInetRecvmsg(InetFile, Inet, UserMsg, Flags);
        }
    }
    {
        PTMFS_FILE NlFile;
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, &NlFile);

        if (Netlink != NULL)
        {
            return TmLinuxNetlinkRecvmsg(NlFile, Netlink, UserMsg, Flags);
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Socket);
    if (Result != 0)
    {
        return Result;
    }
    Result = TmUnixCopyMsghdr(UserMsg, Header, &Iov, &IovCount);
    if (Result != 0)
    {
        TmUnixRelease(Socket);
        return Result;
    }

    RtlZeroMemory(&Cursor, sizeof(Cursor));
    Cursor.Iov = Iov;
    Cursor.Count = IovCount;
    Result = TmUnixRecv(File, Socket, &Cursor, Flags, &Received);
    if (Result >= 0)
    {
        PVOID Name = *(PVOID *)Header;

        Put = TmUnixPutControl(Socket, &Received, *(PVOID *)(Header + 32), *(PULONG64)(Header + 40),
                               Flags, &Used);
        if (Put == 0 && Name != NULL)
        {
            ULONG NameLength = *(PULONG)(Header + 8);
            ULONG Length = min(NameLength, Received.From.Length);

            if (Length != 0 && TmLinuxCopyToUser(Name, Received.From.Data, Length, 1) != 0)
            {
                Put = -TM_EFAULT;
            }
            NameLength = Received.From.Length;
            if (Put == 0 && TmLinuxCopyToUser((PUCHAR)UserMsg + 8, &NameLength, sizeof(NameLength), 1) != 0)
            {
                Put = -TM_EFAULT;
            }
        }
        if (Put == 0)
        {
            LONG MsgFlags = (LONG)Received.MsgFlags;

            if (TmLinuxCopyToUser((PUCHAR)UserMsg + 40, &Used, sizeof(Used), 1) != 0 ||
                TmLinuxCopyToUser((PUCHAR)UserMsg + 48, &MsgFlags, sizeof(MsgFlags), 1) != 0)
            {
                Put = -TM_EFAULT;
            }
        }
        if (Put != 0)
        {
            Result = Put;
        }
    }
    TmUnixReceivedRelease(&Received);

    if (Iov != NULL)
    {
        ExFreePoolWithTag(Iov, TM_UNIX_MSG_TAG);
    }
    TmUnixRelease(Socket);
    return Result;
}

static
LONG_PTR
TmUnixPutOption(
    _Out_ PVOID UserValue,
    _Inout_ PLONG UserLength,
    _In_reads_bytes_(Size) PVOID Value,
    _In_ ULONG Size)
{
    LONG Length;

    if (TmLinuxCopyFromUser(&Length, UserLength, sizeof(Length), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Length < 0)
    {
        return -TM_EINVAL;
    }
    if ((ULONG)Length > Size)
    {
        Length = (LONG)Size;
    }
    if (Length != 0 && TmLinuxCopyToUser(UserValue, Value, (SIZE_T)Length, 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (TmLinuxCopyToUser(UserLength, &Length, sizeof(Length), 1) != 0)
    {
        return -TM_EFAULT;
    }
    return 0;
}

LONG_PTR
TmLinuxSysGetsockopt(
    _In_ LONG Fd,
    _In_ LONG Level,
    _In_ LONG Option,
    _Out_ PVOID UserValue,
    _Inout_ PLONG UserLength)
{
    PTMFS_FILE File;
    PTM_UNIX_SOCKET Socket;
    LONG IntValue = 0;
    LONG64 Pair[2];
    LONG Linger[2];
    TM_UNIX_CRED Cred;
    PVOID Value = &IntValue;
    ULONG Size = sizeof(IntValue);
    LONG_PTR Result;

    {
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, NULL);

        if (Inet != NULL)
        {
            return TmLinuxInetGetsockopt(Inet, Level, Option, UserValue, UserLength);
        }
    }
    {
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, NULL);

        if (Netlink != NULL)
        {
            return TmLinuxNetlinkGetsockopt(Netlink, Level, Option, UserValue, UserLength);
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Socket);
    if (Result != 0)
    {
        return Result;
    }
    if (Level != TM_SOL_SOCKET)
    {
        TmUnixLogOnce(4, "getsockopt level on AF_UNIX", Level);
        TmUnixRelease(Socket);
        return -TM_EOPNOTSUPP;
    }

    ExAcquireFastMutex(&TmUnixLock);
    switch (Option)
    {
        case TM_SO_TYPE: IntValue = (LONG)Socket->Type; break;
        case TM_SO_ERROR: IntValue = Socket->Error; Socket->Error = 0; break;
        case TM_SO_SNDBUF: IntValue = (LONG)Socket->SndBuf; break;
        case TM_SO_RCVBUF: IntValue = (LONG)Socket->RcvBuf; break;
        case TM_SO_PASSCRED: IntValue = Socket->PassCred; break;
        case TM_SO_PASSSEC: IntValue = Socket->PassSec; break;
        case TM_SO_ACCEPTCONN: IntValue = (Socket->State == TmUnixListening); break;
        case TM_SO_PROTOCOL: IntValue = 0; break;
        case TM_SO_DOMAIN: IntValue = TM_AF_UNIX; break;
        case TM_SO_REUSEADDR: IntValue = Socket->ReuseAddr; break;
        case TM_SO_KEEPALIVE: IntValue = Socket->KeepAlive; break;
        case TM_SO_BROADCAST: IntValue = Socket->Broadcast; break;
        case TM_SO_OOBINLINE: IntValue = Socket->OobInline; break;
        case TM_SO_PRIORITY: IntValue = Socket->Priority; break;
        case TM_SO_RCVLOWAT: IntValue = (LONG)Socket->RcvLowat; break;
        case TM_SO_SNDLOWAT: IntValue = 1; break;
        case TM_SO_PEEK_OFF: IntValue = -1; break;
        case TM_SO_LINGER:
            Linger[0] = Socket->Linger[0];
            Linger[1] = Socket->Linger[1];
            Value = Linger;
            Size = sizeof(Linger);
            break;
        case TM_SO_RCVTIMEO_OLD:
        case TM_SO_RCVTIMEO_NEW:
            Pair[0] = Socket->RcvTimeoValue[0];
            Pair[1] = Socket->RcvTimeoValue[1];
            Value = Pair;
            Size = sizeof(Pair);
            break;
        case TM_SO_SNDTIMEO_OLD:
        case TM_SO_SNDTIMEO_NEW:
            Pair[0] = Socket->SndTimeoValue[0];
            Pair[1] = Socket->SndTimeoValue[1];
            Value = Pair;
            Size = sizeof(Pair);
            break;
        case TM_SO_PEERCRED:
            if (Socket->HasPeerCred)
            {
                Cred = Socket->PeerCred;
            }
            else
            {
                Cred.Pid = 0;
                Cred.Uid = TM_UNIX_OVERFLOW_ID;
                Cred.Gid = TM_UNIX_OVERFLOW_ID;
            }
            Value = &Cred;
            Size = sizeof(Cred);
            break;
        default:
            Result = -TM_ENOPROTOOPT;
            break;
    }
    ExReleaseFastMutex(&TmUnixLock);
    TmUnixRelease(Socket);

    if (Result != 0)
    {
        TmUnixLogOnce(5, "getsockopt option on AF_UNIX", Option);
        return Result;
    }
    return TmUnixPutOption(UserValue, UserLength, Value, Size);
}

static
LONG_PTR
TmUnixTimeoutValue(
    _In_ PLONG64 Pair,
    _Out_ PULONG64 Timeout)
{
    if (Pair[1] < 0 || Pair[1] >= 1000000)
    {
        return -TM_EDOM;
    }
    if (Pair[0] < 0)
    {
        *Timeout = 1;
    }
    else if (Pair[0] == 0 && Pair[1] == 0)
    {
        *Timeout = 0;
    }
    else
    {
        *Timeout = (ULONG64)Pair[0] * 10000000ULL + (ULONG64)Pair[1] * 10ULL;
    }
    return 0;
}

LONG_PTR
TmLinuxSysSetsockopt(
    _In_ LONG Fd,
    _In_ LONG Level,
    _In_ LONG Option,
    _In_opt_ PVOID UserValue,
    _In_ LONG Length)
{
    PTMFS_FILE File;
    PTM_UNIX_SOCKET Socket;
    UCHAR Value[16];
    LONG IntValue;
    ULONG Need = sizeof(LONG), Unsigned;
    ULONG64 Timeout = 0;
    LONG_PTR Result;

    {
        PTM_INET_SOCKET Inet = TmLinuxInetFromFd(Fd, NULL);

        if (Inet != NULL)
        {
            return TmLinuxInetSetsockopt(Inet, Level, Option, UserValue, Length);
        }
    }
    {
        PTM_NL_SOCKET Netlink = TmLinuxNetlinkFromFd(Fd, NULL);

        if (Netlink != NULL)
        {
            return TmLinuxNetlinkSetsockopt(Netlink, Level, Option, UserValue, Length);
        }
    }
    Result = TmUnixFromFd(Fd, &File, &Socket);
    if (Result != 0)
    {
        return Result;
    }
    if (Level != TM_SOL_SOCKET)
    {
        TmUnixLogOnce(6, "setsockopt level on AF_UNIX", Level);
        TmUnixRelease(Socket);
        return -TM_EOPNOTSUPP;
    }
    if (Option == TM_SO_LINGER)
    {
        Need = 8;
    }
    else if (Option == TM_SO_RCVTIMEO_OLD || Option == TM_SO_RCVTIMEO_NEW ||
             Option == TM_SO_SNDTIMEO_OLD || Option == TM_SO_SNDTIMEO_NEW)
    {
        Need = 16;
    }
    if (Length < (LONG)Need)
    {
        TmUnixRelease(Socket);
        return -TM_EINVAL;
    }
    RtlZeroMemory(Value, sizeof(Value));
    if (TmLinuxCopyFromUser(Value, UserValue, Need, 1) != 0)
    {
        TmUnixRelease(Socket);
        return -TM_EFAULT;
    }
    IntValue = *(PLONG)Value;
    Unsigned = (ULONG)IntValue;
    if (Need == 16)
    {
        Result = TmUnixTimeoutValue((PLONG64)Value, &Timeout);
        if (Result != 0)
        {
            TmUnixRelease(Socket);
            return Result;
        }
    }

    ExAcquireFastMutex(&TmUnixLock);
    switch (Option)
    {
        case TM_SO_SNDBUF:
            Unsigned = min(Unsigned, (ULONG)TM_UNIX_QUEUE_LIMIT);
            Socket->SndBuf = max(Unsigned * 2, (ULONG)TM_UNIX_MIN_SNDBUF);
            break;
        case TM_SO_RCVBUF:
            Unsigned = min(Unsigned, (ULONG)TM_UNIX_QUEUE_LIMIT);
            Socket->RcvBuf = max(Unsigned * 2, (ULONG)TM_UNIX_MIN_RCVBUF);
            break;
        case TM_SO_SNDBUFFORCE:
            Socket->SndBuf = max(min(Unsigned, 0x3FFFFFFFUL) * 2, (ULONG)TM_UNIX_MIN_SNDBUF);
            break;
        case TM_SO_RCVBUFFORCE:
            Socket->RcvBuf = max(min(Unsigned, 0x3FFFFFFFUL) * 2, (ULONG)TM_UNIX_MIN_RCVBUF);
            break;
        case TM_SO_PASSCRED: Socket->PassCred = (IntValue != 0); break;
        case TM_SO_PASSSEC: Socket->PassSec = (IntValue != 0); break;
        case TM_SO_REUSEADDR: Socket->ReuseAddr = (IntValue != 0); break;
        case TM_SO_KEEPALIVE: Socket->KeepAlive = (IntValue != 0); break;
        case TM_SO_BROADCAST: Socket->Broadcast = (IntValue != 0); break;
        case TM_SO_OOBINLINE: Socket->OobInline = (IntValue != 0); break;
        case TM_SO_PRIORITY: Socket->Priority = IntValue; break;
        case TM_SO_RCVLOWAT: Socket->RcvLowat = (IntValue < 1) ? 1 : (ULONG)IntValue; break;
        case TM_SO_LINGER:
            Socket->Linger[0] = (*(PLONG)Value != 0);
            Socket->Linger[1] = *(PLONG)(Value + 4);
            break;
        case TM_SO_RCVTIMEO_OLD:
        case TM_SO_RCVTIMEO_NEW:
            Socket->RcvTimeo = Timeout;
            Socket->RcvTimeoValue[0] = (Timeout != 0 && ((PLONG64)Value)[0] >= 0) ? ((PLONG64)Value)[0] : 0;
            Socket->RcvTimeoValue[1] = (Timeout != 0 && ((PLONG64)Value)[0] >= 0) ? ((PLONG64)Value)[1] : 0;
            break;
        case TM_SO_SNDTIMEO_OLD:
        case TM_SO_SNDTIMEO_NEW:
            Socket->SndTimeo = Timeout;
            Socket->SndTimeoValue[0] = (Timeout != 0 && ((PLONG64)Value)[0] >= 0) ? ((PLONG64)Value)[0] : 0;
            Socket->SndTimeoValue[1] = (Timeout != 0 && ((PLONG64)Value)[0] >= 0) ? ((PLONG64)Value)[1] : 0;
            break;
        case TM_SO_PEEK_OFF:
            Result = -TM_EOPNOTSUPP;
            break;
        default:
            Result = -TM_ENOPROTOOPT;
            break;
    }
    ExReleaseFastMutex(&TmUnixLock);
    TmUnixRelease(Socket);

    if (Result != 0)
    {
        TmUnixLogOnce(7 + (Option == TM_SO_PEEK_OFF), "setsockopt option on AF_UNIX", Option);
    }
    return Result;
}

ULONG
TmLinuxUnixPollEvents(
    _In_ PTMFS_FILE File)
{
    PTM_UNIX_SOCKET Socket = File->SpecialContext;
    ULONG Events = 0;

    if (Socket == NULL)
    {
        return TM_POLLHUP;
    }
    ExAcquireFastMutex(&TmUnixLock);
    if (Socket->State == TmUnixListening)
    {
        if (!IsListEmpty(&Socket->AcceptQueue))
        {
            Events |= TM_POLLIN;
        }
    }
    else
    {
        if (!IsListEmpty(&Socket->RxQueue))
        {
            Events |= TM_POLLIN;
        }
        if (Socket->ShutRead)
        {
            Events |= TM_POLLIN | TM_POLLRDHUP;
        }
        if (Socket->ShutRead && Socket->ShutWrite)
        {
            Events |= TM_POLLHUP;
        }
        if (TmUnixIsConnectionType(Socket))
        {
            if (Socket->State != TmUnixConnected)
            {
                Events |= TM_POLLOUT | TM_POLLHUP;
            }
            else if (Socket->Peer == NULL || Socket->Peer->Closed ||
                     (Socket->Type == TM_SOCK_STREAM ?
                      Socket->Peer->RxBytes < TM_UNIX_QUEUE_LIMIT :
                      TmUnixMessageRoomLocked(Socket->Peer, 0)))
            {
                Events |= TM_POLLOUT;
            }
        }
        else if (Socket->Peer == NULL || Socket->Peer->Closed || TmUnixMessageRoomLocked(Socket->Peer, 0))
        {
            Events |= TM_POLLOUT;
        }
    }
    ExReleaseFastMutex(&TmUnixLock);
    return Events;
}

LONG_PTR
TmLinuxUnixIoctl(
    _In_ PTMFS_FILE File,
    _In_ ULONG Request,
    _In_ PVOID UserArgument)
{
    PTM_UNIX_SOCKET Socket = File->SpecialContext;
    LONG Value = 0;

    if (Socket == NULL)
    {
        return -TM_EBADF;
    }
    if (Request != TM_FIONREAD && Request != TM_TIOCOUTQ)
    {
        return -TM_ENOTTY;
    }
    ExAcquireFastMutex(&TmUnixLock);
    if (Request == TM_TIOCOUTQ)
    {
        if (Socket->Peer != NULL && !Socket->Peer->Closed && Socket->Type == TM_SOCK_STREAM)
        {
            Value = (LONG)Socket->Peer->RxBytes;
        }
    }
    else if (Socket->State == TmUnixListening)
    {
        Value = -TM_EINVAL;
    }
    else if (Socket->Type == TM_SOCK_STREAM)
    {
        Value = (LONG)Socket->RxBytes;
    }
    else if (!IsListEmpty(&Socket->RxQueue))
    {
        Value = (LONG)CONTAINING_RECORD(Socket->RxQueue.Flink, TM_UNIX_MESSAGE, Entry)->Length;
    }
    ExReleaseFastMutex(&TmUnixLock);
    if (Value < 0)
    {
        return Value;
    }
    return TmLinuxCopyToUser(UserArgument, &Value, sizeof(Value), 1);
}
