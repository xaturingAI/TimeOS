/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l20_tcp.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of AF_INET TCP
 *              sockets over the loopback interface (docs/design/linux-net.md
 *              steps 2 and 3): listen with and without bind, blocking and
 *              non-blocking connect, SO_ERROR, refused connections, accept
 *              and accept4 flags, names, send/recv/read/write, MSG_PEEK,
 *              MSG_DONTWAIT, MSG_WAITALL, readv/writev, shutdown and
 *              half-close, EOF, EPIPE and SIGPIPE, a 1 MiB transfer from a
 *              forked child, poll and epoll readiness.
 *
 * Prints "L20 PASS <name>" or "L20 FAIL <name> <value>", then
 * "L20 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l20tcp.exe l20_tcp.c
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

#define SYS_read          0
#define SYS_write         1
#define SYS_close         3
#define SYS_poll          7
#define SYS_readv         19
#define SYS_writev        20
#define SYS_nanosleep     35
#define SYS_getpid        39
#define SYS_socket        41
#define SYS_connect       42
#define SYS_accept        43
#define SYS_sendto        44
#define SYS_recvfrom      45
#define SYS_shutdown      48
#define SYS_bind          49
#define SYS_listen        50
#define SYS_getsockname   51
#define SYS_getpeername   52
#define SYS_setsockopt    54
#define SYS_getsockopt    55
#define SYS_fork          57
#define SYS_exit          60
#define SYS_wait4         61
#define SYS_fcntl         72
#define SYS_epoll_wait    232
#define SYS_epoll_ctl     233
#define SYS_exit_group    231
#define SYS_accept4       288
#define SYS_epoll_create1 291

#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_NONBLOCK 04000
#define SOCK_CLOEXEC 02000000
#define SOL_SOCKET 1
#define SO_REUSEADDR 2
#define SO_TYPE 3
#define SO_ERROR 4
#define SO_ACCEPTCONN 30
#define SO_PROTOCOL 38
#define IPPROTO_TCP 6
#define MSG_PEEK 2
#define MSG_DONTWAIT 0x40
#define MSG_WAITALL 0x100
#define MSG_NOSIGNAL 0x4000
#define POLLIN 1
#define POLLOUT 4
#define POLLERR 8
#define POLLHUP 0x10
#define POLLRDHUP 0x2000
#define EPOLLIN 1
#define EPOLL_CTL_ADD 1
#define F_GETFD 1
#define F_GETFL 3
#define O_NONBLOCK 04000
#define SHUT_RD 0
#define SHUT_WR 1

#define EPIPE 32
#define EAGAIN 11
#define EINVAL 22
#define ENOTCONN 107
#define EISCONN 106
#define ECONNRESET 104
#define ECONNREFUSED 111
#define EINPROGRESS 115

struct sockaddr_in { u16 family; u16 port; u32 addr; u8 zero[8]; };
struct iovec { void *base; u64 len; };
struct pollfd { int fd; short events; short revents; };
struct timespec { i64 sec; i64 nsec; };
struct epoll_event { u32 events; u64 data; } __attribute__((packed));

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
    out(ok ? "L20 PASS " : "L20 FAIL ");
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
static void sleep_ms(i64 ms)
{
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000 };
    sc(SYS_nanosleep, (i64)&t, 0, 0, 0);
}
static struct sockaddr_in loop(u16 port)
{
    struct sockaddr_in a;
    mset(&a, 0, sizeof(a));
    a.family = AF_INET;
    a.port = htons(port);
    a.addr = 0x0100007f;
    return a;
}
static i64 tcp(int flags) { return sc(SYS_socket, AF_INET, SOCK_STREAM | flags, 0, 0); }
static u16 port_of(int fd)
{
    struct sockaddr_in a;
    u32 len = sizeof(a);
    if (sc(SYS_getsockname, fd, (i64)&a, (i64)&len, 0) != 0) return 0;
    return htons(a.port);
}
static int poll1(int fd, short events, int timeout)
{
    struct pollfd p = { fd, events, 0 };
    i64 r = sc(SYS_poll, (i64)&p, 1, timeout, 0);
    return r < 0 ? (int)r : p.revents;
}
static i64 getopt_int(int fd, int level, int opt)
{
    int v = -1;
    u32 len = sizeof(v);
    i64 r = sc6(SYS_getsockopt, fd, level, opt, (i64)&v, (i64)&len, 0);
    return r < 0 ? r * 1000 : v;
}
static i64 connect_to(int fd, u16 port)
{
    struct sockaddr_in a = loop(port);
    return sc(SYS_connect, fd, (i64)&a, sizeof(a), 0);
}
static i64 send_all(int fd, const void *p, u64 n)
{
    return sc6(SYS_sendto, fd, (i64)p, (i64)n, MSG_NOSIGNAL, 0, 0);
}
static i64 recv_n(int fd, void *p, u64 n, int flags)
{
    return sc6(SYS_recvfrom, fd, (i64)p, (i64)n, flags, 0, 0);
}

