/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_inet.c
 * PURPOSE:         Linux personality AF_INET/AF_INET6 sockets on the NT network
 *                  stack: each socket is a kernel handle to an AFD endpoint
 *                  (\Device\Afd\Endpoint); requests are IRPs owned by the
 *                  socket, not by a thread, made with AFD_IMMEDIATE or on a
 *                  non-blocking endpoint, and the personality does the Linux
 *                  waiting
 * PROGRAMMER:      TimeOS contributors
 *
 * Design: docs/design/linux-net.md (approved 2026-11-14). Written from the
 * man pages socket(7), ip(7), ipv6(7), udp(7), tcp(7), the UAPI constants
 * listed in docs/THIRD_PARTY.md, and the AFD interface in
 * sdk/include/reactos/drivers/afd/shared.h. No Linux source was used.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#include <tdi.h>

#define AFD_PACKET_COMMAND_LENGTH       15
#define AfdCommand                      "AfdOpenPacketXX"
#define AFD_ENDPOINT_CONNECTIONLESS     0x1
#define AFD_ENDPOINT_MESSAGE_ORIENTED   0x10
#define AFD_SHARE_UNIQUE                0x0L
#define AFD_SHARE_REUSE                 0x1L
#define AFD_IMMEDIATE                   0x4L
#define AFD_EVENT_RECEIVE               0x0001
#define AFD_EVENT_SEND                  0x0004
#define AFD_EVENT_DISCONNECT            0x0008
#define AFD_EVENT_ABORT                 0x0010
#define AFD_EVENT_CLOSE                 0x0020
#define AFD_EVENT_CONNECT               0x0040
#define AFD_EVENT_ACCEPT                0x0080
#define AFD_EVENT_CONNECT_FAIL          0x0100
#define AFD_MAX_EVENTS                  10
#define AFD_INFO_BLOCKING_MODE          0x02L
#define AFD_DISCONNECT_SEND             0x01L
#define AFD_DISCONNECT_RECV             0x02L
#define TM_AFD_CODE(Operation, Method)  (((FILE_DEVICE_NETWORK) << 12) | ((Operation) << 2) | (Method))
#define IOCTL_AFD_BIND                  TM_AFD_CODE(0, METHOD_NEITHER)
#define IOCTL_AFD_CONNECT               TM_AFD_CODE(1, METHOD_NEITHER)
#define IOCTL_AFD_START_LISTEN          TM_AFD_CODE(2, METHOD_NEITHER)
#define IOCTL_AFD_WAIT_FOR_LISTEN       TM_AFD_CODE(3, METHOD_BUFFERED)
#define IOCTL_AFD_ACCEPT                TM_AFD_CODE(4, METHOD_BUFFERED)
#define IOCTL_AFD_RECV                  TM_AFD_CODE(5, METHOD_NEITHER)
#define IOCTL_AFD_RECV_DATAGRAM         TM_AFD_CODE(6, METHOD_NEITHER)
#define IOCTL_AFD_SEND                  TM_AFD_CODE(7, METHOD_NEITHER)
#define IOCTL_AFD_SEND_DATAGRAM         TM_AFD_CODE(8, METHOD_NEITHER)
#define IOCTL_AFD_DISCONNECT            TM_AFD_CODE(10, METHOD_NEITHER)
#define IOCTL_AFD_GET_SOCK_NAME         TM_AFD_CODE(11, METHOD_NEITHER)
#define IOCTL_AFD_SET_INFO              TM_AFD_CODE(14, METHOD_NEITHER)
#define IOCTL_AFD_ENUM_NETWORK_EVENTS   TM_AFD_CODE(34, METHOD_NEITHER)

typedef UINT_PTR SOCKET;

typedef struct _AFD_WSABUF
{
    UINT len;
    PCHAR buf;
} AFD_WSABUF, *PAFD_WSABUF;

typedef struct _AFD_CREATE_PACKET
{
    DWORD EndpointFlags;
    DWORD GroupID;
    DWORD SizeOfTransportName;
    WCHAR TransportName[1];
} AFD_CREATE_PACKET, *PAFD_CREATE_PACKET;

typedef struct _AFD_BIND_DATA
{
    ULONG ShareType;
    TRANSPORT_ADDRESS Address;
} AFD_BIND_DATA, *PAFD_BIND_DATA;

typedef struct _AFD_RECV_INFO
{
    PAFD_WSABUF BufferArray;
    ULONG BufferCount;
    ULONG AfdFlags;
    ULONG TdiFlags;
} AFD_RECV_INFO, *PAFD_RECV_INFO, AFD_SEND_INFO, *PAFD_SEND_INFO;

typedef struct _AFD_RECV_INFO_UDP
{
    PAFD_WSABUF BufferArray;
    ULONG BufferCount;
    ULONG AfdFlags;
    ULONG TdiFlags;
    PVOID Address;
    PLONG AddressLength;
} AFD_RECV_INFO_UDP, *PAFD_RECV_INFO_UDP;

typedef struct _AFD_SEND_INFO_UDP
{
    PAFD_WSABUF BufferArray;
    ULONG BufferCount;
    ULONG AfdFlags;
    TDI_REQUEST_SEND_DATAGRAM TdiRequest;
    TDI_CONNECTION_INFORMATION TdiConnection;
} AFD_SEND_INFO_UDP, *PAFD_SEND_INFO_UDP;

typedef struct _AFD_CONNECT_INFO
{
    BOOLEAN UseSAN;
    ULONG Root;
    ULONG Unknown;
    TRANSPORT_ADDRESS RemoteAddress;
} AFD_CONNECT_INFO, *PAFD_CONNECT_INFO;

typedef struct _AFD_LISTEN_DATA
{
    BOOLEAN UseSAN;
    ULONG Backlog;
    BOOLEAN UseDelayedAcceptance;
} AFD_LISTEN_DATA, *PAFD_LISTEN_DATA;

typedef struct _AFD_RECEIVED_ACCEPT_DATA
{
    ULONG SequenceNumber;
    TRANSPORT_ADDRESS Address;
} AFD_RECEIVED_ACCEPT_DATA, *PAFD_RECEIVED_ACCEPT_DATA;

typedef struct _AFD_ACCEPT_DATA
{
    ULONG UseSAN;
    ULONG SequenceNumber;
    HANDLE ListenHandle;
} AFD_ACCEPT_DATA, *PAFD_ACCEPT_DATA;

typedef struct _AFD_DISCONNECT_INFO
{
    ULONG DisconnectType;
    LARGE_INTEGER Timeout;
} AFD_DISCONNECT_INFO, *PAFD_DISCONNECT_INFO;

typedef struct _AFD_INFO
{
    ULONG InformationClass;
    union
    {
        ULONG Ulong;
        LARGE_INTEGER LargeInteger;
        BOOLEAN Boolean;
    } Information;
    ULONG Padding;
} AFD_INFO, *PAFD_INFO;

typedef struct _AFD_ENUM_NETWORK_EVENTS_INFO
{
    HANDLE Event;
    ULONG PollEvents;
    NTSTATUS EventStatus[AFD_MAX_EVENTS];
} AFD_ENUM_NETWORK_EVENTS_INFO, *PAFD_ENUM_NETWORK_EVENTS_INFO;

#define NDEBUG
#include <debug.h>

#define TM_EPERM            1
#define TM_EINTR            4
#define TM_EIO              5
#define TM_EBADF            9
#define TM_EAGAIN           11
#define TM_ENOMEM           12
#define TM_EACCES           13
#define TM_EFAULT           14
#define TM_EINVAL           22
#define TM_EMFILE           24
#define TM_EPIPE            32
#define TM_ENOTSOCK         88
#define TM_EDESTADDRREQ     89
#define TM_EMSGSIZE         90
#define TM_ENOPROTOOPT      92
#define TM_EPROTONOSUPPORT  93
#define TM_ESOCKTNOSUPPORT  94
#define TM_EOPNOTSUPP       95
#define TM_EAFNOSUPPORT     97
#define TM_EADDRINUSE       98
#define TM_EADDRNOTAVAIL    99
#define TM_ENETDOWN         100
#define TM_ENETUNREACH      101
#define TM_ECONNABORTED     103
#define TM_ECONNRESET       104
#define TM_ENOBUFS          105
#define TM_EISCONN          106
#define TM_ENOTCONN         107
#define TM_ETIMEDOUT        110
#define TM_ECONNREFUSED     111
#define TM_EHOSTUNREACH     113
#define TM_EALREADY         114
#define TM_EINPROGRESS      115

#define TM_O_NONBLOCK       0x800
#define TM_O_CLOEXEC        0x80000

#define TM_POLLIN           0x0001
#define TM_POLLOUT          0x0004
#define TM_POLLERR          0x0008
#define TM_POLLHUP          0x0010
#define TM_POLLRDHUP        0x2000

#define TM_AF_UNSPEC        0
#define TM_AF_INET          2
#define TM_AF_INET6         10
#define TM_WIN_AF_INET6     23
#define TM_SOCK_STREAM      1
#define TM_SOCK_DGRAM       2
#define TM_SOCK_RAW         3
#define TM_SOCK_TYPE_MASK   0xF
#define TM_IPPROTO_IP       0
#define TM_IPPROTO_TCP      6
#define TM_IPPROTO_UDP      17
#define TM_IPPROTO_IPV6     41

#define TM_SOL_SOCKET       1
#define TM_SO_REUSEADDR     2
#define TM_SO_TYPE          3
#define TM_SO_ERROR         4
#define TM_SO_BROADCAST     6
#define TM_SO_SNDBUF        7
#define TM_SO_RCVBUF        8
#define TM_SO_KEEPALIVE     9
#define TM_SO_RCVTIMEO_OLD  20
#define TM_SO_SNDTIMEO_OLD  21
#define TM_SO_ACCEPTCONN    30
#define TM_SO_PROTOCOL      38
#define TM_SO_DOMAIN        39
#define TM_SO_RCVTIMEO_NEW  66
#define TM_SO_SNDTIMEO_NEW  67
#define TM_IP_TTL           2
#define TM_IPV6_V6ONLY      26

#define TM_MSG_OOB          0x1
#define TM_MSG_PEEK         0x2
#define TM_MSG_TRUNC        0x20
#define TM_MSG_DONTWAIT     0x40
#define TM_MSG_WAITALL      0x100
#define TM_MSG_NOSIGNAL     0x4000
#define TM_MSG_CMSG_CLOEXEC 0x40000000

#define TM_FIONREAD         0x541B

#define TM_INET_TAG         'nImT'
#define TM_INET_DGRAM_MAX   65507
#define TM_INET_STREAM_MAX  (4 * 1024 * 1024)
#define TM_INET_RECV_MAX    (256 * 1024)
#define TM_INET_ADDR_MAX    28
#define TM_INET_LINGER_SECONDS  60

#define TM_INET_REQUEST_PENDING 0
#define TM_INET_REQUEST_DONE    1
#define TM_INET_REQUEST_CLOSING 2
#define TM_INET_REQUEST_BUFFER  160

typedef struct _TM_INET_SOCKET TM_INET_SOCKET;

typedef struct _TM_INET_REQUEST
{
    KEVENT Done;
    PIRP Irp;
    NTSTATUS Status;
    ULONG_PTR Information;
    volatile LONG State;
    PTM_INET_SOCKET Socket;
    UCHAR Buffer[TM_INET_REQUEST_BUFFER];
} TM_INET_REQUEST, *PTM_INET_REQUEST;

struct _TM_INET_SOCKET
{
    HANDLE Afd;
    PFILE_OBJECT FileObject;
    FAST_MUTEX Lock;
    KEVENT OpLock;
    ULONG Family;
    ULONG Type;
    ULONG Protocol;
    BOOLEAN Bound;
    BOOLEAN HasPeer;
    BOOLEAN ShutRead;
    BOOLEAN ShutWrite;
    BOOLEAN ReuseAddr;
    BOOLEAN Broadcast;
    BOOLEAN KeepAlive;
    BOOLEAN V6Only;
    BOOLEAN Listening;
    BOOLEAN Connecting;
    BOOLEAN Connected;
    BOOLEAN ConnectFailed;
    BOOLEAN Dead;
    BOOLEAN ResetSeen;
    UCHAR Peer[TM_INET_ADDR_MAX];
    ULONG PeerLength;
    LONG Error;
    LONG Ttl;
    ULONG SndBuf;
    ULONG RcvBuf;
    ULONG64 RcvTimeo;
    ULONG64 SndTimeo;
    LONG64 RcvTimeoValue[2];
    LONG64 SndTimeoValue[2];
    PTM_INET_REQUEST Connect;
    PTM_INET_REQUEST Disconnect;
    PTM_INET_REQUEST Linger;
    WORK_QUEUE_ITEM CloseWork;
    KTIMER LingerTimer;
    KDPC LingerDpc;
};

static LONG TmInetLogged;

static
VOID
TmInetLogOnce(
    _In_ ULONG Key,
    _In_ PCSTR What,
    _In_ LONG64 Value)
{
    CHAR Comm[16];

    if (Key < 32 && !InterlockedBitTestAndSet(&TmInetLogged, Key))
    {
        TmLinuxThreadComm(PsGetCurrentThread()->AbiThreadData, Comm);
        DPRINT1("TMABI LINUX: %s (%I64d) by %s: refused\n", What, Value, Comm);
    }
}

