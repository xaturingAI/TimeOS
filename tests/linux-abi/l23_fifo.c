/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l23_fifo.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of mknod/mknodat and
 *              named pipes (fifo(7)): node types and errors, opens that wait
 *              for the other side or fail with ENXIO, data, EOF, POLLHUP
 *              rules, EPIPE, O_RDWR, data dropped with the last opener,
 *              ESPIPE; character device nodes when run as root.
 *
 * Prints "L23 PASS <name>" or "L23 FAIL <name> <value>", then
 * "L23 DONE <failures>". The same binary on real Linux is the reference
 * (device nodes need root there; as another user the test expects EPERM).
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l23fifo.exe l23_fifo.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
typedef unsigned short u16;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = 0;
    register i64 r9 __asm__("r9") = 0;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_stat        4
#define SYS_fstat       5
#define SYS_poll        7
#define SYS_lseek       8
#define SYS_rt_sigaction 13
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_fork        57
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_mkdir       83
#define SYS_rmdir       84
#define SYS_unlink      87
#define SYS_umask       95
#define SYS_geteuid     107
#define SYS_mknod       133
#define SYS_exit_group  231
#define SYS_openat      257
#define SYS_mknodat     259

#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_NONBLOCK  04000
#define O_DIRECTORY 0200000
#define S_IFIFO     0010000
#define S_IFCHR     0020000
#define S_IFDIR     0040000
#define S_IFREG     0100000
#define S_IFSOCK    0140000
#define POLLIN      1
#define POLLHUP     0x10

static char line[256];
static unsigned long line_len;
static void out(const char *s)
{
    while (*s)
    {
        if (line_len < sizeof(line) - 1) line[line_len++] = *s;
        if (*s++ == '\n') { sc(SYS_write, 1, (i64)line, (i64)line_len, 0); line_len = 0; }
    }
}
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
    out(ok ? "L23 PASS " : "L23 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static char dir[64], path[96], path2[96];
static void make_path(char *dst, const char *leaf)
{
    int i = 0, j = 0;
    while (dir[i]) { dst[i] = dir[i]; i++; }
    dst[i++] = '/';
    while (leaf[j]) dst[i++] = leaf[j++];
    dst[i] = 0;
}
static void sleep_ms(long ms)
{
    i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 };
    sc(SYS_nanosleep, (i64)ts, 0, 0, 0);
}
static u32 st_mode(const char *p)
{
    u64 st[18];
    return sc(SYS_stat, (i64)p, (i64)st, 0, 0) == 0 ? (u32)st[3] : 0;
}
static short poll1(i64 fd, short events)
{
    struct { int fd; short events, revents; } p = { (int)fd, events, 0 };
    i64 r = sc(SYS_poll, (i64)&p, 1, 0, 0);
    return r < 0 ? (short)r : p.revents;
}

static void nodes(void)
{
    i64 r, dfd;
    u64 st[18];

    r = sc(SYS_mknod, (i64)path, S_IFIFO | 0640, 0, 0);
    check("mknod fifo", r == 0, r);
    check("fifo type and mode", st_mode(path) == (S_IFIFO | 0640), st_mode(path));
    r = sc(SYS_mknod, (i64)path, S_IFIFO | 0640, 0, 0);
    check("mknod existing EEXIST", r == -17, r);
    make_path(path2, "dir");
    r = sc(SYS_mknod, (i64)path2, S_IFDIR | 0755, 0, 0);
    check("mknod directory EPERM", r == -1, r);
    r = sc(SYS_mknod, (i64)path2, 0030000 | 0644, 0, 0);
    check("mknod bad type EINVAL", r == -22, r);
    make_path(path2, "reg");
    r = sc(SYS_mknod, (i64)path2, 0644, 0, 0);
    check("mknod type 0 makes a regular file", r == 0 && st_mode(path2) == (S_IFREG | 0644), st_mode(path2));
    sc(SYS_unlink, (i64)path2, 0, 0, 0);
    make_path(path2, "sock");
    r = sc(SYS_mknod, (i64)path2, S_IFSOCK | 0600, 0, 0);
    check("mknod socket node", r == 0 && st_mode(path2) == (S_IFSOCK | 0600), st_mode(path2));
    r = sc(SYS_open, (i64)path2, O_RDONLY, 0, 0);
    check("open socket node ENXIO", r == -6, r);
    sc(SYS_unlink, (i64)path2, 0, 0, 0);
    dfd = sc(SYS_open, (i64)dir, O_RDONLY | O_DIRECTORY, 0, 0);
    r = sc(SYS_mknodat, dfd, (i64)"at-fifo", S_IFIFO | 0600, 0);
    make_path(path2, "at-fifo");
    check("mknodat relative to a directory", r == 0 && st_mode(path2) == (S_IFIFO | 0600), r);
    sc(SYS_unlink, (i64)path2, 0, 0, 0);
    sc(SYS_close, dfd, 0, 0, 0);
    r = sc(SYS_open, (i64)path, O_RDONLY | O_NONBLOCK, 0, 0);
    check("fstat of an open fifo", r >= 0 && sc(SYS_fstat, r, (i64)st, 0, 0) == 0 &&
          (st[3] & 0170000) == S_IFIFO && st[6] == 0, (i64)st[3]);
    check("lseek on a fifo ESPIPE", sc(SYS_lseek, r, 0, 0, 0) == -29, 0);
    sc(SYS_close, r, 0, 0, 0);
}

