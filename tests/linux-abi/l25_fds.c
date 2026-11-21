/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l25_fds.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of many file
 *              descriptors and RLIMIT_NOFILE: 1500 open descriptors, dup2 and
 *              F_DUPFD near the limit, EMFILE at the soft limit, fork sharing
 *              high descriptors, close_range, /proc/self/fd for a high one.
 *
 * Prints "L25 PASS <name>" or "L25 FAIL <name> <value>", then
 * "L25 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l25fds.exe l25_fds.c
 */

typedef unsigned long u64;
typedef long i64;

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

#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_dup         32
#define SYS_dup2        33
#define SYS_fork        57
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_fcntl       72
#define SYS_readlink    89
#define SYS_getrlimit   97
#define SYS_setrlimit   160
#define SYS_exit_group  231
#define SYS_close_range 436
#define F_DUPFD 0
#define F_GETFD 1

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
    out(ok ? "L25 PASS " : "L25 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static void main_c(void)
{
    u64 lim[2], saved[2];
    i64 r, base, fd = -1, i, opened = 0, pid;
    int status = -1;
    char target[64];

    sc(SYS_getrlimit, 7, (i64)saved, 0, 0);
    check("RLIMIT_NOFILE hard limit at least 2000", saved[1] >= 2000, (i64)saved[1]);
    lim[0] = 2000;
    lim[1] = saved[1];
    r = sc(SYS_setrlimit, 7, (i64)lim, 0, 0);
    check("raise the soft limit to 2000", r == 0, r);

    base = sc(SYS_open, (i64)"/dev/null", 2, 0, 0);
    check("open /dev/null", base >= 0, base);
    for (i = 0; i < 1500; i++)
    {
        fd = sc(SYS_dup, base, 0, 0, 0);
        if (fd < 0) break;
        opened++;
    }
    check("1500 more descriptors", opened == 1500, opened);
    check("the last one is above 1500", fd >= 1500, fd);
    check("a high descriptor works", sc(SYS_write, fd, (i64)"x", 1, 0) == 1, fd);

    r = sc(SYS_dup2, base, 1900, 0, 0);
    check("dup2 to 1900", r == 1900, r);
    r = sc(SYS_dup2, base, 2000, 0, 0);
    check("dup2 to the soft limit EBADF", r == -9, r);
    r = sc(SYS_fcntl, base, F_DUPFD, 1999, 0);
    check("F_DUPFD from 1999", r == 1999, r);
    r = sc(SYS_fcntl, base, F_DUPFD, 2000, 0);
    check("F_DUPFD from the soft limit EINVAL", r == -22, r);

    for (i = 0; i < 600; i++)
    {
        r = sc(SYS_dup, base, 0, 0, 0);
        if (r < 0) break;
    }
    check("EMFILE once every number below the limit is used", r == -24, r);

    r = sc(SYS_readlink, (i64)"/proc/self/fd/1900", (i64)target, sizeof(target), 0);
    check("/proc/self/fd/1900", r == 9 && target[0] == '/' && target[5] == 'n', r);

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        sc(SYS_exit, (sc(SYS_fcntl, 1900, F_GETFD, 0, 0) == 0 &&
                      sc(SYS_write, 1999, (i64)"y", 1, 0) == 1) ? 0 : 1, 0, 0, 0);
    }
    sc(SYS_wait4, pid, (i64)&status, 0, 0);
    check("a forked child has the high descriptors", status == 0, status);

    r = sc(SYS_close_range, 3, ~0U, 0, 0);
    check("close_range", r == 0 && sc(SYS_fcntl, 1900, F_GETFD, 0, 0) == -9 &&
          sc(SYS_fcntl, 1999, F_GETFD, 0, 0) == -9 && sc(SYS_fcntl, 3, F_GETFD, 0, 0) == -9, r);
    r = sc(SYS_dup, 1, 0, 0, 0);
    check("lowest number again after closing", r == 3, r);
    sc(SYS_close, r, 0, 0, 0);
    sc(SYS_setrlimit, 7, (i64)saved, 0, 0);

    out("L25 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