static
LONG_PTR
TmInetErrno(
    _In_ NTSTATUS Status)
{
    switch (Status)
    {
        case STATUS_CANT_WAIT:                  return -TM_EAGAIN;
        case STATUS_ADDRESS_ALREADY_EXISTS:
        case STATUS_SHARING_VIOLATION:          return -TM_EADDRINUSE;
        case STATUS_INVALID_ADDRESS_COMPONENT:
        case STATUS_INVALID_ADDRESS:            return -TM_EADDRNOTAVAIL;
        case STATUS_CONNECTION_REFUSED:
        case STATUS_REMOTE_NOT_LISTENING:
        case STATUS_PORT_UNREACHABLE:           return -TM_ECONNREFUSED;
        case STATUS_NETWORK_UNREACHABLE:        return -TM_ENETUNREACH;
        case STATUS_HOST_UNREACHABLE:           return -TM_EHOSTUNREACH;
        case STATUS_IO_TIMEOUT:                 return -TM_ETIMEDOUT;
        case STATUS_CONNECTION_RESET:
        case STATUS_REMOTE_DISCONNECT:          return -TM_ECONNRESET;
        case STATUS_CONNECTION_ABORTED:
        case STATUS_LOCAL_DISCONNECT:
        case STATUS_CANCELLED:                  return -TM_ECONNABORTED;
        case STATUS_INVALID_CONNECTION:         return -TM_ENOTCONN;
        case STATUS_NO_MEMORY:
        case STATUS_INSUFFICIENT_RESOURCES:     return -TM_ENOBUFS;
        case STATUS_ACCESS_DENIED:              return -TM_EACCES;
        case STATUS_INVALID_PARAMETER:          return -TM_EINVAL;
        case STATUS_NETWORK_BUSY:
        case STATUS_DEVICE_NOT_READY:           return -TM_ENETDOWN;
        default:
            DPRINT1("TMABI LINUX: network status 0x%lx mapped to -EIO\n", Status);
            return -TM_EIO;
    }
}

static
LONG_PTR
TmInetWait(
    _In_ ULONG64 Deadline)
{
    if (Deadline != 0 && KeQueryInterruptTime() >= Deadline)
    {
        return -TM_EAGAIN;
    }
    if (!TmLinuxEventSleep() && TmLinuxSignalPendingForCurrent())
    {
        return Deadline ? -TM_EINTR : -TM_ERESTARTSYS;
    }
    return 0;
}

static
ULONG64
TmInetDeadline(
    _In_ ULONG64 Timeout)
{
    return Timeout ? KeQueryInterruptTime() + Timeout : 0;
}

static
VOID
TmInetOpLock(
    _In_ PTM_INET_SOCKET Socket)
{
    KeWaitForSingleObject(&Socket->OpLock, Executive, KernelMode, FALSE, NULL);
}

static
VOID
TmInetOpUnlock(
    _In_ PTM_INET_SOCKET Socket)
{
    KeSetEvent(&Socket->OpLock, IO_NO_INCREMENT, FALSE);
}

static IO_COMPLETION_ROUTINE TmInetRequestDone;

static
NTSTATUS
NTAPI
TmInetRequestDone(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_reads_opt_(_Inexpressible_("varies")) PVOID Context)
{
    PTM_INET_REQUEST Request = Context;
    PTM_INET_SOCKET Socket = Request->Socket;
    LONG Old;

    UNREFERENCED_PARAMETER(DeviceObject);
    Request->Status = Irp->IoStatus.Status;
    Request->Information = Irp->IoStatus.Information;
    Old = InterlockedCompareExchange(&Request->State, TM_INET_REQUEST_DONE, TM_INET_REQUEST_PENDING);
    KeSetEvent(&Request->Done, IO_NO_INCREMENT, FALSE);
    if (Old == TM_INET_REQUEST_CLOSING)
    {
        ExQueueWorkItem(&Socket->CloseWork, DelayedWorkQueue);
    }
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static
NTSTATUS
TmInetStart(
    _In_ PTM_INET_SOCKET Socket,
    _Out_ PTM_INET_REQUEST Request,
    _In_ ULONG Code,
    _In_reads_bytes_opt_(InLength) PVOID In,
    _In_ ULONG InLength,
    _Out_writes_bytes_opt_(OutLength) PVOID Out,
    _In_ ULONG OutLength,
    _In_ BOOLEAN CopyInput)
{
    PDEVICE_OBJECT Device = IoGetRelatedDeviceObject(Socket->FileObject);
    BOOLEAN Buffered = ((Code & 3) == METHOD_BUFFERED);
    PIO_STACK_LOCATION Stack;
    PIRP Irp;

    KeInitializeEvent(&Request->Done, NotificationEvent, FALSE);
    Request->Irp = NULL;
    Request->Status = STATUS_PENDING;
    Request->Information = 0;
    Request->State = TM_INET_REQUEST_PENDING;
    Request->Socket = Socket;
    if ((Buffered && max(InLength, OutLength) > sizeof(Request->Buffer)) ||
        (CopyInput && InLength > sizeof(Request->Buffer)))
    {
        return STATUS_INVALID_PARAMETER;
    }
    Irp = IoAllocateIrp(Device->StackSize, FALSE);
    if (Irp == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Irp->RequestorMode = KernelMode;
    Irp->Tail.Overlay.OriginalFileObject = Socket->FileObject;
    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Irp->IoStatus.Information = 0;
    Stack = IoGetNextIrpStackLocation(Irp);
    Stack->MajorFunction = IRP_MJ_DEVICE_CONTROL;
    Stack->FileObject = Socket->FileObject;
    Stack->Parameters.DeviceIoControl.IoControlCode = Code;
    Stack->Parameters.DeviceIoControl.InputBufferLength = InLength;
    Stack->Parameters.DeviceIoControl.OutputBufferLength = OutLength;
    if (Buffered)
    {
        RtlZeroMemory(Request->Buffer, sizeof(Request->Buffer));
        if (InLength != 0)
        {
            RtlCopyMemory(Request->Buffer, In, InLength);
        }
        Irp->AssociatedIrp.SystemBuffer = Request->Buffer;
    }
    else
    {
        if (CopyInput && InLength != 0)
        {
            RtlCopyMemory(Request->Buffer, In, InLength);
            In = Request->Buffer;
        }
        Stack->Parameters.DeviceIoControl.Type3InputBuffer = In;
        Irp->UserBuffer = Out;
    }
    Request->Irp = Irp;
    IoSetCompletionRoutine(Irp, TmInetRequestDone, Request, TRUE, TRUE, TRUE);
    return IoCallDriver(Device, Irp);
}

static
NTSTATUS
TmInetIoctl(
    _In_ PTM_INET_SOCKET Socket,
    _In_ ULONG Code,
    _In_reads_bytes_opt_(InLength) PVOID In,
    _In_ ULONG InLength,
    _Out_writes_bytes_opt_(OutLength) PVOID Out,
    _In_ ULONG OutLength,
    _Out_opt_ PULONG_PTR Information)
{
    TM_INET_REQUEST Request;
    NTSTATUS Status;

    if (Information != NULL)
    {
        *Information = 0;
    }
    Status = TmInetStart(Socket, &Request, Code, In, InLength, Out, OutLength, FALSE);
    if (Request.Irp == NULL)
    {
        return Status;
    }
    KeWaitForSingleObject(&Request.Done, Executive, KernelMode, FALSE, NULL);
    Status = Request.Status;
    if ((Code & 3) == METHOD_BUFFERED && Out != NULL && OutLength != 0)
    {
        RtlCopyMemory(Out, Request.Buffer, OutLength);
    }
    if (Information != NULL)
    {
        *Information = Request.Information;
    }
    IoFreeIrp(Request.Irp);
    return Status;
}

static
NTSTATUS
TmInetStartAsync(
    _In_ PTM_INET_SOCKET Socket,
    _In_ ULONG Code,
    _In_reads_bytes_(InLength) PVOID In,
    _In_ ULONG InLength,
    _Out_ PTM_INET_REQUEST *Started)
{
    PTM_INET_REQUEST Request;
    NTSTATUS Status;

    *Started = NULL;
    Request = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Request), TM_INET_TAG);
    if (Request == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Status = TmInetStart(Socket, Request, Code, In, InLength, NULL, 0, TRUE);
    if (Request->Irp == NULL)
    {
        ExFreePoolWithTag(Request, TM_INET_TAG);
        return Status;
    }
    *Started = Request;
    return Status;
}

static
BOOLEAN
TmInetRequestFinished(
    _In_ PTM_INET_REQUEST Request)
{
    return KeReadStateEvent(&Request->Done) != 0;
}

static
VOID
TmInetRequestFree(
    _In_ PTM_INET_REQUEST Request)
{
    IoFreeIrp(Request->Irp);
    ExFreePoolWithTag(Request, TM_INET_TAG);
}

static
VOID
TmInetWaitAndFree(
    _Inout_ PTM_INET_REQUEST *Slot)
{
    PTM_INET_REQUEST Request = *Slot;
    LARGE_INTEGER Timeout;

    if (Request == NULL)
    {
        return;
    }
    *Slot = NULL;
    Timeout.QuadPart = -10LL * 1000 * 1000 * 10;
    if (KeWaitForSingleObject(&Request->Done, Executive, KernelMode, FALSE, &Timeout) == STATUS_TIMEOUT)
    {
        DPRINT1("TMABI LINUX: network request %p did not finish after close; left allocated\n", Request);
        return;
    }
    TmInetRequestFree(Request);
}

static
ULONG
TmInetAddressSize(
    _In_ ULONG Family)
{
    return (Family == TM_AF_INET6) ? 28 : 16;
}

static
LONG_PTR
TmInetCopyAddress(
    _In_ PTM_INET_SOCKET Socket,
    _In_ PVOID UserAddress,
    _In_ ULONG Length,
    _Out_writes_(TM_INET_ADDR_MAX) PUCHAR Address)
{
    USHORT Family;

    if ((LONG)Length < 0 || Length < sizeof(Family))
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(&Family, UserAddress, sizeof(Family), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Family != Socket->Family)
    {
        return -TM_EAFNOSUPPORT;
    }
    if (Length < TmInetAddressSize(Socket->Family))
    {
        return -TM_EINVAL;
    }
    RtlZeroMemory(Address, TM_INET_ADDR_MAX);
    if (TmLinuxCopyFromUser(Address, UserAddress, TmInetAddressSize(Socket->Family), 1) != 0)
    {
        return -TM_EFAULT;
    }
    return 0;
}

static
ULONG
TmInetToTransport(
    _In_ ULONG Family,
    _In_reads_(TM_INET_ADDR_MAX) const UCHAR *Address,
    _Out_writes_bytes_(64) PUCHAR Buffer)
{
    PTRANSPORT_ADDRESS Transport = (PTRANSPORT_ADDRESS)Buffer;
    ULONG Size = TmInetAddressSize(Family);

    RtlZeroMemory(Buffer, 64);
    Transport->TAAddressCount = 1;
    Transport->Address[0].AddressLength = (USHORT)(Size - sizeof(USHORT));
    Transport->Address[0].AddressType = (Family == TM_AF_INET6) ? TM_WIN_AF_INET6 : TM_AF_INET;
    RtlCopyMemory(Transport->Address[0].Address, Address + sizeof(USHORT), Size - sizeof(USHORT));
    return FIELD_OFFSET(TRANSPORT_ADDRESS, Address[0].Address) + Size - sizeof(USHORT);
}

static
ULONG
TmInetFromWindowsSockaddr(
    _In_ ULONG Family,
    _In_reads_bytes_(Length) const UCHAR *Windows,
    _In_ ULONG Length,
    _Out_writes_(TM_INET_ADDR_MAX) PUCHAR Address)
{
    ULONG Size = TmInetAddressSize(Family);
    USHORT LinuxFamily = (USHORT)Family;

    RtlZeroMemory(Address, TM_INET_ADDR_MAX);
    RtlCopyMemory(Address, Windows, min(Length, Size));
    RtlCopyMemory(Address, &LinuxFamily, sizeof(LinuxFamily));
    return Size;
}

static
LONG_PTR
TmInetPutAddress(
    _In_opt_ PVOID UserAddress,
    _In_opt_ PVOID UserLength,
    _In_reads_bytes_(Size) const UCHAR *Address,
    _In_ ULONG Size)
{
    LONG Length;

    if (UserAddress == NULL || UserLength == NULL)
    {
        return 0;
    }
    if (TmLinuxCopyFromUser(&Length, UserLength, sizeof(Length), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Length < 0)
    {
        return -TM_EINVAL;
    }
    if (Length != 0 && Size != 0 &&
        TmLinuxCopyToUser(UserAddress, (PVOID)Address, min((ULONG)Length, Size), 1) != 0)
    {
        return -TM_EFAULT;
    }
    Length = (LONG)Size;
    return TmLinuxCopyToUser(UserLength, &Length, sizeof(Length), 1);
}

static
NTSTATUS
TmInetOpenEndpoint(
    _Inout_ PTM_INET_SOCKET Socket)
{
    UNICODE_STRING Device = RTL_CONSTANT_STRING(L"\\Device\\Afd\\Endpoint");
    PCWSTR Transport;
    UNICODE_STRING TransportName;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Iosb;
    PFILE_FULL_EA_INFORMATION Ea;
    PAFD_CREATE_PACKET Packet;
    ULONG PacketSize, EaSize;
    NTSTATUS Status;

    if (Socket->Type == TM_SOCK_STREAM)
    {
        Transport = (Socket->Family == TM_AF_INET6) ? L"\\Device\\Tcp6" : L"\\Device\\Tcp";
    }
    else
    {
        Transport = (Socket->Family == TM_AF_INET6) ? L"\\Device\\Udp6" : L"\\Device\\Udp";
    }
    RtlInitUnicodeString(&TransportName, Transport);
    PacketSize = FIELD_OFFSET(AFD_CREATE_PACKET, TransportName) + TransportName.Length + sizeof(WCHAR);
    EaSize = FIELD_OFFSET(FILE_FULL_EA_INFORMATION, EaName) + AFD_PACKET_COMMAND_LENGTH + 1 + PacketSize;
    Ea = ExAllocatePoolWithTag(PagedPool, EaSize, TM_INET_TAG);
    if (Ea == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Ea, EaSize);
    Ea->EaNameLength = AFD_PACKET_COMMAND_LENGTH;
    RtlCopyMemory(Ea->EaName, AfdCommand, AFD_PACKET_COMMAND_LENGTH + 1);
    Ea->EaValueLength = (USHORT)PacketSize;
    Packet = (PAFD_CREATE_PACKET)(Ea->EaName + AFD_PACKET_COMMAND_LENGTH + 1);
    Packet->SizeOfTransportName = TransportName.Length;
    RtlCopyMemory(Packet->TransportName, TransportName.Buffer, TransportName.Length);
    if (Socket->Type == TM_SOCK_DGRAM)
    {
        Packet->EndpointFlags = AFD_ENDPOINT_CONNECTIONLESS | AFD_ENDPOINT_MESSAGE_ORIENTED;
    }

    InitializeObjectAttributes(&Attributes, &Device, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateFile(&Socket->Afd, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &Attributes, &Iosb, NULL, 0,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF, 0, Ea, EaSize);
    ExFreePoolWithTag(Ea, TM_INET_TAG);
    if (!NT_SUCCESS(Status))
    {
        Socket->Afd = NULL;
        return Status;
    }
    Status = ObReferenceObjectByHandle(Socket->Afd, 0, IoFileObjectType, KernelMode,
                                       (PVOID *)&Socket->FileObject, NULL);
    if (!NT_SUCCESS(Status))
    {
        Socket->FileObject = NULL;
    }
    return Status;
}

static
VOID
TmInetFree(
    _In_ PTM_INET_SOCKET Socket)
{
    if (Socket->Afd != NULL)
    {
        ZwClose(Socket->Afd);
    }
    TmInetWaitAndFree(&Socket->Connect);
    if (Socket->Linger == Socket->Disconnect)
    {
        Socket->Linger = NULL;
    }
    TmInetWaitAndFree(&Socket->Linger);
    TmInetWaitAndFree(&Socket->Disconnect);
    if (Socket->FileObject != NULL)
    {
        ObDereferenceObject(Socket->FileObject);
    }
    ExFreePoolWithTag(Socket, TM_INET_TAG);
}

static
VOID
NTAPI
TmInetCloseWorker(
    _In_ PVOID Context)
{
    PTM_INET_SOCKET Socket = Context;

    KeCancelTimer(&Socket->LingerTimer);
    KeFlushQueuedDpcs();
    TmInetFree(Socket);
}

static
VOID
NTAPI
TmInetLingerExpired(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Argument1,
    _In_opt_ PVOID Argument2)
{
    PTM_INET_SOCKET Socket = Context;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Argument1);
    UNREFERENCED_PARAMETER(Argument2);
    if (Socket != NULL && Socket->Linger != NULL)
    {
        IoCancelIrp(Socket->Linger->Irp);
    }
}

static
NTSTATUS
TmInetSetNonBlocking(
    _In_ PTM_INET_SOCKET Socket)
{
    AFD_INFO Info;

    RtlZeroMemory(&Info, sizeof(Info));
    Info.InformationClass = AFD_INFO_BLOCKING_MODE;
    Info.Information.Boolean = TRUE;
    return TmInetIoctl(Socket, IOCTL_AFD_SET_INFO, &Info, sizeof(Info), NULL, 0, NULL);
}

static
ULONG
TmInetAfdEvents(
    _In_ PTM_INET_SOCKET Socket)
{
    AFD_ENUM_NETWORK_EVENTS_INFO Info;

    RtlZeroMemory(&Info, sizeof(Info));
    if (!NT_SUCCESS(TmInetIoctl(Socket, IOCTL_AFD_ENUM_NETWORK_EVENTS, &Info, sizeof(Info), NULL, 0, NULL)))
    {
        return 0;
    }
    return Info.PollEvents;
}

static
LONG_PTR
TmInetCreate(
    _In_ ULONG Family,
    _In_ ULONG SocketType,
    _Out_ PTM_INET_SOCKET *Created)
{
    PTM_INET_SOCKET Socket;
    NTSTATUS Status;

    *Created = NULL;
    Socket = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Socket), TM_INET_TAG);
    if (Socket == NULL)
    {
        return -TM_ENOMEM;
    }
    RtlZeroMemory(Socket, sizeof(*Socket));
    ExInitializeFastMutex(&Socket->Lock);
    KeInitializeEvent(&Socket->OpLock, SynchronizationEvent, TRUE);
    KeInitializeTimer(&Socket->LingerTimer);
    KeInitializeDpc(&Socket->LingerDpc, TmInetLingerExpired, Socket);
    ExInitializeWorkItem(&Socket->CloseWork, TmInetCloseWorker, Socket);
    Socket->Family = Family;
    Socket->Type = SocketType;
    Socket->Protocol = (SocketType == TM_SOCK_STREAM) ? TM_IPPROTO_TCP : TM_IPPROTO_UDP;
    Socket->Ttl = 64;
    Socket->SndBuf = (SocketType == TM_SOCK_STREAM) ? 16384 : 212992;
    Socket->RcvBuf = (SocketType == TM_SOCK_STREAM) ? 131072 : 212992;
    Status = TmInetOpenEndpoint(Socket);
    if (NT_SUCCESS(Status) && SocketType == TM_SOCK_STREAM)
    {
        Status = TmInetSetNonBlocking(Socket);
    }
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: AFD endpoint for family %lu type %lu: 0x%lx\n", Family, SocketType, Status);
        TmInetFree(Socket);
        return (Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_OBJECT_PATH_NOT_FOUND)
               ? -TM_EAFNOSUPPORT : TmInetErrno(Status);
    }
    *Created = Socket;
    return 0;
}