static void nonblocking(void)
{
    i64 rd, wr, r;
    char buf[16];

    r = sc(SYS_open, (i64)path, O_WRONLY | O_NONBLOCK, 0, 0);
    check("nonblocking writer without reader ENXIO", r == -6, r);
    rd = sc(SYS_open, (i64)path, O_RDONLY | O_NONBLOCK, 0, 0);
    check("nonblocking reader opens at once", rd >= 0, rd);
    check("no POLLHUP before any writer", poll1(rd, POLLIN) == 0, poll1(rd, POLLIN));
    r = sc(SYS_read, rd, (i64)buf, sizeof(buf), 0);
    check("read with no writer yet: EOF", r == 0, r);
    wr = sc(SYS_open, (i64)path, O_WRONLY | O_NONBLOCK, 0, 0);
    check("nonblocking writer with a reader", wr >= 0, wr);
    r = sc(SYS_read, rd, (i64)buf, sizeof(buf), 0);
    check("empty with a writer: EAGAIN", r == -11, r);
    check("write", sc(SYS_write, wr, (i64)"hello", 5, 0) == 5, 0);
    check("POLLIN", poll1(rd, POLLIN) == POLLIN, poll1(rd, POLLIN));
    r = sc(SYS_read, rd, (i64)buf, sizeof(buf), 0);
    check("read what was written", r == 5 && buf[0] == 'h' && buf[4] == 'o', r);
    sc(SYS_close, wr, 0, 0, 0);
    check("POLLHUP after the writer closed", poll1(rd, POLLIN) == POLLHUP, poll1(rd, POLLIN));
    r = sc(SYS_read, rd, (i64)buf, sizeof(buf), 0);
    check("EOF after the writer closed", r == 0, r);
    sc(SYS_close, rd, 0, 0, 0);
}

static void epipe(void)
{
    i64 act[4] = { 1 /* SIG_IGN */, 0, 0, 0 };
    i64 rd, wr, r;

    sc(SYS_rt_sigaction, 13 /* SIGPIPE */, (i64)act, 0, 8);
    rd = sc(SYS_open, (i64)path, O_RDONLY | O_NONBLOCK, 0, 0);
    wr = sc(SYS_open, (i64)path, O_WRONLY | O_NONBLOCK, 0, 0);
    sc(SYS_close, rd, 0, 0, 0);
    r = sc(SYS_write, wr, (i64)"x", 1, 0);
    check("write with no reader left EPIPE", r == -32, r);
    sc(SYS_close, wr, 0, 0, 0);
}

static void rdwr(void)
{
    i64 fd, r;
    char buf[8];

    fd = sc(SYS_open, (i64)path, O_RDWR, 0, 0);
    check("O_RDWR opens without waiting", fd >= 0, fd);
    check("O_RDWR write", sc(SYS_write, fd, (i64)"abc", 3, 0) == 3, 0);
    r = sc(SYS_read, fd, (i64)buf, 2, 0);
    check("O_RDWR reads its own data", r == 2 && buf[0] == 'a' && buf[1] == 'b', r);
    sc(SYS_close, fd, 0, 0, 0);
    fd = sc(SYS_open, (i64)path, O_RDWR | O_NONBLOCK, 0, 0);
    r = sc(SYS_read, fd, (i64)buf, sizeof(buf), 0);
    check("data dropped when the last opener closed", r == -11, r);
    sc(SYS_close, fd, 0, 0, 0);
}

