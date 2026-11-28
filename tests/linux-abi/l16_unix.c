/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l16_unix.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of AF_UNIX sockets:
 *              socketpair, SOCK_DGRAM and SOCK_SEQPACKET message boundaries,
 *              sendto/recvfrom, sendmsg/recvmsg, SCM_RIGHTS (also to a forked
 *              child), SCM_CREDENTIALS with SO_PASSCRED, MSG_PEEK,
 *              MSG_DONTWAIT, MSG_WAITALL, MSG_TRUNC, MSG_CTRUNC, MSG_NOSIGNAL,
 *              shutdown, getsockname/getpeername, abstract and autobound
 *              addresses, getsockopt/setsockopt, FIONREAD, poll.
 *
 * Prints "L16 PASS <name>" or "L16 FAIL <name> <value>", then
 * "L16 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l16unix.exe l16_unix.c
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

/* Linux x86-64 system call numbers (arch/x86/entry/syscalls/syscall_64.tbl) */
#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_stat        4
#define SYS_poll        7
#define SYS_rt_sigaction 13
#define SYS_ioctl       16
#define SYS_readv       19
#define SYS_writev      20
#define SYS_pipe        22
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_socket      41
#define SYS_connect     42
#define SYS_accept      43
#define SYS_sendto      44
#define SYS_recvfrom    45
#define SYS_sendmsg     46
#define SYS_recvmsg     47
#define SYS_shutdown    48
#define SYS_bind        49
#define SYS_listen      50
#define SYS_getsockname 51
#define SYS_getpeername 52
#define SYS_socketpair  53
#define SYS_setsockopt  54
#define SYS_getsockopt  55
#define SYS_fork        57
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_fcntl       72
#define SYS_unlink      87
#define SYS_getuid      102
#define SYS_getgid      104
#define SYS_exit_group  231

#define AF_UNIX 1
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_RAW 3
#define SOCK_SEQPACKET 5
#define SOCK_NONBLOCK 04000
#define SOCK_CLOEXEC 02000000

#define SOL_SOCKET 1
#define SO_TYPE 3
#define SO_ERROR 4
#define SO_SNDBUF 7
#define SO_RCVBUF 8
#define SO_PASSCRED 16
#define SO_PEERCRED 17
#define SO_ACCEPTCONN 30
#define SO_PROTOCOL 38
#define SO_DOMAIN 39
#define SCM_RIGHTS 1
#define SCM_CREDENTIALS 2

#define MSG_PEEK 2
#define MSG_CTRUNC 8
#define MSG_TRUNC 0x20
#define MSG_DONTWAIT 0x40
#define MSG_WAITALL 0x100
#define MSG_NOSIGNAL 0x4000
#define MSG_CMSG_CLOEXEC 0x40000000

#define SHUT_RD 0
#define SHUT_WR 1
#define SHUT_RDWR 2

#define POLLIN 1
#define POLLOUT 4
#define POLLHUP 0x10
#define POLLRDHUP 0x2000

#define FIONREAD 0x541B
#define F_GETFD 1

#define EBADF 9
#define EAGAIN 11
#define ENOENT 2
#define EINVAL 22
#define EPIPE 32
#define ENOTSOCK 88
#define EDESTADDRREQ 89
#define EMSGSIZE 90
#define ENOPROTOOPT 92
#define ESOCKTNOSUPPORT 94
#define EOPNOTSUPP 95
#define EADDRINUSE 98
#define EISCONN 106
#define ENOTCONN 107
#define ECONNREFUSED 111

struct iovec { void *base; u64 len; };
struct msghdr
{
    void *name;
    u32 namelen;
    struct iovec *iov;
    u64 iovlen;
    void *control;
    u64 controllen;
    int flags;
};
struct cmsghdr { u64 len; int level; int type; };
struct ucred { u32 pid; u32 uid; u32 gid; };
struct sockaddr_un { u16 family; char path[108]; };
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
    out(ok ? "L16 PASS " : "L16 FAIL ");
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
static void mcpy(void *d, const void *s, u64 n) { u8 *x = d; const u8 *y = s; while (n--) *x++ = *y++; }
static void nap(i64 ms) { i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 }; sc(SYS_nanosleep, (i64)ts, 0, 0, 0); }
static void exit_now(int code) { sc(SYS_exit_group, code, 0, 0, 0); }
static int wait_status(i64 pid)
{
    int status = 0;
    i64 r = sc6(SYS_wait4, pid, (i64)&status, 0, 0, 0, 0);
    return (r < 0) ? -1 : status;
}
static i64 pair(int type, int sv[2]) { return sc(SYS_socketpair, AF_UNIX, type, 0, (i64)sv); }
static i64 sendb(int fd, const char *s, u64 n, int flags) { return sc6(SYS_sendto, fd, (i64)s, (i64)n, flags, 0, 0); }
static i64 recvb(int fd, void *b, u64 n, int flags) { return sc6(SYS_recvfrom, fd, (i64)b, (i64)n, flags, 0, 0); }
static u32 addr_of(struct sockaddr_un *a, const char *path)
{
    u64 n = slen(path);
    mset(a, 0, sizeof(*a));
    a->family = AF_UNIX;
    mcpy(a->path, path, n);
    return (u32)(2 + n + 1);
}
static u32 abstract_of(struct sockaddr_un *a, const char *name)
{
    u64 n = slen(name);
    mset(a, 0, sizeof(*a));
    a->family = AF_UNIX;
    mcpy(a->path + 1, name, n);
    return (u32)(2 + 1 + n);
}
static i64 getopt_int(int fd, int opt)
{
    int v = -12345;
    u32 len = sizeof(v);
    i64 r = sc6(SYS_getsockopt, fd, SOL_SOCKET, opt, (i64)&v, (i64)&len, 0);
    if (r < 0) return r * 1000;
    if (len != sizeof(v)) return -999;
    return v;
}
static i64 setopt_int(int fd, int opt, int v)
{
    return sc6(SYS_setsockopt, fd, SOL_SOCKET, opt, (i64)&v, sizeof(v), 0);
}
static int poll1(int fd, short events)
{
    struct pollfd p = { fd, events, 0 };
    i64 r = sc(SYS_poll, (i64)&p, 1, 0, 0);
    return (r < 0) ? (int)r : p.revents;
}