static
VOID
TmInetCheckConnect(
    _In_ PTM_INET_SOCKET Socket)
{
    PTM_INET_REQUEST Request;
    NTSTATUS Status;

    ExAcquireFastMutex(&Socket->Lock);
    Request = Socket->Connect;
    if (Request == NULL || !TmInetRequestFinished(Request))
    {
        ExReleaseFastMutex(&Socket->Lock);
        return;
    }
    Socket->Connect = NULL;
    Socket->Connecting = FALSE;
    Status = Request->Status;
    if (NT_SUCCESS(Status))
    {
        Socket->Connected = TRUE;
        Socket->HasPeer = TRUE;
    }
    else
    {
        Socket->ConnectFailed = TRUE;
        Socket->Error = (Status == STATUS_CONNECTION_RESET || Status == STATUS_REMOTE_DISCONNECT ||
                         Status == STATUS_CONNECTION_ABORTED) ? TM_ECONNREFUSED : (LONG)-TmInetErrno(Status);
    }
    ExReleaseFastMutex(&Socket->Lock);
    TmInetRequestFree(Request);
}

static
LONG
TmInetTakeError(
    _In_ PTM_INET_SOCKET Socket)
{
    LONG Error;

    ExAcquireFastMutex(&Socket->Lock);
    Error = Socket->Error;
    Socket->Error = 0;
    ExReleaseFastMutex(&Socket->Lock);
    return Error;
}

static
VOID
TmInetMarkReset(
    _In_ PTM_INET_SOCKET Socket)
{
    ExAcquireFastMutex(&Socket->Lock);
    if (!Socket->ResetSeen)
    {
        Socket->ResetSeen = TRUE;
        Socket->Error = TM_ECONNRESET;
    }
    Socket->Dead = TRUE;
    ExReleaseFastMutex(&Socket->Lock);
}

VOID
TmLinuxInetFileClosed(
    _In_ PVOID Context)
{
    PTM_INET_SOCKET Socket = Context;
    PTM_INET_REQUEST Linger = NULL;
    AFD_DISCONNECT_INFO Info;
    LARGE_INTEGER Due;

    TmInetCheckConnect(Socket);
    if (Socket->Type == TM_SOCK_STREAM && Socket->Connected && !Socket->Dead)
    {
        if (Socket->Disconnect == NULL && !Socket->ShutWrite)
        {
            RtlZeroMemory(&Info, sizeof(Info));
            Info.DisconnectType = AFD_DISCONNECT_SEND;
            Info.Timeout.QuadPart = -1000000LL;
            TmInetStartAsync(Socket, IOCTL_AFD_DISCONNECT, &Info, sizeof(Info), &Socket->Disconnect);
        }
        Linger = Socket->Disconnect;
    }
    if (Linger != NULL)
    {
        Socket->Linger = Linger;
        Due.QuadPart = -10LL * 1000 * 1000 * TM_INET_LINGER_SECONDS;
        KeSetTimer(&Socket->LingerTimer, Due, &Socket->LingerDpc);
        if (InterlockedCompareExchange(&Linger->State, TM_INET_REQUEST_CLOSING, TM_INET_REQUEST_PENDING) ==
            TM_INET_REQUEST_PENDING)
        {
            return;
        }
        KeCancelTimer(&Socket->LingerTimer);
        KeFlushQueuedDpcs();
    }
    TmInetFree(Socket);
}

LONG_PTR
TmLinuxInetSocket(
    _In_ LONG Family,
    _In_ ULONG Type,
    _In_ LONG Protocol)
{
    PTM_INET_SOCKET Socket;
    PTMFS_FILE File;
    ULONG SocketType = Type & TM_SOCK_TYPE_MASK;
    LONG_PTR Result;

    if (Type & ~(TM_SOCK_TYPE_MASK | TM_O_NONBLOCK | TM_O_CLOEXEC))
    {
        return -TM_EINVAL;
    }
    if (SocketType == TM_SOCK_RAW)
    {
        TmInetLogOnce(0, "raw IP socket (users and jails are not implemented)", Protocol);
        return -TM_EPERM;
    }
    if (SocketType == TM_SOCK_STREAM)
    {
        if (Protocol != 0 && Protocol != TM_IPPROTO_TCP)
        {
            return -TM_EPROTONOSUPPORT;
        }
    }
    else if (SocketType == TM_SOCK_DGRAM)
    {
        if (Protocol != 0 && Protocol != TM_IPPROTO_UDP)
        {
            return -TM_EPROTONOSUPPORT;
        }
    }
    else
    {
        return -TM_ESOCKTNOSUPPORT;
    }

    Result = TmInetCreate((ULONG)Family, SocketType, &Socket);
    if (Result != 0)
    {
        return Result;
    }
    File = TmLinuxCreateSpecialFile(TM_SPECIAL_INET, Socket, Type, TMFS_FILE_SOCKET);
    if (File == NULL)
    {
        TmInetFree(Socket);
        return -TM_ENOMEM;
    }
    File->Inode->Mode = 0777;
    return TmLinuxInstallSpecialFile(File, Type);
}

PTM_INET_SOCKET
TmLinuxInetFromFd(
    _In_ LONG Fd,
    _Out_opt_ PTMFS_FILE *OutFile)
{
    PTMFS_FILE File = (Fd >= 0) ? TmfsGetFileFromFd((ULONG)Fd) : NULL;

    if (File == NULL || File->SpecialType != TM_SPECIAL_INET || File->SpecialContext == NULL)
    {
        return NULL;
    }
    if (OutFile != NULL)
    {
        *OutFile = File;
    }
    return File->SpecialContext;
}

static
LONG_PTR
TmInetBindAddress(
    _Inout_ PTM_INET_SOCKET Socket,
    _In_reads_(TM_INET_ADDR_MAX) const UCHAR *Address)
{
    UCHAR Buffer[sizeof(ULONG) + 64];
    PAFD_BIND_DATA Bind = (PAFD_BIND_DATA)Buffer;
    UCHAR Out[64];
    ULONG Size;
    ULONG_PTR AddressHandle = 0;
    NTSTATUS Status;

    Size = TmInetToTransport(Socket->Family, Address, (PUCHAR)&Bind->Address);
    Bind->ShareType = Socket->ReuseAddr ? AFD_SHARE_REUSE : AFD_SHARE_UNIQUE;
    Status = TmInetIoctl(Socket, IOCTL_AFD_BIND, Bind, FIELD_OFFSET(AFD_BIND_DATA, Address) + Size,
                         Out, sizeof(Out), &AddressHandle);
    /* AFD opens a handle to the TDI address object in the calling process's
     * handle table and returns it in the IOSB (MSAFD keeps it and closes it
     * in closesocket). We never use it; left open, it keeps the address
     * object, its port and any TCP listener alive until the process exits.
     * The bind runs in the caller's own system call, so the handle is in
     * this process's table. */
    if (NT_SUCCESS(Status) && AddressHandle != 0)
    {
        ZwClose((HANDLE)AddressHandle);
    }
    if (!NT_SUCCESS(Status))
    {
        return TmInetErrno(Status);
    }
    Socket->Bound = TRUE;
    return 0;
}

