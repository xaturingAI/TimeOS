/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_netlink.c
 * PURPOSE:         Linux personality AF_NETLINK sockets (NETLINK_KOBJECT_UEVENT),
 *                  classic BPF socket filters, and kernel device events from
 *                  the uevent files of /sys
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/linux-netlink.md (steps 1 and 2). Written from the man
 * pages netlink(7), socket(7), cmsg(3), the UAPI headers linux/netlink.h and
 * linux/filter.h (constants and layouts, docs/THIRD_PARTY.md), the sysfs ABI
 * document sysfs-uevent, and behaviour observed on Linux 7.3 with
 * tests/linux-abi/l35_netlink.c. No Linux source was used.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_NL_TAG           'lNmT'

#define TM_EPERM            1
#define TM_ENOENT           2
#define TM_EINTR            4
#define TM_EAGAIN           11
#define TM_ENOMEM           12
#define TM_EFAULT           14
#define TM_EINVAL           22
#define TM_ENOTTY           25
#define TM_EDOM             33
#define TM_EMSGSIZE         90
#define TM_ENOPROTOOPT      92
#define TM_EPROTONOSUPPORT  93
#define TM_ESOCKTNOSUPPORT  94
#define TM_EOPNOTSUPP       95
#define TM_EADDRINUSE       98
#define TM_ENOBUFS          105
#define TM_ECONNREFUSED     111
#define TM_ERESTARTSYS      512

#define TM_O_NONBLOCK       0x800
#define TM_O_CLOEXEC        0x80000
#define TM_SOCK_DGRAM       2
#define TM_SOCK_RAW         3
#define TM_SOCK_TYPE_MASK   0xF

#define TM_AF_UNSPEC        0
#define TM_AF_NETLINK       16
#define TM_NETLINK_KOBJECT_UEVENT 15
#define TM_NETLINK_MAX_PROTOCOL   32

#define TM_POLLIN           0x0001
#define TM_POLLOUT          0x0004
#define TM_POLLERR          0x0008
#define TM_POLLRDNORM       0x0040
#define TM_POLLWRNORM       0x0100
#define TM_POLLWRBAND       0x0200

#define TM_MSG_OOB          0x1
#define TM_MSG_PEEK         0x2
#define TM_MSG_CTRUNC       0x8
#define TM_MSG_TRUNC        0x20
#define TM_MSG_DONTWAIT     0x40

#define TM_SOL_SOCKET       1
#define TM_SO_TYPE          3
#define TM_SO_ERROR         4
#define TM_SO_SNDBUF        7
#define TM_SO_RCVBUF        8
#define TM_SO_PASSCRED      16
#define TM_SO_RCVTIMEO_OLD  20
#define TM_SO_SNDTIMEO_OLD  21
#define TM_SO_ATTACH_FILTER 26
#define TM_SO_DETACH_FILTER 27
#define TM_SO_SNDBUFFORCE   32
#define TM_SO_RCVBUFFORCE   33
#define TM_SO_PROTOCOL      38
#define TM_SO_DOMAIN        39
#define TM_SO_LOCK_FILTER   44
#define TM_SO_RCVTIMEO_NEW  66
#define TM_SO_SNDTIMEO_NEW  67
#define TM_SCM_CREDENTIALS  2

#define TM_SOL_NETLINK              270
#define TM_NETLINK_ADD_MEMBERSHIP   1
#define TM_NETLINK_DROP_MEMBERSHIP  2
#define TM_NETLINK_PKTINFO          3
#define TM_NETLINK_BROADCAST_ERROR  4
#define TM_NETLINK_NO_ENOBUFS       5
#define TM_NETLINK_LISTEN_ALL_NSID  8
#define TM_NETLINK_LIST_MEMBERSHIPS 9
#define TM_NETLINK_CAP_ACK          10
#define TM_NETLINK_EXT_ACK          11
#define TM_NETLINK_GET_STRICT_CHK   12

#define TM_CAP_NET_ADMIN    12

#define TM_NL_ADDR_SIZE     12
#define TM_NL_BUF_DEFAULT   212992
#define TM_NL_RCVBUF_MIN    2304
#define TM_NL_SNDBUF_MIN    4608
#define TM_NL_BUF_MAX       212992      /* net.core.rmem_max / wmem_max */
#define TM_NL_OVERHEAD      576         /* counted per queued message, like a buffer's own size */
#define TM_NL_SEND_MAX      (16 * 1024 * 1024)
#define TM_NL_IOV_MAX       1024
#define TM_NL_AUTOBIND_LOW  4096

#define TM_BPF_MAXINSNS     4096
#define TM_BPF_MEMWORDS     16

#define TM_UEVENT_BUFFER    2048

typedef struct _TM_NL_MESSAGE
{
    LIST_ENTRY Entry;
    ULONG Length;
    ULONG SourcePort;
    ULONG Group;            /* 1-32, or 0 for a message sent to this socket */
    ULONG CredPid, CredUid, CredGid;
    UCHAR Data[ANYSIZE_ARRAY];
} TM_NL_MESSAGE, *PTM_NL_MESSAGE;

typedef struct _TM_BPF_INSN
{
    USHORT Code;
    UCHAR Jt;
    UCHAR Jf;
    ULONG K;
} TM_BPF_INSN, *PTM_BPF_INSN;

typedef struct _TM_NL_SOCKET
{
    LIST_ENTRY Entry;           /* TmNlSockets */
    ULONG Protocol;
    ULONG Type;
    BOOLEAN Bound;
    BOOLEAN Overrun;            /* a message was dropped: next receive -ENOBUFS */
    BOOLEAN PassCred, PktInfo, NoEnobufs, BroadcastError, ListenAllNsid, CapAck, ExtAck, StrictChk;
    BOOLEAN FilterLocked;
    ULONG PortId;
    ULONG Groups;               /* bit N-1: member of group N */
    ULONG DstPort, DstGroup;    /* connect() */
    LIST_ENTRY Queue;
    ULONG Queued;               /* bytes counted against RcvBuf */
    ULONG RcvBuf, SndBuf;
    ULONG64 RcvTimeout, SndTimeout;     /* 100 ns units, 0: none */
    PTM_BPF_INSN Filter;
    ULONG FilterLength;
} TM_NL_SOCKET, *PTM_NL_SOCKET;

static FAST_MUTEX TmNlLock;
static LIST_ENTRY TmNlSockets;
static LONG TmNlAutobindNext = -(LONG)TM_NL_AUTOBIND_LOW;
static LONG TmNlLogged;
static ULONG64 TmUeventSeqnum;

static
VOID
TmNlLogOnce(
    _In_ ULONG Key,
    _In_ PCSTR What,
    _In_ LONG Value)
{
    if (Key < 32 && !InterlockedBitTestAndSet(&TmNlLogged, Key))
    {
        DPRINT1("TMABI LINUX: netlink: %s (%s, %ld): refused\n", What, PsGetCurrentProcess()->ImageFileName, Value);
    }
}

/* ---------------------------------------------------------------- BPF */

/*
 * Check a classic BPF program as Linux does before attaching it: known
 * instructions only, jumps inside the program, constant division by zero
 * and shifts of 32 or more refused, scratch memory read only after it is
 * written on every path, and the last instruction a return.
 */
static
BOOLEAN
TmBpfCheck(
    _In_reads_(Length) const TM_BPF_INSN *Code,
    _In_ ULONG Length)
{
    PUSHORT Valid;
    ULONG Pc;
    BOOLEAN Ok = FALSE;

    if (Length == 0 || Length > TM_BPF_MAXINSNS)
    {
        return FALSE;
    }
    Valid = ExAllocatePoolWithTag(PagedPool, Length * sizeof(USHORT), TM_NL_TAG);
    if (Valid == NULL)
    {
        return FALSE;
    }
    for (Pc = 0; Pc < Length; Pc++)
    {
        Valid[Pc] = 0xFFFF;
    }
    Valid[0] = 0;
    for (Pc = 0; Pc < Length; Pc++)
    {
        const TM_BPF_INSN *I = &Code[Pc];
        USHORT Mem = Valid[Pc];
        ULONG Next = Pc + 1;

        switch (I->Code)
        {
            /* ALU with K or X */
            case 0x04: case 0x0c: case 0x14: case 0x1c: case 0x24: case 0x2c:   /* add sub mul */
            case 0x44: case 0x4c: case 0x54: case 0x5c: case 0xa4: case 0xac:   /* or and xor */
            case 0x6c: case 0x7c:                                               /* lsh rsh X */
            case 0x84:                                                          /* neg */
            case 0x3c: case 0x9c:                                               /* div mod X */
                break;
            case 0x34: case 0x94:                                               /* div mod K */
                if (I->K == 0)
                {
                    goto Done;
                }
                break;
            case 0x64: case 0x74:                                               /* lsh rsh K */
                if (I->K >= 32)
                {
                    goto Done;
                }
                break;
            /* loads */
            case 0x20: case 0x28: case 0x30:                                    /* ld [k] */
                if (I->K >= 0xFFFFF000)
                {
                    TmNlLogOnce(1, "BPF ancillary load (SKF_AD_*)", (LONG)I->K);
                    goto Done;
                }
                break;
            case 0x40: case 0x48: case 0x50:                                    /* ld [x+k] */
            case 0x80: case 0x00: case 0x81: case 0x01: case 0xb1:              /* len imm msh */
                break;
            case 0x60: case 0x61:                                               /* ld mem */
                if (I->K >= TM_BPF_MEMWORDS || !(Mem & (1 << I->K)))
                {
                    goto Done;
                }
                break;
            case 0x02: case 0x03:                                               /* st stx */
                if (I->K >= TM_BPF_MEMWORDS)
                {
                    goto Done;
                }
                Mem |= (USHORT)(1 << I->K);
                break;
            case 0x07: case 0x87:                                               /* tax txa */
                break;
            case 0x06: case 0x16:                                               /* ret k, a */
                Next = Length;
                break;
            case 0x05:                                                          /* ja */
                if (I->K >= Length - Pc - 1)
                {
                    goto Done;
                }
                Valid[Pc + 1 + I->K] &= Mem;
                Next = Length;
                break;
            case 0x15: case 0x1d: case 0x25: case 0x2d:                         /* jeq jgt */
            case 0x35: case 0x3d: case 0x45: case 0x4d:                         /* jge jset */
                if (Pc + 1 + I->Jt >= Length || Pc + 1 + I->Jf >= Length)
                {
                    goto Done;
                }
                Valid[Pc + 1 + I->Jt] &= Mem;
                Valid[Pc + 1 + I->Jf] &= Mem;
                Next = Length;
                break;
            default:
                goto Done;
        }
        if (Next < Length)
        {
            Valid[Next] &= Mem;
        }
    }
    Ok = (Code[Length - 1].Code == 0x06 || Code[Length - 1].Code == 0x16);
Done:
    ExFreePoolWithTag(Valid, TM_NL_TAG);
    return Ok;
}

