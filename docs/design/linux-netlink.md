# Netlink, device events and udev (ladder L9)

Status: steps 1 to 3 done (2026-11-21): `l35_netlink.c` 66/66, `tests/alpine/run.sh --script udev.sh` 14/14. Step 4 (NETLINK_ROUTE) is next. Owner asked for this work on
2026-11-21 ("work on the Netlink Device events and udev").

## Why

Wayland compositors find keyboards, mice and GPUs through libinput and
libudev. libudev lists devices by walking `/sys` and learns about new ones
from a netlink socket (`AF_NETLINK`, `NETLINK_KOBJECT_UEVENT`). udevd (eudev
on Alpine, systemd-udevd elsewhere) reads the kernel's events, applies its
rules, writes its database under `/run/udev`, and re-sends each event to
libudev listeners on netlink group 2. `ip`, `ifconfig` and most network
tools use `NETLINK_ROUTE` (step 4 below).

## Sources

netlink(7), netlink(3), socket(7), the UAPI headers `linux/netlink.h` and
`linux/filter.h` (constants and struct layouts, logged in
`docs/THIRD_PARTY.md`), the sysfs ABI documents `sysfs-uevent` and
`sysfs-devices` (what writing to `uevent` does), and behaviour observed on
Linux 7.3 with `tests/linux-abi/l35_netlink.c` (run as root of a user and
network namespace: `unshare --map-root-user --net`). No Linux source is used.

## Step 1: netlink sockets for device events (`tmabi_linux_netlink.c`)

- `socket(AF_NETLINK, SOCK_RAW or SOCK_DGRAM, NETLINK_KOBJECT_UEVENT)`;
  other types `-ESOCKTNOSUPPORT`; other protocols `-EPROTONOSUPPORT`
  (logged once) until they are written.
- Addresses are `struct sockaddr_nl` (12 bytes: family, pad, port id,
  group mask). `bind` with port id 0 picks one: the process id if it is
  free, otherwise a negative number counting down from -4096. Binding a
  used port id gives `-EADDRINUSE`; binding again with another port id
  `-EINVAL`. `getsockname`/`getpeername`, `connect` (and `AF_UNSPEC`).
- 32 multicast groups per protocol: the bind mask (replaces groups 1-32),
  `NETLINK_ADD_MEMBERSHIP`/`DROP_MEMBERSHIP`, `NETLINK_LIST_MEMBERSHIPS`.
  Receiving device events needs no privilege; sending to a group or to
  another socket needs `CAP_NET_ADMIN`, as on Linux (`-EPERM`).
- Datagram queue per socket, limited by `SO_RCVBUF`; a message that does
  not fit is dropped and the next receive reports `-ENOBUFS` once (not
  with `NETLINK_NO_ENOBUFS`). `MSG_PEEK`, `MSG_TRUNC`, `MSG_DONTWAIT`,
  `SO_RCVTIMEO`, `poll`/`epoll` (no ioctls: `-ENOTTY`, as on Linux).
- The sender address of a received message is the sender's port id (0 for
  the kernel) and the group mask it was sent to. `SO_PASSCRED` adds
  `SCM_CREDENTIALS` (pid 0, uid 0, gid 0 for kernel events): udev ignores
  messages without them. `NETLINK_PKTINFO` adds the group.
- Classic BPF socket filters (`SO_ATTACH_FILTER`, `SO_DETACH_FILTER`,
  `SO_LOCK_FILTER`), checked as Linux checks them and run on each message
  before it is queued (0 drops it, a smaller value cuts it). libudev filters
  by subsystem this way. Loads of the Linux "ancillary" fields
  (`SKF_AD_*`) are refused with `-EINVAL` (logged).
- Messages sent to the kernel itself (port 0, no group) on this protocol:
  `-EOPNOTSUPP`, logged (Linux uses them only to re-send events into other
  network namespaces).

## Step 2: device tree in /sys and kernel events (`tmabi_linux_uevent.c`)

- Devices live under `/sys/devices` with a `uevent` file (its properties:
  `MAJOR`, `MINOR`, `DEVNAME`, `DEVTYPE`, ...) and a `subsystem` link to
  `/sys/class/<subsystem>`. `/sys/block/<disk>`, `/sys/class/<subsystem>/<name>`
  and `/sys/dev/{block,char}/<major>:<minor>` are links into it.
  Disks: `/sys/devices/virtual/block/sdX` (TimeOS does not show the PCI and
  SCSI path yet, so they are listed as virtual devices).
- The kernel event is `ACTION@DEVPATH\0ACTION=..\0DEVPATH=..\0SUBSYSTEM=..\0`,
  then the device's properties, then `SEQNUM=n\0`, sent to group 1 from
  port 0. `/sys/kernel/uevent_seqnum` shows the last number.
- Writing `add`, `remove`, `change`, `move`, `online`, `offline`, `bind`
  or `unbind` to a `uevent` file sends that event (`udevadm trigger`).
  An optional UUID and `KEY=value` words follow the action; with no UUID
  the event carries `SYNTH_UUID=0`. Anything else: `-EINVAL`.
- Hot-plug events from drivers come with the devices that need them (input,
  DRM) in later steps.

## Step 3: udev

Alpine's `eudev` 3.2.14 (`apk add eudev`) in the Alpine root of the image,
with no changes: `udevd --daemon`, `udevadm trigger --action=add`,
`udevadm settle`, `udevadm info --path/--name`, `udevadm monitor --udev
--subsystem-match=mem` (udevd re-sends each event to group 2; libudev's BPF
filter drops other subsystems), `udevadm control --exit`. Test:
`tests/alpine/udev.sh` (run by `tests/alpine/run.sh --script udev.sh`; needs
internet for the package). Nothing in the kernel had to change for udev
beyond steps 1 and 2.

## Step 4: NETLINK_ROUTE

`RTM_GETLINK`, `RTM_GETADDR`, `RTM_GETROUTE` dumps from the NT network
interfaces, so `ip addr`, `ip route` and `ifconfig` work; changes
(`RTM_NEWADDR`...) `-EOPNOTSUPP` until a design for changing NT interface
settings is approved.