static
LONG_PTR
TmInetAutobind(
    _Inout_ PTM_INET_SOCKET Socket)
{
    UCHAR Any[TM_INET_ADDR_MAX];
    USHORT Family = (USHORT)Socket->Family;
    LONG_PTR Result = 0;

    TmInetOpLock(Socket);
    if (!Socket->Bound)
    {
        RtlZeroMemory(Any, sizeof(Any));
        RtlCopyMemory(Any, &Family, sizeof(Family));
        Result = TmInetBindAddress(Socket, Any);
    }
    TmInetOpUnlock(Socket);
    return Result;
}

LONG_PTR
TmLinuxInetBind(
    _In_ PTM_INET_SOCKET Socket,
    _In_ PVOID UserAddress,
    _In_ ULONG Length)
{
    UCHAR Address[TM_INET_ADDR_MAX];
    LONG_PTR Result;

    Result = TmInetCopyAddress(Socket, UserAddress, Length, Address);
    if (Result != 0)
    {
        return Result;
    }
    TmInetOpLock(Socket);
    Result = Socket->Bound ? -TM_EINVAL : TmInetBindAddress(Socket, Address);
    TmInetOpUnlock(Socket);
    return Result;
}

static
LONG_PTR
TmInetConnectResult(
    _In_ PTM_INET_SOCKET Socket)
{
    LONG Error;

    if (Socket->Connected)
    {
        return 0;
    }
    Error = TmInetTakeError(Socket);
    return Error ? -(LONG_PTR)Error : -TM_ECONNABORTED;
}

static
LONG_PTR
TmInetStreamConnect(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _In_reads_(TM_INET_ADDR_MAX) const UCHAR *Address)
{
    UCHAR Buffer[FIELD_OFFSET(AFD_CONNECT_INFO, RemoteAddress) + 64];
    PAFD_CONNECT_INFO Info = (PAFD_CONNECT_INFO)Buffer;
    BOOLEAN NonBlocking = (File->Flags & TM_O_NONBLOCK) != 0;
    PTM_INET_REQUEST Request;
    ULONG64 Deadline;
    LONG_PTR Result;
    NTSTATUS Status;
    ULONG Size;

    TmInetOpLock(Socket);
    TmInetCheckConnect(Socket);
    if (Socket->Listening || Socket->Connected)
    {
        TmInetOpUnlock(Socket);
        return -TM_EISCONN;
    }
    if (Socket->Connecting)
    {
        TmInetOpUnlock(Socket);
        if (NonBlocking)
        {
            return -TM_EALREADY;
        }
    }
    else
    {
        RtlZeroMemory(Buffer, sizeof(Buffer));
        Size = FIELD_OFFSET(AFD_CONNECT_INFO, RemoteAddress) +
               TmInetToTransport(Socket->Family, Address, (PUCHAR)&Info->RemoteAddress);
        ExAcquireFastMutex(&Socket->Lock);
        RtlCopyMemory(Socket->Peer, Address, TM_INET_ADDR_MAX);
        Socket->PeerLength = TmInetAddressSize(Socket->Family);
        Socket->Connecting = TRUE;
        Socket->ConnectFailed = FALSE;
        Socket->Error = 0;
        ExReleaseFastMutex(&Socket->Lock);
        Status = TmInetStartAsync(Socket, IOCTL_AFD_CONNECT, Buffer, Size, &Request);
        if (Request == NULL)
        {
            Socket->Connecting = FALSE;
            TmInetOpUnlock(Socket);
            return TmInetErrno(Status);
        }
        Socket->Bound = TRUE;
        ExAcquireFastMutex(&Socket->Lock);
        Socket->Connect = Request;
        ExReleaseFastMutex(&Socket->Lock);
        TmInetCheckConnect(Socket);
        TmInetOpUnlock(Socket);
        if (!Socket->Connecting)
        {
            return TmInetConnectResult(Socket);
        }
        if (NonBlocking)
        {
            return -TM_EINPROGRESS;
        }
    }

    Deadline = TmInetDeadline(Socket->SndTimeo);
    for (;;)
    {
        TmInetCheckConnect(Socket);
        if (!Socket->Connecting)
        {
            break;
        }
        Result = TmInetWait(Deadline);
        if (Result != 0)
        {
            return (Result == -TM_EAGAIN) ? -TM_EINPROGRESS : Result;
        }
    }
    return TmInetConnectResult(Socket);
}

LONG_PTR
TmLinuxInetConnect(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _In_ PVOID UserAddress,
    _In_ ULONG Length)
{
    UCHAR Address[TM_INET_ADDR_MAX];
    USHORT Family;
    LONG_PTR Result;

    if (Length >= sizeof(Family) && TmLinuxCopyFromUser(&Family, UserAddress, sizeof(Family), 1) == 0 &&
        Family == TM_AF_UNSPEC)
    {
        if (Socket->Type == TM_SOCK_STREAM)
        {
            TmInetLogOnce(7, "connect AF_UNSPEC on a TCP socket", 0);
            return -TM_EOPNOTSUPP;
        }
        ExAcquireFastMutex(&Socket->Lock);
        Socket->HasPeer = FALSE;
        ExReleaseFastMutex(&Socket->Lock);
        return 0;
    }
    Result = TmInetCopyAddress(Socket, UserAddress, Length, Address);
    if (Result != 0)
    {
        return Result;
    }
    if (Socket->Type == TM_SOCK_STREAM)
    {
        return TmInetStreamConnect(File, Socket, Address);
    }
    Result = TmInetAutobind(Socket);
    if (Result != 0)
    {
        return Result;
    }
    ExAcquireFastMutex(&Socket->Lock);
    RtlCopyMemory(Socket->Peer, Address, sizeof(Address));
    Socket->PeerLength = TmInetAddressSize(Socket->Family);
    Socket->HasPeer = TRUE;
    ExReleaseFastMutex(&Socket->Lock);
    return 0;
}

LONG_PTR
TmLinuxInetGetName(
    _In_ PTM_INET_SOCKET Socket,
    _In_ PVOID UserAddress,
    _In_ PVOID UserLength,
    _In_ BOOLEAN Peer)
{
    UCHAR Address[TM_INET_ADDR_MAX], Out[64];
    USHORT Family = (USHORT)Socket->Family;
    ULONG_PTR Returned;
    ULONG Size = TmInetAddressSize(Socket->Family);
    NTSTATUS Status;

    TmInetCheckConnect(Socket);
    if (Peer)
    {
        ExAcquireFastMutex(&Socket->Lock);
        if (!Socket->HasPeer || (Socket->Type == TM_SOCK_STREAM && !Socket->Connected))
        {
            ExReleaseFastMutex(&Socket->Lock);
            return -TM_ENOTCONN;
        }
        RtlCopyMemory(Address, Socket->Peer, sizeof(Address));
        ExReleaseFastMutex(&Socket->Lock);
        return TmInetPutAddress(UserAddress, UserLength, Address, Size);
    }
    RtlZeroMemory(Address, sizeof(Address));
    RtlCopyMemory(Address, &Family, sizeof(Family));
    if (Socket->Bound)
    {
        RtlZeroMemory(Out, sizeof(Out));
        Status = TmInetIoctl(Socket, IOCTL_AFD_GET_SOCK_NAME, NULL, 0, Out, sizeof(Out), &Returned);
        if (NT_SUCCESS(Status))
        {
            PTRANSPORT_ADDRESS Transport = &((PTDI_ADDRESS_INFO)Out)->Address;

            TmInetFromWindowsSockaddr(Socket->Family, (PUCHAR)&Transport->Address[0].AddressType,
                                      Transport->Address[0].AddressLength + sizeof(USHORT), Address);
        }
    }
    return TmInetPutAddress(UserAddress, UserLength, Address, Size);
}

static
LONG_PTR
TmInetSendDatagram(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _In_reads_bytes_(Length) PUCHAR Data,
    _In_ ULONG Length,
    _In_ ULONG Flags,
    _In_opt_ const UCHAR *Destination)
{
    UCHAR Address[TM_INET_ADDR_MAX], Transport[64];
    AFD_SEND_INFO_UDP Send;
    AFD_WSABUF Buffer;
    ULONG64 Deadline = TmInetDeadline(Socket->SndTimeo);
    LONG_PTR Result;
    NTSTATUS Status;

    if (Length > TM_INET_DGRAM_MAX)
    {
        return -TM_EMSGSIZE;
    }
    ExAcquireFastMutex(&Socket->Lock);
    if (Socket->ShutWrite)
    {
        ExReleaseFastMutex(&Socket->Lock);
        return -TM_EPIPE;
    }
    if (Destination == NULL)
    {
        if (!Socket->HasPeer)
        {
            ExReleaseFastMutex(&Socket->Lock);
            return -TM_EDESTADDRREQ;
        }
        RtlCopyMemory(Address, Socket->Peer, sizeof(Address));
    }
    else
    {
        RtlCopyMemory(Address, Destination, sizeof(Address));
    }
    ExReleaseFastMutex(&Socket->Lock);
    Result = TmInetAutobind(Socket);
    if (Result != 0)
    {
        return Result;
    }

    TmInetToTransport(Socket->Family, Address, Transport);
    Buffer.buf = (PCHAR)Data;
    Buffer.len = Length;
    for (;;)
    {
        RtlZeroMemory(&Send, sizeof(Send));
        Send.BufferArray = &Buffer;
        Send.BufferCount = 1;
        Send.AfdFlags = AFD_IMMEDIATE;
        Send.TdiConnection.RemoteAddress = Transport;
        Send.TdiConnection.RemoteAddressLength = sizeof(Transport);
        Status = TmInetIoctl(Socket, IOCTL_AFD_SEND_DATAGRAM, &Send, sizeof(Send), NULL, 0, NULL);
        if (Status != STATUS_CANT_WAIT)
        {
            break;
        }
        if ((File->Flags & TM_O_NONBLOCK) || (Flags & TM_MSG_DONTWAIT))
        {
            return -TM_EAGAIN;
        }
        Result = TmInetWait(Deadline);
        if (Result != 0)
        {
            return Result;
        }
    }
    if (!NT_SUCCESS(Status))
    {
        return TmInetErrno(Status);
    }
    return (LONG_PTR)Length;
}

static
LONG_PTR
TmInetReceiveDatagram(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _Out_writes_bytes_(Length) PUCHAR Data,
    _In_ ULONG Length,
    _In_ ULONG Flags,
    _Out_writes_opt_(TM_INET_ADDR_MAX) PUCHAR From,
    _Out_opt_ PULONG FromSize,
    _Out_opt_ PULONG MsgFlags)
{
    UCHAR WindowsFrom[TM_INET_ADDR_MAX], Address[TM_INET_ADDR_MAX];
    LONG WindowsFromLength;
    AFD_RECV_INFO_UDP Receive;
    AFD_WSABUF Buffer;
    ULONG64 Deadline = TmInetDeadline(Socket->RcvTimeo);
    ULONG_PTR Received;
    LONG_PTR Result;
    NTSTATUS Status;
    PUCHAR Bounce = NULL;
    ULONG BounceSize = 0;

    Result = TmInetAutobind(Socket);
    if (Result != 0)
    {
        return Result;
    }
    if (Flags & TM_MSG_TRUNC)
    {
        BounceSize = TM_INET_DGRAM_MAX;
        Bounce = ExAllocatePoolWithTag(PagedPool, BounceSize, TM_INET_TAG);
        if (Bounce == NULL)
        {
            return -TM_ENOMEM;
        }
    }
    for (;;)
    {
        if (Socket->ShutRead)
        {
            Result = 0;
            break;
        }
        RtlZeroMemory(&Receive, sizeof(Receive));
        Buffer.buf = (PCHAR)(Bounce ? Bounce : Data);
        Buffer.len = Bounce ? BounceSize : Length;
        WindowsFromLength = sizeof(WindowsFrom);
        Receive.BufferArray = &Buffer;
        Receive.BufferCount = 1;
        Receive.AfdFlags = AFD_IMMEDIATE;
        Receive.TdiFlags = TDI_RECEIVE_NORMAL | ((Flags & TM_MSG_PEEK) ? TDI_RECEIVE_PEEK : 0);
        Receive.Address = WindowsFrom;
        Receive.AddressLength = &WindowsFromLength;
        Status = TmInetIoctl(Socket, IOCTL_AFD_RECV_DATAGRAM, &Receive, sizeof(Receive), NULL, 0, &Received);
        if (Status == STATUS_CANT_WAIT)
        {
            if ((File->Flags & TM_O_NONBLOCK) || (Flags & TM_MSG_DONTWAIT))
            {
                Result = -TM_EAGAIN;
                break;
            }
            Result = TmInetWait(Deadline);
            if (Result != 0)
            {
                break;
            }
            continue;
        }
        if (!NT_SUCCESS(Status) && Status != STATUS_BUFFER_OVERFLOW && Status != STATUS_RECEIVE_PARTIAL)
        {
            Result = TmInetErrno(Status);
            break;
        }
        TmInetFromWindowsSockaddr(Socket->Family, WindowsFrom, (ULONG)WindowsFromLength, Address);
        if (Socket->HasPeer &&
            !RtlEqualMemory(Address + 2, Socket->Peer + 2, (Socket->Family == TM_AF_INET6) ? 22 : 6) &&
            !(Flags & TM_MSG_PEEK))
        {
            continue;
        }
        if (Status == STATUS_BUFFER_OVERFLOW || Status == STATUS_RECEIVE_PARTIAL ||
            (Bounce != NULL && Received > Length))
        {
            if (MsgFlags != NULL)
            {
                *MsgFlags |= TM_MSG_TRUNC;
            }
        }
        if (Bounce != NULL)
        {
            RtlCopyMemory(Data, Bounce, min((ULONG)Received, Length));
            Result = (LONG_PTR)Received;
        }
        else
        {
            Result = (LONG_PTR)min((ULONG)Received, Length);
        }
        if (From != NULL)
        {
            RtlCopyMemory(From, Address, TM_INET_ADDR_MAX);
            *FromSize = TmInetAddressSize(Socket->Family);
        }
        break;
    }
    if (Bounce != NULL)
    {
        ExFreePoolWithTag(Bounce, TM_INET_TAG);
    }
    return Result;
}