static
BOOLEAN
TmBpfLoad(
    _In_reads_bytes_(Length) const UCHAR *Packet,
    _In_ ULONG Length,
    _In_ ULONG Offset,
    _In_ ULONG Size,
    _Out_ PULONG Value)
{
    if (Offset >= 0x80000000 || Offset > Length || Size > Length - Offset)
    {
        return FALSE;   /* past the end, or a Linux "negative" offset (no such header here) */
    }
    if (Size == 4)
        *Value = ((ULONG)Packet[Offset] << 24) | ((ULONG)Packet[Offset + 1] << 16) |
                 ((ULONG)Packet[Offset + 2] << 8) | Packet[Offset + 3];
    else if (Size == 2)
        *Value = ((ULONG)Packet[Offset] << 8) | Packet[Offset + 1];
    else
        *Value = Packet[Offset];
    return TRUE;
}

/* Run a checked program: how many bytes of the message to keep (0 drops it) */
static
ULONG
TmBpfRun(
    _In_reads_(Length) const TM_BPF_INSN *Code,
    _In_ ULONG Length,
    _In_reads_bytes_(Size) const UCHAR *Packet,
    _In_ ULONG Size)
{
    ULONG A = 0, X = 0, Mem[TM_BPF_MEMWORDS], Pc = 0, Value;

    RtlZeroMemory(Mem, sizeof(Mem));
    while (Pc < Length)
    {
        const TM_BPF_INSN *I = &Code[Pc++];
        ULONG Src = (I->Code & 0x08) ? X : I->K;

        switch (I->Code & 0x07)
        {
            case 0x00:  /* LD */
                switch (I->Code)
                {
                    case 0x20: case 0x28: case 0x30:
                    case 0x40: case 0x48: case 0x50:
                    {
                        ULONG Width = ((I->Code & 0x18) == 0x00) ? 4 : ((I->Code & 0x18) == 0x08) ? 2 : 1;
                        ULONG Offset = (I->Code & 0x40) ? X + I->K : I->K;

                        if (!TmBpfLoad(Packet, Size, Offset, Width, &Value))
                        {
                            return 0;
                        }
                        A = Value;
                        break;
                    }
                    case 0x80: A = Size; break;
                    case 0x00: A = I->K; break;
                    case 0x60: A = Mem[I->K]; break;
                }
                break;
            case 0x01:  /* LDX */
                switch (I->Code)
                {
                    case 0x81: X = Size; break;
                    case 0x01: X = I->K; break;
                    case 0x61: X = Mem[I->K]; break;
                    case 0xb1:
                        if (!TmBpfLoad(Packet, Size, I->K, 1, &Value))
                        {
                            return 0;
                        }
                        X = (Value & 0xF) * 4;
                        break;
                }
                break;
            case 0x02: Mem[I->K] = A; break;
            case 0x03: Mem[I->K] = X; break;
            case 0x04:  /* ALU */
                switch (I->Code & 0xF0)
                {
                    case 0x00: A += Src; break;
                    case 0x10: A -= Src; break;
                    case 0x20: A *= Src; break;
                    case 0x30: if (Src == 0) return 0; A /= Src; break;
                    case 0x90: if (Src == 0) return 0; A %= Src; break;
                    case 0x40: A |= Src; break;
                    case 0x50: A &= Src; break;
                    case 0xa0: A ^= Src; break;
                    case 0x60: A <<= (Src & 31); break;
                    case 0x70: A >>= (Src & 31); break;
                    case 0x80: A = (ULONG)(-(LONG)A); break;
                }
                break;
            case 0x05:  /* JMP */
                switch (I->Code & 0xF0)
                {
                    case 0x00: Pc += I->K; break;
                    case 0x10: Pc += (A == Src) ? I->Jt : I->Jf; break;
                    case 0x20: Pc += (A > Src) ? I->Jt : I->Jf; break;
                    case 0x30: Pc += (A >= Src) ? I->Jt : I->Jf; break;
                    case 0x40: Pc += (A & Src) ? I->Jt : I->Jf; break;
                }
                break;
            case 0x06:  /* RET */
                return (I->Code == 0x16) ? A : I->K;
            case 0x07:  /* MISC */
                if (I->Code == 0x07) X = A; else A = X;
                break;
        }
    }
    return 0;
}

/* ------------------------------------------------------------ sockets */

VOID
TmLinuxNetlinkInitialize(VOID)
{
    ExInitializeFastMutex(&TmNlLock);
    InitializeListHead(&TmNlSockets);
    TmfsUeventWriteHook = TmLinuxUeventWrite;
}

static
BOOLEAN
TmNlCanSend(
    _In_ PTM_NL_SOCKET Socket)
{
    /* No protocol written so far lets an unprivileged process send to a
     * group or another socket (Linux: NL_CFG_F_NONROOT_SEND) */
    UNREFERENCED_PARAMETER(Socket);
    return TmLinuxCapable(TM_CAP_NET_ADMIN);
}

static
PTM_NL_SOCKET
TmNlFindPortLocked(
    _In_ ULONG Protocol,
    _In_ ULONG PortId)
{
    PLIST_ENTRY Entry;

    for (Entry = TmNlSockets.Flink; Entry != &TmNlSockets; Entry = Entry->Flink)
    {
        PTM_NL_SOCKET Other = CONTAINING_RECORD(Entry, TM_NL_SOCKET, Entry);

        if (Other->Bound && Other->Protocol == Protocol && Other->PortId == PortId)
        {
            return Other;
        }
    }
    return NULL;
}

/* Port id 0 asks for one: the process id when free, else -4096, -4097... */
static
VOID
TmNlAutobindLocked(
    _Inout_ PTM_NL_SOCKET Socket)
{
    ULONG Port = HandleToUlong(PsGetCurrentProcess()->UniqueProcessId);

    if (Socket->Bound)
    {
        return;
    }
    while (Port == 0 || TmNlFindPortLocked(Socket->Protocol, Port) != NULL)
    {
        Port = (ULONG)TmNlAutobindNext--;
        if (TmNlAutobindNext > -(LONG)TM_NL_AUTOBIND_LOW)
        {
            TmNlAutobindNext = -(LONG)TM_NL_AUTOBIND_LOW;
        }
    }
    Socket->PortId = Port;
    Socket->Bound = TRUE;
}

static
VOID
TmNlFreeMessages(
    _Inout_ PTM_NL_SOCKET Socket)
{
    while (!IsListEmpty(&Socket->Queue))
    {
        ExFreePoolWithTag(CONTAINING_RECORD(RemoveHeadList(&Socket->Queue), TM_NL_MESSAGE, Entry), TM_NL_TAG);
    }
    Socket->Queued = 0;
}

VOID
TmLinuxNetlinkFileClosed(
    _In_ PVOID Context)
{
    PTM_NL_SOCKET Socket = Context;

    ExAcquireFastMutex(&TmNlLock);
    RemoveEntryList(&Socket->Entry);
    TmNlFreeMessages(Socket);
    ExReleaseFastMutex(&TmNlLock);
    if (Socket->Filter != NULL)
    {
        ExFreePoolWithTag(Socket->Filter, TM_NL_TAG);
    }
    ExFreePoolWithTag(Socket, TM_NL_TAG);
}