/* A listener, a connected client and the accepted server end */
static int make_pair(int *listener, int *client, int *server)
{
    i64 l = tcp(0), c, s;
    u16 port;

    if (l < 0 || sc(SYS_listen, l, 4, 0, 0) != 0) return 0;
    port = port_of((int)l);
    c = tcp(0);
    if (c < 0 || connect_to((int)c, port) != 0) return 0;
    s = sc(SYS_accept, l, 0, 0, 0);
    if (s < 0) return 0;
    *listener = (int)l;
    *client = (int)c;
    *server = (int)s;
    return 1;
}

static void setup_test(void)
{
    struct sockaddr_in a, peer;
    u32 len;
    i64 l, c, s, r;
    u16 port;

    l = tcp(0);
    check("socket AF_INET SOCK_STREAM", l >= 0, l);
    check("SO_TYPE", getopt_int((int)l, SOL_SOCKET, SO_TYPE) == SOCK_STREAM, getopt_int((int)l, SOL_SOCKET, SO_TYPE));
    check("SO_PROTOCOL", getopt_int((int)l, SOL_SOCKET, SO_PROTOCOL) == IPPROTO_TCP,
          getopt_int((int)l, SOL_SOCKET, SO_PROTOCOL));
    check("poll unconnected", poll1((int)l, POLLIN | POLLOUT, 0) == (POLLOUT | POLLHUP), poll1((int)l, POLLIN | POLLOUT, 0));
    r = recv_n((int)l, &a, 1, MSG_DONTWAIT);
    check("recv unconnected", r == -ENOTCONN, r);
    r = send_all((int)l, "x", 1);
    check("send unconnected", r == -EPIPE, r);
    check("SO_ACCEPTCONN before listen", getopt_int((int)l, SOL_SOCKET, SO_ACCEPTCONN) == 0,
          getopt_int((int)l, SOL_SOCKET, SO_ACCEPTCONN));
    r = sc(SYS_listen, l, 8, 0, 0);
    check("listen without bind", r == 0, r);
    port = port_of((int)l);
    check("listen autobinds a port", port != 0, port);
    check("SO_ACCEPTCONN", getopt_int((int)l, SOL_SOCKET, SO_ACCEPTCONN) == 1,
          getopt_int((int)l, SOL_SOCKET, SO_ACCEPTCONN));
    check("poll idle listener", poll1((int)l, POLLIN | POLLOUT, 0) == 0, poll1((int)l, POLLIN | POLLOUT, 0));

    c = tcp(0);
    r = connect_to((int)c, port);
    check("blocking connect", r == 0, r);
    r = connect_to((int)c, port);
    check("connect again", r == -EISCONN, r);
    check("poll listener with a connection", poll1((int)l, POLLIN, 1000) == POLLIN, poll1((int)l, POLLIN, 0));
    len = sizeof(peer);
    mset(&peer, 0x55, sizeof(peer));
    s = sc(SYS_accept, l, (i64)&peer, (i64)&len, 0);
    check("accept", s >= 0, s);
    check("accept address", len == 16 && peer.family == AF_INET && peer.addr == 0x0100007f &&
          htons(peer.port) == port_of((int)c), htons(peer.port));
    len = sizeof(a);
    r = sc(SYS_getpeername, c, (i64)&a, (i64)&len, 0);
    check("getpeername", r == 0 && htons(a.port) == port && a.addr == 0x0100007f, htons(a.port));
    len = sizeof(a);
    r = sc(SYS_getsockname, s, (i64)&a, (i64)&len, 0);
    check("getsockname accepted", r == 0 && htons(a.port) == port && a.addr == 0x0100007f, htons(a.port));
    check("poll connected", poll1((int)c, POLLIN | POLLOUT, 0) == POLLOUT, poll1((int)c, POLLIN | POLLOUT, 0));
    r = getopt_int((int)c, SOL_SOCKET, SO_ERROR);
    check("SO_ERROR connected", r == 0, r);
    sc(SYS_close, c, 0, 0, 0);
    sc(SYS_close, s, 0, 0, 0);

    {
        i64 nl = tcp(SOCK_NONBLOCK), nc, ns, fl, fd;

        sc(SYS_listen, nl, 4, 0, 0);
        port = port_of((int)nl);
        r = sc(SYS_accept, nl, 0, 0, 0);
        check("accept on empty non-blocking listener", r == -EAGAIN, r);
        nc = tcp(SOCK_NONBLOCK);
        r = connect_to((int)nc, port);
        check("non-blocking connect", r == -EINPROGRESS || r == 0, r);
        check("poll after non-blocking connect", (poll1((int)nc, POLLOUT, 2000) & POLLOUT) != 0,
              poll1((int)nc, POLLOUT, 0));
        r = getopt_int((int)nc, SOL_SOCKET, SO_ERROR);
        check("SO_ERROR after non-blocking connect", r == 0, r);
        poll1((int)nl, POLLIN, 2000);
        ns = sc(SYS_accept4, nl, 0, 0, SOCK_NONBLOCK | SOCK_CLOEXEC);
        check("accept4", ns >= 0, ns);
        fl = sc(SYS_fcntl, ns, F_GETFL, 0, 0);
        fd = sc(SYS_fcntl, ns, F_GETFD, 0, 0);
        check("accept4 flags", fl >= 0 && (fl & O_NONBLOCK) && fd == 1, fl);
        r = recv_n((int)ns, &a, 1, 0);
        check("recv on empty non-blocking socket", r == -EAGAIN, r);
        sc(SYS_close, nc, 0, 0, 0);
        sc(SYS_close, ns, 0, 0, 0);
        sc(SYS_close, nl, 0, 0, 0);
    }
    sc(SYS_close, l, 0, 0, 0);
}