static
LONG_PTR
TmInetStreamReady(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _In_ ULONG Flags,
    _In_ BOOLEAN Sending)
{
    BOOLEAN NonBlocking = (File->Flags & TM_O_NONBLOCK) || (Flags & TM_MSG_DONTWAIT);
    LONG Error;
    LONG_PTR Result;

    for (;;)
    {
        TmInetCheckConnect(Socket);
        if (!Socket->Connecting)
        {
            break;
        }
        if (NonBlocking)
        {
            return -TM_EAGAIN;
        }
        Result = TmInetWait(0);
        if (Result != 0)
        {
            return Result;
        }
    }
    Error = TmInetTakeError(Socket);
    if (Error != 0)
    {
        return -(LONG_PTR)Error;
    }
    if (Sending)
    {
        return (!Socket->Connected || Socket->Dead || Socket->ShutWrite) ? -TM_EPIPE : 0;
    }
    if (Socket->Listening || (!Socket->Connected && !Socket->ConnectFailed))
    {
        return -TM_ENOTCONN;
    }
    return (!Socket->Connected || Socket->Dead) ? 1 : 0;
}

static
LONG_PTR
TmInetStreamSend(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _In_reads_bytes_(Length) PUCHAR Data,
    _In_ ULONG Length,
    _In_ ULONG Flags)
{
    BOOLEAN NonBlocking = (File->Flags & TM_O_NONBLOCK) || (Flags & TM_MSG_DONTWAIT);
    ULONG64 Deadline = TmInetDeadline(Socket->SndTimeo);
    AFD_SEND_INFO Send;
    AFD_WSABUF Buffer;
    ULONG_PTR Sent;
    ULONG Done = 0;
    LONG_PTR Result;
    NTSTATUS Status;

    Result = TmInetStreamReady(File, Socket, Flags, TRUE);
    if (Result != 0)
    {
        return Result;
    }
    while (Done < Length)
    {
        Buffer.buf = (PCHAR)(Data + Done);
        Buffer.len = Length - Done;
        RtlZeroMemory(&Send, sizeof(Send));
        Send.BufferArray = &Buffer;
        Send.BufferCount = 1;
        Send.AfdFlags = AFD_IMMEDIATE;
        Status = TmInetIoctl(Socket, IOCTL_AFD_SEND, &Send, sizeof(Send), NULL, 0, &Sent);
        if (Status == STATUS_CANT_WAIT || (NT_SUCCESS(Status) && Sent == 0))
        {
            if (NonBlocking)
            {
                return Done ? (LONG_PTR)Done : -TM_EAGAIN;
            }
            Result = TmInetWait(Deadline);
            if (Result != 0)
            {
                return Done ? (LONG_PTR)Done : Result;
            }
            continue;
        }
        if (!NT_SUCCESS(Status))
        {
            if (Done != 0)
            {
                return (LONG_PTR)Done;
            }
            if (Status == STATUS_CONNECTION_RESET || Status == STATUS_CONNECTION_ABORTED)
            {
                TmInetMarkReset(Socket);
                Result = TmInetTakeError(Socket);
                return Result ? -Result : -TM_EPIPE;
            }
            if (Status == STATUS_INVALID_CONNECTION || Status == STATUS_FILE_CLOSED ||
                Status == STATUS_LOCAL_DISCONNECT || Status == STATUS_REMOTE_DISCONNECT)
            {
                ExAcquireFastMutex(&Socket->Lock);
                Socket->Dead = TRUE;
                ExReleaseFastMutex(&Socket->Lock);
                return -TM_EPIPE;
            }
            return TmInetErrno(Status);
        }
        Done += (ULONG)Sent;
    }
    return (LONG_PTR)Done;
}

static
LONG_PTR
TmInetStreamReceive(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _Out_writes_bytes_(Length) PUCHAR Data,
    _In_ ULONG Length,
    _In_ ULONG Flags)
{
    BOOLEAN NonBlocking = (File->Flags & TM_O_NONBLOCK) || (Flags & TM_MSG_DONTWAIT);
    BOOLEAN WaitAll = (Flags & TM_MSG_WAITALL) && !(Flags & TM_MSG_PEEK);
    ULONG64 Deadline = TmInetDeadline(Socket->RcvTimeo);
    AFD_RECV_INFO Receive;
    AFD_WSABUF Buffer;
    ULONG_PTR Received;
    ULONG Done = 0;
    LONG_PTR Result;
    NTSTATUS Status;

    Result = TmInetStreamReady(File, Socket, Flags, FALSE);
    if (Result != 0)
    {
        return (Result == 1) ? 0 : Result;
    }
    if (Length == 0)
    {
        return 0;
    }
    for (;;)
    {
        Buffer.buf = (PCHAR)(Data + Done);
        Buffer.len = Length - Done;
        RtlZeroMemory(&Receive, sizeof(Receive));
        Receive.BufferArray = &Buffer;
        Receive.BufferCount = 1;
        Receive.AfdFlags = AFD_IMMEDIATE;
        Receive.TdiFlags = TDI_RECEIVE_NORMAL | ((Flags & TM_MSG_PEEK) ? TDI_RECEIVE_PEEK : 0);
        Status = TmInetIoctl(Socket, IOCTL_AFD_RECV, &Receive, sizeof(Receive), NULL, 0, &Received);
        if (Status == STATUS_CANT_WAIT)
        {
            if (Done != 0 && !WaitAll)
            {
                return (LONG_PTR)Done;
            }
            if (NonBlocking)
            {
                return Done ? (LONG_PTR)Done : -TM_EAGAIN;
            }
            Result = TmInetWait(Deadline);
            if (Result != 0)
            {
                return Done ? (LONG_PTR)Done : Result;
            }
            continue;
        }
        if (!NT_SUCCESS(Status))
        {
            if (Done != 0)
            {
                return (LONG_PTR)Done;
            }
            if (Status == STATUS_CONNECTION_RESET || Status == STATUS_CONNECTION_ABORTED ||
                Status == STATUS_REMOTE_DISCONNECT)
            {
                TmInetMarkReset(Socket);
                Result = TmInetTakeError(Socket);
                return Result ? -Result : 0;
            }
            return TmInetErrno(Status);
        }
        if (Received == 0)
        {
            return (LONG_PTR)Done;
        }
        Done += (ULONG)Received;
        if (!WaitAll || Done >= Length)
        {
            return (LONG_PTR)Done;
        }
    }
}

static
LONG_PTR
TmInetSend(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _In_reads_bytes_(Length) PUCHAR Data,
    _In_ ULONG Length,
    _In_ ULONG Flags,
    _In_opt_ const UCHAR *Destination)
{
    if (Socket->Type == TM_SOCK_STREAM)
    {
        return TmInetStreamSend(File, Socket, Data, Length, Flags);
    }
    return TmInetSendDatagram(File, Socket, Data, Length, Flags, Destination);
}

static
LONG_PTR
TmInetReceive(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _Out_writes_bytes_(Length) PUCHAR Data,
    _In_ ULONG Length,
    _In_ ULONG Flags,
    _Out_writes_opt_(TM_INET_ADDR_MAX) PUCHAR From,
    _Out_opt_ PULONG FromSize,
    _Out_opt_ PULONG MsgFlags)
{
    if (MsgFlags != NULL)
    {
        *MsgFlags = 0;
    }
    if (FromSize != NULL)
    {
        *FromSize = 0;
    }
    if (Socket->Type == TM_SOCK_STREAM)
    {
        return TmInetStreamReceive(File, Socket, Data, Length, Flags);
    }
    return TmInetReceiveDatagram(File, Socket, Data, Length, Flags, From, FromSize, MsgFlags);
}

static
ULONG
TmInetSendLimit(
    _In_ PTM_INET_SOCKET Socket)
{
    return (Socket->Type == TM_SOCK_STREAM) ? TM_INET_STREAM_MAX : TM_INET_DGRAM_MAX;
}

static
ULONG
TmInetReceiveLimit(
    _In_ PTM_INET_SOCKET Socket)
{
    return (Socket->Type == TM_SOCK_STREAM) ? TM_INET_RECV_MAX : TM_INET_DGRAM_MAX;
}

LONG_PTR
TmLinuxInetSendTo(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ ULONG Flags,
    _In_opt_ PVOID UserAddress,
    _In_ ULONG AddressLength)
{
    UCHAR Address[TM_INET_ADDR_MAX];
    BOOLEAN HasAddress = (UserAddress != NULL && AddressLength != 0 && Socket->Type != TM_SOCK_STREAM);
    PUCHAR Data;
    LONG_PTR Result;

    if (Flags & TM_MSG_OOB)
    {
        return -TM_EOPNOTSUPP;
    }
    if (HasAddress)
    {
        Result = TmInetCopyAddress(Socket, UserAddress, AddressLength, Address);
        if (Result != 0)
        {
            return Result;
        }
    }
    if (Length > TmInetSendLimit(Socket))
    {
        if (Socket->Type != TM_SOCK_STREAM)
        {
            return -TM_EMSGSIZE;
        }
        Length = TmInetSendLimit(Socket);
    }
    Data = ExAllocatePoolWithTag(PagedPool, max(Length, 1), TM_INET_TAG);
    if (Data == NULL)
    {
        return -TM_ENOMEM;
    }
    if (Length != 0 && TmLinuxCopyFromUser(Data, UserBuffer, Length, 1) != 0)
    {
        ExFreePoolWithTag(Data, TM_INET_TAG);
        return -TM_EFAULT;
    }
    Result = TmInetSend(File, Socket, Data, (ULONG)Length, Flags, HasAddress ? Address : NULL);
    ExFreePoolWithTag(Data, TM_INET_TAG);
    return Result;
}

LONG_PTR
TmLinuxInetRecvFrom(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _Out_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ ULONG Flags,
    _Out_opt_ PVOID UserAddress,
    _Inout_opt_ PVOID UserAddressLength,
    _Out_opt_ PULONG MsgFlags)
{
    UCHAR From[TM_INET_ADDR_MAX];
    ULONG FromSize = 0, Copy;
    PUCHAR Data;
    LONG_PTR Result, Put;

    if (Flags & TM_MSG_OOB)
    {
        return -TM_EOPNOTSUPP;
    }
    if (Length > TmInetReceiveLimit(Socket))
    {
        Length = TmInetReceiveLimit(Socket);
    }
    Data = ExAllocatePoolWithTag(PagedPool, max(Length, 1), TM_INET_TAG);
    if (Data == NULL)
    {
        return -TM_ENOMEM;
    }
    Result = TmInetReceive(File, Socket, Data, (ULONG)Length, Flags, From, &FromSize, MsgFlags);
    if (Result >= 0)
    {
        Copy = (ULONG)min((ULONG64)Result, (ULONG64)Length);
        if (Copy != 0 && TmLinuxCopyToUser(UserBuffer, Data, Copy, 1) != 0)
        {
            Result = -TM_EFAULT;
        }
        else if (FromSize != 0 || Socket->Type == TM_SOCK_STREAM)
        {
            Put = TmInetPutAddress(UserAddress, UserAddressLength, From, FromSize);
            if (Put != 0)
            {
                Result = Put;
            }
        }
    }
    ExFreePoolWithTag(Data, TM_INET_TAG);
    return Result;
}

LONG_PTR
TmLinuxInetReadWrite(
    _In_ PTMFS_FILE File,
    _In_ PVOID UserBuffer,
    _In_ SIZE_T Length,
    _In_ BOOLEAN IsWrite)
{
    PTM_INET_SOCKET Socket = File->SpecialContext;

    if (IsWrite)
    {
        return TmLinuxInetSendTo(File, Socket, UserBuffer, Length, 0, NULL, 0);
    }
    return TmLinuxInetRecvFrom(File, Socket, UserBuffer, Length, 0, NULL, NULL, NULL);
}