LONG_PTR
TmLinuxNetlinkSocket(
    _In_ ULONG Type,
    _In_ LONG Protocol)
{
    PTM_NL_SOCKET Socket;
    PTMFS_FILE File;
    ULONG SocketType = Type & TM_SOCK_TYPE_MASK;

    if (Type & ~(TM_SOCK_TYPE_MASK | TM_O_NONBLOCK | TM_O_CLOEXEC))
    {
        return -TM_EINVAL;
    }
    if (SocketType != TM_SOCK_RAW && SocketType != TM_SOCK_DGRAM)
    {
        return -TM_ESOCKTNOSUPPORT;
    }
    if (Protocol < 0 || Protocol >= TM_NETLINK_MAX_PROTOCOL)
    {
        return -TM_EPROTONOSUPPORT;
    }
    if (Protocol != TM_NETLINK_KOBJECT_UEVENT)
    {
        TmNlLogOnce(0, "netlink protocol other than NETLINK_KOBJECT_UEVENT", Protocol);
        return -TM_EPROTONOSUPPORT;
    }
    Socket = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Socket), TM_NL_TAG);
    if (Socket == NULL)
    {
        return -TM_ENOMEM;
    }
    RtlZeroMemory(Socket, sizeof(*Socket));
    Socket->Protocol = (ULONG)Protocol;
    Socket->Type = SocketType;
    Socket->RcvBuf = TM_NL_BUF_DEFAULT;
    Socket->SndBuf = TM_NL_BUF_DEFAULT;
    InitializeListHead(&Socket->Queue);
    File = TmLinuxCreateSpecialFile(TM_SPECIAL_NETLINK, Socket, Type, TMFS_FILE_SOCKET);
    if (File == NULL)
    {
        ExFreePoolWithTag(Socket, TM_NL_TAG);
        return -TM_ENOMEM;
    }
    File->Inode->Mode = 0777;
    ExAcquireFastMutex(&TmNlLock);
    InsertTailList(&TmNlSockets, &Socket->Entry);
    ExReleaseFastMutex(&TmNlLock);
    return TmLinuxInstallSpecialFile(File, Type);
}

PTM_NL_SOCKET
TmLinuxNetlinkFromFd(
    _In_ LONG Fd,
    _Out_opt_ PTMFS_FILE *OutFile)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    if (File == NULL || File->SpecialType != TM_SPECIAL_NETLINK || File->SpecialContext == NULL)
    {
        return NULL;
    }
    if (OutFile != NULL)
    {
        *OutFile = File;
    }
    return File->SpecialContext;
}

/* sockaddr_nl from user memory: family, pad, port id, groups */
static
LONG_PTR
TmNlCopyAddress(
    _In_ PVOID UserAddress,
    _In_ ULONG Length,
    _Out_ PUSHORT Family,
    _Out_ PULONG Port,
    _Out_ PULONG Groups)
{
    UCHAR Raw[TM_NL_ADDR_SIZE];

    if (Length < TM_NL_ADDR_SIZE)
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(Raw, UserAddress, TM_NL_ADDR_SIZE, 1) != 0)
    {
        return -TM_EFAULT;
    }
    *Family = *(PUSHORT)Raw;
    *Port = *(PULONG)(Raw + 4);
    *Groups = *(PULONG)(Raw + 8);
    return 0;
}

static
LONG_PTR
TmNlPutAddress(
    _In_opt_ PVOID UserAddress,
    _In_opt_ PVOID UserLength,
    _In_ ULONG Port,
    _In_ ULONG Groups)
{
    UCHAR Raw[TM_NL_ADDR_SIZE];
    LONG Given;

    if (UserAddress == NULL || UserLength == NULL)
    {
        return 0;
    }
    if (TmLinuxCopyFromUser(&Given, UserLength, sizeof(Given), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Given < 0)
    {
        return -TM_EINVAL;
    }
    RtlZeroMemory(Raw, sizeof(Raw));
    *(PUSHORT)Raw = TM_AF_NETLINK;
    *(PULONG)(Raw + 4) = Port;
    *(PULONG)(Raw + 8) = Groups;
    if (TmLinuxCopyToUser(UserAddress, Raw, min((ULONG)Given, (ULONG)TM_NL_ADDR_SIZE), 1) != 0)
    {
        return -TM_EFAULT;
    }
    Given = TM_NL_ADDR_SIZE;
    if (TmLinuxCopyToUser(UserLength, &Given, sizeof(Given), 1) != 0)
    {
        return -TM_EFAULT;
    }
    return 0;
}

LONG_PTR
TmLinuxNetlinkBind(
    _In_ PTM_NL_SOCKET Socket,
    _In_ PVOID UserAddress,
    _In_ ULONG Length)
{
    USHORT Family;
    ULONG Port, Groups;
    LONG_PTR Result = TmNlCopyAddress(UserAddress, Length, &Family, &Port, &Groups);

    if (Result != 0)
    {
        return Result;
    }
    if (Family != TM_AF_NETLINK)
    {
        return -TM_EINVAL;
    }
    ExAcquireFastMutex(&TmNlLock);
    if (Socket->Bound)
    {
        if (Port != 0 && Port != Socket->PortId)
        {
            Result = -TM_EINVAL;
        }
    }
    else if (Port != 0)
    {
        if (TmNlFindPortLocked(Socket->Protocol, Port) != NULL)
        {
            Result = -TM_EADDRINUSE;
        }
        else
        {
            Socket->PortId = Port;
            Socket->Bound = TRUE;
        }
    }
    else
    {
        TmNlAutobindLocked(Socket);
    }
    if (Result == 0)
    {
        Socket->Groups = Groups;
    }
    ExReleaseFastMutex(&TmNlLock);
    return Result;
}

LONG_PTR
TmLinuxNetlinkConnect(
    _In_ PTM_NL_SOCKET Socket,
    _In_ PVOID UserAddress,
    _In_ ULONG Length)
{
    USHORT Family;
    ULONG Port, Groups, Group = 0;
    LONG_PTR Result;

    if (Length < sizeof(USHORT))
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(&Family, UserAddress, sizeof(Family), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Family == TM_AF_UNSPEC)
    {
        ExAcquireFastMutex(&TmNlLock);
        Socket->DstPort = 0;
        Socket->DstGroup = 0;
        ExReleaseFastMutex(&TmNlLock);
        return 0;
    }
    Result = TmNlCopyAddress(UserAddress, Length, &Family, &Port, &Groups);
    if (Result != 0)
    {
        return Result;
    }
    if (Family != TM_AF_NETLINK)
    {
        return -TM_EINVAL;
    }
    if (Groups != 0 && !TmNlCanSend(Socket))
    {
        return -TM_EPERM;
    }
    while (Groups != 0 && !(Groups & (1u << Group)))
    {
        Group++;
    }
    ExAcquireFastMutex(&TmNlLock);
    TmNlAutobindLocked(Socket);
    Socket->DstPort = Port;
    Socket->DstGroup = (Groups != 0) ? Group + 1 : 0;
    ExReleaseFastMutex(&TmNlLock);
    return 0;
}

LONG_PTR
TmLinuxNetlinkGetName(
    _In_ PTM_NL_SOCKET Socket,
    _In_ PVOID UserAddress,
    _In_ PVOID UserLength,
    _In_ BOOLEAN Peer)
{
    ULONG Port, Groups;

    ExAcquireFastMutex(&TmNlLock);
    if (Peer)
    {
        Port = Socket->DstPort;
        Groups = Socket->DstGroup ? (1u << (Socket->DstGroup - 1)) : 0;
    }
    else
    {
        Port = Socket->Bound ? Socket->PortId : 0;
        Groups = Socket->Groups;
    }
    ExReleaseFastMutex(&TmNlLock);
    return TmNlPutAddress(UserAddress, UserLength, Port, Groups);
}

/*
 * Queue a copy of a message on Target after its filter. FALSE when the
 * receive buffer is full (the message is not queued).
 */
static
BOOLEAN
TmNlDeliverLocked(
    _Inout_ PTM_NL_SOCKET Target,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length,
    _In_ ULONG SourcePort,
    _In_ ULONG Group,
    _In_ ULONG CredPid,
    _In_ ULONG CredUid,
    _In_ ULONG CredGid)
{
    PTM_NL_MESSAGE Message;
    ULONG Keep = Length;

    if (Target->Queued > Target->RcvBuf)
    {
        return FALSE;
    }
    if (Target->Filter != NULL)
    {
        Keep = TmBpfRun(Target->Filter, Target->FilterLength, Data, Length);
        if (Keep == 0)
        {
            return TRUE;    /* dropped by the filter, not an overrun */
        }
        Keep = min(Keep, Length);
    }
    Message = ExAllocatePoolWithTag(PagedPool, FIELD_OFFSET(TM_NL_MESSAGE, Data) + Keep + 1, TM_NL_TAG);
    if (Message == NULL)
    {
        return FALSE;
    }
    RtlCopyMemory(Message->Data, Data, Keep);
    Message->Length = Keep;
    Message->SourcePort = SourcePort;
    Message->Group = Group;
    Message->CredPid = CredPid;
    Message->CredUid = CredUid;
    Message->CredGid = CredGid;
    InsertTailList(&Target->Queue, &Message->Entry);
    Target->Queued += Keep + TM_NL_OVERHEAD;
    return TRUE;
}

/* To every member of Group of Protocol except the sender's own port */
static
VOID
TmNlBroadcastLocked(
    _In_ ULONG Protocol,
    _In_ ULONG Group,
    _In_ ULONG SourcePort,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length,
    _In_ ULONG CredPid,
    _In_ ULONG CredUid,
    _In_ ULONG CredGid)
{
    PLIST_ENTRY Entry;

    for (Entry = TmNlSockets.Flink; Entry != &TmNlSockets; Entry = Entry->Flink)
    {
        PTM_NL_SOCKET Other = CONTAINING_RECORD(Entry, TM_NL_SOCKET, Entry);

        if (Other->Protocol != Protocol || !(Other->Groups & (1u << (Group - 1))) ||
            (Other->Bound ? Other->PortId : 0) == SourcePort)
        {
            continue;
        }
        if (!TmNlDeliverLocked(Other, Data, Length, SourcePort, Group, CredPid, CredUid, CredGid))
        {
            Other->Overrun = TRUE;
        }
    }
}

static
VOID
TmNlCurrentCred(
    _Out_ PULONG Pid,
    _Out_ PULONG Uid,
    _Out_ PULONG Gid)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;

    *Pid = HandleToUlong(PsGetCurrentProcess()->UniqueProcessId);
    *Uid = (Data != NULL) ? Data->Uid[0] : 0;
    *Gid = (Data != NULL) ? Data->Gid[0] : 0;
}