static void pair_test(void)
{
    int sv[2], w[2];
    char buf[64];
    i64 r;

    r = pair(SOCK_STREAM, sv);
    check("socketpair stream", r == 0 && sv[0] >= 0 && sv[1] > sv[0], r);
    r = sc(SYS_write, sv[0], (i64)"ping", 4, 0);
    mset(buf, 0, sizeof(buf));
    check("stream a to b", r == 4 && sc(SYS_read, sv[1], (i64)buf, 64, 0) == 4 && !mcmp(buf, "ping", 4), r);
    r = sc(SYS_write, sv[1], (i64)"pong!", 5, 0);
    check("stream b to a", r == 5 && sc(SYS_read, sv[0], (i64)buf, 64, 0) == 5 && !mcmp(buf, "pong!", 5), r);
    sc(SYS_write, sv[0], (i64)"ab", 2, 0);
    sc(SYS_write, sv[0], (i64)"cd", 2, 0);
    r = sc(SYS_read, sv[1], (i64)buf, 64, 0);
    check("stream joins writes", r == 4 && !mcmp(buf, "abcd", 4), r);

    sc(SYS_write, sv[0], (i64)"xyz", 3, 0);
    r = recvb(sv[1], buf, 64, MSG_PEEK);
    check("MSG_PEEK keeps data", r == 3 && recvb(sv[1], buf, 64, 0) == 3 && !mcmp(buf, "xyz", 3), r);
    r = recvb(sv[1], buf, 64, MSG_DONTWAIT);
    check("MSG_DONTWAIT empty", r == -EAGAIN, r);
    sc(SYS_write, sv[0], (i64)"12345", 5, 0);
    r = 0;
    sc(SYS_ioctl, sv[1], FIONREAD, (i64)&r, 0);
    check("FIONREAD stream", (int)r == 5, r);
    recvb(sv[1], buf, 64, 0);

    r = pair(SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, w);
    check("socketpair flags", r == 0 && sc(SYS_fcntl, w[0], F_GETFD, 0, 0) == 1 &&
          sc(SYS_read, w[1], (i64)buf, 1, 0) == -EAGAIN, r);
    sc(SYS_close, w[0], 0, 0, 0);
    sc(SYS_close, w[1], 0, 0, 0);

    r = pair(SOCK_STREAM | 0x100, w);
    check("socketpair bad flags", r == -EINVAL, r);
    r = sc(SYS_socketpair, AF_UNIX, 7, 0, (i64)w);
    check("socketpair bad type", r == -ESOCKTNOSUPPORT, r);
    r = sc(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, 1);
    check("socketpair bad pointer", r == -14, r);

    check("SO_TYPE stream", getopt_int(sv[0], SO_TYPE) == SOCK_STREAM, getopt_int(sv[0], SO_TYPE));
    check("SO_DOMAIN", getopt_int(sv[0], SO_DOMAIN) == AF_UNIX, getopt_int(sv[0], SO_DOMAIN));
    check("SO_PROTOCOL", getopt_int(sv[0], SO_PROTOCOL) == 0, getopt_int(sv[0], SO_PROTOCOL));
    check("SO_ERROR", getopt_int(sv[0], SO_ERROR) == 0, getopt_int(sv[0], SO_ERROR));
    check("SO_ACCEPTCONN", getopt_int(sv[0], SO_ACCEPTCONN) == 0, getopt_int(sv[0], SO_ACCEPTCONN));
    r = setopt_int(sv[0], SO_SNDBUF, 65536);
    check("SO_SNDBUF doubled", r == 0 && getopt_int(sv[0], SO_SNDBUF) == 131072, getopt_int(sv[0], SO_SNDBUF));
    r = setopt_int(sv[0], SO_RCVBUF, 65536);
    check("SO_RCVBUF doubled", r == 0 && getopt_int(sv[0], SO_RCVBUF) == 131072, getopt_int(sv[0], SO_RCVBUF));
    r = getopt_int(sv[0], 9999);
    check("unknown option", r == -ENOPROTOOPT * 1000, r);
    {
        struct ucred c;
        u32 len = sizeof(c);
        r = sc6(SYS_getsockopt, sv[0], SOL_SOCKET, SO_PEERCRED, (i64)&c, (i64)&len, 0);
        check("SO_PEERCRED socketpair", r == 0 && len == 12 && c.pid == (u32)sc(SYS_getpid, 0, 0, 0, 0) &&
              c.uid == (u32)sc(SYS_getuid, 0, 0, 0, 0) && c.gid == (u32)sc(SYS_getgid, 0, 0, 0, 0), r);
    }
    {
        int p[2];
        sc(SYS_pipe, (i64)p, 0, 0, 0);
        r = getopt_int(p[0], SO_TYPE);
        check("getsockopt not a socket", r == -ENOTSOCK * 1000, r);
        r = sc(SYS_shutdown, p[0], SHUT_RD, 0, 0);
        check("shutdown not a socket", r == -ENOTSOCK, r);
        sc(SYS_close, p[0], 0, 0, 0);
        sc(SYS_close, p[1], 0, 0, 0);
    }

    r = sc(SYS_shutdown, sv[0], 5, 0, 0);
    check("shutdown bad how", r == -EINVAL, r);
    r = sc(SYS_shutdown, sv[0], SHUT_WR, 0, 0);
    check("shutdown SHUT_WR", r == 0, r);
    r = poll1(sv[1], POLLIN | POLLRDHUP);
    check("poll after peer SHUT_WR", r == (POLLIN | POLLRDHUP), r);
    r = sc(SYS_read, sv[1], (i64)buf, 64, 0);
    check("read EOF after SHUT_WR", r == 0, r);
    r = sendb(sv[0], "z", 1, MSG_NOSIGNAL);
    check("send after own SHUT_WR", r == -EPIPE, r);
    r = sc(SYS_write, sv[1], (i64)"back", 4, 0);
    check("other way still open", r == 4 && sc(SYS_read, sv[0], (i64)buf, 64, 0) == 4, r);
    r = sc(SYS_shutdown, sv[0], SHUT_RD, 0, 0);
    r = sc(SYS_read, sv[0], (i64)buf, 64, 0);
    check("read after own SHUT_RD", r == 0, r);
    sc(SYS_close, sv[0], 0, 0, 0);
    r = poll1(sv[1], POLLIN | POLLOUT);
    check("poll after peer close", r == (POLLIN | POLLOUT | POLLHUP), r);
    r = sendb(sv[1], "z", 1, MSG_NOSIGNAL);
    check("send to closed peer", r == -EPIPE, r);
    sc(SYS_close, sv[1], 0, 0, 0);
}

