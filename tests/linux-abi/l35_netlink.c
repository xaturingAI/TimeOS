/*
 * l35_netlink.c: netlink sockets for device events (NETLINK_KOBJECT_UEVENT),
 * docs/design/linux-netlink.md steps 1 and 2.
 *
 * Reference: the same binary on Linux 7.3 as root of a user and network
 * namespace (unshare --map-root-user --net ./l35netlink.exe), which gives
 * CAP_NET_ADMIN over that namespace's netlink sockets. Checks that need a
 * device of TimeOS's /sys (writing a uevent file sends an event) cannot run
 * there (sysfs belongs to the real root): they print "skip" when the write
 * is refused.
 *
 * Prints "L35 ok <name>" or "L35 FAIL <name> ..." per check, then
 * "L35 DONE pass=N fail=M"; exit status 1 if anything failed.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/filter.h>
#include <linux/netlink.h>

#ifndef SOL_NETLINK
#define SOL_NETLINK 270
#endif

static int pass, fail;

static void check(const char *name, int ok, long got)
{
    if (ok) { pass++; printf("L35 ok %s\n", name); }
    else { fail++; printf("L35 FAIL %s got=%ld errno=%d\n", name, got, errno); }
    fflush(stdout);
}

static int uevent_socket(int groups)
{
    struct sockaddr_nl a = { .nl_family = AF_NETLINK, .nl_groups = groups };
    int s = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    if (s >= 0 && groups && bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) { close(s); return -1; }
    return s;
}

static int send_group(int s, int group, const void *data, size_t len)
{
    struct sockaddr_nl to = { .nl_family = AF_NETLINK, .nl_groups = 1u << (group - 1) };
    return (int)sendto(s, data, len, 0, (struct sockaddr *)&to, sizeof(to));
}

/* receive with sender address, credentials and group; -1 on error */
struct got { long n; int flags; struct sockaddr_nl from; socklen_t fromlen; int have_cred; struct ucred cred;
             int have_pkt; unsigned group; char data[2048]; };

static long recv_one(int s, struct got *g, size_t want, int flags)
{
    char control[128];
    struct iovec iov = { g->data, want };
    struct msghdr m = { .msg_name = &g->from, .msg_namelen = sizeof(g->from), .msg_iov = &iov, .msg_iovlen = 1,
                        .msg_control = control, .msg_controllen = sizeof(control) };
    struct cmsghdr *c;

    memset(&g->from, 0x55, sizeof(g->from));
    g->have_cred = g->have_pkt = 0;
    g->n = recvmsg(s, &m, flags);
    g->flags = m.msg_flags;
    g->fromlen = m.msg_namelen;
    if (g->n < 0) return -1;
    for (c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
    {
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_CREDENTIALS)
        { g->have_cred = 1; memcpy(&g->cred, CMSG_DATA(c), sizeof(g->cred)); }
        if (c->cmsg_level == SOL_NETLINK && c->cmsg_type == NETLINK_PKTINFO)
        { g->have_pkt = 1; memcpy(&g->group, CMSG_DATA(c), sizeof(g->group)); }
    }
    return g->n;
}

static int env_has(const char *buf, long n, const char *kv)
{
    long i = 0;
    while (i < n)
    {
        if (strcmp(buf + i, kv) == 0) return 1;
        i += (long)strlen(buf + i) + 1;
    }
    return 0;
}

static int env_starts(const char *buf, long n, const char *prefix)
{
    long i = 0;
    while (i < n)
    {
        if (strncmp(buf + i, prefix, strlen(prefix)) == 0) return 1;
        i += (long)strlen(buf + i) + 1;
    }
    return 0;
}