/* Gather user iovecs ({base, length} pairs in kernel memory) into Buffer */
static
LONG_PTR
TmNlGather(
    _In_reads_(Count) ULONG64 (*Iov)[2],
    _In_ ULONG Count,
    _Out_writes_bytes_(Length) PUCHAR Buffer,
    _In_ ULONG Length)
{
    ULONG i, Done = 0;

    for (i = 0; i < Count && Done < Length; i++)
    {
        ULONG Chunk = (ULONG)min(Iov[i][1], (ULONG64)(Length - Done));

        if (Chunk != 0 && TmLinuxCopyFromUser(Buffer + Done, (PVOID)(ULONG_PTR)Iov[i][0], Chunk, 1) != 0)
        {
            return -TM_EFAULT;
        }
        Done += Chunk;
    }
    return 0;
}

static
LONG_PTR
TmNlScatter(
    _In_reads_(Count) ULONG64 (*Iov)[2],
    _In_ ULONG Count,
    _In_reads_bytes_(Length) const UCHAR *Buffer,
    _In_ ULONG Length)
{
    ULONG i, Done = 0;

    for (i = 0; i < Count && Done < Length; i++)
    {
        ULONG Chunk = (ULONG)min(Iov[i][1], (ULONG64)(Length - Done));

        if (Chunk != 0 && TmLinuxCopyToUser((PVOID)(ULONG_PTR)Iov[i][0], (PVOID)(Buffer + Done), Chunk, 1) != 0)
        {
            return -TM_EFAULT;
        }
        Done += Chunk;
    }
    return 0;
}

static
LONG_PTR
TmNlIovTotal(
    _In_reads_(Count) ULONG64 (*Iov)[2],
    _In_ ULONG Count,
    _Out_ PULONG Total)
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
        if (Sum > 0x7FFFF000)
        {
            return -TM_EINVAL;
        }
    }
    *Total = (ULONG)Sum;
    return 0;
}

