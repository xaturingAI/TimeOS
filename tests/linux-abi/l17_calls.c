/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l17_calls.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of calls found missing
 *              by comparing the dispatcher with the UAPI table and by tracing
 *              Alpine's apk: linkat and O_TMPFILE, honest unshare, eventfd,
 *              select/pselect6, ppoll's signal mask, getrusage, times,
 *              wait4's rusage, close_range, preadv/pwritev(2), fallocate,
 *              utime/utimes/futimesat, creat, pause, personality, the set*id
 *              and group calls, getpriority/setpriority, sched_* parameters.
 *
 * Prints "L17 PASS <name>" or "L17 FAIL <name> <value>", then
 * "L17 DONE <failures>". The same binary on real Linux is the reference
 * (as a normal user; checks that depend on being root branch on getuid()).
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l17calls.exe l17_calls.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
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
#define SYS_fstat       5
#define SYS_lseek       8
#define SYS_rt_sigaction 13
#define SYS_rt_sigprocmask 14
#define SYS_pipe        22
#define SYS_select      23
#define SYS_dup         32
#define SYS_pause       34
#define SYS_setitimer   38
#define SYS_getpid      39
#define SYS_fork        57
#define SYS_wait4       61
#define SYS_kill        62
#define SYS_fcntl       72
#define SYS_mkdir       83
#define SYS_rmdir       84
#define SYS_creat       85
#define SYS_link        86
#define SYS_unlink      87
#define SYS_getrusage   98
#define SYS_times       100
#define SYS_getuid      102
#define SYS_setuid      105
#define SYS_getgroups   115
#define SYS_setgroups   116
#define SYS_setresuid   117
#define SYS_utime       132
#define SYS_personality 135
#define SYS_getpriority 140
#define SYS_setpriority 141
#define SYS_sched_getparam 143
#define SYS_sched_setscheduler 144
#define SYS_sched_getscheduler 145
#define SYS_sched_get_priority_max 146
#define SYS_sched_get_priority_min 147
#define SYS_utimes      235
#define SYS_futimesat   261
#define SYS_linkat      265
#define SYS_pselect6    270
#define SYS_ppoll       271
#define SYS_unshare     272
#define SYS_eventfd     284
#define SYS_fallocate   285
#define SYS_eventfd2    290
#define SYS_preadv      295
#define SYS_pwritev     296
#define SYS_preadv2     327
#define SYS_pwritev2    328
#define SYS_close_range 436
#define SYS_exit_group  231

#define AT_FDCWD (-100)
#define AT_SYMLINK_FOLLOW 0x400
#define AT_EMPTY_PATH 0x1000
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_EXCL 0200
#define O_TRUNC 01000
#define O_TMPFILE 020200000
#define F_GETFD 1

#define EPERM 1
#define ENOENT 2
#define ESRCH 3
#define EINTR 4
#define EBADF 9
#define EAGAIN 11
#define EEXIST 17
#define ENOTDIR 20
#define EINVAL 22
#define ESPIPE 29
#define EOPNOTSUPP 95