static
LONG_PTR
TmInetCopyIov(
    _In_ PVOID UserIov,
    _In_ ULONG64 Count,
    _In_ ULONG Limit,
    _In_ BOOLEAN Stream,
    _Outptr_ PUCHAR *Data,
    _Out_ PULONG Total,
    _In_ BOOLEAN Gather)
{
    ULONG64 (*Iov)[2];
    ULONG64 Sum = 0, i, Done = 0, Chunk;

    *Data = NULL;
    *Total = 0;
    if (Count > 1024)
    {
        return -TM_EMSGSIZE;
    }
    Iov = ExAllocatePoolWithTag(PagedPool, (SIZE_T)max(Count, 1) * 16, TM_INET_TAG);
    if (Iov == NULL)
    {
        return -TM_ENOMEM;
    }
    if (Count != 0 && TmLinuxCopyFromUser(Iov, UserIov, (SIZE_T)Count * 16, 1) != 0)
    {
        ExFreePoolWithTag(Iov, TM_INET_TAG);
        return -TM_EFAULT;
    }
    for (i = 0; i < Count; i++)
    {
        if ((LONG64)Iov[i][1] < 0)
        {
            ExFreePoolWithTag(Iov, TM_INET_TAG);
            return -TM_EINVAL;
        }
        Sum += Iov[i][1];
    }
    if (Sum > Limit)
    {
        if (Gather && !Stream)
        {
            ExFreePoolWithTag(Iov, TM_INET_TAG);
            return -TM_EMSGSIZE;
        }
        Sum = Limit;
    }
    *Data = ExAllocatePoolWithTag(PagedPool, (SIZE_T)max(Sum, 1), TM_INET_TAG);
    if (*Data == NULL)
    {
        ExFreePoolWithTag(Iov, TM_INET_TAG);
        return -TM_ENOMEM;
    }
    if (Gather)
    {
        for (i = 0; i < Count && Done < Sum; i++)
        {
            Chunk = min(Iov[i][1], Sum - Done);
            if (Chunk != 0 &&
                TmLinuxCopyFromUser(*Data + Done, (PVOID)(ULONG_PTR)Iov[i][0], (SIZE_T)Chunk, 1) != 0)
            {
                ExFreePoolWithTag(*Data, TM_INET_TAG);
                ExFreePoolWithTag(Iov, TM_INET_TAG);
                *Data = NULL;
                return -TM_EFAULT;
            }
            Done += Chunk;
        }
    }
    ExFreePoolWithTag(Iov, TM_INET_TAG);
    *Total = (ULONG)Sum;
    return 0;
}

static
LONG_PTR
TmInetScatter(
    _In_ PVOID UserIov,
    _In_ ULONG64 Count,
    _In_reads_bytes_(Length) PUCHAR Data,
    _In_ ULONG Length)
{
    ULONG64 Iov[2], i;
    ULONG Done = 0;

    for (i = 0; i < Count && Done < Length; i++)
    {
        ULONG Chunk;

        if (TmLinuxCopyFromUser(Iov, (PUCHAR)UserIov + i * 16, 16, 1) != 0)
        {
            return -TM_EFAULT;
        }
        Chunk = (ULONG)min(Iov[1], (ULONG64)(Length - Done));
        if (Chunk != 0 && TmLinuxCopyToUser((PVOID)(ULONG_PTR)Iov[0], Data + Done, Chunk, 1) != 0)
        {
            return -TM_EFAULT;
        }
        Done += Chunk;
    }
    return 0;
}

LONG_PTR
TmLinuxInetReadvWritev(
    _In_ PTMFS_FILE File,
    _In_ PVOID UserIov,
    _In_ ULONG Count,
    _In_ BOOLEAN IsWrite)
{
    PTM_INET_SOCKET Socket = File->SpecialContext;
    BOOLEAN Stream = (Socket->Type == TM_SOCK_STREAM);
    PUCHAR Data;
    ULONG Total;
    LONG_PTR Result;

    Result = TmInetCopyIov(UserIov, Count, IsWrite ? TmInetSendLimit(Socket) : TmInetReceiveLimit(Socket),
                           Stream, &Data, &Total, IsWrite);
    if (Result != 0)
    {
        return Result;
    }
    if (IsWrite)
    {
        Result = TmInetSend(File, Socket, Data, Total, 0, NULL);
    }
    else
    {
        Result = TmInetReceive(File, Socket, Data, Total, 0, NULL, NULL, NULL);
        if (Result > 0)
        {
            LONG_PTR Copy = TmInetScatter(UserIov, Count, Data, (ULONG)min((ULONG64)Result, Total));

            if (Copy != 0)
            {
                Result = Copy;
            }
        }
    }
    ExFreePoolWithTag(Data, TM_INET_TAG);
    return Result;
}