static
LONG_PTR
TmNlWait(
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

/*
 * Send one message. HaveAddress: Port/Groups name the destination;
 * otherwise the connected one. Cred: from SCM_CREDENTIALS, or the caller's.
 */
static
LONG_PTR
TmNlSend(
    _In_ PTMFS_FILE File,
    _In_ PTM_NL_SOCKET Socket,
    _In_reads_(Count) ULONG64 (*Iov)[2],
    _In_ ULONG Count,
    _In_ ULONG Flags,
    _In_ BOOLEAN HaveAddress,
    _In_ ULONG Port,
    _In_ ULONG Groups,
    _In_ const ULONG *Cred)
{
    ULONG Total, Group = 0, Pid, Uid, Gid;
    PUCHAR Buffer;
    LONG_PTR Result;
    ULONG64 Deadline;

    if (Flags & TM_MSG_OOB)
    {
        return -TM_EOPNOTSUPP;
    }
    Result = TmNlIovTotal(Iov, Count, &Total);
    if (Result != 0)
    {
        return Result;
    }
    if (HaveAddress)
    {
        if (Groups != 0)
        {
            while (!(Groups & (1u << Group)))
            {
                Group++;
            }
            Group++;
        }
        if ((Port != 0 || Group != 0) && !TmNlCanSend(Socket))
        {
            return -TM_EPERM;
        }
    }
    else
    {
        ExAcquireFastMutex(&TmNlLock);
        Port = Socket->DstPort;
        Group = Socket->DstGroup;
        ExReleaseFastMutex(&TmNlLock);
    }
    if (Port == 0 && Group == 0)
    {
        /* Linux uses messages to the kernel on this protocol only to re-send
         * events into other network namespaces, which TimeOS does not have */
        TmNlLogOnce(2, "netlink message to the kernel (NETLINK_KOBJECT_UEVENT)", (LONG)Total);
        return -TM_EOPNOTSUPP;
    }
    if (Total > Socket->SndBuf - 32 || Total > TM_NL_SEND_MAX)
    {
        return -TM_EMSGSIZE;
    }
    Buffer = ExAllocatePoolWithTag(PagedPool, Total + 1, TM_NL_TAG);
    if (Buffer == NULL)
    {
        return -TM_ENOBUFS;
    }
    Result = TmNlGather(Iov, Count, Buffer, Total);
    if (Result != 0)
    {
        ExFreePoolWithTag(Buffer, TM_NL_TAG);
        return Result;
    }
    if (Cred != NULL)
    {
        Pid = Cred[0];
        Uid = Cred[1];
        Gid = Cred[2];
    }
    else
    {
        TmNlCurrentCred(&Pid, &Uid, &Gid);
    }

    Deadline = Socket->SndTimeout ? KeQueryInterruptTime() + Socket->SndTimeout : 0;
    for (;;)
    {
        PTM_NL_SOCKET Target;

        ExAcquireFastMutex(&TmNlLock);
        TmNlAutobindLocked(Socket);
        if (Group != 0)
        {
            TmNlBroadcastLocked(Socket->Protocol, Group, Socket->PortId, Buffer, Total, Pid, Uid, Gid);
            Group = 0;  /* sent once, even if the unicast part has to wait */
        }
        if (Port == 0)
        {
            ExReleaseFastMutex(&TmNlLock);
            Result = Total;
            break;
        }
        Target = TmNlFindPortLocked(Socket->Protocol, Port);
        if (Target == NULL)
        {
            ExReleaseFastMutex(&TmNlLock);
            Result = -TM_ECONNREFUSED;
            break;
        }
        if (TmNlDeliverLocked(Target, Buffer, Total, Socket->PortId, 0, Pid, Uid, Gid))
        {
            ExReleaseFastMutex(&TmNlLock);
            Result = Total;
            break;
        }
        if ((File->Flags & TM_O_NONBLOCK) || (Flags & TM_MSG_DONTWAIT))
        {
            Target->Overrun = TRUE;
            ExReleaseFastMutex(&TmNlLock);
            Result = -TM_EAGAIN;
            break;
        }
        ExReleaseFastMutex(&TmNlLock);
        Result = TmNlWait(Deadline);
        if (Result != 0)
        {
            break;
        }
    }
    ExFreePoolWithTag(Buffer, TM_NL_TAG);
    return Result;
}

/*
 * Receive one message. Iov: where the data goes. Name/NameLength: sender
 * address (user pointers, NameLength an int*) for recvfrom; for recvmsg
 * the caller passes OutName and fills the msghdr itself.
 */
typedef struct _TM_NL_RECEIVED
{
    ULONG Length;           /* of the whole message */
    ULONG Copied;
    ULONG SourcePort;
    ULONG Group;
    ULONG CredPid, CredUid, CredGid;
} TM_NL_RECEIVED, *PTM_NL_RECEIVED;

static
LONG_PTR
TmNlReceive(
    _In_ PTMFS_FILE File,
    _In_ PTM_NL_SOCKET Socket,
    _In_reads_(Count) ULONG64 (*Iov)[2],
    _In_ ULONG Count,
    _In_ ULONG Flags,
    _Out_ PTM_NL_RECEIVED Received)
{
    ULONG Room;
    PTM_NL_MESSAGE Message, Copy = NULL;
    LONG_PTR Result;
    ULONG64 Deadline;

    if (Flags & TM_MSG_OOB)
    {
        return -TM_EOPNOTSUPP;
    }
    Result = TmNlIovTotal(Iov, Count, &Room);
    if (Result != 0)
    {
        return Result;
    }
    Deadline = Socket->RcvTimeout ? KeQueryInterruptTime() + Socket->RcvTimeout : 0;
    for (;;)
    {
        ExAcquireFastMutex(&TmNlLock);
        if (Socket->Overrun)
        {
            Socket->Overrun = FALSE;
            ExReleaseFastMutex(&TmNlLock);
            return -TM_ENOBUFS;
        }
        if (!IsListEmpty(&Socket->Queue))
        {
            Message = CONTAINING_RECORD(Socket->Queue.Flink, TM_NL_MESSAGE, Entry);
            if (Flags & TM_MSG_PEEK)
            {
                Copy = ExAllocatePoolWithTag(PagedPool, FIELD_OFFSET(TM_NL_MESSAGE, Data) + Message->Length + 1,
                                             TM_NL_TAG);
                if (Copy != NULL)
                {
                    RtlCopyMemory(Copy, Message, FIELD_OFFSET(TM_NL_MESSAGE, Data) + Message->Length);
                }
                ExReleaseFastMutex(&TmNlLock);
                if (Copy == NULL)
                {
                    return -TM_ENOMEM;
                }
            }
            else
            {
                RemoveEntryList(&Message->Entry);
                Socket->Queued -= min(Socket->Queued, Message->Length + TM_NL_OVERHEAD);
                ExReleaseFastMutex(&TmNlLock);
                Copy = Message;
            }
            break;
        }
        ExReleaseFastMutex(&TmNlLock);
        if ((File->Flags & TM_O_NONBLOCK) || (Flags & TM_MSG_DONTWAIT))
        {
            return -TM_EAGAIN;
        }
        Result = TmNlWait(Deadline);
        if (Result != 0)
        {
            return Result;
        }
    }

    Received->Length = Copy->Length;
    Received->Copied = min(Room, Copy->Length);
    Received->SourcePort = Copy->SourcePort;
    Received->Group = Copy->Group;
    Received->CredPid = Copy->CredPid;
    Received->CredUid = Copy->CredUid;
    Received->CredGid = Copy->CredGid;
    Result = TmNlScatter(Iov, Count, Copy->Data, Received->Copied);
    ExFreePoolWithTag(Copy, TM_NL_TAG);
    return Result;
}

LONG_PTR
TmLinuxNetlinkSendTo(
    _In_ PTMFS_FILE File,
    _In_ PTM_NL_SOCKET Socket,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ ULONG Flags,
    _In_opt_ PVOID UserAddress,
    _In_ ULONG AddressLength)
{
    ULONG64 Iov[1][2];
    USHORT Family;
    ULONG Port = 0, Groups = 0;

    Iov[0][0] = (ULONG64)(ULONG_PTR)UserBuffer;
    Iov[0][1] = Length;
    if (UserAddress != NULL)
    {
        LONG_PTR Result = TmNlCopyAddress(UserAddress, AddressLength, &Family, &Port, &Groups);

        if (Result != 0)
        {
            return Result;
        }
        if (Family != TM_AF_NETLINK)
        {
            return -TM_EINVAL;
        }
    }
    return TmNlSend(File, Socket, Iov, 1, Flags, UserAddress != NULL, Port, Groups, NULL);
}

LONG_PTR
TmLinuxNetlinkRecvFrom(
    _In_ PTMFS_FILE File,
    _In_ PTM_NL_SOCKET Socket,
    _Out_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ ULONG Flags,
    _In_opt_ PVOID UserAddress,
    _In_opt_ PVOID UserAddressLength)
{
    ULONG64 Iov[1][2];
    TM_NL_RECEIVED Got;
    LONG_PTR Result;

    Iov[0][0] = (ULONG64)(ULONG_PTR)UserBuffer;
    Iov[0][1] = Length;
    Result = TmNlReceive(File, Socket, Iov, 1, Flags, &Got);
    if (Result != 0)
    {
        return Result;
    }
    Result = TmNlPutAddress(UserAddress, UserAddressLength, Got.SourcePort, Got.Group ? (1u << (Got.Group - 1)) : 0);
    if (Result != 0)
    {
        return Result;
    }
    return (Flags & TM_MSG_TRUNC) ? Got.Length : Got.Copied;
}

LONG_PTR
TmLinuxNetlinkReadvWritev(
    _In_ PTMFS_FILE File,
    _In_reads_(Count) ULONG64 (*Iov)[2],
    _In_ ULONG Count,
    _In_ BOOLEAN IsWrite)
{
    PTM_NL_SOCKET Socket = File->SpecialContext;
    TM_NL_RECEIVED Got;
    LONG_PTR Result;

    if (IsWrite)
    {
        return TmNlSend(File, Socket, Iov, Count, 0, FALSE, 0, 0, NULL);
    }
    Result = TmNlReceive(File, Socket, Iov, Count, 0, &Got);
    return (Result != 0) ? Result : (LONG_PTR)Got.Copied;
}

LONG_PTR
TmLinuxNetlinkReadWrite(
    _In_ PTMFS_FILE File,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ BOOLEAN IsWrite)
{
    ULONG64 Iov[1][2];

    Iov[0][0] = (ULONG64)(ULONG_PTR)UserBuffer;
    Iov[0][1] = Length;
    return TmLinuxNetlinkReadvWritev(File, Iov, 1, IsWrite);
}

/* msghdr: name 0, namelen 8, iov 16, iovlen 24, control 32, controllen 40, flags 48 */
static
LONG_PTR
TmNlCopyMsghdr(
    _In_ PVOID UserMsg,
    _Out_writes_bytes_(56) PUCHAR Header,
    _Outptr_result_maybenull_ ULONG64 (**Iov)[2],
    _Out_ PULONG Count)
{
    ULONG64 IovCount;

    *Iov = NULL;
    *Count = 0;
    if (TmLinuxCopyFromUser(Header, UserMsg, 56, 1) != 0)
    {
        return -TM_EFAULT;
    }
    IovCount = *(PULONG64)(Header + 24);
    if (IovCount > TM_NL_IOV_MAX)
    {
        return -TM_EMSGSIZE;
    }
    if (IovCount == 0)
    {
        return 0;
    }
    *Iov = ExAllocatePoolWithTag(PagedPool, (SIZE_T)IovCount * 16, TM_NL_TAG);
    if (*Iov == NULL)
    {
        return -TM_ENOMEM;
    }
    if (TmLinuxCopyFromUser(*Iov, *(PVOID *)(Header + 16), (SIZE_T)IovCount * 16, 1) != 0)
    {
        ExFreePoolWithTag(*Iov, TM_NL_TAG);
        *Iov = NULL;
        return -TM_EFAULT;
    }
    *Count = (ULONG)IovCount;
    return 0;
}

LONG_PTR
TmLinuxNetlinkSendmsg(
    _In_ PTMFS_FILE File,
    _In_ PTM_NL_SOCKET Socket,
    _In_ PVOID UserMsg,
    _In_ ULONG Flags)
{
    UCHAR Header[56];
    ULONG64 (*Iov)[2];
    ULONG Count, Port = 0, Groups = 0, Cred[3], *UseCred = NULL;
    USHORT Family;
    PVOID Name, Control;
    ULONG NameLength;
    ULONG64 ControlLength;
    LONG_PTR Result = TmNlCopyMsghdr(UserMsg, Header, &Iov, &Count);

    if (Result != 0)
    {
        return Result;
    }
    Name = *(PVOID *)Header;
    NameLength = *(PULONG)(Header + 8);
    Control = *(PVOID *)(Header + 32);
    ControlLength = *(PULONG64)(Header + 40);
    if (Name != NULL && NameLength != 0)
    {
        Result = TmNlCopyAddress(Name, NameLength, &Family, &Port, &Groups);
        if (Result == 0 && Family != TM_AF_NETLINK)
        {
            Result = -TM_EINVAL;
        }
    }
    /* Control: only SCM_CREDENTIALS, the caller's own ids unless root */
    if (Result == 0 && Control != NULL && ControlLength != 0)
    {
        UCHAR Buffer[256];
        ULONG Offset = 0;

        if (ControlLength > sizeof(Buffer))
        {
            Result = -TM_ENOBUFS;
        }
        else if (TmLinuxCopyFromUser(Buffer, Control, (SIZE_T)ControlLength, 1) != 0)
        {
            Result = -TM_EFAULT;
        }
        while (Result == 0 && Offset + 16 <= ControlLength)
        {
            ULONG64 Length = *(PULONG64)(Buffer + Offset);
            LONG Level = *(PLONG)(Buffer + Offset + 8), Type = *(PLONG)(Buffer + Offset + 12);

            if (Length < 16 || Offset + Length > ControlLength)
            {
                Result = -TM_EINVAL;
                break;
            }
            if (Level == TM_SOL_SOCKET && Type == TM_SCM_CREDENTIALS && Length == 16 + 12)
            {
                ULONG Pid, Uid, Gid;

                RtlCopyMemory(Cred, Buffer + Offset + 16, 12);
                TmNlCurrentCred(&Pid, &Uid, &Gid);
                if ((Cred[0] != Pid || Cred[1] != Uid || Cred[2] != Gid) && !TmLinuxCapable(21 /* CAP_SYS_ADMIN */))
                {
                    Result = -TM_EPERM;
                    break;
                }
                UseCred = Cred;
            }
            else
            {
                Result = -TM_EINVAL;
                break;
            }
            Offset += (ULONG)((Length + 7) & ~7ULL);
        }
    }
    if (Result == 0)
    {
        Result = TmNlSend(File, Socket, Iov, Count, Flags, Name != NULL && NameLength != 0, Port, Groups, UseCred);
    }
    if (Iov != NULL)
    {
        ExFreePoolWithTag(Iov, TM_NL_TAG);
    }
    return Result;
}

LONG_PTR
TmLinuxNetlinkRecvmsg(
    _In_ PTMFS_FILE File,
    _In_ PTM_NL_SOCKET Socket,
    _Inout_ PVOID UserMsg,
    _In_ ULONG Flags)
{
    UCHAR Header[56], Control[64], Address[TM_NL_ADDR_SIZE];
    ULONG64 (*Iov)[2];
    ULONG Count, Used = 0, MsgFlags = 0;
    ULONG64 ControlRoom;
    PVOID Name, ControlUser;
    LONG NameLength;
    TM_NL_RECEIVED Got;
    LONG_PTR Result = TmNlCopyMsghdr(UserMsg, Header, &Iov, &Count);
    BOOLEAN PktInfo, PassCred;

    if (Result != 0)
    {
        return Result;
    }
    Result = TmNlReceive(File, Socket, Iov, Count, Flags, &Got);
    if (Iov != NULL)
    {
        ExFreePoolWithTag(Iov, TM_NL_TAG);
    }
    if (Result != 0)
    {
        return Result;
    }
    if (Got.Copied < Got.Length)
    {
        MsgFlags |= TM_MSG_TRUNC;
    }

    Name = *(PVOID *)Header;
    NameLength = *(PLONG)(Header + 8);
    if (Name != NULL)
    {
        RtlZeroMemory(Address, sizeof(Address));
        *(PUSHORT)Address = TM_AF_NETLINK;
        *(PULONG)(Address + 4) = Got.SourcePort;
        *(PULONG)(Address + 8) = Got.Group ? (1u << (Got.Group - 1)) : 0;
        if (NameLength > 0 &&
            TmLinuxCopyToUser(Name, Address, min((ULONG)NameLength, (ULONG)TM_NL_ADDR_SIZE), 1) != 0)
        {
            return -TM_EFAULT;
        }
        *(PLONG)(Header + 8) = TM_NL_ADDR_SIZE;
    }

    /* NETLINK_PKTINFO first, then SCM_CREDENTIALS, as Linux orders them */
    ExAcquireFastMutex(&TmNlLock);
    PktInfo = Socket->PktInfo;
    PassCred = Socket->PassCred;
    ExReleaseFastMutex(&TmNlLock);
    ControlUser = *(PVOID *)(Header + 32);
    ControlRoom = *(PULONG64)(Header + 40);
    RtlZeroMemory(Control, sizeof(Control));
    if (PktInfo)
    {
        if (ControlRoom >= Used + 20)
        {
            *(PULONG64)(Control + Used) = 20;
            *(PLONG)(Control + Used + 8) = TM_SOL_NETLINK;
            *(PLONG)(Control + Used + 12) = TM_NETLINK_PKTINFO;
            *(PULONG)(Control + Used + 16) = Got.Group;
            Used += 24;
        }
        else
        {
            MsgFlags |= TM_MSG_CTRUNC;
        }
    }
    if (PassCred)
    {
        if (ControlRoom >= Used + 28)
        {
            *(PULONG64)(Control + Used) = 28;
            *(PLONG)(Control + Used + 8) = TM_SOL_SOCKET;
            *(PLONG)(Control + Used + 12) = TM_SCM_CREDENTIALS;
            *(PULONG)(Control + Used + 16) = Got.CredPid;
            *(PULONG)(Control + Used + 20) = Got.CredUid;
            *(PULONG)(Control + Used + 24) = Got.CredGid;
            Used += 32;
        }
        else
        {
            MsgFlags |= TM_MSG_CTRUNC;
        }
    }
    Used = (ULONG)min((ULONG64)Used, ControlRoom);
    if (Used != 0 && TmLinuxCopyToUser(ControlUser, Control, Used, 1) != 0)
    {
        return -TM_EFAULT;
    }
    *(PULONG64)(Header + 40) = Used;
    *(PULONG)(Header + 48) = MsgFlags;
    if (TmLinuxCopyToUser((PUCHAR)UserMsg + 8, Header + 8, 4, 1) != 0 ||
        TmLinuxCopyToUser((PUCHAR)UserMsg + 40, Header + 40, 12, 1) != 0)
    {
        return -TM_EFAULT;
    }
    return (Flags & TM_MSG_TRUNC) ? Got.Length : Got.Copied;
}

ULONG
TmLinuxNetlinkPollEvents(
    _In_ PTMFS_FILE File)
{
    PTM_NL_SOCKET Socket = File->SpecialContext;
    ULONG Events = TM_POLLOUT | TM_POLLWRNORM | TM_POLLWRBAND;

    if (Socket == NULL)
    {
        return 0;
    }
    ExAcquireFastMutex(&TmNlLock);
    if (!IsListEmpty(&Socket->Queue))
    {
        Events |= TM_POLLIN | TM_POLLRDNORM;
    }
    if (Socket->Overrun)
    {
        Events |= TM_POLLERR;
    }
    ExReleaseFastMutex(&TmNlLock);
    return Events;
}

LONG_PTR
TmLinuxNetlinkIoctl(
    _In_ PTMFS_FILE File,
    _In_ ULONG Request,
    _In_ PVOID UserArgument)
{
    UNREFERENCED_PARAMETER(File);
    UNREFERENCED_PARAMETER(Request);
    UNREFERENCED_PARAMETER(UserArgument);
    return -TM_ENOTTY;   /* netlink sockets have no ioctls (not even FIONREAD) */
}

static
LONG_PTR
TmNlPutInt(
    _Out_ PVOID UserValue,
    _Inout_ PVOID UserLength,
    _In_reads_bytes_(Size) const VOID *Value,
    _In_ ULONG Size)
{
    LONG Given;

    if (TmLinuxCopyFromUser(&Given, UserLength, sizeof(Given), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Given < 0)
    {
        return -TM_EINVAL;
    }
    Given = (LONG)min((ULONG)Given, Size);
    if (TmLinuxCopyToUser(UserValue, (PVOID)Value, (SIZE_T)Given, 1) != 0 ||
        TmLinuxCopyToUser(UserLength, &Given, sizeof(Given), 1) != 0)
    {
        return -TM_EFAULT;
    }
    return 0;
}

LONG_PTR
TmLinuxNetlinkGetsockopt(
    _In_ PTM_NL_SOCKET Socket,
    _In_ LONG Level,
    _In_ LONG Option,
    _Out_ PVOID UserValue,
    _Inout_ PVOID UserLength)
{
    LONG Value = 0;

    if (Level == TM_SOL_NETLINK)
    {
        LONG Given;

        if (TmLinuxCopyFromUser(&Given, UserLength, sizeof(Given), 1) != 0)
        {
            return -TM_EFAULT;
        }
        if (Option == TM_NETLINK_LIST_MEMBERSHIPS)
        {
            ULONG Groups = Socket->Groups;

            /* a too short buffer still learns the needed length */
            if (Given >= 4 && TmLinuxCopyToUser(UserValue, &Groups, 4, 1) != 0)
            {
                return -TM_EFAULT;
            }
            Given = 4;
            return (TmLinuxCopyToUser(UserLength, &Given, sizeof(Given), 1) != 0) ? -TM_EFAULT : 0;
        }
        if (Given < (LONG)sizeof(LONG))
        {
            return -TM_EINVAL;
        }
        switch (Option)
        {
            case TM_NETLINK_PKTINFO: Value = Socket->PktInfo; break;
            case TM_NETLINK_BROADCAST_ERROR: Value = Socket->BroadcastError; break;
            case TM_NETLINK_NO_ENOBUFS: Value = Socket->NoEnobufs; break;
            case TM_NETLINK_LISTEN_ALL_NSID: Value = Socket->ListenAllNsid; break;
            case TM_NETLINK_CAP_ACK: Value = Socket->CapAck; break;
            case TM_NETLINK_EXT_ACK: Value = Socket->ExtAck; break;
            case TM_NETLINK_GET_STRICT_CHK: Value = Socket->StrictChk; break;
            default: return -TM_ENOPROTOOPT;
        }
        return TmNlPutInt(UserValue, UserLength, &Value, sizeof(Value));
    }
    if (Level != TM_SOL_SOCKET)
    {
        return -TM_ENOPROTOOPT;
    }
    switch (Option)
    {
        case TM_SO_TYPE: Value = (LONG)Socket->Type; break;
        case TM_SO_DOMAIN: Value = TM_AF_NETLINK; break;
        case TM_SO_PROTOCOL: Value = (LONG)Socket->Protocol; break;
        case TM_SO_ERROR:
            ExAcquireFastMutex(&TmNlLock);
            Value = Socket->Overrun ? TM_ENOBUFS : 0;
            Socket->Overrun = FALSE;
            ExReleaseFastMutex(&TmNlLock);
            break;
        case TM_SO_RCVBUF: Value = (LONG)Socket->RcvBuf; break;
        case TM_SO_SNDBUF: Value = (LONG)Socket->SndBuf; break;
        case TM_SO_PASSCRED: Value = Socket->PassCred; break;
        case TM_SO_LOCK_FILTER: Value = Socket->FilterLocked; break;
        case TM_SO_RCVTIMEO_OLD:
        case TM_SO_SNDTIMEO_OLD:
        case TM_SO_RCVTIMEO_NEW:
        case TM_SO_SNDTIMEO_NEW:
        {
            ULONG64 Timeout = (Option == TM_SO_RCVTIMEO_OLD || Option == TM_SO_RCVTIMEO_NEW) ? Socket->RcvTimeout
                                                                                            : Socket->SndTimeout;
            LONG64 Tv[2];

            Tv[0] = (LONG64)(Timeout / 10000000);
            Tv[1] = (LONG64)((Timeout % 10000000) / 10);
            return TmNlPutInt(UserValue, UserLength, Tv, sizeof(Tv));
        }
        default:
            return -TM_ENOPROTOOPT;
    }
    return TmNlPutInt(UserValue, UserLength, &Value, sizeof(Value));
}

static
LONG_PTR
TmNlAttachFilter(
    _Inout_ PTM_NL_SOCKET Socket,
    _In_ PVOID UserValue,
    _In_ ULONG Length)
{
    UCHAR Program[16];
    USHORT Count;
    PTM_BPF_INSN Code, Old;

    if (Length < 16)
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(Program, UserValue, 16, 1) != 0)
    {
        return -TM_EFAULT;
    }
    Count = *(PUSHORT)Program;
    if (Count == 0 || Count > TM_BPF_MAXINSNS)
    {
        return -TM_EINVAL;
    }
    Code = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)Count * sizeof(TM_BPF_INSN), TM_NL_TAG);
    if (Code == NULL)
    {
        return -TM_ENOMEM;
    }
    if (TmLinuxCopyFromUser(Code, *(PVOID *)(Program + 8), (SIZE_T)Count * sizeof(TM_BPF_INSN), 1) != 0)
    {
        ExFreePoolWithTag(Code, TM_NL_TAG);
        return -TM_EFAULT;
    }
    if (!TmBpfCheck(Code, Count))
    {
        ExFreePoolWithTag(Code, TM_NL_TAG);
        return -TM_EINVAL;
    }
    ExAcquireFastMutex(&TmNlLock);
    if (Socket->FilterLocked)
    {
        ExReleaseFastMutex(&TmNlLock);
        ExFreePoolWithTag(Code, TM_NL_TAG);
        return -TM_EPERM;
    }
    Old = Socket->Filter;
    Socket->Filter = Code;
    Socket->FilterLength = Count;
    ExReleaseFastMutex(&TmNlLock);
    if (Old != NULL)
    {
        ExFreePoolWithTag(Old, TM_NL_TAG);
    }
    return 0;
}