static void refused_test(void)
{
    struct sockaddr_in a;
    i64 t = tcp(0), c, r;
    u16 port = 1;

    c = tcp(0);
    r = connect_to((int)c, port);
    check("connect refused", r == -ECONNREFUSED, r);
    sc(SYS_close, c, 0, 0, 0);
    c = tcp(SOCK_NONBLOCK);
    r = connect_to((int)c, port);
    check("non-blocking connect refused", r == -EINPROGRESS || r == -ECONNREFUSED, r);
    if (r == -EINPROGRESS)
    {
        int ev = poll1((int)c, POLLOUT, 2000);
        check("poll refused connect", (ev & (POLLOUT | POLLERR)) != 0, ev);
        i64 e = getopt_int((int)c, SOL_SOCKET, SO_ERROR);
        check("SO_ERROR refused", e == ECONNREFUSED, e);
        e = getopt_int((int)c, SOL_SOCKET, SO_ERROR);
        check("SO_ERROR cleared", e == 0, e);
    }
    sc(SYS_close, c, 0, 0, 0);

    sc(SYS_listen, t, 1, 0, 0);
    port = port_of((int)t);
    sc(SYS_close, t, 0, 0, 0);
    t = tcp(0);
    a = loop(port);
    r = sc(SYS_bind, t, (i64)&a, sizeof(a), 0);
    check("port is free after closing a listener", r == 0, r);
    sc(SYS_close, t, 0, 0, 0);
}

