/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l30_pidfd.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of process file
 *              descriptors: pidfd_open (errors, close-on-exec), poll
 *              readable when the process ends, pidfd_send_signal,
 *              waitid(P_PIDFD), ESRCH once reaped, pidfd_getfd.
 *
 * Prints "L30 PASS <name>" or "L30 FAIL <name> <value>", then
 * "L30 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l30pidfd.exe l30_pidfd.c
 */

typedef unsigned long u64;
typedef long i64;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = e;
    register i64 r9 __asm__("r9") = 0;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SYS_write       1
#define SYS_close       3
#define SYS_poll        7
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_fork        57
#define SYS_exit        60
#define SYS_fcntl       72
#define SYS_exit_group  231
#define SYS_waitid      247
#define SYS_pidfd_send_signal 424
#define SYS_pidfd_open  434
#define SYS_pidfd_getfd 438
#define P_PIDFD         3
#define WEXITED         4

static char line[256];
static unsigned long line_len;
static void out(const char *s)
{
    while (*s)
    {
        if (line_len < sizeof(line) - 1) line[line_len++] = *s;
        if (*s++ == '\n') { sc(SYS_write, 1, (i64)line, (i64)line_len, 0, 0); line_len = 0; }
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
    out(ok ? "L30 PASS " : "L30 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static short poll1(i64 fd, int ms)
{
    struct { int fd; short events, revents; } p = { (int)fd, 1, 0 };
    i64 r = sc(SYS_poll, (i64)&p, 1, ms, 0, 0);
    return r < 0 ? (short)r : p.revents;
}

static void main_c(void)
{
    i64 pid, fd, r, self, dup;
    int info[32];

    r = sc(SYS_pidfd_open, sc(SYS_getpid, 0, 0, 0, 0, 0), 0x40000000, 0, 0, 0);
    check("pidfd_open unknown flag EINVAL", r == -22, r);
    r = sc(SYS_pidfd_open, 0, 0, 0, 0, 0);
    check("pidfd_open pid 0 EINVAL", r == -22, r);
    r = sc(SYS_pidfd_open, 0x3ffffff0, 0, 0, 0, 0);
    check("pidfd_open of no process ESRCH", r == -3, r);

    pid = sc(SYS_fork, 0, 0, 0, 0, 0);
    if (pid == 0)
    {
        i64 ts[2] = { 30, 0 };
        sc(SYS_nanosleep, (i64)ts, 0, 0, 0, 0);
        sc(SYS_exit, 0, 0, 0, 0, 0);
    }
    fd = sc(SYS_pidfd_open, pid, 0, 0, 0, 0);
    check("pidfd_open of a child", fd >= 0, fd);
    check("close-on-exec", sc(SYS_fcntl, fd, 1 /* F_GETFD */, 0, 0, 0) == 1, 0);
    check("not readable while it runs", poll1(fd, 0) == 0, poll1(fd, 0));
    r = sc(SYS_pidfd_send_signal, fd, 0, 0, 0, 0);
    check("pidfd_send_signal 0: it is there", r == 0, r);
    r = sc(SYS_pidfd_send_signal, fd, 9, 0, 0x80, 0);
    check("pidfd_send_signal unknown flag EINVAL", r == -22, r);
    r = sc(SYS_pidfd_send_signal, fd, 9, 0, 0, 0);
    check("pidfd_send_signal SIGKILL", r == 0, r);
    check("readable once it ended", poll1(fd, 3000) == 1, poll1(fd, 0));
    r = sc(SYS_pidfd_send_signal, fd, 0, 0, 0, 0);
    check("a zombie still takes signal 0", r == 0, r);
    r = sc(SYS_waitid, P_PIDFD, fd, (i64)info, WEXITED, 0);
    check("waitid(P_PIDFD)", r == 0 && info[4] == (int)pid && info[6] == 9, info[6]);
    r = sc(SYS_pidfd_send_signal, fd, 0, 0, 0, 0);
    check("reaped: ESRCH", r == -3, r);
    sc(SYS_close, fd, 0, 0, 0, 0);
    r = sc(SYS_waitid, P_PIDFD, 1000, (i64)info, WEXITED, 0);
    check("waitid(P_PIDFD) on no pidfd EBADF", r == -9, r);

    self = sc(SYS_pidfd_open, sc(SYS_getpid, 0, 0, 0, 0, 0), 0, 0, 0, 0);
    dup = sc(SYS_pidfd_getfd, self, 1, 0, 0, 0);
    check("pidfd_getfd copies a descriptor", dup >= 0 && sc(SYS_write, dup, (i64)"", 0, 0, 0) == 0, dup);
    check("the copy is close-on-exec", dup >= 0 && sc(SYS_fcntl, dup, 1, 0, 0, 0) == 1, 0);
    r = sc(SYS_pidfd_getfd, self, 900, 0, 0, 0);
    check("pidfd_getfd of no descriptor EBADF", r == -9, r);

    out("L30 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
