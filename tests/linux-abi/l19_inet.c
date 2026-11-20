/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l19_inet.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of AF_INET UDP
 *              sockets over the loopback interface (docs/design/linux-net.md
 *              step 1): socket, bind, getsockname, sendto/recvfrom with the
 *              sender's address, datagram boundaries, truncation and
 *              MSG_TRUNC, MSG_PEEK, MSG_DONTWAIT, SOCK_NONBLOCK,
 *              SO_RCVTIMEO, connect and send/recv/read/write, getpeername,
 *              EDESTADDRREQ, EADDRINUSE, EADDRNOTAVAIL, poll readiness,
 *              sendmsg/recvmsg, a datagram from a forked child, and the
 *              refusals (raw sockets, socketpair).
 *
 * Prints "L19 PASS <name>" or "L19 FAIL <name> <value>", then
 * "L19 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l19inet.exe l19_inet.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

static i64 sc6(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e, i64 f)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = e;
    register i64 r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10),
                     "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return ret;
}
#define sc(n, a, b, c, d) sc6(n, a, b, c, d, 0, 0)

#define SYS_read        0
#define SYS_write       1
#define SYS_close       3
#define SYS_poll        7
#define SYS_getpid      39
#define SYS_socket      41
#define SYS_connect     42
#define SYS_sendto      44
#define SYS_recvfrom    45
#define SYS_sendmsg     46
#define SYS_recvmsg     47
#define SYS_bind        49
#define SYS_getsockname 51
#define SYS_getpeername 52
#define SYS_socketpair  53
#define SYS_setsockopt  54
#define SYS_getsockopt  55
#define SYS_fork        57
#define SYS_wait4       61
#define SYS_exit_group  231

#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_RAW 3
#define SOCK_NONBLOCK 04000
#define SOL_SOCKET 1
#define SO_TYPE 3
#define SO_ERROR 4
#define SO_RCVTIMEO 20
#define SO_PROTOCOL 38
#define SO_DOMAIN 39
#define IPPROTO_UDP 17
#define MSG_PEEK 2
#define MSG_TRUNC 0x20
#define MSG_DONTWAIT 0x40
#define POLLIN 1
#define POLLOUT 4

#define EPERM 1
#define EAGAIN 11
#define EINVAL 22
#define EDESTADDRREQ 89
#define EOPNOTSUPP 95
#define EAFNOSUPPORT 97
#define EADDRINUSE 98
#define EADDRNOTAVAIL 99