LONG_PTR
TmLinuxInetSendmsg(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _In_ PVOID UserMsg,
    _In_ ULONG Flags)
{
    UCHAR Header[56], Address[TM_INET_ADDR_MAX];
    BOOLEAN HasAddress;
    PVOID Name;
    ULONG NameLength, Total;
    PUCHAR Data;
    LONG_PTR Result;

    if (TmLinuxCopyFromUser(Header, UserMsg, sizeof(Header), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Flags & TM_MSG_OOB)
    {
        return -TM_EOPNOTSUPP;
    }
    Name = *(PVOID *)Header;
    NameLength = *(PULONG)(Header + 8);
    HasAddress = (Name != NULL && NameLength != 0 && Socket->Type != TM_SOCK_STREAM);
    if (HasAddress)
    {
        Result = TmInetCopyAddress(Socket, Name, NameLength, Address);
        if (Result != 0)
        {
            return Result;
        }
    }
    if (*(PULONG64)(Header + 40) != 0)
    {
        TmInetLogOnce(2, "sendmsg control data on an IP socket", (LONG64)*(PULONG64)(Header + 40));
        return -TM_EINVAL;
    }
    Result = TmInetCopyIov(*(PVOID *)(Header + 16), *(PULONG64)(Header + 24), TmInetSendLimit(Socket),
                           Socket->Type == TM_SOCK_STREAM, &Data, &Total, TRUE);
    if (Result != 0)
    {
        return Result;
    }
    Result = TmInetSend(File, Socket, Data, Total, Flags, HasAddress ? Address : NULL);
    ExFreePoolWithTag(Data, TM_INET_TAG);
    return Result;
}

LONG_PTR
TmLinuxInetRecvmsg(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _Inout_ PVOID UserMsg,
    _In_ ULONG Flags)
{
    UCHAR Header[56], From[TM_INET_ADDR_MAX];
    ULONG FromSize = 0, Total, MsgFlags = 0;
    ULONG64 Zero = 0;
    PUCHAR Data;
    LONG_PTR Result, Copy;

    if (TmLinuxCopyFromUser(Header, UserMsg, sizeof(Header), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Flags & TM_MSG_OOB)
    {
        return -TM_EOPNOTSUPP;
    }
    Result = TmInetCopyIov(*(PVOID *)(Header + 16), *(PULONG64)(Header + 24), TmInetReceiveLimit(Socket),
                           Socket->Type == TM_SOCK_STREAM, &Data, &Total, FALSE);
    if (Result != 0)
    {
        return Result;
    }
    Result = TmInetReceive(File, Socket, Data, Total, Flags, From, &FromSize, &MsgFlags);
    if (Result >= 0)
    {
        Copy = TmInetScatter(*(PVOID *)(Header + 16), *(PULONG64)(Header + 24), Data,
                             (ULONG)min((ULONG64)Result, Total));
        if (Copy == 0 && *(PVOID *)Header != NULL)
        {
            ULONG NameLength = *(PULONG)(Header + 8);

            if ((FromSize != 0 && TmLinuxCopyToUser(*(PVOID *)Header, From, min(NameLength, FromSize), 1) != 0) ||
                TmLinuxCopyToUser((PUCHAR)UserMsg + 8, &FromSize, sizeof(FromSize), 1) != 0)
            {
                Copy = -TM_EFAULT;
            }
        }
        if (Copy == 0 && (TmLinuxCopyToUser((PUCHAR)UserMsg + 40, &Zero, sizeof(Zero), 1) != 0 ||
                          TmLinuxCopyToUser((PUCHAR)UserMsg + 48, &MsgFlags, sizeof(MsgFlags), 1) != 0))
        {
            Copy = -TM_EFAULT;
        }
        if (Copy != 0)
        {
            Result = Copy;
        }
    }
    ExFreePoolWithTag(Data, TM_INET_TAG);
    return Result;
}

static
LONG_PTR
TmInetStreamShutdown(
    _In_ PTM_INET_SOCKET Socket,
    _In_ LONG How)
{
    AFD_DISCONNECT_INFO Info;
    PTM_INET_REQUEST Request;
    NTSTATUS Status;

    TmInetCheckConnect(Socket);
    if (!Socket->Connected)
    {
        return -TM_ENOTCONN;
    }
    TmInetOpLock(Socket);
    RtlZeroMemory(&Info, sizeof(Info));
    Info.Timeout.QuadPart = -1000000LL;
    if (How != 1 && !Socket->ShutRead)
    {
        Info.DisconnectType = AFD_DISCONNECT_RECV;
        Status = TmInetIoctl(Socket, IOCTL_AFD_DISCONNECT, &Info, sizeof(Info), NULL, 0, NULL);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("TMABI LINUX: shutdown(SHUT_RD) on a TCP socket: 0x%lx\n", Status);
        }
        Socket->ShutRead = TRUE;
    }
    if (How != 0 && !Socket->ShutWrite)
    {
        if (!Socket->Dead && Socket->Disconnect == NULL)
        {
            Info.DisconnectType = AFD_DISCONNECT_SEND;
            Status = TmInetStartAsync(Socket, IOCTL_AFD_DISCONNECT, &Info, sizeof(Info), &Request);
            if (Request == NULL)
            {
                TmInetOpUnlock(Socket);
                return TmInetErrno(Status);
            }
            Socket->Disconnect = Request;
        }
        Socket->ShutWrite = TRUE;
    }
    TmInetOpUnlock(Socket);
    return 0;
}

LONG_PTR
TmLinuxInetShutdown(
    _In_ PTM_INET_SOCKET Socket,
    _In_ LONG How)
{
    if (How < 0 || How > 2)
    {
        return -TM_EINVAL;
    }
    if (Socket->Type == TM_SOCK_STREAM)
    {
        return TmInetStreamShutdown(Socket, How);
    }
    ExAcquireFastMutex(&Socket->Lock);
    if (!Socket->HasPeer)
    {
        ExReleaseFastMutex(&Socket->Lock);
        return -TM_ENOTCONN;
    }
    if (How != 1)
    {
        Socket->ShutRead = TRUE;
    }
    if (How != 0)
    {
        Socket->ShutWrite = TRUE;
    }
    ExReleaseFastMutex(&Socket->Lock);
    return 0;
}

static
ULONG
TmInetStreamPollEvents(
    _In_ PTM_INET_SOCKET Socket)
{
    ULONG Events = 0, Afd;
    BOOLEAN ReceiveShut;

    TmInetCheckConnect(Socket);
    if (Socket->Listening)
    {
        return (TmInetAfdEvents(Socket) & AFD_EVENT_ACCEPT) ? TM_POLLIN : 0;
    }
    if (Socket->Connecting)
    {
        return 0;
    }
    if (!Socket->Connected)
    {
        if (Socket->ConnectFailed)
        {
            return (Socket->Error ? TM_POLLERR : 0) | TM_POLLIN | TM_POLLOUT | TM_POLLHUP | TM_POLLRDHUP;
        }
        return TM_POLLOUT | TM_POLLHUP;
    }
    Afd = Socket->Dead ? 0 : TmInetAfdEvents(Socket);
    if (Afd & AFD_EVENT_ABORT)
    {
        TmInetMarkReset(Socket);
    }
    if (Socket->Error != 0)
    {
        Events |= TM_POLLERR;
    }
    if (Socket->Dead)
    {
        return Events | TM_POLLIN | TM_POLLOUT | TM_POLLHUP | TM_POLLRDHUP;
    }
    ReceiveShut = Socket->ShutRead || (Afd & (AFD_EVENT_DISCONNECT | AFD_EVENT_CLOSE)) != 0;
    if ((Afd & AFD_EVENT_RECEIVE) || ReceiveShut)
    {
        Events |= TM_POLLIN;
    }
    if (ReceiveShut)
    {
        Events |= TM_POLLRDHUP;
    }
    if (Socket->ShutWrite || (Afd & AFD_EVENT_SEND))
    {
        Events |= TM_POLLOUT;
    }
    if (Socket->ShutWrite && ReceiveShut)
    {
        Events |= TM_POLLHUP;
    }
    return Events;
}

ULONG
TmLinuxInetPollEvents(
    _In_ PTMFS_FILE File)
{
    PTM_INET_SOCKET Socket = File->SpecialContext;
    ULONG Events = TM_POLLOUT;

    if (Socket == NULL)
    {
        return TM_POLLHUP;
    }
    if (Socket->Type == TM_SOCK_STREAM)
    {
        return TmInetStreamPollEvents(Socket);
    }
    if (Socket->ShutRead)
    {
        Events |= TM_POLLIN | TM_POLLRDHUP;
    }
    if (Socket->Bound && (TmInetAfdEvents(Socket) & AFD_EVENT_RECEIVE))
    {
        Events |= TM_POLLIN;
    }
    return Events;
}

LONG_PTR
TmLinuxInetIoctl(
    _In_ PTMFS_FILE File,
    _In_ ULONG Request,
    _In_ PVOID UserArgument)
{
    PTM_INET_SOCKET Socket = File->SpecialContext;
    LONG Value = 0;

    if (Request != TM_FIONREAD)
    {
        return -25;
    }
    if (Socket->Listening)
    {
        return -TM_EINVAL;
    }
    if (TmLinuxInetPollEvents(File) & TM_POLLIN)
    {
        PUCHAR Bounce = ExAllocatePoolWithTag(PagedPool, TM_INET_DGRAM_MAX, TM_INET_TAG);
        AFD_WSABUF Buffer;
        ULONG_PTR Received = 0;

        if (Bounce != NULL)
        {
            Buffer.buf = (PCHAR)Bounce;
            Buffer.len = TM_INET_DGRAM_MAX;
            if (Socket->Type == TM_SOCK_STREAM)
            {
                AFD_RECV_INFO Receive;

                RtlZeroMemory(&Receive, sizeof(Receive));
                Receive.BufferArray = &Buffer;
                Receive.BufferCount = 1;
                Receive.AfdFlags = AFD_IMMEDIATE;
                Receive.TdiFlags = TDI_RECEIVE_NORMAL | TDI_RECEIVE_PEEK;
                if (NT_SUCCESS(TmInetIoctl(Socket, IOCTL_AFD_RECV, &Receive, sizeof(Receive), NULL, 0, &Received)))
                {
                    Value = (LONG)Received;
                }
            }
            else
            {
                AFD_RECV_INFO_UDP Receive;
                UCHAR From[TM_INET_ADDR_MAX];
                LONG FromLength = sizeof(From);

                RtlZeroMemory(&Receive, sizeof(Receive));
                Receive.BufferArray = &Buffer;
                Receive.BufferCount = 1;
                Receive.AfdFlags = AFD_IMMEDIATE;
                Receive.TdiFlags = TDI_RECEIVE_NORMAL | TDI_RECEIVE_PEEK;
                Receive.Address = From;
                Receive.AddressLength = &FromLength;
                if (NT_SUCCESS(TmInetIoctl(Socket, IOCTL_AFD_RECV_DATAGRAM, &Receive, sizeof(Receive), NULL, 0,
                                           &Received)))
                {
                    Value = (LONG)Received;
                }
            }
            ExFreePoolWithTag(Bounce, TM_INET_TAG);
        }
    }
    return TmLinuxCopyToUser(UserArgument, &Value, sizeof(Value), 1);
}

LONG_PTR
TmLinuxInetListen(
    _In_ PTM_INET_SOCKET Socket,
    _In_ LONG Backlog)
{
    AFD_LISTEN_DATA Listen;
    LONG_PTR Result;
    NTSTATUS Status;

    if (Socket->Type != TM_SOCK_STREAM)
    {
        return -TM_EOPNOTSUPP;
    }
    TmInetCheckConnect(Socket);
    if (Socket->Connected || Socket->Connecting)
    {
        return -TM_EINVAL;
    }
    if (Socket->Listening)
    {
        return 0;
    }
    Result = TmInetAutobind(Socket);
    if (Result != 0)
    {
        return Result;
    }
    TmInetOpLock(Socket);
    RtlZeroMemory(&Listen, sizeof(Listen));
    Listen.Backlog = (ULONG)min(max(Backlog, 1), 4096);
    Status = TmInetIoctl(Socket, IOCTL_AFD_START_LISTEN, &Listen, sizeof(Listen), NULL, 0, NULL);
    if (NT_SUCCESS(Status))
    {
        Socket->Listening = TRUE;
    }
    TmInetOpUnlock(Socket);
    return NT_SUCCESS(Status) ? 0 : TmInetErrno(Status);
}

LONG_PTR
TmLinuxInetAccept(
    _In_ PTMFS_FILE File,
    _In_ PTM_INET_SOCKET Socket,
    _In_opt_ PVOID UserAddress,
    _In_opt_ PVOID UserLength,
    _In_ ULONG Flags)
{
    UCHAR Pending[96], Address[TM_INET_ADDR_MAX];
    PAFD_RECEIVED_ACCEPT_DATA Received = (PAFD_RECEIVED_ACCEPT_DATA)Pending;
    AFD_ACCEPT_DATA Accept;
    PTM_INET_SOCKET New;
    PTMFS_FILE NewFile;
    ULONG64 Deadline;
    LONG_PTR Result;
    NTSTATUS Status;

    if (Flags & ~(TM_O_NONBLOCK | TM_O_CLOEXEC))
    {
        return -TM_EINVAL;
    }
    if (Socket->Type != TM_SOCK_STREAM)
    {
        return -TM_EOPNOTSUPP;
    }
    if (!Socket->Listening)
    {
        return -TM_EINVAL;
    }
    Deadline = TmInetDeadline(Socket->RcvTimeo);
    for (;;)
    {
        RtlZeroMemory(Pending, sizeof(Pending));
        Status = TmInetIoctl(Socket, IOCTL_AFD_WAIT_FOR_LISTEN, NULL, 0, Pending, sizeof(Pending), NULL);
        if (Status != STATUS_CANT_WAIT)
        {
            break;
        }
        if (File->Flags & TM_O_NONBLOCK)
        {
            return -TM_EAGAIN;
        }
        Result = TmInetWait(Deadline);
        if (Result != 0)
        {
            return Result;
        }
    }
    if (!NT_SUCCESS(Status))
    {
        return TmInetErrno(Status);
    }
    TmInetFromWindowsSockaddr(Socket->Family, (PUCHAR)&Received->Address.Address[0].AddressType,
                              Received->Address.Address[0].AddressLength + sizeof(USHORT), Address);
    Result = TmInetCreate(Socket->Family, TM_SOCK_STREAM, &New);
    if (Result != 0)
    {
        return Result;
    }
    RtlZeroMemory(&Accept, sizeof(Accept));
    Accept.SequenceNumber = Received->SequenceNumber;
    Accept.ListenHandle = New->Afd;
    Status = TmInetIoctl(Socket, IOCTL_AFD_ACCEPT, &Accept, sizeof(Accept), NULL, 0, NULL);
    if (!NT_SUCCESS(Status))
    {
        TmInetFree(New);
        return (Status == STATUS_UNSUCCESSFUL) ? -TM_ECONNABORTED : TmInetErrno(Status);
    }
    New->Bound = TRUE;
    New->Connected = TRUE;
    New->HasPeer = TRUE;
    RtlCopyMemory(New->Peer, Address, sizeof(Address));
    New->PeerLength = TmInetAddressSize(New->Family);
    TmInetSetNonBlocking(New);
    Result = TmInetPutAddress(UserAddress, UserLength, Address, New->PeerLength);
    if (Result != 0)
    {
        TmLinuxInetFileClosed(New);
        return Result;
    }
    NewFile = TmLinuxCreateSpecialFile(TM_SPECIAL_INET, New, TM_SOCK_STREAM | Flags, TMFS_FILE_SOCKET);
    if (NewFile == NULL)
    {
        TmLinuxInetFileClosed(New);
        return -TM_ENOMEM;
    }
    NewFile->Inode->Mode = 0777;
    return TmLinuxInstallSpecialFile(NewFile, Flags);
}

static
LONG_PTR
TmInetTimeout(
    _In_ PLONG64 Pair,
    _Out_ PULONG64 Timeout)
{
    if (Pair[1] < 0 || Pair[1] >= 1000000)
    {
        return -33;
    }
    *Timeout = (Pair[0] < 0) ? 1 :
               (Pair[0] == 0 && Pair[1] == 0) ? 0 : (ULONG64)Pair[0] * 10000000ULL + (ULONG64)Pair[1] * 10ULL;
    return 0;
}

LONG_PTR
TmLinuxInetGetsockopt(
    _In_ PTM_INET_SOCKET Socket,
    _In_ LONG Level,
    _In_ LONG Option,
    _Out_ PVOID UserValue,
    _Inout_ PLONG UserLength)
{
    LONG IntValue = 0, Length;
    LONG64 Pair[2];
    PVOID Value = &IntValue;
    ULONG Size = sizeof(IntValue);

    if (Level == TM_SOL_SOCKET)
    {
        switch (Option)
        {
            case TM_SO_TYPE: IntValue = (LONG)Socket->Type; break;
            case TM_SO_DOMAIN: IntValue = (LONG)Socket->Family; break;
            case TM_SO_PROTOCOL: IntValue = (LONG)Socket->Protocol; break;
            case TM_SO_ERROR:
                TmInetCheckConnect(Socket);
                IntValue = TmInetTakeError(Socket);
                break;
            case TM_SO_REUSEADDR: IntValue = Socket->ReuseAddr; break;
            case TM_SO_BROADCAST: IntValue = Socket->Broadcast; break;
            case TM_SO_KEEPALIVE: IntValue = Socket->KeepAlive; break;
            case TM_SO_ACCEPTCONN: IntValue = Socket->Listening; break;
            case TM_SO_SNDBUF: IntValue = (LONG)Socket->SndBuf; break;
            case TM_SO_RCVBUF: IntValue = (LONG)Socket->RcvBuf; break;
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
            default:
                TmInetLogOnce(3, "getsockopt SOL_SOCKET option on an IP socket", Option);
                return -TM_ENOPROTOOPT;
        }
    }
    else if (Level == TM_IPPROTO_IP && Option == TM_IP_TTL && Socket->Family == TM_AF_INET)
    {
        IntValue = Socket->Ttl;
    }
    else if (Level == TM_IPPROTO_IPV6 && Option == TM_IPV6_V6ONLY && Socket->Family == TM_AF_INET6)
    {
        IntValue = Socket->V6Only;
    }
    else
    {
        TmInetLogOnce(4, "getsockopt option on an IP socket", ((LONG64)Level << 32) | (ULONG)Option);
        return -TM_ENOPROTOOPT;
    }
    if (TmLinuxCopyFromUser(&Length, UserLength, sizeof(Length), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Length < 0)
    {
        return -TM_EINVAL;
    }
    Length = (LONG)min((ULONG)Length, Size);
    if (Length != 0 && TmLinuxCopyToUser(UserValue, Value, (SIZE_T)Length, 1) != 0)
    {
        return -TM_EFAULT;
    }
    return TmLinuxCopyToUser(UserLength, &Length, sizeof(Length), 1);
}

LONG_PTR
TmLinuxInetSetsockopt(
    _In_ PTM_INET_SOCKET Socket,
    _In_ LONG Level,
    _In_ LONG Option,
    _In_opt_ PVOID UserValue,
    _In_ LONG Length)
{
    LONG64 Pair[2];
    LONG IntValue = 0;
    ULONG64 Timeout;
    LONG_PTR Result;

    if (Level == TM_SOL_SOCKET && (Option == TM_SO_RCVTIMEO_OLD || Option == TM_SO_RCVTIMEO_NEW ||
                                   Option == TM_SO_SNDTIMEO_OLD || Option == TM_SO_SNDTIMEO_NEW))
    {
        if (Length < (LONG)sizeof(Pair))
        {
            return -TM_EINVAL;
        }
        if (TmLinuxCopyFromUser(Pair, UserValue, sizeof(Pair), 1) != 0)
        {
            return -TM_EFAULT;
        }
        Result = TmInetTimeout(Pair, &Timeout);
        if (Result != 0)
        {
            return Result;
        }
        if (Option == TM_SO_RCVTIMEO_OLD || Option == TM_SO_RCVTIMEO_NEW)
        {
            Socket->RcvTimeo = Timeout;
            Socket->RcvTimeoValue[0] = Timeout ? max(Pair[0], 0) : 0;
            Socket->RcvTimeoValue[1] = Timeout && Pair[0] >= 0 ? Pair[1] : 0;
        }
        else
        {
            Socket->SndTimeo = Timeout;
            Socket->SndTimeoValue[0] = Timeout ? max(Pair[0], 0) : 0;
            Socket->SndTimeoValue[1] = Timeout && Pair[0] >= 0 ? Pair[1] : 0;
        }
        return 0;
    }
    if (Length < (LONG)sizeof(IntValue))
    {
        return -TM_EINVAL;
    }
    if (TmLinuxCopyFromUser(&IntValue, UserValue, sizeof(IntValue), 1) != 0)
    {
        return -TM_EFAULT;
    }
    if (Level == TM_SOL_SOCKET)
    {
        switch (Option)
        {
            case TM_SO_REUSEADDR:
                if (Socket->Bound)
                {
                    TmInetLogOnce(5, "SO_REUSEADDR after bind (only applied at bind)", IntValue);
                    return -TM_EINVAL;
                }
                Socket->ReuseAddr = (IntValue != 0);
                return 0;
            case TM_SO_SNDBUF:
                Socket->SndBuf = max(min((ULONG)IntValue, 212992UL) * 2, 4608UL);
                return 0;
            case TM_SO_RCVBUF:
                Socket->RcvBuf = max(min((ULONG)IntValue, 212992UL) * 2, 2304UL);
                return 0;
            case TM_SO_KEEPALIVE:
                if (Socket->Type == TM_SOCK_STREAM && IntValue != 0)
                {
                    TmInetLogOnce(8, "SO_KEEPALIVE on a TCP socket (keep-alive probes are not sent)", IntValue);
                    return -TM_ENOPROTOOPT;
                }
                Socket->KeepAlive = (IntValue != 0);
                return 0;
            default:
                break;
        }
    }
    TmInetLogOnce(6, "setsockopt option on an IP socket (not supported yet)", ((LONG64)Level << 32) | (ULONG)Option);
    return -TM_ENOPROTOOPT;
}

#define TM_ETC_FILE_RESOLV      ((TMFS_DEV_TYPE)(TMFS_DEV_GENERATED | 1))
#define TM_ETC_TEXT_MAX         1024
#define TM_ETC_NAMESERVERS_MAX  3
#define TM_ETC_SEARCH_MAX       6
#define TM_ETC_VALUE_CHARS      512

static const CHAR TmEtcResolvHeader[] =
    "# Generated by TimeOS from the network settings. A program that writes\n"
    "# this file replaces it, and it is no longer generated.\n";

static const CHAR TmEtcHosts[] =
    "127.0.0.1\tlocalhost\n"
    "::1\tlocalhost ip6-localhost ip6-loopback\n";

typedef struct _TM_ETC_RESOLV
{
    CHAR Servers[TM_ETC_NAMESERVERS_MAX][46];
    ULONG ServerCount;
    CHAR Search[TM_ETC_SEARCH_MAX][254];
    ULONG SearchCount;
} TM_ETC_RESOLV, *PTM_ETC_RESOLV;

static
ULONG
TmEtcQueryString(
    _In_ HANDLE Key,
    _In_ PCWSTR Name,
    _Out_writes_(TM_ETC_VALUE_CHARS) PWCHAR Text)
{
    UCHAR Buffer[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + TM_ETC_VALUE_CHARS * sizeof(WCHAR)];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PKEY_VALUE_PARTIAL_INFORMATION)Buffer;
    UNICODE_STRING ValueName;
    ULONG Returned, Chars, i;

    RtlInitUnicodeString(&ValueName, Name);
    if (!NT_SUCCESS(ZwQueryValueKey(Key, &ValueName, KeyValuePartialInformation, Info, sizeof(Buffer), &Returned)) ||
        (Info->Type != REG_SZ && Info->Type != REG_MULTI_SZ))
    {
        return 0;
    }
    Chars = min(Info->DataLength / sizeof(WCHAR), TM_ETC_VALUE_CHARS - 1);
    RtlCopyMemory(Text, Info->Data, Chars * sizeof(WCHAR));
    for (i = 0; i < Chars; i++)
    {
        if (Text[i] == L'\0')
        {
            Text[i] = L' ';
        }
    }
    Text[Chars] = L'\0';
    return Chars;
}

static
BOOLEAN
TmEtcAddressChar(
    _In_ WCHAR Char)
{
    return (Char >= L'0' && Char <= L'9') || (Char >= L'a' && Char <= L'f') || (Char >= L'A' && Char <= L'F') ||
           Char == L'.' || Char == L':';
}

static
BOOLEAN
TmEtcDomainChar(
    _In_ WCHAR Char)
{
    return (Char >= L'0' && Char <= L'9') || (Char >= L'a' && Char <= L'z') || (Char >= L'A' && Char <= L'Z') ||
           Char == L'.' || Char == L'-';
}

static
VOID
TmEtcAddTokens(
    _In_ PCWSTR Text,
    _In_ BOOLEAN Domains,
    _Inout_ PTM_ETC_RESOLV Resolv)
{
    ULONG Start = 0, End, i, Length;
    CHAR Token[254];

    for (;;)
    {
        while (Text[Start] == L' ' || Text[Start] == L',' || Text[Start] == L';' || Text[Start] == L'\t')
        {
            Start++;
        }
        if (Text[Start] == L'\0')
        {
            return;
        }
        End = Start;
        while (Text[End] != L'\0' && Text[End] != L' ' && Text[End] != L',' && Text[End] != L';' &&
               Text[End] != L'\t')
        {
            End++;
        }
        Length = End - Start;
        for (i = 0; i < Length && Length < (Domains ? 254 : 46); i++)
        {
            if (Domains ? !TmEtcDomainChar(Text[Start + i]) : !TmEtcAddressChar(Text[Start + i]))
            {
                break;
            }
            Token[i] = (CHAR)Text[Start + i];
        }
        if (Length != 0 && i == Length)
        {
            PULONG Count = Domains ? &Resolv->SearchCount : &Resolv->ServerCount;
            ULONG Max = Domains ? TM_ETC_SEARCH_MAX : TM_ETC_NAMESERVERS_MAX;
            ULONG Slot = Domains ? 254 : 46;
            PCHAR Base = Domains ? &Resolv->Search[0][0] : &Resolv->Servers[0][0];
            ULONG k;

            Token[Length] = '\0';
            for (k = 0; k < *Count; k++)
            {
                if (strcmp(Base + k * Slot, Token) == 0)
                {
                    break;
                }
            }
            if (k == *Count && *Count < Max)
            {
                RtlCopyMemory(Base + k * Slot, Token, Length + 1);
                (*Count)++;
            }
        }
        Start = End;
    }
}

static
HANDLE
TmEtcOpenKey(
    _In_opt_ HANDLE Root,
    _In_ PCWSTR Path)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Key;

    RtlInitUnicodeString(&Name, Path);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, Root, NULL);
    return NT_SUCCESS(ZwOpenKey(&Key, KEY_READ, &Attributes)) ? Key : NULL;
}