static void sigpipe_test(void)
{
    int sv[2];
    i64 pid, r;
    int status;

    pair(SOCK_STREAM, sv);
    sc(SYS_close, sv[1], 0, 0, 0);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        sendb(sv[0], "x", 1, 0);
        exit_now(0);
    }
    status = wait_status(pid);
    check("send raises SIGPIPE", (status & 0x7f) == 13, status);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        r = sendb(sv[0], "x", 1, MSG_NOSIGNAL);
        exit_now(r == -EPIPE ? 0 : 1);
    }
    status = wait_status(pid);
    check("MSG_NOSIGNAL no SIGPIPE", status == 0, status);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        struct iovec iov = { "x", 1 };
        struct msghdr m;
        mset(&m, 0, sizeof(m));
        m.iov = &iov;
        m.iovlen = 1;
        sc(SYS_sendmsg, sv[0], (i64)&m, 0, 0);
        exit_now(0);
    }
    status = wait_status(pid);
    check("sendmsg raises SIGPIPE", (status & 0x7f) == 13, status);
    sc(SYS_close, sv[0], 0, 0, 0);
}

static void dgram_test(void)
{
    int sv[2];
    char buf[64];
    struct iovec iov[2];
    struct msghdr m;
    i64 r, n;

    r = pair(SOCK_DGRAM, sv);
    check("socketpair dgram", r == 0, r);
    check("SO_TYPE dgram", getopt_int(sv[0], SO_TYPE) == SOCK_DGRAM, getopt_int(sv[0], SO_TYPE));
    sc(SYS_write, sv[0], (i64)"ab", 2, 0);
    sc(SYS_write, sv[0], (i64)"cde", 3, 0);
    r = 0;
    sc(SYS_ioctl, sv[1], FIONREAD, (i64)&r, 0);
    check("FIONREAD dgram is next message", (int)r == 2, r);
    r = sc(SYS_read, sv[1], (i64)buf, 64, 0);
    n = sc(SYS_read, sv[1], (i64)buf + 10, 64, 0);
    check("dgram keeps boundaries", r == 2 && n == 3 && !mcmp(buf, "ab", 2) && !mcmp(buf + 10, "cde", 3), r * 10 + n);

    sc(SYS_write, sv[0], (i64)"hello", 5, 0);
    r = recvb(sv[1], buf, 2, 0);
    n = recvb(sv[1], buf, 64, MSG_DONTWAIT);
    check("dgram short read drops rest", r == 2 && n == -EAGAIN, r * 1000 + n);

    sc(SYS_write, sv[0], (i64)"hello", 5, 0);
    r = recvb(sv[1], buf, 1, MSG_TRUNC);
    check("MSG_TRUNC gives real length", r == 5, r);

    sc(SYS_write, sv[0], (i64)"hello", 5, 0);
    iov[0].base = buf;
    iov[0].len = 3;
    mset(&m, 0, sizeof(m));
    m.iov = iov;
    m.iovlen = 1;
    r = sc(SYS_recvmsg, sv[1], (i64)&m, 0, 0);
    check("recvmsg MSG_TRUNC flag", r == 3 && (m.flags & MSG_TRUNC), m.flags);

    iov[0].base = "one";
    iov[0].len = 3;
    iov[1].base = "two";
    iov[1].len = 3;
    r = sc(SYS_writev, sv[0], (i64)iov, 2, 0);
    n = sc(SYS_read, sv[1], (i64)buf, 64, 0);
    check("writev is one datagram", r == 6 && n == 6 && !mcmp(buf, "onetwo", 6), n);

    r = sendb(sv[0], "", 0, 0);
    n = sc(SYS_read, sv[1], (i64)buf, 64, 0);
    check("empty datagram", r == 0 && n == 0, r * 10 + n);

    for (n = 0; n < 100000; n++)
    {
        r = sendb(sv[0], "f", 1, MSG_DONTWAIT);
        if (r != 1) break;
    }
    check("dgram queue fills", r == -EAGAIN && n > 8, n);
    check("poll full dgram no POLLOUT", !(poll1(sv[0], POLLOUT) & POLLOUT), poll1(sv[0], POLLOUT));
    sc(SYS_close, sv[0], 0, 0, 0);
    sc(SYS_close, sv[1], 0, 0, 0);
}