LONG_PTR
TmLinuxNetlinkSetsockopt(
    _In_ PTM_NL_SOCKET Socket,
    _In_ LONG Level,
    _In_ LONG Option,
    _In_opt_ PVOID UserValue,
    _In_ ULONG Length)
{
    LONG Value = 0;
    LONG_PTR Result = 0;

    if (Level == TM_SOL_SOCKET && Option == TM_SO_ATTACH_FILTER)
    {
        return TmNlAttachFilter(Socket, UserValue, Length);
    }
    if (Level == TM_SOL_SOCKET &&
        (Option == TM_SO_RCVTIMEO_OLD || Option == TM_SO_SNDTIMEO_OLD ||
         Option == TM_SO_RCVTIMEO_NEW || Option == TM_SO_SNDTIMEO_NEW))
    {
        LONG64 Tv[2];
        ULONG64 Timeout;

        if (Length < sizeof(Tv))
        {
            return -TM_EINVAL;
        }
        if (TmLinuxCopyFromUser(Tv, UserValue, sizeof(Tv), 1) != 0)
        {
            return -TM_EFAULT;
        }
        if (Tv[1] < 0 || Tv[1] >= 1000000)
        {
            return -TM_EDOM;
        }
        Timeout = (Tv[0] < 0) ? 0 : (ULONG64)Tv[0] * 10000000 + (ULONG64)Tv[1] * 10;
        ExAcquireFastMutex(&TmNlLock);
        if (Option == TM_SO_RCVTIMEO_OLD || Option == TM_SO_RCVTIMEO_NEW)
            Socket->RcvTimeout = Timeout;
        else
            Socket->SndTimeout = Timeout;
        ExReleaseFastMutex(&TmNlLock);
        return 0;
    }
    /* every other option takes an int (Linux reads 4 bytes, fewer is -EINVAL) */
    if (Length < sizeof(LONG))
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(&Value, UserValue, sizeof(Value), 1) != 0)
    {
        return -TM_EFAULT;
    }
    ExAcquireFastMutex(&TmNlLock);
    if (Level == TM_SOL_NETLINK)
    {
        switch (Option)
        {
            case TM_NETLINK_ADD_MEMBERSHIP:
            case TM_NETLINK_DROP_MEMBERSHIP:
                if (Value <= 0 || Value > 32)
                {
                    Result = -TM_EINVAL;
                }
                else if (Option == TM_NETLINK_ADD_MEMBERSHIP)
                {
                    Socket->Groups |= 1u << (Value - 1);
                }
                else
                {
                    Socket->Groups &= ~(1u << (Value - 1));
                }
                break;
            case TM_NETLINK_PKTINFO: Socket->PktInfo = (Value != 0); break;
            case TM_NETLINK_BROADCAST_ERROR: Socket->BroadcastError = (Value != 0); break;
            case TM_NETLINK_NO_ENOBUFS:
                Socket->NoEnobufs = (Value != 0);
                if (Value != 0)
                {
                    Socket->Overrun = FALSE;
                }
                break;
            case TM_NETLINK_LISTEN_ALL_NSID: Socket->ListenAllNsid = (Value != 0); break;
            case TM_NETLINK_CAP_ACK: Socket->CapAck = (Value != 0); break;
            case TM_NETLINK_EXT_ACK: Socket->ExtAck = (Value != 0); break;
            case TM_NETLINK_GET_STRICT_CHK: Socket->StrictChk = (Value != 0); break;
            default: Result = -TM_ENOPROTOOPT; break;
        }
    }
    else if (Level == TM_SOL_SOCKET)
    {
        switch (Option)
        {
            case TM_SO_PASSCRED: Socket->PassCred = (Value != 0); break;
            case TM_SO_RCVBUF:
            case TM_SO_RCVBUFFORCE:
            case TM_SO_SNDBUF:
            case TM_SO_SNDBUFFORCE:
            {
                BOOLEAN Force = (Option == TM_SO_RCVBUFFORCE || Option == TM_SO_SNDBUFFORCE);
                BOOLEAN Receive = (Option == TM_SO_RCVBUF || Option == TM_SO_RCVBUFFORCE);
                ULONG Size = (ULONG)max(Value, 0);
                ULONG Minimum = Receive ? TM_NL_RCVBUF_MIN : TM_NL_SNDBUF_MIN;

                if (Force && !TmLinuxCapable(TM_CAP_NET_ADMIN))
                {
                    Result = -TM_EPERM;
                    break;
                }
                if (!Force)
                {
                    Size = min(Size, (ULONG)TM_NL_BUF_MAX);
                }
                Size = (Size > 0x3FFFFFFF) ? 0x7FFFFFFE : Size * 2;
                Size = max(Size, Minimum);
                if (Receive)
                    Socket->RcvBuf = Size;
                else
                    Socket->SndBuf = Size;
                break;
            }
            case TM_SO_DETACH_FILTER:
                if (Socket->FilterLocked)
                {
                    Result = -TM_EPERM;
                }
                else if (Socket->Filter == NULL)
                {
                    Result = -TM_ENOENT;
                }
                else
                {
                    ExFreePoolWithTag(Socket->Filter, TM_NL_TAG);
                    Socket->Filter = NULL;
                    Socket->FilterLength = 0;
                }
                break;
            case TM_SO_LOCK_FILTER:
                if (Socket->FilterLocked && Value == 0)
                {
                    Result = -TM_EPERM;
                }
                else
                {
                    Socket->FilterLocked = (Value != 0);
                }
                break;
            default:
                Result = -TM_ENOPROTOOPT;
                break;
        }
    }
    else
    {
        Result = -TM_ENOPROTOOPT;
    }
    ExReleaseFastMutex(&TmNlLock);
    return Result;
}