struct sockaddr_in { u16 family; u16 port; u32 addr; u8 zero[8]; };
struct iovec { void *base; u64 len; };
struct msghdr { void *name; u32 namelen; struct iovec *iov; u64 iovlen; void *control; u64 controllen; int flags; };
struct pollfd { int fd; short events; short revents; };

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sc(SYS_write, 1, (i64)s, (i64)slen(s), 0); }
static void out_num(i64 v)
{
    char buf[24];
    int i = 23, neg = v < 0;
    u64 u = neg ? (u64)(-v) : (u64)v;
    buf[i] = 0;
    do { buf[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) buf[--i] = '-';
    out(buf + i);
}
static int failures;
static void check(const char *name, int ok, i64 value)
{
    out(ok ? "L19 PASS " : "L19 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static int mcmp(const void *a, const void *b, u64 n)
{
    const u8 *x = a, *y = b;
    for (; n; n--, x++, y++) if (*x != *y) return 1;
    return 0;
}
static void mset(void *p, int v, u64 n) { u8 *d = p; while (n--) *d++ = (u8)v; }
static u16 htons(u16 v) { return (u16)((v << 8) | (v >> 8)); }
static void exit_now(int code) { sc(SYS_exit_group, code, 0, 0, 0); }
static struct sockaddr_in loop(u16 port)
{
    struct sockaddr_in a;
    mset(&a, 0, sizeof(a));
    a.family = AF_INET;
    a.port = htons(port);
    a.addr = 0x0100007f;
    return a;
}
static i64 udp(int flags) { return sc(SYS_socket, AF_INET, SOCK_DGRAM | flags, 0, 0); }
static u16 port_of(int fd)
{
    struct sockaddr_in a;
    u32 len = sizeof(a);
    if (sc(SYS_getsockname, fd, (i64)&a, (i64)&len, 0) != 0) return 0;
    return htons(a.port);
}
static int poll1(int fd, short events)
{
    struct pollfd p = { fd, events, 0 };
    i64 r = sc(SYS_poll, (i64)&p, 1, 0, 0);
    return r < 0 ? (int)r : p.revents;
}
static i64 getopt_int(int fd, int opt)
{
    int v = -1;
    u32 len = sizeof(v);
    i64 r = sc6(SYS_getsockopt, fd, SOL_SOCKET, opt, (i64)&v, (i64)&len, 0);
    return r < 0 ? r * 1000 : v;
}

static void basic_test(void)
{
    struct sockaddr_in a, from;
    u32 len;
    char buf[64];
    i64 r, rx, tx;
    u16 port;

    rx = udp(0);
    check("socket AF_INET SOCK_DGRAM", rx >= 0, rx);
    check("SO_TYPE", getopt_int(rx, SO_TYPE) == SOCK_DGRAM, getopt_int(rx, SO_TYPE));
    check("SO_DOMAIN", getopt_int(rx, SO_DOMAIN) == AF_INET, getopt_int(rx, SO_DOMAIN));
    check("SO_PROTOCOL", getopt_int(rx, SO_PROTOCOL) == IPPROTO_UDP, getopt_int(rx, SO_PROTOCOL));
    len = sizeof(a);
    mset(&a, 0x55, sizeof(a));
    r = sc(SYS_getsockname, rx, (i64)&a, (i64)&len, 0);
    check("getsockname unbound", r == 0 && len == 16 && a.family == AF_INET && a.port == 0 && a.addr == 0, a.port);
    a = loop(0);
    r = sc(SYS_bind, rx, (i64)&a, sizeof(a), 0);
    port = port_of(rx);
    check("bind 127.0.0.1:0", r == 0 && port != 0, r);
    len = sizeof(a);
    sc(SYS_getsockname, rx, (i64)&a, (i64)&len, 0);
    check("getsockname bound", a.addr == 0x0100007f && htons(a.port) == port, a.addr);
    r = sc(SYS_bind, rx, (i64)&a, sizeof(a), 0);
    check("bind twice", r == -EINVAL, r);

    check("poll empty", poll1(rx, POLLIN | POLLOUT) == POLLOUT, poll1(rx, POLLIN | POLLOUT));
    r = sc6(SYS_recvfrom, rx, (i64)buf, sizeof(buf), MSG_DONTWAIT, 0, 0);
    check("MSG_DONTWAIT empty", r == -EAGAIN, r);

    tx = udp(0);
    a = loop(port);
    r = sc6(SYS_sendto, tx, (i64)"hello", 5, 0, (i64)&a, sizeof(a));
    check("sendto", r == 5, r);
    check("sender autobound", port_of(tx) != 0, port_of(tx));
    check("poll readable", (poll1(rx, POLLIN) & POLLIN) != 0, poll1(rx, POLLIN));
    len = sizeof(from);
    mset(&from, 0, sizeof(from));
    mset(buf, 0, sizeof(buf));
    r = sc6(SYS_recvfrom, rx, (i64)buf, sizeof(buf), 0, (i64)&from, (i64)&len);
    check("recvfrom data", r == 5 && !mcmp(buf, "hello", 5), r);
    check("recvfrom address", len == 16 && from.family == AF_INET && from.addr == 0x0100007f &&
          htons(from.port) == port_of(tx), htons(from.port));

    sc6(SYS_sendto, tx, (i64)"ab", 2, 0, (i64)&a, sizeof(a));
    sc6(SYS_sendto, tx, (i64)"cde", 3, 0, (i64)&a, sizeof(a));
    r = sc6(SYS_recvfrom, rx, (i64)buf, sizeof(buf), 0, 0, 0);
    tx = tx;
    {
        i64 r2 = sc6(SYS_recvfrom, rx, (i64)buf, sizeof(buf), 0, 0, 0);
        check("datagram boundaries", r == 2 && r2 == 3, r * 10 + r2);
    }

    sc6(SYS_sendto, tx, (i64)"truncate", 8, 0, (i64)&a, sizeof(a));
    r = sc6(SYS_recvfrom, rx, (i64)buf, 3, 0, 0, 0);
    {
        i64 r2 = sc6(SYS_recvfrom, rx, (i64)buf, sizeof(buf), MSG_DONTWAIT, 0, 0);
        check("short read drops the rest", r == 3 && r2 == -EAGAIN, r * 1000 + r2);
    }
    sc6(SYS_sendto, tx, (i64)"truncate", 8, 0, (i64)&a, sizeof(a));
    r = sc6(SYS_recvfrom, rx, (i64)buf, 3, MSG_TRUNC, 0, 0);
    check("MSG_TRUNC real length", r == 8, r);

    sc6(SYS_sendto, tx, (i64)"peek", 4, 0, (i64)&a, sizeof(a));
    r = sc6(SYS_recvfrom, rx, (i64)buf, sizeof(buf), MSG_PEEK, 0, 0);
    {
        i64 r2 = sc6(SYS_recvfrom, rx, (i64)buf, sizeof(buf), 0, 0, 0);
        check("MSG_PEEK", r == 4 && r2 == 4 && !mcmp(buf, "peek", 4), r);
    }

    sc6(SYS_sendto, tx, (i64)"hello", 5, 0, (i64)&a, sizeof(a));
    {
        struct iovec iov = { buf, 2 };
        struct msghdr m;
        mset(&m, 0, sizeof(m));
        m.name = &from;
        m.namelen = sizeof(from);
        m.iov = &iov;
        m.iovlen = 1;
        r = sc(SYS_recvmsg, rx, (i64)&m, 0, 0);
        check("recvmsg MSG_TRUNC flag and name", r == 2 && (m.flags & MSG_TRUNC) && m.namelen == 16 &&
              htons(from.port) == port_of(tx), m.flags);
    }
    {
        struct iovec iov[2] = { { "one", 3 }, { "two", 3 } };
        struct msghdr m;
        mset(&m, 0, sizeof(m));
        m.name = &a;
        m.namelen = sizeof(a);
        m.iov = iov;
        m.iovlen = 2;
        r = sc(SYS_sendmsg, tx, (i64)&m, 0, 0);
        {
            i64 r2 = sc6(SYS_recvfrom, rx, (i64)buf, sizeof(buf), 0, 0, 0);
            check("sendmsg gathers one datagram", r == 6 && r2 == 6 && !mcmp(buf, "onetwo", 6), r2);
        }
    }

    r = sc(SYS_write, tx, (i64)"x", 1, 0);
    check("write unconnected", r == -EDESTADDRREQ, r);
    r = sc(SYS_connect, tx, (i64)&a, sizeof(a), 0);
    check("connect", r == 0, r);
    len = sizeof(from);
    r = sc(SYS_getpeername, tx, (i64)&from, (i64)&len, 0);
    check("getpeername", r == 0 && htons(from.port) == port, htons(from.port));
    r = sc(SYS_write, tx, (i64)"via-write", 9, 0);
    {
        i64 r2 = sc(SYS_read, rx, (i64)buf, sizeof(buf), 0);
        check("write and read", r == 9 && r2 == 9 && !mcmp(buf, "via-write", 9), r2);
    }
    {
        i64 other = udp(0);
        struct sockaddr_in me = loop(port_of(tx));
        sc6(SYS_sendto, other, (i64)"stranger", 8, 0, (i64)&me, sizeof(me));
        sc6(SYS_sendto, rx, (i64)"peer", 4, 0, (i64)&me, sizeof(me));
        r = sc6(SYS_recvfrom, tx, (i64)buf, sizeof(buf), 0, 0, 0);
        check("connected socket only hears its peer", r == 4 && !mcmp(buf, "peer", 4), r);
        sc(SYS_close, other, 0, 0, 0);
    }

    {
        i64 dup = udp(0);
        struct sockaddr_in same = loop(port);
        r = sc(SYS_bind, dup, (i64)&same, sizeof(same), 0);
        check("bind port in use", r == -EADDRINUSE, r);
        sc(SYS_close, dup, 0, 0, 0);
    }
    {
        i64 far = udp(0);
        struct sockaddr_in na = loop(0);
        na.addr = 0x01ffff0a;
        r = sc(SYS_bind, far, (i64)&na, sizeof(na), 0);
        check("bind foreign address", r == -EADDRNOTAVAIL, r);
        na.family = 1;
        r = sc(SYS_bind, far, (i64)&na, sizeof(na), 0);
        check("bind wrong family", r == -EAFNOSUPPORT || r == -EINVAL, r);
        na.family = AF_INET;
        r = sc(SYS_bind, far, (i64)&na, 4, 0);
        check("bind short address", r == -EINVAL, r);
        sc(SYS_close, far, 0, 0, 0);
    }

    {
        i64 nb = udp(SOCK_NONBLOCK);
        struct sockaddr_in any = loop(0);
        sc(SYS_bind, nb, (i64)&any, sizeof(any), 0);
        r = sc(SYS_read, nb, (i64)buf, sizeof(buf), 0);
        check("SOCK_NONBLOCK read", r == -EAGAIN, r);
        sc(SYS_close, nb, 0, 0, 0);
    }
    {
        i64 tv[2] = { 0, 150000 };
        i64 to = udp(0);
        struct sockaddr_in any = loop(0);
        sc(SYS_bind, to, (i64)&any, sizeof(any), 0);
        r = sc6(SYS_setsockopt, to, SOL_SOCKET, SO_RCVTIMEO, (i64)tv, sizeof(tv), 0);
        {
            i64 r2 = sc(SYS_read, to, (i64)buf, sizeof(buf), 0);
            check("SO_RCVTIMEO", r == 0 && r2 == -EAGAIN, r2);
        }
        sc(SYS_close, to, 0, 0, 0);
    }

    {
        i64 pid = sc(SYS_fork, 0, 0, 0, 0);
        int status = 0;
        if (pid == 0)
        {
            i64 c = udp(0);
            struct sockaddr_in dst = loop(port);
            sc6(SYS_sendto, c, (i64)"child", 5, 0, (i64)&dst, sizeof(dst));
            exit_now(0);
        }
        r = sc6(SYS_recvfrom, rx, (i64)buf, sizeof(buf), 0, 0, 0);
        sc6(SYS_wait4, pid, (i64)&status, 0, 0, 0, 0);
        check("datagram from a forked child", r == 5 && !mcmp(buf, "child", 5), r);
    }

    sc(SYS_close, tx, 0, 0, 0);
    sc(SYS_close, rx, 0, 0, 0);

    {
        int sv[2];
        r = sc(SYS_socketpair, AF_INET, SOCK_DGRAM, 0, (i64)sv);
        check("socketpair AF_INET", r == -EOPNOTSUPP, r);
        r = sc(SYS_socket, AF_INET, SOCK_RAW, 1, 0);
        check("raw socket refused", r == -EPERM || r >= 0, r);
        if (r >= 0) sc(SYS_close, r, 0, 0, 0);
    }
}

static int main_c(void)
{
    basic_test();
    out("L19 DONE ");
    out_num(failures);
    out("\n");
    return failures;
}

__attribute__((used)) static void start_c(void) { sc(SYS_exit_group, main_c(), 0, 0, 0); }

__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xor %ebp, %ebp\n"
        "    and $-16, %rsp\n"
        "    call start_c\n"
        "    hlt\n");