static
VOID
TmEtcReadResolv(
    _Out_ PTM_ETC_RESOLV Resolv)
{
    static const PCWSTR SearchValues[] = { L"SearchList", L"Domain", L"DhcpDomain" };
    UCHAR Buffer[FIELD_OFFSET(KEY_BASIC_INFORMATION, Name) + 128 * sizeof(WCHAR)];
    PKEY_BASIC_INFORMATION Basic = (PKEY_BASIC_INFORMATION)Buffer;
    WCHAR Name[129];
    PWCHAR Text;
    HANDLE Parameters, Interfaces, Interface;
    ULONG Index, Returned, i;

    RtlZeroMemory(Resolv, sizeof(*Resolv));
    Text = ExAllocatePoolWithTag(PagedPool, TM_ETC_VALUE_CHARS * sizeof(WCHAR), TM_INET_TAG);
    if (Text == NULL)
    {
        return;
    }
    Parameters = TmEtcOpenKey(NULL, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters");
    if (Parameters != NULL)
    {
        if (TmEtcQueryString(Parameters, L"NameServer", Text) != 0)
        {
            TmEtcAddTokens(Text, FALSE, Resolv);
        }
        for (i = 0; i < RTL_NUMBER_OF(SearchValues) && Resolv->SearchCount == 0; i++)
        {
            if (TmEtcQueryString(Parameters, SearchValues[i], Text) != 0)
            {
                TmEtcAddTokens(Text, TRUE, Resolv);
            }
        }
        Interfaces = TmEtcOpenKey(Parameters, L"Interfaces");
        if (Interfaces != NULL)
        {
            for (Index = 0;
                 NT_SUCCESS(ZwEnumerateKey(Interfaces, Index, KeyBasicInformation, Basic, sizeof(Buffer), &Returned));
                 Index++)
            {
                ULONG Chars = min(Basic->NameLength / sizeof(WCHAR), 128);

                RtlCopyMemory(Name, Basic->Name, Chars * sizeof(WCHAR));
                Name[Chars] = L'\0';
                Interface = TmEtcOpenKey(Interfaces, Name);
                if (Interface == NULL)
                {
                    continue;
                }
                if (TmEtcQueryString(Interface, L"NameServer", Text) != 0 ||
                    TmEtcQueryString(Interface, L"DhcpNameServer", Text) != 0)
                {
                    TmEtcAddTokens(Text, FALSE, Resolv);
                }
                if (Resolv->SearchCount == 0 &&
                    (TmEtcQueryString(Interface, L"Domain", Text) != 0 ||
                     TmEtcQueryString(Interface, L"DhcpDomain", Text) != 0))
                {
                    TmEtcAddTokens(Text, TRUE, Resolv);
                }
                ZwClose(Interface);
            }
            ZwClose(Interfaces);
        }
        ZwClose(Parameters);
    }
    ExFreePoolWithTag(Text, TM_INET_TAG);
}

static
VOID
TmEtcAppend(
    _Inout_updates_(TM_ETC_TEXT_MAX) PCHAR Text,
    _Inout_ PULONG Length,
    _In_ PCSTR Piece)
{
    SIZE_T Size = strlen(Piece);

    if (*Length + Size < TM_ETC_TEXT_MAX)
    {
        RtlCopyMemory(Text + *Length, Piece, Size);
        *Length += (ULONG)Size;
    }
}

static
ULONG
TmEtcFormatResolv(
    _Out_writes_(TM_ETC_TEXT_MAX) PCHAR Text)
{
    TM_ETC_RESOLV Resolv;
    ULONG Length = 0, i;

    TmEtcReadResolv(&Resolv);
    TmEtcAppend(Text, &Length, TmEtcResolvHeader);
    for (i = 0; i < Resolv.ServerCount; i++)
    {
        TmEtcAppend(Text, &Length, "nameserver ");
        TmEtcAppend(Text, &Length, Resolv.Servers[i]);
        TmEtcAppend(Text, &Length, "\n");
    }
    if (Resolv.SearchCount != 0)
    {
        TmEtcAppend(Text, &Length, "search");
        for (i = 0; i < Resolv.SearchCount; i++)
        {
            TmEtcAppend(Text, &Length, " ");
            TmEtcAppend(Text, &Length, Resolv.Search[i]);
        }
        TmEtcAppend(Text, &Length, "\n");
    }
    return Length;
}

VOID
TmLinuxInetRefreshEtc(
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_INODE Inode = Dentry->Inode;
    PCHAR Text;
    ULONG Length;

    if (Inode == NULL || Inode->DevType != TM_ETC_FILE_RESOLV)
    {
        return;
    }
    Text = ExAllocatePoolWithTag(PagedPool, TM_ETC_TEXT_MAX, TM_INET_TAG);
    if (Text == NULL)
    {
        return;
    }
    Length = TmEtcFormatResolv(Text);
    ExAcquireFastMutex(&Inode->Lock);
    if (Inode->DevType == TM_ETC_FILE_RESOLV && Inode->Data != NULL && Inode->Section == NULL &&
        Inode->DataCapacity >= Length)
    {
        RtlCopyMemory(Inode->Data, Text, Length);
        Inode->Size = Length;
        Inode->DataSize = Length;
    }
    ExReleaseFastMutex(&Inode->Lock);
    ExFreePoolWithTag(Text, TM_INET_TAG);
}

static
BOOLEAN
TmEtcCreate(
    _In_ PTMFS_DENTRY Etc,
    _In_ PCSTR Name,
    _In_reads_bytes_(Length) const VOID *Bytes,
    _In_ ULONG Length,
    _Outptr_opt_ PTMFS_DENTRY *Created)
{
    PTMFS_DENTRY Dentry;
    PTMFS_FILE File;
    ULONG Written = 0;
    NTSTATUS Status;

    Status = TmfsCreateFile(Etc, (PCHAR)Name, (ULONG)strlen(Name), 0644, &Dentry);
    if (!NT_SUCCESS(Status))
    {
        if (Status != STATUS_OBJECT_NAME_COLLISION)
        {
            DPRINT1("TMABI LINUX: cannot create /etc/%s: 0x%lx\n", Name, Status);
        }
        return FALSE;
    }
    Status = TmfsOpenFile(Dentry, 1, &File);
    if (NT_SUCCESS(Status))
    {
        Status = TmfsWriteFile(File, (PVOID)Bytes, Length, &Written);
        TmfsCloseFile(File);
    }
    if (!NT_SUCCESS(Status) || Written != Length)
    {
        DPRINT1("TMABI LINUX: cannot write /etc/%s: 0x%lx\n", Name, Status);
    }
    if (Created != NULL)
    {
        *Created = Dentry;
    }
    else
    {
        TmfsDereferenceDentry(Dentry);
    }
    return TRUE;
}

VOID
NTAPI
TmLinuxInetSeedEtc(VOID)
{
    UNICODE_STRING EtcPath = RTL_CONSTANT_STRING(L"/etc");
    PTMFS_SUPERBLOCK Superblock = TmfsGlobalSuperblock;
    PTMFS_DENTRY Etc, Resolv;
    PCHAR Text;
    ULONG Length;

    if (Superblock == NULL || Superblock->Root == NULL ||
        !NT_SUCCESS(TmfsLookupPath(Superblock->Root, &EtcPath, &Etc)))
    {
        return;
    }
    Text = ExAllocatePoolWithTag(PagedPool, TM_ETC_TEXT_MAX, TM_INET_TAG);
    if (Text != NULL)
    {
        Length = TmEtcFormatResolv(Text);
        if (TmEtcCreate(Etc, "resolv.conf", Text, Length, &Resolv))
        {
            Resolv->Inode->DevType = TM_ETC_FILE_RESOLV;
            TmfsDereferenceDentry(Resolv);
        }
        ExFreePoolWithTag(Text, TM_INET_TAG);
    }
    TmEtcCreate(Etc, "hosts", TmEtcHosts, sizeof(TmEtcHosts) - 1, NULL);
    TmfsDereferenceDentry(Etc);
}