static int wait_child(i64 pid)
{
    int status = -1;
    sc(SYS_wait4, pid, (i64)&status, 0, 0);
    return status;
}

static void blocking(void)
{
    i64 pid, fd, r;
    char buf[8];
    int status;

    /* The reader opens first and waits; the writer comes 200 ms later */
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        sleep_ms(200);
        fd = sc(SYS_open, (i64)path, O_WRONLY, 0, 0);
        sc(SYS_write, fd, (i64)"w", 1, 0);
        sc(SYS_exit, fd >= 0 ? 0 : 1, 0, 0, 0);
    }
    fd = sc(SYS_open, (i64)path, O_RDONLY, 0, 0);
    check("blocking reader waits for a writer", fd >= 0, fd);
    r = sc(SYS_read, fd, (i64)buf, sizeof(buf), 0);
    check("then reads its data", r == 1 && buf[0] == 'w', r);
    status = wait_child(pid);
    r = sc(SYS_read, fd, (i64)buf, sizeof(buf), 0);
    check("and EOF when it is gone", r == 0 && status == 0, r);
    sc(SYS_close, fd, 0, 0, 0);

    /* The writer opens first and waits for a reader */
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        fd = sc(SYS_open, (i64)path, O_WRONLY, 0, 0);
        r = sc(SYS_write, fd, (i64)"r", 1, 0);
        sc(SYS_exit, (fd >= 0 && r == 1) ? 0 : 1, 0, 0, 0);
    }
    sleep_ms(200);
    fd = sc(SYS_open, (i64)path, O_RDONLY, 0, 0);
    r = sc(SYS_read, fd, (i64)buf, sizeof(buf), 0);
    status = wait_child(pid);
    check("blocking writer waits for a reader", fd >= 0 && r == 1 && buf[0] == 'r' && status == 0, status);
    sc(SYS_close, fd, 0, 0, 0);
}

static void devices(void)
{
    i64 r, fd, root = sc(SYS_geteuid, 0, 0, 0, 0) == 0;
    u64 st[18];
    char buf[4];

    make_path(path2, "null");
    r = sc(SYS_mknod, (i64)path2, S_IFCHR | 0666, (1 << 8) | 3, 0);
    if (!root)
    {
        check("mknod char device as a user EPERM", r == -1, r);
        return;
    }
    check("mknod char 1:3", r == 0, r);
    check("its st_rdev", sc(SYS_stat, (i64)path2, (i64)st, 0, 0) == 0 && st[5] == 0x103 &&
          (st[3] & 0170000) == S_IFCHR, (i64)st[5]);
    fd = sc(SYS_open, (i64)path2, O_RDWR, 0, 0);
    check("it works as /dev/null", fd >= 0 && sc(SYS_write, fd, (i64)"x", 1, 0) == 1 &&
          sc(SYS_read, fd, (i64)buf, 4, 0) == 0, fd);
    sc(SYS_close, fd, 0, 0, 0);
    sc(SYS_unlink, (i64)path2, 0, 0, 0);
    make_path(path2, "nodriver");
    r = sc(SYS_mknod, (i64)path2, S_IFCHR | 0600, (240 << 8) | 7, 0);
    fd = sc(SYS_open, (i64)path2, O_RDONLY, 0, 0);
    check("char device without a driver ENXIO", r == 0 && fd == -6, fd);
    sc(SYS_unlink, (i64)path2, 0, 0, 0);
}

static void main_c(void)
{
    i64 pid = sc(SYS_getpid, 0, 0, 0, 0);
    int i = 0;
    const char *base = "/tmp/l23-";

    while (base[i]) { dir[i] = base[i]; i++; }
    dir[i++] = (char)('0' + pid % 10);
    dir[i++] = (char)('0' + (pid / 10) % 10);
    dir[i++] = (char)('0' + (pid / 100) % 10);
    dir[i++] = (char)('0' + (pid / 1000) % 10);
    dir[i] = 0;
    sc(SYS_umask, 0, 0, 0, 0);
    sc(SYS_mkdir, (i64)dir, 0755, 0, 0);
    make_path(path, "fifo");

    nodes();
    nonblocking();
    epipe();
    rdwr();
    blocking();
    devices();
    check("unlink the fifo", sc(SYS_unlink, (i64)path, 0, 0, 0) == 0, 0);
    sc(SYS_rmdir, (i64)dir, 0, 0, 0);

    out("L23 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