static void test_socket_calls(void)
{
    struct sockaddr_nl a;
    socklen_t len;
    int s, s2, s3, v, r;

    s = socket(AF_NETLINK, SOCK_RAW, NETLINK_KOBJECT_UEVENT);
    check("socket raw", s >= 0, s);
    close(s);
    s = socket(AF_NETLINK, SOCK_STREAM, NETLINK_KOBJECT_UEVENT);
    check("socket stream ESOCKTNOSUPPORT", s < 0 && errno == ESOCKTNOSUPPORT, s);
    s = socket(AF_NETLINK, SOCK_DGRAM, 40);
    check("protocol 40 EPROTONOSUPPORT", s < 0 && errno == EPROTONOSUPPORT, s);
    r = socketpair(AF_NETLINK, SOCK_DGRAM, NETLINK_KOBJECT_UEVENT, (int[2]){0});
    check("socketpair EOPNOTSUPP", r < 0 && errno == EOPNOTSUPP, r);

    s = socket(AF_NETLINK, SOCK_DGRAM, NETLINK_KOBJECT_UEVENT);
    len = sizeof(a);
    memset(&a, 0x55, sizeof(a));
    r = getsockname(s, (struct sockaddr *)&a, &len);
    check("getsockname unbound", r == 0 && len == 12 && a.nl_family == AF_NETLINK && a.nl_pid == 0 && a.nl_groups == 0, a.nl_pid);
    len = sizeof(v);
    r = getsockopt(s, SOL_SOCKET, SO_DOMAIN, &v, &len);
    check("SO_DOMAIN", r == 0 && v == AF_NETLINK, v);
    r = getsockopt(s, SOL_SOCKET, SO_PROTOCOL, &v, &len);
    check("SO_PROTOCOL", r == 0 && v == NETLINK_KOBJECT_UEVENT, v);
    r = getsockopt(s, SOL_SOCKET, SO_TYPE, &v, &len);
    check("SO_TYPE", r == 0 && v == SOCK_DGRAM, v);

    memset(&a, 0, sizeof(a));
    a.nl_family = AF_NETLINK;
    r = bind(s, (struct sockaddr *)&a, 8);
    check("bind short EINVAL", r < 0 && errno == EINVAL, r);
    a.nl_family = AF_INET;
    r = bind(s, (struct sockaddr *)&a, sizeof(a));
    check("bind family EINVAL", r < 0 && errno == EINVAL, r);
    a.nl_family = AF_NETLINK;
    a.nl_groups = 1;
    r = bind(s, (struct sockaddr *)&a, sizeof(a));
    len = sizeof(a);
    getsockname(s, (struct sockaddr *)&a, &len);
    check("autobind gives the pid", r == 0 && a.nl_pid == (unsigned)getpid() && a.nl_groups == 1, a.nl_pid);

    s2 = socket(AF_NETLINK, SOCK_DGRAM, NETLINK_KOBJECT_UEVENT);
    memset(&a, 0, sizeof(a));
    a.nl_family = AF_NETLINK;
    r = bind(s2, (struct sockaddr *)&a, sizeof(a));
    len = sizeof(a);
    getsockname(s2, (struct sockaddr *)&a, &len);
    check("second autobind negative", r == 0 && (int)a.nl_pid < 0, (int)a.nl_pid);
    s3 = socket(AF_NETLINK, SOCK_DGRAM, NETLINK_KOBJECT_UEVENT);
    a.nl_pid = getpid();
    r = bind(s3, (struct sockaddr *)&a, sizeof(a));
    check("bind used port EADDRINUSE", r < 0 && errno == EADDRINUSE, r);
    a.nl_pid = 4242;
    r = bind(s3, (struct sockaddr *)&a, sizeof(a));
    check("bind port 4242", r == 0, r);
    a.nl_pid = 4243;
    r = bind(s3, (struct sockaddr *)&a, sizeof(a));
    check("rebind other port EINVAL", r < 0 && errno == EINVAL, r);
    a.nl_pid = 4242;
    a.nl_groups = 6;
    r = bind(s3, (struct sockaddr *)&a, sizeof(a));
    len = sizeof(a);
    getsockname(s3, (struct sockaddr *)&a, &len);
    check("rebind same port sets groups", r == 0 && a.nl_groups == 6, a.nl_groups);
    {
        unsigned m[4] = { 0 };
        len = sizeof(m);
        v = 5;
        setsockopt(s3, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP, &v, sizeof(v));
        v = 2;
        setsockopt(s3, SOL_NETLINK, NETLINK_DROP_MEMBERSHIP, &v, sizeof(v));
        r = getsockopt(s3, SOL_NETLINK, NETLINK_LIST_MEMBERSHIPS, m, &len);
        check("memberships 3 and 5", r == 0 && m[0] == 0x14, m[0]);
        v = 0;
        r = setsockopt(s3, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP, &v, sizeof(v));
        check("membership 0 EINVAL", r < 0 && errno == EINVAL, r);
    }
    r = listen(s3, 1);
    check("listen EOPNOTSUPP", r < 0 && errno == EOPNOTSUPP, r);
    r = shutdown(s3, SHUT_RDWR);
    check("shutdown EOPNOTSUPP", r < 0 && errno == EOPNOTSUPP, r);

    memset(&a, 0, sizeof(a));
    a.nl_family = AF_NETLINK;
    a.nl_pid = 4242;
    r = connect(s2, (struct sockaddr *)&a, sizeof(a));
    len = sizeof(a);
    memset(&a, 0x55, sizeof(a));
    getpeername(s2, (struct sockaddr *)&a, &len);
    check("connect and getpeername", r == 0 && a.nl_pid == 4242 && a.nl_groups == 0 && len == 12, a.nl_pid);
    r = (int)send(s2, "direct", 6, 0);
    {
        struct got g;
        long n = recv_one(s3, &g, sizeof(g.data), MSG_DONTWAIT);
        check("unicast to connected peer", r == 6 && n == 6 && memcmp(g.data, "direct", 6) == 0 && g.from.nl_groups == 0 &&
              (int)g.from.nl_pid < 0, n);
    }
    a.nl_family = AF_UNSPEC;
    r = connect(s2, (struct sockaddr *)&a, sizeof(a));
    len = sizeof(a);
    getpeername(s2, (struct sockaddr *)&a, &len);
    check("connect AF_UNSPEC", r == 0 && a.nl_pid == 0, a.nl_pid);
    memset(&a, 0, sizeof(a));
    a.nl_family = AF_NETLINK;
    a.nl_pid = 777777;
    r = (int)sendto(s2, "x", 1, 0, (struct sockaddr *)&a, sizeof(a));
    check("unicast to nobody ECONNREFUSED", r < 0 && errno == ECONNREFUSED, r);
    close(s);
    close(s2);
    close(s3);
}