static void seqpacket_test(void)
{
    int sv[2], l, c, a;
    char buf[64];
    struct sockaddr_un sa;
    u32 len;
    i64 r, n;

    r = pair(SOCK_SEQPACKET, sv);
    check("socketpair seqpacket", r == 0, r);
    sc(SYS_write, sv[0], (i64)"ab", 2, 0);
    sc(SYS_write, sv[0], (i64)"cde", 3, 0);
    r = sc(SYS_read, sv[1], (i64)buf, 64, 0);
    n = sc(SYS_read, sv[1], (i64)buf, 64, 0);
    check("seqpacket keeps boundaries", r == 2 && n == 3, r * 10 + n);
    sc(SYS_close, sv[0], 0, 0, 0);
    r = sc(SYS_read, sv[1], (i64)buf, 64, 0);
    check("seqpacket EOF", r == 0, r);
    sc(SYS_close, sv[1], 0, 0, 0);

    sc(SYS_unlink, (i64)"/tmp/l16sp", 0, 0, 0);
    l = (int)sc(SYS_socket, AF_UNIX, SOCK_SEQPACKET, 0, 0);
    len = addr_of(&sa, "/tmp/l16sp");
    r = sc(SYS_bind, l, (i64)&sa, len, 0);
    r = r ? r : sc(SYS_listen, l, 4, 0, 0);
    check("seqpacket listen", r == 0 && getopt_int(l, SO_ACCEPTCONN) == 1, r);
    c = (int)sc(SYS_socket, AF_UNIX, SOCK_SEQPACKET, 0, 0);
    r = sc(SYS_connect, c, (i64)&sa, len, 0);
    a = (int)sc(SYS_accept, l, 0, 0, 0);
    check("seqpacket connect and accept", r == 0 && a >= 0, r);
    sendb(c, "m1", 2, 0);
    sendb(c, "m22", 3, 0);
    r = recvb(a, buf, 64, 0);
    n = recvb(a, buf, 64, 0);
    check("seqpacket connected boundaries", r == 2 && n == 3, r * 10 + n);
    sc(SYS_close, a, 0, 0, 0);
    sc(SYS_close, c, 0, 0, 0);
    sc(SYS_close, l, 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l16sp", 0, 0, 0);
}

static int send_fd(int sock, int fd, const char *data)
{
    union { struct cmsghdr h; char b[24]; } u;
    struct iovec iov = { (void *)data, 1 };
    struct msghdr m;

    mset(&u, 0, sizeof(u));
    u.h.len = 20;
    u.h.level = SOL_SOCKET;
    u.h.type = SCM_RIGHTS;
    mcpy(u.b + 16, &fd, 4);
    mset(&m, 0, sizeof(m));
    m.iov = &iov;
    m.iovlen = 1;
    m.control = &u;
    m.controllen = 24;
    return (int)sc(SYS_sendmsg, sock, (i64)&m, 0, 0);
}

static int recv_fd(int sock, int flags, char *data, int *mflags)
{
    union { struct cmsghdr h; char b[24]; } u;
    struct iovec iov = { data, 1 };
    struct msghdr m;
    int fd = -1;
    i64 r;

    mset(&u, 0, sizeof(u));
    mset(&m, 0, sizeof(m));
    m.iov = &iov;
    m.iovlen = 1;
    m.control = &u;
    m.controllen = 24;
    r = sc(SYS_recvmsg, sock, (i64)&m, flags, 0);
    if (mflags) *mflags = m.flags;
    if (r != 1) return (int)(r < 0 ? r : -1000);
    if (m.controllen != 24 || u.h.len != 20 || u.h.level != SOL_SOCKET || u.h.type != SCM_RIGHTS)
        return -2000 - (int)m.controllen;
    mcpy(&fd, u.b + 16, 4);
    return fd;
}

static void rights_test(void)
{
    int sv[2], p[2], fd, flags, status;
    char c, buf[16];
    i64 r, pid;

    pair(SOCK_STREAM, sv);
    sc(SYS_pipe, (i64)p, 0, 0, 0);
    r = send_fd(sv[0], p[0], "A");
    check("sendmsg SCM_RIGHTS", r == 1, r);
    fd = recv_fd(sv[1], 0, &c, &flags);
    check("recvmsg SCM_RIGHTS", fd >= 0 && fd != p[0] && c == 'A', fd);
    sc(SYS_write, p[1], (i64)"via", 3, 0);
    r = sc(SYS_read, fd, (i64)buf, 16, 0);
    check("received fd is the pipe", r == 3 && !mcmp(buf, "via", 3), r);
    check("received fd not cloexec", sc(SYS_fcntl, fd, F_GETFD, 0, 0) == 0, sc(SYS_fcntl, fd, F_GETFD, 0, 0));
    sc(SYS_close, fd, 0, 0, 0);

    send_fd(sv[0], p[0], "B");
    fd = recv_fd(sv[1], MSG_CMSG_CLOEXEC, &c, &flags);
    check("MSG_CMSG_CLOEXEC", fd >= 0 && sc(SYS_fcntl, fd, F_GETFD, 0, 0) == 1, fd);
    sc(SYS_close, fd, 0, 0, 0);

    r = send_fd(sv[0], 200, "C");
    check("SCM_RIGHTS bad fd", r == -EBADF, r);

    {
        union { struct cmsghdr h; char b[24]; } u;
        struct iovec iov = { (void *)"U", 1 };
        struct msghdr m;
        int i, ok = 1;

        for (i = 0; i < 64 && ok; i++)
        {
            mset(&u, 0, sizeof(u));
            u.h.len = 20;
            u.h.level = SOL_SOCKET;
            u.h.type = SCM_RIGHTS;
            mcpy(u.b + 16, &p[0], 4);
            mset(&m, 0, sizeof(m));
            m.iov = &iov;
            m.iovlen = 1;
            m.control = &u;
            m.controllen = 20;
            r = sc(SYS_sendmsg, sv[0], (i64)&m, 0, 0);
            fd = recv_fd(sv[1], 0, &c, &flags);
            ok = r == 1 && fd >= 0 && c == 'U';
            if (fd >= 0) sc(SYS_close, fd, 0, 0, 0);
        }
        check("SCM_RIGHTS unpadded controllen 20", ok, r);
    }

    send_fd(sv[0], p[0], "D");
    {
        struct iovec iov = { &c, 1 };
        struct msghdr m;
        char small[8];
        mset(&m, 0, sizeof(m));
        m.iov = &iov;
        m.iovlen = 1;
        m.control = small;
        m.controllen = sizeof(small);
        r = sc(SYS_recvmsg, sv[1], (i64)&m, 0, 0);
        check("small control MSG_CTRUNC", r == 1 && (m.flags & MSG_CTRUNC) && m.controllen == 0, m.flags);
    }

    sc(SYS_write, sv[0], (i64)"xy", 2, 0);
    send_fd(sv[0], p[0], "E");
    sc(SYS_write, sv[0], (i64)"zw", 2, 0);
    {
        union { struct cmsghdr h; char b[24]; } u;
        struct iovec iov = { buf, 16 };
        struct msghdr m;
        mset(&m, 0, sizeof(m));
        m.iov = &iov;
        m.iovlen = 1;
        m.control = &u;
        m.controllen = 24;
        r = sc(SYS_recvmsg, sv[1], (i64)&m, 0, 0);
        check("stream read stops after fds", r == 3 && !mcmp(buf, "xyE", 3) && m.controllen == 24, r);
        if (m.controllen == 24) { mcpy(&fd, u.b + 16, 4); sc(SYS_close, fd, 0, 0, 0); }
        r = sc(SYS_read, sv[1], (i64)buf, 16, 0);
        check("rest after fds", r == 2 && !mcmp(buf, "zw", 2), r);
    }

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        int got = recv_fd(sv[1], 0, &c, 0);
        if (got < 0) exit_now(2);
        sc(SYS_write, got, (i64)"child", 5, 0);
        exit_now(0);
    }
    sc(SYS_close, p[1], 0, 0, 0);
    {
        int q[2];
        sc(SYS_pipe, (i64)q, 0, 0, 0);
        send_fd(sv[0], q[1], "F");
        sc(SYS_close, q[1], 0, 0, 0);
        status = wait_status(pid);
        r = sc(SYS_read, q[0], (i64)buf, 16, 0);
        check("fd passed to forked child", status == 0 && r == 5 && !mcmp(buf, "child", 5), status * 100 + r);
        r = sc(SYS_read, q[0], (i64)buf, 16, 0);
        check("passed fd closed by child exit", r == 0, r);
        sc(SYS_close, q[0], 0, 0, 0);
    }

    send_fd(sv[0], p[0], "G");
    sc(SYS_close, sv[1], 0, 0, 0);
    sc(SYS_close, sv[0], 0, 0, 0);
    sc(SYS_close, p[0], 0, 0, 0);
}

