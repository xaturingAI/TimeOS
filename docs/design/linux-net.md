# Design: Linux networking (AF_INET, AF_INET6) on the NT network stack (roadmap step 8)

Status: **approved 2026-11-14** (AFD from kernel mode as the transport; test
both e1000e and virtio-net; raw sockets stay `-EPERM` until users and jails).
Written 2026-11-14.

**Step 0 done 2026-11-15** (`tests/net/run.sh --model e1000e|virtio-net-pci`):
with both cards the NT side gets a DHCP lease from QEMU (10.0.2.15, gateway
10.0.2.2, DNS 10.0.2.3) and `ping` reaches the gateway and loopback. e1000e
(Intel 82574L) stands for real hardware, virtio-net for VMs.

**Real hardware** (checked 2026-11-15): Linux networking sits on AFD, so any
card with an NT driver works for Linux programs. Driver coverage is the gap:
`e1000e` covers Intel chips up to the 82574/82579 and one I219; there is no
driver for Realtek RTL8111/8168/8125 (the most common wired chip, and the one
in the development PC), Intel I225/I226, or Intel/Qualcomm/Realtek PCIe Wi-Fi.
`usbrndis` (phone USB tethering) exists and is the near-term fallback. A
Realtek driver is proposed as a separate workstream (owner decision pending).

## 1. Why

Alpine's `apk` now runs on TimeOS from a local package (test
`tests/linux-abi/alpine_test.sh`), but `apk add`, `apk update`, `wget`,
`curl`, DNS lookups, and almost every service need IPv4/IPv6 sockets. Today
`socket(AF_INET, ...)` returns `-EAFNOSUPPORT` (logged). This is the largest
missing piece between "Alpine packages install from a local file" (L6) and
"`apk add` from the mirrors" (L7).

## 2. What exists in the tree

| Component | Where | State (read 2026-11-14) |
|---|---|---|
| TCP/IP | `drivers/network/tcpip` (lwIP based) | Used by the NT side (Winsock). Not yet verified in our QEMU runs |
| AFD (socket driver behind Winsock) | `drivers/network/afd` | Mature ReactOS code: bind, connect, listen, read, write, select, event selection |
| WSK (Winsock Kernel) | `drivers/network/netio/netio.c` | Partial: `WskReceiveFrom`, `WskGetLocalAddress`, `WskSocketConnect`, `WskControlClient` are `STATUS_NOT_IMPLEMENTED` |
| NDIS, NIC drivers | `drivers/network/ndis`, `dd/` | `netkvm` (virtio-net), `e1000e`, `pcnet`, `rtl8139`, `vmxnet3` and others |

## 3. Proposal

### 3.1 Transport: the personality talks to AFD from kernel mode

A Linux `AF_INET`/`AF_INET6` socket is a TimeOS special file
(`TM_SPECIAL_INET`, like `TM_SPECIAL_UNIX`) whose context holds a kernel
handle to an AFD endpoint (`\Device\Afd\Endpoint`, opened the way `msafd`
does, with the address family, type and protocol in the EA buffer). Each
Linux call becomes one AFD request (`IOCTL_AFD_BIND`, `CONNECT`, `START_LISTEN`,
`ACCEPT`, `SEND`, `RECV`, `SEND_DATAGRAM`, `RECV_DATAGRAM`, `GET_INFO`/`SET_INFO`,
`SELECT` for readiness, `DISCONNECT` for `shutdown`).

Why AFD and not WSK: AFD is the path the NT side already depends on and is the
most tested code we have; WSK is half finished. WSK stays an option for later
(it would avoid handles), and finishing it would also help NT drivers.

Rejected: a second TCP/IP stack inside the personality (two stacks fighting
over one NIC, double the attack surface); a user-mode proxy process (extra
copies and latency, and it breaks `SCM_RIGHTS`/`fork` semantics).

### 3.2 Semantics kept Linux-exact in the personality

AFD gives Winsock semantics; the personality translates:

- **Errors**: NT status / Winsock codes mapped to Linux errno (`-ECONNREFUSED`,
  `-ETIMEDOUT`, `-EHOSTUNREACH`, `-EADDRINUSE`, `-EINPROGRESS` for non-blocking
  connect, then `SO_ERROR`).
- **Blocking**: the personality's own waits (signals, `SA_RESTART`,
  `SO_RCVTIMEO`), AFD used non-blocking underneath; readiness for `poll`,
  `epoll`, `select` from `IOCTL_AFD_SELECT`.
- **`fork`**: the file (and so the AFD handle) is shared by reference, as
  descriptors are today; the kernel handle lives in the system process so it
  is valid from any Linux process.
- **Options**: `SO_REUSEADDR` (Linux meaning, not Windows' port stealing),
  `SO_KEEPALIVE`, `TCP_NODELAY`, `SO_RCVBUF`/`SNDBUF`, `IP_TTL`,
  `IPV6_V6ONLY` (Linux default off), `SO_BROADCAST`, `IP_ADD_MEMBERSHIP` later.
- **Addresses**: `struct sockaddr_in`/`sockaddr_in6` copied to Winsock's (same
  layout except the family number for IPv6: Linux 10, Windows 23).
- `SIGPIPE`, `MSG_NOSIGNAL`, `MSG_PEEK`, `MSG_DONTWAIT`, `MSG_WAITALL` as for
  AF_UNIX today.

### 3.3 Configuration the Linux side sees

- `/etc/resolv.conf` and `/etc/hosts` generated from the NT DNS settings
  (`Tcpip\Parameters`), refreshed when they change; a Linux program that
  writes its own file keeps it.
- `/proc/net/{tcp,udp,tcp6,udp6,dev,route,if_inet6}` from AFD/tcpip
  information (`ss`, `netstat`, `ip` read them).
- `ioctl` `SIOCGIFCONF`, `SIOCGIFADDR`, `SIOCGIFFLAGS`, `SIOCGIFINDEX` for
  busybox `ifconfig`/`ip`. **netlink (`AF_NETLINK`) is a separate step** (L9).
- Network namespaces: not in this step (L8, with jails).

### 3.4 Security

The personality opens AFD endpoints on behalf of Linux processes with the
process's token, so the NT firewall and later jail network scopes (AGENTS.md
section 7) apply. Raw sockets (`SOCK_RAW`, `ping`) need the jail-scoped
"root" capability; until users exist (`linux-users.md`) they stay `-EPERM`.

## 4. Steps (each with a test on Linux and TimeOS)

0. **NT networking in QEMU first**: boot with `-nic user,model=virtio-net-pci`
   (or `e1000e`), check DHCP and a TCP connection from the NT side (a small
   Winsock test program). Nothing above works without this.
1. UDP: `socket`, `bind`, `sendto`/`recvfrom`, `connect`, `getsockname`;
   DNS lookup with musl's resolver against QEMU's DNS (10.0.2.3).
2. TCP client: `connect` (blocking and non-blocking + `SO_ERROR`), `send`/
   `recv`, `shutdown`, `poll`/`epoll` readiness. Test: busybox `wget` from a
   small HTTP server on the host (QEMU `hostfwd`/guestfwd), then `apk` with
   `--repository http://10.0.2.2:.../` from a local mirror on the host.
3. TCP server: `bind`/`listen`/`accept`, `SO_REUSEADDR`.
4. IPv6, `/proc/net`, interface `ioctl`s, generated `resolv.conf`.
5. `apk add` from the real Alpine mirror over HTTPS (TLS is in user space:
   apk uses its own libraries).

Tests: `tests/linux-abi/l19_inet.c` (differential, against the loopback
interface and QEMU's user network), plus the Alpine test with a network
repository.

## 5. Questions for the owner

1. Approve AFD from kernel mode as the transport (3.1)?
2. Which NIC for the test VM: virtio-net (`netkvm`, fastest) or e1000e?
3. OK that raw sockets (`ping`) stay `-EPERM` until users/jails exist?