static void data_test(void)
{
    int l, c, s;
    char buf[64];
    struct iovec iov[2];
    i64 r;

    if (!make_pair(&l, &c, &s))
    {
        check("connected pair", 0, 0);
        return;
    }
    r = send_all(c, "hello", 5);
    check("send", r == 5, r);
    check("poll readable", (poll1(s, POLLIN, 1000) & POLLIN) != 0, poll1(s, POLLIN, 0));
    r = recv_n(s, buf, 2, MSG_PEEK);
    check("MSG_PEEK", r == 2 && !mcmp(buf, "he", 2), r);
    r = recv_n(s, buf, sizeof(buf), 0);
    check("recv", r == 5 && !mcmp(buf, "hello", 5), r);
    r = recv_n(s, buf, sizeof(buf), MSG_DONTWAIT);
    check("MSG_DONTWAIT empty", r == -EAGAIN, r);

    r = sc(SYS_write, c, (i64)"via-write", 9, 0);
    check("write", r == 9, r);
    r = sc(SYS_read, s, (i64)buf, 9, 0);
    check("read", r == 9 && !mcmp(buf, "via-write", 9), r);

    iov[0].base = "one";
    iov[0].len = 3;
    iov[1].base = "two";
    iov[1].len = 3;
    r = sc(SYS_writev, s, (i64)iov, 2, 0);
    check("writev", r == 6, r);
    mset(buf, 0, sizeof(buf));
    iov[0].base = buf;
    iov[0].len = 2;
    iov[1].base = buf + 10;
    iov[1].len = 4;
    r = sc(SYS_readv, c, (i64)iov, 2, 0);
    check("readv", r == 6 && !mcmp(buf, "on", 2) && !mcmp(buf + 10, "etwo", 4), r);

    {
        i64 pid = sc(SYS_fork, 0, 0, 0, 0);

        if (pid == 0)
        {
            send_all(c, "ab", 2);
            sleep_ms(200);
            send_all(c, "cd", 2);
            sc(SYS_exit, 0, 0, 0, 0);
        }
        r = recv_n(s, buf, 4, MSG_WAITALL);
        check("MSG_WAITALL", r == 4 && !mcmp(buf, "abcd", 4), r);
        sc(SYS_wait4, pid, 0, 0, 0);
    }

    r = sc(SYS_shutdown, c, SHUT_WR, 0, 0);
    check("shutdown SHUT_WR", r == 0, r);
    r = recv_n(s, buf, sizeof(buf), 0);
    check("EOF after peer SHUT_WR", r == 0, r);
    check("poll after peer SHUT_WR", (poll1(s, POLLIN | POLLRDHUP, 0) & (POLLIN | POLLRDHUP)) == (POLLIN | POLLRDHUP),
          poll1(s, POLLIN | POLLRDHUP, 0));
    r = send_all(s, "back", 4);
    check("half-close: other direction works", r == 4, r);
    r = recv_n(c, buf, 4, MSG_WAITALL);
    check("half-close: data arrives", r == 4 && !mcmp(buf, "back", 4), r);
    r = send_all(c, "x", 1);
    check("send after own SHUT_WR", r == -EPIPE, r);

    sc(SYS_close, s, 0, 0, 0);
    r = recv_n(c, buf, sizeof(buf), 0);
    check("EOF after peer close", r == 0, r);
    sc(SYS_close, c, 0, 0, 0);
    sc(SYS_close, l, 0, 0, 0);
}

static void epipe_test(void)
{
    int l, c, s, i, status = 0;
    i64 r = 0, pid;

    if (!make_pair(&l, &c, &s))
    {
        check("connected pair", 0, 0);
        return;
    }
    sc(SYS_close, s, 0, 0, 0);
    sleep_ms(100);
    for (i = 0; i < 50; i++)
    {
        r = send_all(c, "x", 1);
        if (r < 0) break;
        sleep_ms(20);
    }
    check("send to a closed peer fails", r == -EPIPE || r == -ECONNRESET, r);
    r = send_all(c, "x", 1);
    check("then EPIPE", r == -EPIPE, r);
    sc(SYS_close, c, 0, 0, 0);
    sc(SYS_close, l, 0, 0, 0);

    if (!make_pair(&l, &c, &s))
    {
        check("connected pair", 0, 0);
        return;
    }
    sc(SYS_close, s, 0, 0, 0);
    sleep_ms(100);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        for (i = 0; i < 50; i++)
        {
            sc(SYS_write, c, (i64)"x", 1, 0);
            sleep_ms(20);
        }
        sc(SYS_exit, 0, 0, 0, 0);
    }
    sc(SYS_wait4, pid, (i64)&status, 0, 0);
    check("SIGPIPE kills the writer", (status & 0x7f) == 13, status);
    sc(SYS_close, c, 0, 0, 0);
    sc(SYS_close, l, 0, 0, 0);
}