static void cred_test(void)
{
    int sv[2];
    union { struct cmsghdr h; char b[32]; } u;
    struct ucred cr;
    struct iovec iov;
    struct msghdr m;
    char c;
    i64 r;

    pair(SOCK_DGRAM, sv);
    r = setopt_int(sv[1], SO_PASSCRED, 1);
    check("SO_PASSCRED set", r == 0 && getopt_int(sv[1], SO_PASSCRED) == 1, r);
    sc(SYS_write, sv[0], (i64)"c", 1, 0);
    iov.base = &c;
    iov.len = 1;
    mset(&m, 0, sizeof(m));
    mset(&u, 0, sizeof(u));
    m.iov = &iov;
    m.iovlen = 1;
    m.control = &u;
    m.controllen = sizeof(u);
    r = sc(SYS_recvmsg, sv[1], (i64)&m, 0, 0);
    mcpy(&cr, u.b + 16, 12);
    check("SCM_CREDENTIALS received", r == 1 && u.h.level == SOL_SOCKET && u.h.type == SCM_CREDENTIALS &&
          u.h.len == 28 && m.controllen == 32, (i64)m.controllen * 100 + u.h.type);
    check("credentials are the sender's", cr.pid == (u32)sc(SYS_getpid, 0, 0, 0, 0) &&
          cr.uid == (u32)sc(SYS_getuid, 0, 0, 0, 0) && cr.gid == (u32)sc(SYS_getgid, 0, 0, 0, 0), cr.pid);

    mset(&u, 0, sizeof(u));
    u.h.len = 28;
    u.h.level = SOL_SOCKET;
    u.h.type = SCM_CREDENTIALS;
    cr.pid = 1;
    mcpy(u.b + 16, &cr, 12);
    mset(&m, 0, sizeof(m));
    m.iov = &iov;
    m.iovlen = 1;
    m.control = &u;
    m.controllen = 32;
    r = sc(SYS_sendmsg, sv[0], (i64)&m, 0, 0);
    check("forged pid", sc(SYS_getuid, 0, 0, 0, 0) == 0 ? r == 1 : r == -1, r);
    mset(&m, 0, sizeof(m));
    m.iov = &iov;
    m.iovlen = 1;
    m.control = &u;
    m.controllen = 32;
    u.h.type = 77;
    r = sc(SYS_sendmsg, sv[0], (i64)&m, 0, 0);
    check("unknown cmsg type", r == -EINVAL, r);
    sc(SYS_close, sv[0], 0, 0, 0);
    sc(SYS_close, sv[1], 0, 0, 0);
}