/* ------------------------------------------------------ device events */

/* /sys path of the folder holding Dentry ("/devices/virtual/mem/null") */
static
BOOLEAN
TmUeventDevPath(
    _In_ PTMFS_DENTRY Directory,
    _Out_writes_(Size) PCHAR Path,
    _In_ ULONG Size)
{
    PTMFS_DENTRY Parts[32], D;
    ULONG Count = 0, Used = 0, i;

    for (D = Directory; D != NULL && D->Parent != NULL; D = D->Parent)
    {
        if (D->Parent->Parent == NULL)
        {
            /* D is a top folder: it must be /sys */
            if (D->NameLength != 3 || !RtlEqualMemory(D->Name, "sys", 3))
            {
                return FALSE;
            }
            break;
        }
        if (Count == RTL_NUMBER_OF(Parts))
        {
            return FALSE;
        }
        Parts[Count++] = D;
    }
    if (D == NULL || D->Parent == NULL || Count == 0)
    {
        return FALSE;
    }
    for (i = Count; i-- > 0;)
    {
        if (Used + 1 + Parts[i]->NameLength + 1 > Size)
        {
            return FALSE;
        }
        Path[Used++] = '/';
        RtlCopyMemory(Path + Used, Parts[i]->Name, Parts[i]->NameLength);
        Used += Parts[i]->NameLength;
    }
    Path[Used] = '\0';
    return TRUE;
}