#define SIGUSR1 10
#define SIGALRM 14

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
    out(ok ? "L17 PASS " : "L17 FAIL ");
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
static void exit_now(int code) { sc(SYS_exit_group, code, 0, 0, 0); }
static i64 uid(void) { return sc(SYS_getuid, 0, 0, 0, 0); }
static void utoa(u64 v, char *buf)
{
    char tmp[24];
    int i = 0, j = 0;
    do { tmp[i++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (i) buf[j++] = tmp[--i];
    buf[j] = 0;
}
static i64 put(const char *path, const char *data)
{
    i64 fd = sc(SYS_open, (i64)path, O_RDWR | O_CREAT | O_TRUNC, 0644, 0);
    if (fd < 0) return fd;
    sc(SYS_write, fd, (i64)data, (i64)slen(data), 0);
    return fd;
}
static i64 st_field(const char *path, int index)
{
    u64 st[18];
    i64 r = sc(SYS_stat, (i64)path, (i64)st, 0, 0);
    return r < 0 ? r : (i64)st[index];
}

static volatile int got_signal;
static void on_signal(int s) { got_signal = s; }
__asm__(".text\nl17_restore_rt:\n    mov $15, %eax\n    syscall\n    hlt\n");
extern char l17_restore_rt[];
static void handle(int sig)
{
    u64 act[4] = { (u64)on_signal, 0x04000000, (u64)l17_restore_rt, 0 };
    sc(SYS_rt_sigaction, sig, (i64)act, 0, 8);
}

static void link_test(void)
{
    i64 fd, r;
    char path[40] = "/proc/self/fd/";

    sc(SYS_unlink, (i64)"/tmp/l17a", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l17b", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l17t", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l17u", 0, 0, 0);
    fd = put("/tmp/l17a", "data");
    sc(SYS_close, fd, 0, 0, 0);
    r = sc(SYS_link, (i64)"/tmp/l17a", (i64)"/tmp/l17b", 0, 0);
    check("link", r == 0 && st_field("/tmp/l17b", 2) == 2 && st_field("/tmp/l17a", 1) == st_field("/tmp/l17b", 1), r);
    r = sc6(SYS_linkat, AT_FDCWD, (i64)"/tmp/l17a", AT_FDCWD, (i64)"/tmp/l17b", 0, 0);
    check("linkat existing name", r == -EEXIST, r);
    r = sc6(SYS_linkat, AT_FDCWD, (i64)"/tmp", AT_FDCWD, (i64)"/tmp/l17d", 0, 0);
    check("linkat directory", r == -EPERM, r);
    r = sc6(SYS_linkat, AT_FDCWD, (i64)"/tmp/l17-missing", AT_FDCWD, (i64)"/tmp/l17c", 0, 0);
    check("linkat missing source", r == -ENOENT, r);
    r = sc6(SYS_linkat, AT_FDCWD, (i64)"/tmp/l17a", AT_FDCWD, (i64)"/tmp/l17c", 0x8, 0);
    check("linkat bad flags", r == -EINVAL, r);
    sc(SYS_unlink, (i64)"/tmp/l17b", 0, 0, 0);
    check("unlink drops nlink", st_field("/tmp/l17a", 2) == 1, st_field("/tmp/l17a", 2));
    sc(SYS_unlink, (i64)"/tmp/l17a", 0, 0, 0);

    fd = sc(SYS_open, (i64)"/tmp", O_TMPFILE | O_RDWR, 0600, 0);
    check("O_TMPFILE open", fd >= 0, fd);
    if (fd >= 0)
    {
        u64 st[18];
        char buf[8];

        sc(SYS_write, fd, (i64)"tmp", 3, 0);
        sc(SYS_fstat, fd, (i64)st, 0, 0);
        check("O_TMPFILE nlink 0", st[2] == 0, (i64)st[2]);
        check("O_TMPFILE no name", st_field("/tmp/l17t", 0) == -ENOENT, 0);
        utoa((u64)fd, path + 14);
        r = sc6(SYS_linkat, AT_FDCWD, (i64)path, AT_FDCWD, (i64)"/tmp/l17t", AT_SYMLINK_FOLLOW, 0);
        check("linkat O_TMPFILE via /proc/self/fd", r == 0 && st_field("/tmp/l17t", 6) == 3 &&
              st_field("/tmp/l17t", 2) == 1, r);
        sc(SYS_lseek, fd, 0, 0, 0);
        r = sc(SYS_read, fd, (i64)buf, 8, 0);
        check("O_TMPFILE data", r == 3 && !mcmp(buf, "tmp", 3), r);
        r = sc6(SYS_linkat, fd, (i64)"", AT_FDCWD, (i64)"/tmp/l17u", AT_EMPTY_PATH, 0);
        check("linkat AT_EMPTY_PATH", r == 0 && st_field("/tmp/l17u", 2) == 2, r);
        sc(SYS_close, fd, 0, 0, 0);
    }
    fd = sc(SYS_open, (i64)"/tmp", O_TMPFILE | O_RDWR | O_EXCL, 0600, 0);
    if (fd >= 0)
    {
        utoa((u64)fd, path + 14);
        r = sc6(SYS_linkat, AT_FDCWD, (i64)path, AT_FDCWD, (i64)"/tmp/l17x", AT_SYMLINK_FOLLOW, 0);
        check("O_TMPFILE|O_EXCL not linkable", r == -ENOENT, r);
        sc(SYS_close, fd, 0, 0, 0);
    }
    r = sc(SYS_open, (i64)"/tmp", O_TMPFILE | O_RDONLY, 0600, 0);
    check("O_TMPFILE read-only", r == -EINVAL, r);
    fd = put("/tmp/l17a", "x");
    sc(SYS_close, fd, 0, 0, 0);
    r = sc(SYS_open, (i64)"/tmp/l17a", O_TMPFILE | O_RDWR, 0600, 0);
    check("O_TMPFILE on a file", r == -ENOTDIR, r);
    sc(SYS_unlink, (i64)"/tmp/l17a", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l17t", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l17u", 0, 0, 0);

    fd = sc(SYS_creat, (i64)"/tmp/l17c", 0600, 0, 0);
    {
        char b[4];
        check("creat", fd >= 0 && sc(SYS_write, fd, (i64)"abc", 3, 0) == 3 &&
              sc(SYS_read, fd, (i64)b, 3, 0) == -EBADF, fd);
        sc(SYS_close, fd, 0, 0, 0);
        fd = sc(SYS_creat, (i64)"/tmp/l17c", 0600, 0, 0);
        check("creat truncates", st_field("/tmp/l17c", 6) == 0, st_field("/tmp/l17c", 6));
        sc(SYS_close, fd, 0, 0, 0);
    }
    sc(SYS_unlink, (i64)"/tmp/l17c", 0, 0, 0);
}

static void unshare_test(void)
{
    i64 r;

    check("unshare(0)", sc(SYS_unshare, 0, 0, 0, 0) == 0, 0);
    check("unshare(CLONE_FILES|CLONE_FS) single thread", sc(SYS_unshare, 0x600, 0, 0, 0) == 0, 0);
    r = sc(SYS_unshare, 0x1, 0, 0, 0);
    check("unshare bad flag", r == -EINVAL, r);
    r = sc(SYS_unshare, 0x00020000, 0, 0, 0);
    check("unshare(CLONE_NEWNS) not faked", uid() == 0 ? (r == 0 || r == -EINVAL) : r == -EPERM, r);
}

static void eventfd_test(void)
{
    u64 v;
    i64 fd, r, pid;
    int status;

    fd = sc(SYS_eventfd2, 3, 04000, 0, 0);
    check("eventfd2", fd >= 0, fd);
    v = 4;
    sc(SYS_write, fd, (i64)&v, 8, 0);
    v = 0;
    r = sc(SYS_read, fd, (i64)&v, 8, 0);
    check("eventfd read sums", r == 8 && v == 7, (i64)v);
    r = sc(SYS_read, fd, (i64)&v, 8, 0);
    check("eventfd empty EAGAIN", r == -EAGAIN, r);
    r = sc(SYS_read, fd, (i64)&v, 4, 0);
    check("eventfd short buffer", r == -EINVAL, r);
    v = ~0ULL;
    r = sc(SYS_write, fd, (i64)&v, 8, 0);
    check("eventfd write max", r == -EINVAL, r);
    v = ~0ULL - 1;
    sc(SYS_write, fd, (i64)&v, 8, 0);
    v = 1;
    r = sc(SYS_write, fd, (i64)&v, 8, 0);
    check("eventfd overflow EAGAIN", r == -EAGAIN, r);
    sc(SYS_close, fd, 0, 0, 0);

    fd = sc(SYS_eventfd2, 2, 1 | 04000, 0, 0);
    r = sc(SYS_read, fd, (i64)&v, 8, 0);
    i64 r2 = sc(SYS_read, fd, (i64)&v, 8, 0);
    i64 r3 = sc(SYS_read, fd, (i64)&v, 8, 0);
    check("EFD_SEMAPHORE", r == 8 && r2 == 8 && v == 1 && r3 == -EAGAIN, r3);
    sc(SYS_close, fd, 0, 0, 0);
    r = sc(SYS_eventfd2, 0, 0x10, 0, 0);
    check("eventfd2 bad flags", r == -EINVAL, r);

    fd = sc(SYS_eventfd, 0, 0, 0, 0);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        i64 ts[2] = { 0, 100000000 };
        u64 one = 5;
        sc(35, (i64)ts, 0, 0, 0);
        sc(SYS_write, fd, (i64)&one, 8, 0);
        exit_now(0);
    }
    v = 0;
    r = sc(SYS_read, fd, (i64)&v, 8, 0);
    sc6(SYS_wait4, pid, (i64)&status, 0, 0, 0, 0);
    check("eventfd blocking read across fork", r == 8 && v == 5, (i64)v);
    {
        u64 set[1] = { 1ULL << fd };
        i64 tv[2] = { 0, 0 };
        r = sc6(SYS_select, fd + 1, (i64)set, 0, 0, (i64)tv, 0);
        check("select eventfd empty", r == 0 && set[0] == 0, r);
        v = 1;
        sc(SYS_write, fd, (i64)&v, 8, 0);
        set[0] = 1ULL << fd;
        r = sc6(SYS_select, fd + 1, (i64)set, 0, 0, (i64)tv, 0);
        check("select eventfd ready", r == 1 && set[0] == (1ULL << fd), r);
    }
    sc(SYS_close, fd, 0, 0, 0);
}

static void select_test(void)
{
    int p[2];
    u64 rs[1], ws[1];
    i64 tv[2], r;

    sc(SYS_pipe, (i64)p, 0, 0, 0);
    rs[0] = 1ULL << p[0];
    ws[0] = 1ULL << p[1];
    tv[0] = 0;
    tv[1] = 0;
    r = sc6(SYS_select, p[1] + 1, (i64)rs, (i64)ws, 0, (i64)tv, 0);
    check("select pipe writable only", r == 1 && rs[0] == 0 && ws[0] == (1ULL << p[1]), r);
    sc(SYS_write, p[1], (i64)"x", 1, 0);
    rs[0] = 1ULL << p[0];
    r = sc6(SYS_select, p[0] + 1, (i64)rs, 0, 0, 0, 0);
    check("select pipe readable", r == 1 && rs[0] == (1ULL << p[0]), r);
    {
        u64 big[1] = { 1ULL << 50 };
        r = sc6(SYS_select, 51, (i64)big, 0, 0, (i64)tv, 0);
        check("select bad fd", r == -EBADF, r);
    }
    r = sc6(SYS_select, -1, 0, 0, 0, (i64)tv, 0);
    check("select negative nfds", r == -EINVAL, r);
    tv[0] = 0;
    tv[1] = -1;
    r = sc6(SYS_select, 0, 0, 0, 0, (i64)tv, 0);
    check("select negative timeout", r == -EINVAL, r);
    {
        i64 ts[2] = { 0, 1000000000 };
        r = sc6(SYS_pselect6, 0, 0, 0, 0, (i64)ts, 0);
        check("pselect6 bad nanoseconds", r == -EINVAL, r);
    }
    tv[0] = 0;
    tv[1] = 1000005;
    r = sc6(SYS_select, 0, 0, 0, 0, (i64)tv, 0);
    check("select usec past a second is folded", r == 0, r);
    {
        char c;
        i64 ts[2] = { 0, 60000000 };
        sc(SYS_read, p[0], (i64)&c, 1, 0);
        rs[0] = 1ULL << p[0];
        r = sc6(SYS_pselect6, p[0] + 1, (i64)rs, 0, 0, (i64)ts, 0);
        check("pselect6 timeout", r == 0 && rs[0] == 0 && ts[0] == 0 && ts[1] == 0, r);
        tv[0] = 0;
        tv[1] = 60000;
        rs[0] = 1ULL << p[0];
        r = sc6(SYS_select, p[0] + 1, (i64)rs, 0, 0, (i64)tv, 0);
        check("select timeout updates timeval", r == 0 && tv[0] == 0 && tv[1] == 0, tv[1]);
    }

    {
        u64 block = 1ULL << (SIGUSR1 - 1), none = 0, old = 0;
        i64 ts[2] = { 1, 0 };
        u64 maskarg[2] = { (u64)&none, 8 };

        handle(SIGUSR1);
        sc(SYS_rt_sigprocmask, 0, (i64)&block, 0, 8);
        sc(SYS_kill, sc(SYS_getpid, 0, 0, 0, 0), SIGUSR1, 0, 0);
        got_signal = 0;
        r = sc6(SYS_ppoll, 0, 0, (i64)ts, (i64)&none, 8, 0);
        sc(SYS_rt_sigprocmask, 0, 0, (i64)&old, 8);
        check("ppoll sigmask lets a blocked signal in", r == -EINTR && got_signal == SIGUSR1 && (old & block), r);
        sc(SYS_kill, sc(SYS_getpid, 0, 0, 0, 0), SIGUSR1, 0, 0);
        got_signal = 0;
        ts[0] = 1;
        ts[1] = 0;
        r = sc6(SYS_pselect6, 0, 0, 0, 0, (i64)ts, (i64)maskarg);
        sc(SYS_rt_sigprocmask, 0, 0, (i64)&old, 8);
        check("pselect6 sigmask lets a blocked signal in", r == -EINTR && got_signal == SIGUSR1 && (old & block), r);
        sc(SYS_rt_sigprocmask, 1, (i64)&block, 0, 8);
    }
    sc(SYS_close, p[0], 0, 0, 0);
    sc(SYS_close, p[1], 0, 0, 0);
}

static void burn(i64 ms)
{
    i64 t0[2], t[2];
    sc(228, 2, (i64)t0, 0, 0);
    do { sc(228, 2, (i64)t, 0, 0); }
    while ((t[0] - t0[0]) * 1000 + (t[1] - t0[1]) / 1000000 < ms);
}

static void usage_test(void)
{
    i64 ru[18], ru2[18], tms[4], r, pid;
    int status;

    r = sc(SYS_getrusage, 0, (i64)ru, 0, 0);
    check("getrusage self", r == 0 && ru[4] > 0, ru[4]);
    r = sc(SYS_getrusage, 5, (i64)ru, 0, 0);
    check("getrusage bad who", r == -EINVAL, r);
    r = sc(SYS_getrusage, 0, 1, 0, 0);
    check("getrusage bad pointer", r == -14, r);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        burn(300);
        exit_now(0);
    }
    mset(ru2, 0, sizeof(ru2));
    sc6(SYS_wait4, pid, (i64)&status, 0, (i64)ru2, 0, 0);
    check("wait4 rusage has child CPU time", ru2[0] * 1000 + ru2[1] / 1000 + ru2[2] * 1000 + ru2[3] / 1000 >= 150,
          ru2[0] * 1000 + ru2[1] / 1000);
    r = sc(SYS_getrusage, -1, (i64)ru, 0, 0);
    check("getrusage children", r == 0 && ru[0] * 1000 + ru[1] / 1000 + ru[2] * 1000 + ru[3] / 1000 >= 150, ru[0]);
    r = sc(SYS_times, (i64)tms, 0, 0, 0);
    check("times children", r > 0 && tms[2] + tms[3] >= 15, tms[2] + tms[3]);
    burn(100);
    sc(SYS_times, (i64)tms, 0, 0, 0);
    check("times self", tms[0] + tms[1] >= 5, tms[0] + tms[1]);
    check("times NULL", sc(SYS_times, 0, 0, 0, 0) > 0, 0);
}

static void fd_test(void)
{
    i64 a, b, c, r, fd;
    struct { void *base; u64 len; } iov[2];
    char x[4], y[8];

    a = sc(SYS_dup, 1, 0, 0, 0);
    b = sc(SYS_dup, 1, 0, 0, 0);
    c = sc(SYS_dup, 1, 0, 0, 0);
    r = sc(SYS_close_range, b, c, 4, 0);
    check("close_range CLOEXEC", r == 0 && sc(SYS_fcntl, b, F_GETFD, 0, 0) == 1 &&
          sc(SYS_fcntl, a, F_GETFD, 0, 0) == 0, r);
    r = sc(SYS_close_range, a, c, 0, 0);
    check("close_range closes", r == 0 && sc(SYS_fcntl, a, F_GETFD, 0, 0) == -EBADF &&
          sc(SYS_fcntl, c, F_GETFD, 0, 0) == -EBADF, r);
    check("close_range first > last", sc(SYS_close_range, 9, 3, 0, 0) == -EINVAL, 0);
    check("close_range bad flags", sc(SYS_close_range, 3, 9, 1, 0) == -EINVAL, 0);
    check("close_range past the end", sc(SYS_close_range, 900, ~0U, 0, 0) == 0, 0);

    fd = put("/tmp/l17v", "abcdefghij");
    iov[0].base = x;
    iov[0].len = 3;
    iov[1].base = y;
    iov[1].len = 4;
    r = sc6(SYS_preadv, fd, (i64)iov, 2, 2, 0, 0);
    check("preadv", r == 7 && !mcmp(x, "cde", 3) && !mcmp(y, "fghi", 4) &&
          sc(SYS_lseek, fd, 0, 1, 0) == 10, r);
    iov[0].base = "XY";
    iov[0].len = 2;
    iov[1].base = "Z";
    iov[1].len = 1;
    r = sc6(SYS_pwritev, fd, (i64)iov, 2, 0, 0, 0);
    iov[0].base = y;
    iov[0].len = 4;
    check("pwritev", r == 3 && sc6(SYS_preadv, fd, (i64)iov, 1, 0, 0, 0) == 4 && !mcmp(y, "XYZd", 4), r);
    sc(SYS_lseek, fd, 8, 0, 0);
    iov[0].base = y;
    iov[0].len = 8;
    r = sc6(SYS_preadv2, fd, (i64)iov, 1, -1, 0, 0);
    check("preadv2 current position", r == 2 && !mcmp(y, "ij", 2) && sc(SYS_lseek, fd, 0, 1, 0) == 10, r);
    r = sc6(SYS_pwritev2, fd, (i64)iov, 1, 0, 0, 0x10000);
    check("pwritev2 unknown flag", r == -EOPNOTSUPP, r);
    r = sc6(SYS_preadv, fd, (i64)iov, 1, -5, 0, 0);
    check("preadv negative offset", r == -EINVAL, r);

    r = sc(SYS_fallocate, fd, 0, 0, 4096);
    check("fallocate grows", r == 0 && st_field("/tmp/l17v", 6) == 4096, st_field("/tmp/l17v", 6));
    r = sc(SYS_fallocate, fd, 1, 0, 8192);
    check("fallocate KEEP_SIZE", r == 0 && st_field("/tmp/l17v", 6) == 4096, r);
    r = sc(SYS_fallocate, fd, 0, 0, 0);
    check("fallocate zero length", r == -EINVAL, r);
    sc(SYS_close, fd, 0, 0, 0);
    {
        int p[2];
        sc(SYS_pipe, (i64)p, 0, 0, 0);
        r = sc(SYS_fallocate, p[1], 0, 0, 10);
        check("fallocate pipe", r == -ESPIPE, r);
        sc(SYS_close, p[0], 0, 0, 0);
        sc(SYS_close, p[1], 0, 0, 0);
    }

    {
        i64 tv[4] = { 100, 0, 200, 500000 };
        i64 ub[2] = { 300, 400 };

        r = sc(SYS_utimes, (i64)"/tmp/l17v", (i64)tv, 0, 0);
        check("utimes", r == 0 && st_field("/tmp/l17v", 9) == 100 && st_field("/tmp/l17v", 11) == 200, r);
        r = sc(SYS_utime, (i64)"/tmp/l17v", (i64)ub, 0, 0);
        check("utime", r == 0 && st_field("/tmp/l17v", 9) == 300 && st_field("/tmp/l17v", 11) == 400, r);
        tv[0] = 500;
        tv[2] = 600;
        r = sc(SYS_futimesat, AT_FDCWD, (i64)"/tmp/l17v", (i64)tv, 0);
        check("futimesat", r == 0 && st_field("/tmp/l17v", 11) == 600, r);
        r = sc(SYS_utime, (i64)"/tmp/l17v", 0, 0, 0);
        check("utime NULL is now", r == 0 && st_field("/tmp/l17v", 11) > 1000000000, st_field("/tmp/l17v", 11));
        tv[1] = 1000000;
        r = sc(SYS_utimes, (i64)"/tmp/l17v", (i64)tv, 0, 0);
        check("utimes bad usec", r == -EINVAL, r);
    }
    sc(SYS_unlink, (i64)"/tmp/l17v", 0, 0, 0);
}

static void process_test(void)
{
    i64 r, prio;
    i64 itv[4] = { 0, 0, 0, 80000 };

    handle(SIGALRM);
    got_signal = 0;
    sc(SYS_setitimer, 0, (i64)itv, 0, 0);
    r = sc(SYS_pause, 0, 0, 0, 0);
    check("pause", r == -EINTR && got_signal == SIGALRM, r);

    check("personality query", sc(SYS_personality, 0xffffffff, 0, 0, 0) == 0, 0);
    check("personality PER_LINUX", sc(SYS_personality, 0, 0, 0, 0) == 0, 0);

    r = sc(SYS_setuid, uid(), 0, 0, 0);
    check("setuid to self", r == 0, r);
    r = sc(SYS_setresuid, -1, -1, -1, 0);
    check("setresuid unchanged", r == 0, r);
    {
        /* In a child: as root it succeeds and the rest would run unprivileged */
        i64 pid = sc(SYS_fork, 0, 0, 0, 0);
        int st = -1;

        if (pid == 0)
        {
            r = sc(SYS_setuid, 12345, 0, 0, 0);
            sc(SYS_exit_group, (uid() == 12345 ? r == 0 : r == -EPERM) ? 0 : 1, 0, 0, 0);
        }
        sc(SYS_wait4, pid, (i64)&st, 0, 0);
        check("setuid to another user (root: done; others: EPERM)", st == 0, st);
    }
    r = sc(SYS_getgroups, 0, 0, 0, 0);
    check("getgroups count", r >= 0, r);
    r = sc(SYS_setgroups, 0, 0, 0, 0);
    check("setgroups empty", uid() == 0 ? r == 0 : r == -EPERM, r);
    r = sc(SYS_getgroups, -1, 0, 0, 0);
    check("getgroups negative", r == -EINVAL, r);

    prio = sc(SYS_getpriority, 0, 0, 0, 0);
    check("getpriority", prio >= 1 && prio <= 40, prio);
    r = sc(SYS_setpriority, 0, 0, 20 - prio + 1, 0);
    check("setpriority nicer", r == 0 && sc(SYS_getpriority, 0, 0, 0, 0) == prio - 1, r);
    r = sc(SYS_getpriority, 0, 999999, 0, 0);
    check("getpriority no such process", r == -ESRCH, r);
    r = sc(SYS_getpriority, 5, 0, 0, 0);
    check("getpriority bad which", r == -EINVAL, r);

    check("sched_get_priority_max FIFO", sc(SYS_sched_get_priority_max, 1, 0, 0, 0) == 99, 0);
    check("sched_get_priority_min RR", sc(SYS_sched_get_priority_min, 2, 0, 0, 0) == 1, 0);
    check("sched_get_priority_max OTHER", sc(SYS_sched_get_priority_max, 0, 0, 0, 0) == 0, 0);
    check("sched_get_priority_max bad", sc(SYS_sched_get_priority_max, 77, 0, 0, 0) == -EINVAL, 0);
    check("sched_getscheduler", sc(SYS_sched_getscheduler, 0, 0, 0, 0) == 0, 0);
    {
        int param = 5;
        r = sc(SYS_sched_getparam, 0, (i64)&param, 0, 0);
        check("sched_getparam", r == 0 && param == 0, param);
        param = 0;
        r = sc(SYS_sched_setscheduler, 0, 0, (i64)&param, 0);
        check("sched_setscheduler OTHER", r == 0, r);
        param = 10;
        r = sc(SYS_sched_setscheduler, 0, 1, (i64)&param, 0);
        check("sched_setscheduler FIFO", r == -EPERM || r == 0, r);
        param = 0;
        sc(SYS_sched_setscheduler, 0, 0, (i64)&param, 0);
        r = sc(SYS_sched_getscheduler, 999999, 0, 0, 0);
        check("sched_getscheduler no such process", r == -ESRCH, r);
    }
}

static int main_c(void)
{
    link_test();
    unshare_test();
    eventfd_test();
    select_test();
    usage_test();
    fd_test();
    process_test();
    out("L17 DONE ");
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