static void bulk_test(void)
{
    static u8 chunk[16384];
    int l, c, s, status = 0;
    u64 total = 0, sum = 0, want = 0, i;
    i64 pid, r;

    if (!make_pair(&l, &c, &s))
    {
        check("connected pair", 0, 0);
        return;
    }
    for (i = 0; i < (1 << 20); i++) want += (u8)(i * 7 + 3);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        u64 off = 0, k;
        while (off < (1 << 20))
        {
            for (k = 0; k < sizeof(chunk); k++) chunk[k] = (u8)((off + k) * 7 + 3);
            r = send_all(s, chunk, sizeof(chunk));
            if (r <= 0) sc(SYS_exit, 1, 0, 0, 0);
            off += (u64)r;
            if ((u64)r != sizeof(chunk)) sc(SYS_exit, 2, 0, 0, 0);
        }
        sc(SYS_exit, 0, 0, 0, 0);
    }
    sc(SYS_close, s, 0, 0, 0);
    while (total < (1 << 20))
    {
        r = recv_n(c, chunk, sizeof(chunk), 0);
        if (r <= 0) break;
        for (i = 0; i < (u64)r; i++) sum += chunk[i];
        total += (u64)r;
    }
    sc(SYS_wait4, pid, (i64)&status, 0, 0);
    check("1 MiB from a forked child", total == (1 << 20) && sum == want, (i64)total);
    check("sender exited cleanly", status == 0, status);
    r = recv_n(c, chunk, sizeof(chunk), 0);
    check("EOF after the transfer", r == 0, r);
    sc(SYS_close, c, 0, 0, 0);
    sc(SYS_close, l, 0, 0, 0);
}

static void epoll_test(void)
{
    struct epoll_event ev, got[4];
    i64 ep, l, c, s, r;
    u16 port;

    ep = sc(SYS_epoll_create1, 0, 0, 0, 0);
    l = tcp(0);
    sc(SYS_listen, l, 4, 0, 0);
    port = port_of((int)l);
    ev.events = EPOLLIN;
    ev.data = 42;
    sc(SYS_epoll_ctl, ep, EPOLL_CTL_ADD, l, (i64)&ev);
    r = sc(SYS_epoll_wait, ep, (i64)got, 4, 0);
    check("epoll idle listener", r == 0, r);
    c = tcp(0);
    connect_to((int)c, port);
    r = sc(SYS_epoll_wait, ep, (i64)got, 4, 2000);
    check("epoll listener ready", r == 1 && got[0].data == 42 && (got[0].events & EPOLLIN), r);
    s = sc(SYS_accept, l, 0, 0, 0);
    ev.events = EPOLLIN;
    ev.data = 7;
    sc(SYS_epoll_ctl, ep, EPOLL_CTL_ADD, s, (i64)&ev);
    send_all((int)c, "e", 1);
    r = sc(SYS_epoll_wait, ep, (i64)got, 4, 2000);
    check("epoll data ready", r == 1 && got[0].data == 7, r);
    sc(SYS_close, s, 0, 0, 0);
    sc(SYS_close, c, 0, 0, 0);
    sc(SYS_close, l, 0, 0, 0);
    sc(SYS_close, ep, 0, 0, 0);
}

static void reuse_test(void)
{
    struct sockaddr_in a;
    int one = 1;
    i64 l, l2, r;
    u16 port;

    l = tcp(0);
    r = sc6(SYS_setsockopt, l, SOL_SOCKET, SO_REUSEADDR, (i64)&one, sizeof(one), 0);
    check("SO_REUSEADDR", r == 0, r);
    a = loop(0);
    r = sc(SYS_bind, l, (i64)&a, sizeof(a), 0);
    check("bind 127.0.0.1:0", r == 0, r);
    port = port_of((int)l);
    r = sc(SYS_listen, l, 4, 0, 0);
    check("listen after bind", r == 0 && port_of((int)l) == port, r);
    l2 = tcp(0);
    a = loop(port);
    r = sc(SYS_bind, l2, (i64)&a, sizeof(a), 0);
    check("bind to a listening port", r == -98, r);
    sc(SYS_close, l2, 0, 0, 0);
    sc(SYS_close, l, 0, 0, 0);
}

static int main_c(void)
{
    setup_test();
    refused_test();
    data_test();
    epipe_test();
    bulk_test();
    epoll_test();
    reuse_test();
    out("L20 DONE ");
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