/* Name of /sys/class/<name> the folder's "subsystem" link leads to */
static
BOOLEAN
TmUeventSubsystem(
    _In_ PTMFS_DENTRY Directory,
    _Out_writes_(Size) PCHAR Name,
    _In_ ULONG Size)
{
    PTMFS_DENTRY Link = TmfsLookupCachedDentry(Directory, "subsystem", 9);
    BOOLEAN Found = FALSE;

    if (Link == NULL)
    {
        return FALSE;
    }
    if (Link->Inode != NULL && Link->Inode->FileType == TMFS_FILE_SYMLINK && Link->Inode->Data != NULL)
    {
        PCSTR Target = Link->Inode->Data, Last = strrchr(Target, '/');

        Last = (Last != NULL) ? Last + 1 : Target;
        if (strlen(Last) < Size && *Last != '\0')
        {
            RtlCopyMemory(Name, Last, strlen(Last) + 1);
            Found = TRUE;
        }
    }
    TmfsDereferenceDentry(Link);
    return Found;
}

static
BOOLEAN
TmUeventAppend(
    _Inout_updates_(TM_UEVENT_BUFFER) PCHAR Buffer,
    _Inout_ PULONG Used,
    _In_ PCSTR Text,
    _In_ ULONG Length)
{
    if (*Used + Length + 1 > TM_UEVENT_BUFFER)
    {
        return FALSE;
    }
    RtlCopyMemory(Buffer + *Used, Text, Length);
    Buffer[*Used + Length] = '\0';
    *Used += Length + 1;
    return TRUE;
}

static
BOOLEAN
TmUeventIsUuid(
    _In_reads_(Length) PCSTR Text,
    _In_ ULONG Length)
{
    ULONG i;

    if (Length != 36)
    {
        return FALSE;
    }
    for (i = 0; i < 36; i++)
    {
        CHAR c = Text[i];

        if (i == 8 || i == 13 || i == 18 || i == 23)
        {
            if (c != '-')
                return FALSE;
        }
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
        {
            return FALSE;
        }
    }
    return TRUE;
}

static
BOOLEAN
TmUeventIsKey(
    _In_reads_(Length) PCSTR Text,
    _In_ ULONG Length)
{
    ULONG i;

    if (Length == 0)
    {
        return FALSE;
    }
    for (i = 0; i < Length; i++)
    {
        CHAR c = Text[i];

        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
        {
            return FALSE;
        }
    }
    return TRUE;
}

/*
 * A write to a /sys uevent file: "ACTION [UUID [KEY=value ...]]". Sends the
 * event to group 1 of NETLINK_KOBJECT_UEVENT. Buffer is user memory (the
 * caller probed it and guards the copy).
 */
NTSTATUS
NTAPI
TmLinuxUeventWrite(
    _In_ PTMFS_FILE File,
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG Written)
{
    static const PCSTR Actions[] = { "add", "remove", "change", "move", "online", "offline", "bind", "unbind" };
    PCHAR Input = NULL, Event = NULL, Props = NULL;
    CHAR DevPath[256], Subsystem[64], Line[300];
    ULONG Used = 0, Position = 0, Word, i, PropsLength = 0, ActionIndex = MAXULONG;
    PTMFS_DENTRY Directory = (File->Dentry != NULL) ? File->Dentry->Parent : NULL;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;

    *Written = 0;
    Length = min(Length, (ULONG)4096);
    if (Directory == NULL || !TmUeventDevPath(Directory, DevPath, sizeof(DevPath)) ||
        !TmUeventSubsystem(Directory, Subsystem, sizeof(Subsystem)))
    {
        return STATUS_NO_SUCH_DEVICE;
    }
    Input = ExAllocatePoolWithTag(PagedPool, Length + 1, TM_NL_TAG);
    Event = ExAllocatePoolWithTag(PagedPool, TM_UEVENT_BUFFER, TM_NL_TAG);
    Props = ExAllocatePoolWithTag(PagedPool, TM_UEVENT_BUFFER, TM_NL_TAG);
    if (Input == NULL || Event == NULL || Props == NULL)
    {
        Status = STATUS_NO_MEMORY;
        goto Done;
    }
    RtlCopyMemory(Input, Buffer, Length);   /* may raise; the caller catches it */
    Input[Length] = '\0';

    /* the action word */
    while (Position < Length && (Input[Position] == ' ' || Input[Position] == '\t'))
        Position++;
    Word = Position;
    while (Position < Length && Input[Position] != ' ' && Input[Position] != '\t' && Input[Position] != '\n' &&
           Input[Position] != '\0')
        Position++;
    for (i = 0; i < RTL_NUMBER_OF(Actions); i++)
    {
        if (strlen(Actions[i]) == Position - Word && RtlEqualMemory(Input + Word, Actions[i], Position - Word))
        {
            ActionIndex = i;
        }
    }
    if (ActionIndex == MAXULONG)
    {
        goto Done;
    }

    _snprintf(Line, sizeof(Line), "%s@%s", Actions[ActionIndex], DevPath);
    TmUeventAppend(Event, &Used, Line, (ULONG)strlen(Line));
    _snprintf(Line, sizeof(Line), "ACTION=%s", Actions[ActionIndex]);
    TmUeventAppend(Event, &Used, Line, (ULONG)strlen(Line));
    _snprintf(Line, sizeof(Line), "DEVPATH=%s", DevPath);
    TmUeventAppend(Event, &Used, Line, (ULONG)strlen(Line));
    _snprintf(Line, sizeof(Line), "SUBSYSTEM=%s", Subsystem);
    TmUeventAppend(Event, &Used, Line, (ULONG)strlen(Line));

    /* UUID and KEY=value words (sysfs-uevent); no UUID: SYNTH_UUID=0 */
    for (i = 0; ; i++)
    {
        ULONG Start, End, Equals;

        while (Position < Length && (Input[Position] == ' ' || Input[Position] == '\t'))
            Position++;
        if (Position >= Length || Input[Position] == '\n' || Input[Position] == '\0')
        {
            if (i == 0)
            {
                TmUeventAppend(Event, &Used, "SYNTH_UUID=0", 12);
            }
            break;
        }
        Start = Position;
        while (Position < Length && Input[Position] != ' ' && Input[Position] != '\t' && Input[Position] != '\n' &&
               Input[Position] != '\0')
            Position++;
        End = Position;
        if (i == 0)
        {
            if (!TmUeventIsUuid(Input + Start, End - Start))
            {
                goto Done;
            }
            _snprintf(Line, sizeof(Line), "SYNTH_UUID=%.*s", (int)(End - Start), Input + Start);
        }
        else
        {
            for (Equals = Start; Equals < End && Input[Equals] != '='; Equals++);
            if (Equals == End || !TmUeventIsKey(Input + Start, Equals - Start) || End - Start > 200)
            {
                goto Done;
            }
            _snprintf(Line, sizeof(Line), "SYNTH_ARG_%.*s", (int)(End - Start), Input + Start);
        }
        if (!TmUeventAppend(Event, &Used, Line, (ULONG)strlen(Line)))
        {
            Status = STATUS_NO_MEMORY;
            goto Done;
        }
    }

    /* the device's own properties: the lines of the uevent file */
    ExAcquireFastMutex(&File->Inode->Lock);
    if (File->Inode->Data != NULL)
    {
        PropsLength = (ULONG)min((SIZE_T)File->Inode->Size, (SIZE_T)TM_UEVENT_BUFFER - 1);
        RtlCopyMemory(Props, File->Inode->Data, PropsLength);
    }
    ExReleaseFastMutex(&File->Inode->Lock);
    for (i = 0; i < PropsLength;)
    {
        ULONG End = i;

        while (End < PropsLength && Props[End] != '\n')
            End++;
        if (End > i && !TmUeventAppend(Event, &Used, Props + i, End - i))
        {
            Status = STATUS_NO_MEMORY;
            goto Done;
        }
        i = End + 1;
    }

    ExAcquireFastMutex(&TmNlLock);
    _snprintf(Line, sizeof(Line), "SEQNUM=%I64u", ++TmUeventSeqnum);
    if (!TmUeventAppend(Event, &Used, Line, (ULONG)strlen(Line)))
    {
        ExReleaseFastMutex(&TmNlLock);
        Status = STATUS_NO_MEMORY;
        goto Done;
    }
    TmNlBroadcastLocked(TM_NETLINK_KOBJECT_UEVENT, 1, 0, (PUCHAR)Event, Used, 0, 0, 0);
    ExReleaseFastMutex(&TmNlLock);
    *Written = Length;
    Status = STATUS_SUCCESS;

Done:
    if (Input != NULL) ExFreePoolWithTag(Input, TM_NL_TAG);
    if (Event != NULL) ExFreePoolWithTag(Event, TM_NL_TAG);
    if (Props != NULL) ExFreePoolWithTag(Props, TM_NL_TAG);
    return Status;
}

/* /sys/kernel/uevent_seqnum on open */
BOOLEAN
TmLinuxUeventRefresh(
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_INODE Inode = Dentry->Inode;
    CHAR Text[32];
    ULONG Length;

    if (Inode == NULL || Inode->DevType != TMFS_DEV_SYS_SEQNUM)
    {
        return FALSE;
    }
    ExAcquireFastMutex(&TmNlLock);
    Length = (ULONG)_snprintf(Text, sizeof(Text), "%I64u\n", TmUeventSeqnum);
    ExReleaseFastMutex(&TmNlLock);
    ExAcquireFastMutex(&Inode->Lock);
    if (Inode->Data != NULL && Inode->DataCapacity >= Length)
    {
        RtlCopyMemory(Inode->Data, Text, Length);
        Inode->Size = Length;
        Inode->DataSize = Length;
    }
    ExReleaseFastMutex(&Inode->Lock);
    return TRUE;
}