static void path_test(void)
{
    struct sockaddr_un sa, got;
    char buf[64];
    int l, c, a, d1, d2;
    u32 len, glen;
    i64 r, pid;
    int status;

    sc(SYS_unlink, (i64)"/tmp/l16s", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l16c", 0, 0, 0);
    l = (int)sc(SYS_socket, AF_UNIX, SOCK_STREAM, 0, 0);
    len = addr_of(&sa, "/tmp/l16s");
    sc(SYS_bind, l, (i64)&sa, len, 0);
    sc(SYS_listen, l, 4, 0, 0);
    glen = sizeof(got);
    r = sc(SYS_getsockname, l, (i64)&got, (i64)&glen, 0);
    check("getsockname path", r == 0 && glen == len && !mcmp(got.path, "/tmp/l16s", 10), glen);
    glen = sizeof(got);
    r = sc(SYS_getpeername, l, (i64)&got, (i64)&glen, 0);
    check("getpeername listener", r == -ENOTCONN, r);

    c = (int)sc(SYS_socket, AF_UNIX, SOCK_STREAM, 0, 0);
    glen = sizeof(got);
    r = sc(SYS_getsockname, c, (i64)&got, (i64)&glen, 0);
    check("getsockname unbound", r == 0 && glen == 2 && got.family == AF_UNIX, glen);
    sc(SYS_connect, c, (i64)&sa, len, 0);
    glen = sizeof(got);
    r = sc(SYS_getpeername, c, (i64)&got, (i64)&glen, 0);
    check("getpeername client", r == 0 && glen == len && !mcmp(got.path, "/tmp/l16s", 10), glen);
    glen = sizeof(got);
    mset(&got, 0x55, sizeof(got));
    a = (int)sc(SYS_accept, l, (i64)&got, (i64)&glen, 0);
    check("accept unbound peer", a >= 0 && glen == 2 && got.family == AF_UNIX, glen);
    glen = sizeof(got);
    r = sc(SYS_getsockname, a, (i64)&got, (i64)&glen, 0);
    check("getsockname accepted", r == 0 && glen == len && !mcmp(got.path, "/tmp/l16s", 10), glen);
    glen = 4;
    r = sc(SYS_getsockname, a, (i64)&got, (i64)&glen, 0);
    check("getsockname short buffer", r == 0 && glen == len, glen);
    {
        struct ucred cr;
        u32 cl = sizeof(cr);
        r = sc6(SYS_getsockopt, a, SOL_SOCKET, SO_PEERCRED, (i64)&cr, (i64)&cl, 0);
        check("SO_PEERCRED accepted", r == 0 && cr.pid == (u32)sc(SYS_getpid, 0, 0, 0, 0), cr.pid);
    }
    r = sc(SYS_connect, c, (i64)&sa, len, 0);
    check("connect twice", r == -EISCONN, r);

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        nap(100);
        sendb(c, "part1", 5, 0);
        nap(100);
        sendb(c, "part2", 5, 0);
        exit_now(0);
    }
    r = recvb(a, buf, 10, MSG_WAITALL);
    status = wait_status(pid);
    check("MSG_WAITALL", r == 10 && !mcmp(buf, "part1part2", 10) && status == 0, r);
    sc(SYS_close, a, 0, 0, 0);
    sc(SYS_close, c, 0, 0, 0);

    c = (int)sc(SYS_socket, AF_UNIX, SOCK_STREAM, 0, 0);
    glen = addr_of(&got, "/tmp/l16c");
    sc(SYS_bind, c, (i64)&got, glen, 0);
    sc(SYS_connect, c, (i64)&sa, len, 0);
    glen = sizeof(got);
    a = (int)sc(SYS_accept, l, (i64)&got, (i64)&glen, 0);
    check("accept bound peer", a >= 0 && glen == 2 + 10 && !mcmp(got.path, "/tmp/l16c", 10), glen);
    sc(SYS_close, a, 0, 0, 0);
    sc(SYS_close, c, 0, 0, 0);
    sc(SYS_close, l, 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l16s", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l16c", 0, 0, 0);

    sc(SYS_unlink, (i64)"/tmp/l16d", 0, 0, 0);
    d1 = (int)sc(SYS_socket, AF_UNIX, SOCK_DGRAM, 0, 0);
    len = addr_of(&sa, "/tmp/l16d");
    r = sc(SYS_bind, d1, (i64)&sa, len, 0);
    check("dgram bind", r == 0, r);
    d2 = (int)sc(SYS_socket, AF_UNIX, SOCK_DGRAM, 0, 0);
    r = sendb(d2, "x", 1, 0);
    check("dgram send unconnected", r == -ENOTCONN, r);
    r = sc6(SYS_sendto, d2, (i64)"to", 2, 0, (i64)&sa, len);
    check("dgram sendto path", r == 2, r);
    glen = sizeof(got);
    mset(&got, 0x55, sizeof(got));
    r = sc6(SYS_recvfrom, d1, (i64)buf, 64, 0, (i64)&got, (i64)&glen);
    check("recvfrom unbound sender", r == 2 && glen == 0, glen);
    glen = addr_of(&got, "/tmp/l16c");
    sc(SYS_bind, d2, (i64)&got, glen, 0);
    sc6(SYS_sendto, d2, (i64)"to2", 3, 0, (i64)&sa, len);
    glen = sizeof(got);
    r = sc6(SYS_recvfrom, d1, (i64)buf, 64, 0, (i64)&got, (i64)&glen);
    check("recvfrom bound sender", r == 3 && glen == 12 && !mcmp(got.path, "/tmp/l16c", 10), glen);
    r = sc6(SYS_sendto, d1, (i64)"re", 2, 0, (i64)&got, glen);
    check("dgram reply", r == 2 && recvb(d2, buf, 64, 0) == 2, r);
    r = sc(SYS_connect, d2, (i64)&sa, len, 0);
    check("dgram connect", r == 0 && sendb(d2, "cc", 2, 0) == 2 && recvb(d1, buf, 64, 0) == 2, r);
    glen = sizeof(got);
    r = sc(SYS_getpeername, d2, (i64)&got, (i64)&glen, 0);
    check("dgram getpeername", r == 0 && glen == len, r);
    {
        struct sockaddr_un none;
        u32 nl = addr_of(&none, "/tmp/l16-none");
        r = sc6(SYS_sendto, d2, (i64)"x", 1, 0, (i64)&none, nl);
        check("dgram sendto missing path", r == -ENOENT, r);
        r = sc(SYS_open, (i64)"/tmp/l16-none", 0101, 0644, 0);
        sc(SYS_close, r, 0, 0, 0);
        r = sc6(SYS_sendto, d2, (i64)"x", 1, 0, (i64)&none, nl);
        check("dgram sendto regular file", r == -ECONNREFUSED, r);
        sc(SYS_unlink, (i64)"/tmp/l16-none", 0, 0, 0);
    }
    sc(SYS_close, d1, 0, 0, 0);
    r = sendb(d2, "x", 1, 0);
    check("dgram peer gone", r == -ECONNREFUSED, r);
    sc(SYS_close, d2, 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l16d", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l16c", 0, 0, 0);

    r = sc(SYS_socket, AF_UNIX, SOCK_RAW, 0, 0);
    check("SOCK_RAW is dgram", r >= 0 && getopt_int((int)r, SO_TYPE) == SOCK_DGRAM, r);
    sc(SYS_close, r, 0, 0, 0);
    r = sc(SYS_socket, AF_UNIX, 6, 0, 0);
    check("socket bad type", r == -ESOCKTNOSUPPORT, r);
}