static void test_groups(void)
{
    int a = uevent_socket(2), b = uevent_socket(2), c = uevent_socket(4), sender = uevent_socket(2), on = 1, r;
    struct got g;
    long n;
    struct pollfd p;

    setsockopt(a, SOL_SOCKET, SO_PASSCRED, &on, sizeof(on));
    setsockopt(a, SOL_NETLINK, NETLINK_PKTINFO, &on, sizeof(on));
    p.fd = a; p.events = POLLIN;
    r = poll(&p, 1, 0);
    check("poll empty", r == 0, r);
    r = send_group(sender, 2, "hello group", 11);
    check("send to group 2", r == 11, r);
    r = poll(&p, 1, 1000);
    check("poll readable", r == 1 && (p.revents & POLLIN), p.revents);
    n = recv_one(a, &g, sizeof(g.data), MSG_DONTWAIT);
    check("member gets it", n == 11 && memcmp(g.data, "hello group", 11) == 0, n);
    check("sender address", g.fromlen == 12 && g.from.nl_family == AF_NETLINK && g.from.nl_groups == 2 &&
          (int)g.from.nl_pid < 0, (long)g.from.nl_pid);
    check("SCM_CREDENTIALS of sender", g.have_cred && g.cred.pid == getpid() && g.cred.uid == 0 && g.cred.gid == 0,
          g.have_cred ? g.cred.pid : -1);
    check("NETLINK_PKTINFO group", g.have_pkt && g.group == 2, g.have_pkt ? (long)g.group : -1);
    n = recv_one(b, &g, sizeof(g.data), MSG_DONTWAIT);
    check("second member gets it, no creds", n == 11 && !g.have_cred, n);
    n = recv_one(c, &g, sizeof(g.data), MSG_DONTWAIT);
    check("other group does not", n < 0 && errno == EAGAIN, n);
    n = recv_one(sender, &g, sizeof(g.data), MSG_DONTWAIT);
    check("sender does not get its own", n < 0 && errno == EAGAIN, n);

    send_group(sender, 2, "0123456789", 10);
    n = recv_one(a, &g, 4, MSG_DONTWAIT | MSG_PEEK);
    check("peek truncated", n == 4 && (g.flags & MSG_TRUNC), n);
    n = recv_one(a, &g, 4, MSG_DONTWAIT | MSG_TRUNC);
    check("MSG_TRUNC gives full length", n == 10 && (g.flags & MSG_TRUNC) && memcmp(g.data, "0123", 4) == 0, n);
    n = recv_one(a, &g, sizeof(g.data), MSG_DONTWAIT);
    check("message consumed", n < 0 && errno == EAGAIN, n);
    n = recv(b, g.data, sizeof(g.data), MSG_DONTWAIT);
    check("read via recv", n == 10, n);

    /* ENOBUFS: fill a small receive buffer */
    {
        int small = uevent_socket(8), sz = 4096, i, dropped = 0;
        char big[1500];
        memset(big, 'z', sizeof(big));
        setsockopt(small, SOL_SOCKET, SO_RCVBUF, &sz, sizeof(sz));
        for (i = 0; i < 64; i++) send_group(sender, 4, big, sizeof(big));
        n = recv(small, g.data, sizeof(g.data), MSG_DONTWAIT);
        check("overrun gives ENOBUFS", n < 0 && errno == ENOBUFS, n);
        n = recv(small, g.data, sizeof(g.data), MSG_DONTWAIT);
        check("then queued messages", n == 1500, n);
        while (recv(small, g.data, sizeof(g.data), MSG_DONTWAIT) > 0) dropped++;
        check("queue was limited", dropped < 63, dropped);
        close(small);
    }
    close(a); close(b); close(c); close(sender);
}