static void abstract_test(void)
{
    struct sockaddr_un sa, got;
    char buf[16];
    int l, l2, c, a;
    u32 len, glen;
    i64 r;
    u64 st[18];

    l = (int)sc(SYS_socket, AF_UNIX, SOCK_STREAM, 0, 0);
    len = abstract_of(&sa, "tm-l16-abs");
    r = sc(SYS_bind, l, (i64)&sa, len, 0);
    check("abstract bind", r == 0, r);
    l2 = (int)sc(SYS_socket, AF_UNIX, SOCK_STREAM, 0, 0);
    r = sc(SYS_bind, l2, (i64)&sa, len, 0);
    check("abstract name in use", r == -EADDRINUSE, r);
    r = sc(SYS_stat, (i64)"tm-l16-abs", (i64)st, 0, 0);
    check("abstract makes no file", r == -ENOENT, r);
    sc(SYS_listen, l, 4, 0, 0);
    glen = sizeof(got);
    r = sc(SYS_getsockname, l, (i64)&got, (i64)&glen, 0);
    check("abstract getsockname", r == 0 && glen == len && got.path[0] == 0 && !mcmp(got.path + 1, "tm-l16-abs", 10), glen);
    c = (int)sc(SYS_socket, AF_UNIX, SOCK_STREAM, 0, 0);
    r = sc(SYS_connect, c, (i64)&sa, len, 0);
    a = (int)sc(SYS_accept, l, 0, 0, 0);
    check("abstract connect", r == 0 && a >= 0 && sendb(c, "ab", 2, 0) == 2 && recvb(a, buf, 16, 0) == 2, r);
    {
        struct sockaddr_un other;
        u32 ol = abstract_of(&other, "tm-l16-abs2");
        r = sc(SYS_connect, l2, (i64)&other, ol, 0);
        check("abstract connect nobody", r == -ECONNREFUSED, r);
    }
    sc(SYS_close, a, 0, 0, 0);
    sc(SYS_close, c, 0, 0, 0);
    sc(SYS_close, l, 0, 0, 0);
    r = sc(SYS_bind, l2, (i64)&sa, len, 0);
    check("abstract name freed on close", r == 0, r);
    sc(SYS_close, l2, 0, 0, 0);

    c = (int)sc(SYS_socket, AF_UNIX, SOCK_DGRAM, 0, 0);
    r = sc(SYS_bind, c, (i64)&sa, 2, 0);
    glen = sizeof(got);
    sc(SYS_getsockname, c, (i64)&got, (i64)&glen, 0);
    check("autobind", r == 0 && glen == 8 && got.path[0] == 0, glen);
    r = sc(SYS_bind, c, (i64)&sa, len, 0);
    check("bind twice", r == -EINVAL, r);
    sc(SYS_close, c, 0, 0, 0);
}

static int main_c(void)
{
    pair_test();
    sigpipe_test();
    dgram_test();
    seqpacket_test();
    rights_test();
    cred_test();
    path_test();
    abstract_test();
    out("L16 DONE ");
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