static void test_filter(void)
{
    int a = uevent_socket(2), sender = uevent_socket(2), r, on = 1;
    struct got g;
    long n;
    /* keep messages whose first byte is 'k', cut them to 3 bytes; drop others */
    struct sock_filter code[] = {
        BPF_STMT(BPF_LD | BPF_B | BPF_ABS, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 'k', 0, 1),
        BPF_STMT(BPF_RET | BPF_K, 3),
        BPF_STMT(BPF_RET | BPF_K, 0),
    };
    struct sock_fprog prog = { 4, code };
    struct sock_filter bad[] = { BPF_STMT(BPF_LD | BPF_B | BPF_ABS, 0) };
    struct sock_fprog badprog = { 1, bad };
    struct sock_filter word[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0x41424344, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, 0xffffffff),
        BPF_STMT(BPF_RET | BPF_K, 0),
    };
    struct sock_fprog wordprog = { 4, word };

    r = setsockopt(a, SOL_SOCKET, SO_ATTACH_FILTER, &badprog, sizeof(badprog));
    check("filter without return EINVAL", r < 0 && errno == EINVAL, r);
    r = setsockopt(a, SOL_SOCKET, SO_ATTACH_FILTER, &prog, sizeof(prog));
    check("attach filter", r == 0, r);
    send_group(sender, 2, "drop me", 7);
    send_group(sender, 2, "keep me", 7);
    n = recv(a, g.data, sizeof(g.data), MSG_DONTWAIT);
    check("filter drops and cuts", n == 3 && memcmp(g.data, "kee", 3) == 0, n);
    n = recv(a, g.data, sizeof(g.data), MSG_DONTWAIT);
    check("only one passed", n < 0 && errno == EAGAIN, n);
    r = setsockopt(a, SOL_SOCKET, SO_ATTACH_FILTER, &wordprog, sizeof(wordprog));
    send_group(sender, 2, "ABCDrest", 8);
    send_group(sender, 2, "DCBArest", 8);
    n = recv(a, g.data, sizeof(g.data), MSG_DONTWAIT);
    check("word loads are big-endian", r == 0 && n == 8 && g.data[0] == 'A', n);
    n = recv(a, g.data, sizeof(g.data), MSG_DONTWAIT);
    check("other word dropped", n < 0 && errno == EAGAIN, n);
    r = setsockopt(a, SOL_SOCKET, SO_DETACH_FILTER, &on, sizeof(on));
    send_group(sender, 2, "DCBArest", 8);
    n = recv(a, g.data, sizeof(g.data), MSG_DONTWAIT);
    check("detach filter", r == 0 && n == 8, n);
    r = setsockopt(a, SOL_SOCKET, SO_DETACH_FILTER, &on, sizeof(on));
    check("detach without filter ENOENT", r < 0 && errno == ENOENT, r);
    r = setsockopt(a, SOL_SOCKET, SO_LOCK_FILTER, &on, sizeof(on));
    r = setsockopt(a, SOL_SOCKET, SO_ATTACH_FILTER, &prog, sizeof(prog));
    check("locked filter EPERM", r < 0 && errno == EPERM, r);
    close(a); close(sender);
}

static void test_unprivileged(void)
{
    pid_t pid = fork();
    int status = 0;

    if (pid == 0)
    {
        int s, r, ok = 1;
        struct sockaddr_nl a = { .nl_family = AF_NETLINK, .nl_groups = 1 };
        if (setgid(1000) || setuid(1000)) _exit(9);
        s = socket(AF_NETLINK, SOCK_DGRAM, NETLINK_KOBJECT_UEVENT);
        r = bind(s, (struct sockaddr *)&a, sizeof(a));
        if (r != 0) ok = 0;
        r = send_group(s, 2, "x", 1);
        if (!(r < 0 && errno == EPERM)) ok = 0;
        _exit(ok ? 0 : 1);
    }
    waitpid(pid, &status, 0);
    check("non-root: listen yes, send to group EPERM", WIFEXITED(status) && WEXITSTATUS(status) == 0, status);
}

static void test_uevent(void)
{
    const char *dev = "/sys/devices/virtual/mem/null";
    char path[128], buf[512];
    int s, on = 1, fd, r;
    long n;
    struct got g;
    struct stat st;
    unsigned long seq1 = 0, seq2 = 0;

    r = stat("/sys/class/mem/null", &st);
    check("/sys/class/mem/null is a device folder", r == 0 && S_ISDIR(st.st_mode), r);
    n = readlink("/sys/devices/virtual/mem/null/subsystem", buf, sizeof(buf) - 1);
    if (n > 0) buf[n] = 0;
    check("subsystem link", n > 0 && strcmp(buf, "../../../../class/mem") == 0, n);
    n = readlink("/sys/dev/char/1:3", buf, sizeof(buf) - 1);
    if (n > 0) buf[n] = 0;
    check("/sys/dev/char/1:3", n > 0 && strcmp(buf, "../../devices/virtual/mem/null") == 0, n);
    fd = open("/sys/devices/virtual/mem/null/uevent", O_RDONLY);
    n = fd >= 0 ? read(fd, buf, sizeof(buf) - 1) : -1;
    if (n > 0) buf[n] = 0;
    check("uevent text", n > 0 && strcmp(buf, "MAJOR=1\nMINOR=3\nDEVNAME=null\nDEVMODE=0666\n") == 0, n);
    if (fd >= 0) close(fd);
    fd = open("/sys/kernel/uevent_seqnum", O_RDONLY);
    n = fd >= 0 ? read(fd, buf, sizeof(buf) - 1) : -1;
    if (n > 0) { buf[n] = 0; seq1 = strtoul(buf, NULL, 10); }
    check("uevent_seqnum readable", n > 1 && buf[n - 1] == '\n', n);
    if (fd >= 0) close(fd);

    s = uevent_socket(1);
    setsockopt(s, SOL_SOCKET, SO_PASSCRED, &on, sizeof(on));
    snprintf(path, sizeof(path), "%s/uevent", dev);
    fd = open(path, O_WRONLY);
    if (fd < 0)
    {
        printf("L35 skip uevent writes (open: errno %d; needs TimeOS's /sys)\n", errno);
        close(s);
        return;
    }
    r = (int)write(fd, "bogus\n", 6);
    check("write bogus action EINVAL", r < 0 && errno == EINVAL, r);
    r = (int)write(fd, "change\n", 7);
    check("write change", r == 7, r);
    n = recv_one(s, &g, sizeof(g.data), 0);
    check("kernel event header", n > 0 && strcmp(g.data, "change@/devices/virtual/mem/null") == 0, n);
    check("kernel sender", g.from.nl_pid == 0 && g.from.nl_groups == 1 && g.have_cred && g.cred.pid == 0 && g.cred.uid == 0, g.from.nl_pid);
    check("ACTION DEVPATH SUBSYSTEM", env_has(g.data, n, "ACTION=change") && env_has(g.data, n, "DEVPATH=/devices/virtual/mem/null") &&
          env_has(g.data, n, "SUBSYSTEM=mem"), n);
    check("device properties", env_has(g.data, n, "MAJOR=1") && env_has(g.data, n, "MINOR=3") && env_has(g.data, n, "DEVNAME=null"), n);
    check("SYNTH_UUID=0", env_has(g.data, n, "SYNTH_UUID=0"), n);
    check("SEQNUM", env_starts(g.data, n, "SEQNUM="), n);
    r = (int)write(fd, "add 0d0f1a2b-0000-4000-8000-000000000001 FOO=bar\n", 49);
    n = recv_one(s, &g, sizeof(g.data), 0);
    check("add with UUID and argument", r == 49 && n > 0 && env_has(g.data, n, "ACTION=add") &&
          env_has(g.data, n, "SYNTH_UUID=0d0f1a2b-0000-4000-8000-000000000001") && env_has(g.data, n, "SYNTH_ARG_FOO=bar"), n);
    close(fd);
    fd = open("/sys/kernel/uevent_seqnum", O_RDONLY);
    n = fd >= 0 ? read(fd, buf, sizeof(buf) - 1) : -1;
    if (n > 0) { buf[n] = 0; seq2 = strtoul(buf, NULL, 10); }
    check("uevent_seqnum advanced by 2", seq2 == seq1 + 2, (long)(seq2 - seq1));
    if (fd >= 0) close(fd);
    close(s);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    test_socket_calls();
    test_groups();
    test_filter();
    test_unprivileged();
    test_uevent();
    printf("L35 DONE pass=%d fail=%d\n", pass, fail);
    return fail ? 1 : 0;
}
