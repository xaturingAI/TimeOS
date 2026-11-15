/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l15_gaps.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of prctl names and
 *              flags, /proc/self/comm, PR_SET_PDEATHSIG with
 *              PR_SET_CHILD_SUBREAPER reparenting, F_SETPIPE_SZ,
 *              clone3(CLONE_CLEAR_SIGHAND), rt_sigtimedwait, rt_sigpending,
 *              rt_sigqueueinfo, timer overrun counts, CPU-time timers, tee,
 *              vmsplice, SPLICE_F_NONBLOCK, /proc/<other pid>/fd, extended
 *              attributes, inotify, O_TRUNC and O_EXCL.
 *
 * Prints "L15 PASS <name>" or "L15 FAIL <name> <value>", then
 * "L15 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l15gaps.exe l15_gaps.c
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
#define SYS_fstat       5
#define SYS_lseek       8
#define SYS_rt_sigaction 13
#define SYS_rt_sigprocmask 14
#define SYS_ioctl       16
#define SYS_pipe        22
#define SYS_dup2        33
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_fork        57
#define SYS_wait4       61
#define SYS_kill        62
#define SYS_fcntl       72
#define SYS_rename      82
#define SYS_mkdir       83
#define SYS_rmdir       84
#define SYS_unlink      87
#define SYS_symlink     88
#define SYS_chmod       90
#define SYS_getppid     110
#define SYS_rt_sigpending 127
#define SYS_rt_sigtimedwait 128
#define SYS_rt_sigqueueinfo 129
#define SYS_prctl       157
#define SYS_gettid      186
#define SYS_setxattr    188
#define SYS_lsetxattr   189
#define SYS_fsetxattr   190
#define SYS_getxattr    191
#define SYS_lgetxattr   192
#define SYS_listxattr   194
#define SYS_flistxattr  196
#define SYS_removexattr 197
#define SYS_getdents64  217
#define SYS_timer_create 222
#define SYS_timer_settime 223
#define SYS_timer_gettime 224
#define SYS_timer_getoverrun 225
#define SYS_timer_delete 226
#define SYS_clock_gettime 228
#define SYS_exit_group  231
#define SYS_tgkill      234
#define SYS_inotify_add_watch 254
#define SYS_inotify_rm_watch 255
#define SYS_readlinkat  267
#define SYS_splice      275
#define SYS_tee         276
#define SYS_vmsplice    278
#define SYS_inotify_init1 294
#define SYS_clone3      435

#define AT_FDCWD (-100)
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_EXCL 0200
#define O_TRUNC 01000
#define O_NONBLOCK 04000
#define O_DIRECTORY 0200000
#define SPLICE_F_NONBLOCK 2

#define EPERM 1
#define ENOENT 2
#define EBADF 9
#define EAGAIN 11
#define EEXIST 17
#define ENOTDIR 20
#define EINVAL 22
#define E2BIG 7
#define EBUSY 16
#define EPIPE 32
#define ERANGE 34
#define ENODATA 61
#define EOPNOTSUPP 95

#define IN_ACCESS 0x1
#define IN_MODIFY 0x2
#define IN_ATTRIB 0x4
#define IN_CLOSE_WRITE 0x8
#define IN_CLOSE_NOWRITE 0x10
#define IN_OPEN 0x20
#define IN_MOVED_FROM 0x40
#define IN_MOVED_TO 0x80
#define IN_CREATE 0x100
#define IN_DELETE 0x200
#define IN_DELETE_SELF 0x400
#define IN_MOVE_SELF 0x800
#define IN_IGNORED 0x8000
#define IN_ONLYDIR 0x1000000
#define IN_MASK_CREATE 0x10000000
#define IN_ISDIR 0x40000000
#define IN_ONESHOT 0x80000000u
#define IN_ALL_EVENTS 0xfff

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
    out(ok ? "L15 PASS " : "L15 FAIL ");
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
static int scmp(const char *a, const char *b) { return mcmp(a, b, slen(b) + 1); }
static void mset(void *p, int v, u64 n) { u8 *d = p; while (n--) *d++ = (u8)v; }
static i64 read_all(const char *path, char *buf, i64 size)
{
    i64 fd = sc(SYS_open, (i64)path, O_RDONLY, 0, 0), n = 0, r;
    if (fd < 0) return fd;
    while (n < size - 1 && (r = sc(SYS_read, fd, (i64)buf + n, size - 1 - n, 0)) > 0) n += r;
    sc(SYS_close, fd, 0, 0, 0);
    buf[n] = 0;
    return n;
}
static void nap(i64 ms) { i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 }; sc(SYS_nanosleep, (i64)ts, 0, 0, 0); }
static i64 now_ms(void) { i64 ts[2]; sc(SYS_clock_gettime, 1, (i64)ts, 0, 0); return ts[0] * 1000 + ts[1] / 1000000; }
static i64 put(const char *path, const char *data)
{
    i64 fd = sc(SYS_open, (i64)path, O_WRONLY | O_CREAT | O_TRUNC, 0644, 0);
    sc(SYS_write, fd, (i64)data, (i64)slen(data), 0);
    sc(SYS_close, fd, 0, 0, 0);
    return fd;
}
static void utoa(u64 v, char *buf)
{
    char tmp[24];
    int i = 0, j = 0;
    do { tmp[i++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (i) buf[j++] = tmp[--i];
    buf[j] = 0;
}
static void cat(char *dst, const char *src) { u64 n = slen(dst), i = 0; while (src[i]) { dst[n + i] = src[i]; i++; } dst[n + i] = 0; }
static void exit_now(int code) { sc(SYS_exit_group, code, 0, 0, 0); }
static int wait_code(i64 pid)
{
    int status = 0;
    i64 r = sc6(SYS_wait4, pid, (i64)&status, 0, 0, 0, 0);
    if (r < 0) return -1000 + (int)r;
    return (status & 0x7f) ? -(status & 0x7f) : (status >> 8) & 0xff;
}

__asm__(".text\nl15_restore_rt:\n    mov $15, %eax\n    syscall\n    hlt\n");
extern void l15_restore_rt(void);
static void handler(int sig, void *fn, u64 flags)
{
    struct { void *h; u64 flags; void *restorer; u64 mask; } act = { fn, 0x04000000 | flags, (void *)l15_restore_rt, 0 };
    sc(SYS_rt_sigaction, sig, (i64)&act, 0, 8);
}
static void ignore(int sig)
{
    struct { u64 h; u64 flags; void *restorer; u64 mask; } act = { 1, 0x04000000, (void *)l15_restore_rt, 0 };
    sc(SYS_rt_sigaction, sig, (i64)&act, 0, 8);
}
static void block(int sig, int how) { u64 m = 1ULL << (sig - 1); sc(SYS_rt_sigprocmask, how, (i64)&m, 0, 8); }

/* prctl ********************************************************************/

static volatile int pdeath;
static void on_pdeath(int s) { (void)s; pdeath = 1; }

static void prctl_test(void)
{
    char name[32], buf[64], path[64];
    int v = -1;
    i64 r, self = sc(SYS_getpid, 0, 0, 0, 0);

    r = sc(SYS_prctl, 15 /* PR_SET_NAME */, (i64)"l15name-is-long-enough", 0, 0);
    mset(name, 0, sizeof(name));
    sc(SYS_prctl, 16 /* PR_GET_NAME */, (i64)name, 0, 0);
    check("PR_SET_NAME then PR_GET_NAME (cut to 15 bytes)", r == 0 && scmp(name, "l15name-is-long") == 0, r);
    r = read_all("/proc/self/comm", buf, sizeof(buf));
    check("/proc/self/comm shows it", r == 16 && mcmp(buf, "l15name-is-long\n", 16) == 0, r);
    path[0] = 0;
    cat(path, "/proc/self/task/");
    utoa((u64)sc(SYS_gettid, 0, 0, 0, 0), path + slen(path));
    cat(path, "/comm");
    r = read_all(path, buf, sizeof(buf));
    check("/proc/self/task/<tid>/comm too", r == 16 && mcmp(buf, "l15name-is-long\n", 16) == 0, r);

    check("PR_GET_DUMPABLE is 1", sc(SYS_prctl, 3, 0, 0, 0) == 1, 0);
    sc(SYS_prctl, 1 /* PR_SET_PDEATHSIG */, 12, 0, 0);
    sc(SYS_prctl, 2 /* PR_GET_PDEATHSIG */, (i64)&v, 0, 0);
    check("PR_SET_PDEATHSIG / PR_GET_PDEATHSIG", v == 12, v);
    sc(SYS_prctl, 1, 0, 0, 0);
    check("PR_SET_PDEATHSIG out of range: -EINVAL", sc(SYS_prctl, 1, 65, 0, 0) == -EINVAL, 0);
    check("PR_SET_CHILD_SUBREAPER", sc(SYS_prctl, 36, 1, 0, 0) == 0, 0);
    v = -1;
    sc(SYS_prctl, 37, (i64)&v, 0, 0);
    check("PR_GET_CHILD_SUBREAPER", v == 1, v);

    /* We are a subreaper: our grandchild, orphaned, becomes our child and
     * gets its parent-death signal */
    {
        int p[2];
        i64 a, b = 0, rr;
        sc(SYS_pipe, (i64)p, 0, 0, 0);
        a = sc(SYS_fork, 0, 0, 0, 0);
        if (a == 0)
        {
            b = sc(SYS_fork, 0, 0, 0, 0);
            if (b == 0)
            {
                i64 start;
                int code = 40;
                handler(12, (void *)on_pdeath, 0);
                sc(SYS_prctl, 1, 12, 0, 0);
                sc(SYS_write, p[1], (i64)"r", 1, 0);
                start = now_ms();
                while (!pdeath && now_ms() - start < 3000) nap(5);
                while (sc(SYS_getppid, 0, 0, 0, 0) != self && now_ms() - start < 3000) nap(5);
                if (pdeath) code += 1;
                if (sc(SYS_getppid, 0, 0, 0, 0) == self) code += 2;
                exit_now(code);
            }
            sc(SYS_read, p[0], (i64)&rr, 1, 0);
            exit_now(7);
        }
        check("the middle process exits", wait_code(a) == 7, 0);
        rr = wait_code(-1);
        check("grandchild: pdeathsig and reparented to the subreaper", rr == 43, rr);
        sc(SYS_close, p[0], 0, 0, 0);
        sc(SYS_close, p[1], 0, 0, 0);
    }
    sc(SYS_prctl, 36, 0, 0, 0);
    check("PR_SET_NO_NEW_PRIVS", sc6(SYS_prctl, 38, 1, 0, 0, 0, 0) == 0, 0);
    check("PR_GET_NO_NEW_PRIVS", sc6(SYS_prctl, 39, 0, 0, 0, 0, 0) == 1, 0);
}

/* pipes: size, tee, vmsplice, non-blocking splice ****************************/

static void pipe_test(void)
{
    static char big[140000];
    int p[2], q[2];
    i64 r, f;
    char buf[64];

    ignore(13);
    sc(SYS_pipe, (i64)p, 0, 0, 0);
    check("F_GETPIPE_SZ: 65536", sc(SYS_fcntl, p[0], 1032, 0, 0) == 65536, sc(SYS_fcntl, p[0], 1032, 0, 0));
    r = sc(SYS_fcntl, p[1], 1031, 100000, 0);
    check("F_SETPIPE_SZ 100000: 131072 (power of two pages)", r == 131072, r);
    check("F_GETPIPE_SZ from the other end", sc(SYS_fcntl, p[0], 1032, 0, 0) == 131072, 0);
    r = sc(SYS_fcntl, p[1], 1031, 0, 0);
    check("F_SETPIPE_SZ 0: one page", r == 4096, r);
    sc(SYS_fcntl, p[1], 1031, 131072, 0);
    mset(big, 'z', sizeof(big));
    r = sc(SYS_write, p[1], (i64)big, 70000, 0);
    check("70000 bytes fit", r == 70000, r);
    check("F_SETPIPE_SZ below the content: -EBUSY", sc(SYS_fcntl, p[1], 1031, 4096, 0) == -EBUSY, 0);
    f = sc(SYS_open, (i64)"/tmp", O_RDONLY | O_DIRECTORY, 0, 0);
    check("F_GETPIPE_SZ on a directory: -EBADF", sc(SYS_fcntl, f, 1032, 0, 0) == -EBADF, 0);
    sc(SYS_close, f, 0, 0, 0);
    sc(SYS_close, p[0], 0, 0, 0);
    sc(SYS_close, p[1], 0, 0, 0);

    sc(SYS_pipe, (i64)p, 0, 0, 0);
    sc(SYS_pipe, (i64)q, 0, 0, 0);
    sc(SYS_write, p[1], (i64)"hello", 5, 0);
    r = sc6(SYS_tee, p[0], q[1], 100, 0, 0, 0);
    check("tee copies 5 bytes", r == 5, r);
    mset(buf, 0, sizeof(buf));
    r = sc(SYS_read, q[0], (i64)buf, sizeof(buf), 0);
    check("... into the second pipe", r == 5 && mcmp(buf, "hello", 5) == 0, r);
    r = sc6(SYS_splice, p[0], 0, q[1], 0, 3, 0);
    check("splice pipe to pipe moves 3", r == 3, r);
    mset(buf, 0, sizeof(buf));
    r = sc(SYS_read, p[0], (i64)buf, sizeof(buf), 0);
    check("tee left the data; splice took 3", r == 2 && mcmp(buf, "lo", 2) == 0, r);
    r = sc(SYS_read, q[0], (i64)buf, sizeof(buf), 0);
    check("... and they arrived", r == 3 && mcmp(buf, "hel", 3) == 0, r);
    r = sc6(SYS_tee, p[0], q[1], 100, SPLICE_F_NONBLOCK, 0, 0);
    check("tee from an empty pipe, SPLICE_F_NONBLOCK: -EAGAIN", r == -EAGAIN, r);
    r = sc6(SYS_splice, p[0], 0, q[1], 0, 100, SPLICE_F_NONBLOCK);
    check("splice from an empty pipe, SPLICE_F_NONBLOCK: -EAGAIN", r == -EAGAIN, r);
    put("/tmp/l15sp", "abc");
    f = sc(SYS_open, (i64)"/tmp/l15sp", O_RDWR, 0, 0);
    r = sc6(SYS_splice, p[0], 0, f, 0, 100, SPLICE_F_NONBLOCK);
    check("splice empty pipe to a file, SPLICE_F_NONBLOCK: -EAGAIN", r == -EAGAIN, r);
    check("tee with a file: -EINVAL", sc6(SYS_tee, f, q[1], 10, 0, 0, 0) == -EINVAL, 0);
    {
        struct { void *base; u64 len; } iov[2] = { { "ab", 2 }, { "cde", 3 } };
        r = sc(SYS_vmsplice, p[1], (i64)iov, 2, 0);
        check("vmsplice two pieces into a pipe", r == 5, r);
        mset(buf, 0, sizeof(buf));
        iov[0].base = buf; iov[0].len = 1;
        iov[1].base = buf + 10; iov[1].len = 10;
        r = sc(SYS_vmsplice, p[0], (i64)iov, 2, 0);
        check("vmsplice out of the read end", r == 5 && buf[0] == 'a' && mcmp(buf + 10, "bcde", 4) == 0, r);
        check("vmsplice on a file: -EBADF", sc(SYS_vmsplice, f, (i64)iov, 1, 0) == -EBADF, 0);
        r = sc(SYS_vmsplice, p[0], (i64)iov, 1, SPLICE_F_NONBLOCK);
        check("vmsplice from an empty pipe, nonblocking: -EAGAIN", r == -EAGAIN, r);
        sc(SYS_fcntl, p[1], 1031, 4096, 0);
        sc(SYS_write, p[1], (i64)big, 4096, 0);
        iov[0].base = "x"; iov[0].len = 1;
        r = sc(SYS_vmsplice, p[1], (i64)iov, 1, SPLICE_F_NONBLOCK);
        check("vmsplice into a full pipe, nonblocking: -EAGAIN", r == -EAGAIN, r);
    }
    sc(SYS_close, f, 0, 0, 0);
    sc(SYS_close, q[0], 0, 0, 0);
    sc(SYS_write, p[1], 0, 0, 0);
    r = sc6(SYS_tee, p[0], q[1], 10, 0, 0, 0);
    check("tee into a pipe nobody reads: -EPIPE", r == -EPIPE, r);
    sc(SYS_close, q[1], 0, 0, 0);
    sc(SYS_close, p[0], 0, 0, 0);
    sc(SYS_close, p[1], 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l15sp", 0, 0, 0);
}

/* clone3(CLONE_CLEAR_SIGHAND) ***********************************************/

static void on_usr1(int s) { (void)s; }

static void clear_sighand_test(void)
{
    u64 args[8];
    i64 pid, r;

    handler(10, (void *)on_usr1, 0);
    ignore(12);
    mset(args, 0, sizeof(args));
    args[0] = 0x100000000ULL;   /* CLONE_CLEAR_SIGHAND */
    args[4] = 17;               /* exit_signal SIGCHLD */
    pid = sc(SYS_clone3, (i64)args, 64, 0, 0);
    if (pid == 0)
    {
        u64 old1[4], old2[4];
        sc(SYS_rt_sigaction, 10, 0, (i64)old1, 8);
        sc(SYS_rt_sigaction, 12, 0, (i64)old2, 8);
        exit_now((old1[0] == 0 ? 1 : 0) + (old2[0] == 1 ? 2 : 0));
    }
    r = wait_code(pid);
    check("clone3 CLONE_CLEAR_SIGHAND: handler reset, SIG_IGN kept", pid > 0 && r == 3, pid > 0 ? r : pid);
    args[0] = 0x100000000ULL | 0x800 | 0x100;   /* with CLONE_SIGHAND | CLONE_VM */
    check("CLONE_CLEAR_SIGHAND with CLONE_SIGHAND: -EINVAL", sc(SYS_clone3, (i64)args, 64, 0, 0) == -EINVAL, 0);
    handler(10, 0, 0);
    handler(12, 0, 0);
}

/* rt_sigtimedwait, rt_sigpending, rt_sigqueueinfo ****************************/

static void sigwait_test(void)
{
    u64 set = (1ULL << 9) | (1ULL << 11), pending = 0;
    i64 ts[2] = { 0, 0 }, r, self = sc(SYS_getpid, 0, 0, 0, 0), start;
    u8 info[128], q[128];

    block(10, 0);
    block(12, 0);
    r = sc(SYS_rt_sigtimedwait, (i64)&set, (i64)info, (i64)ts, 8);
    check("rt_sigtimedwait, nothing pending, zero timeout: -EAGAIN", r == -EAGAIN, r);
    sc(SYS_tgkill, self, sc(SYS_gettid, 0, 0, 0, 0), 10, 0);
    sc(SYS_rt_sigpending, (i64)&pending, 8, 0, 0);
    check("rt_sigpending shows the blocked SIGUSR1", (pending & (1ULL << 9)) != 0, (i64)pending);
    mset(info, 0, sizeof(info));
    r = sc(SYS_rt_sigtimedwait, (i64)&set, (i64)info, (i64)ts, 8);
    check("rt_sigtimedwait takes it", r == 10 && *(int *)info == 10, r);
    check("... si_code SI_TKILL, si_pid us", *(int *)(info + 8) == -6 && *(int *)(info + 16) == self,
          *(int *)(info + 8));
    pending = 1;
    sc(SYS_rt_sigpending, (i64)&pending, 8, 0, 0);
    check("... and it is no longer pending", (pending & (1ULL << 9)) == 0, (i64)pending);

    mset(q, 0, sizeof(q));
    *(int *)q = 12;
    *(int *)(q + 8) = -1;       /* SI_QUEUE */
    *(int *)(q + 16) = (int)self;
    *(u64 *)(q + 24) = 0xabcdef12345ULL;
    r = sc(SYS_rt_sigqueueinfo, self, 12, (i64)q, 0);
    check("rt_sigqueueinfo to ourselves", r == 0, r);
    mset(info, 0, sizeof(info));
    r = sc(SYS_rt_sigtimedwait, (i64)&set, (i64)info, (i64)ts, 8);
    check("rt_sigtimedwait gets SIGUSR2 with SI_QUEUE and the value",
          r == 12 && *(int *)(info + 8) == -1 && *(u64 *)(info + 24) == 0xabcdef12345ULL, r);
    *(int *)(q + 8) = 0;
    r = sc(SYS_rt_sigqueueinfo, sc(SYS_getppid, 0, 0, 0, 0), 12, (i64)q, 0);
    check("rt_sigqueueinfo with si_code >= 0 to another process: -EPERM", r == -EPERM, r);

    ts[0] = 0; ts[1] = 60000000;
    start = now_ms();
    r = sc(SYS_rt_sigtimedwait, (i64)&set, 0, (i64)ts, 8);
    check("rt_sigtimedwait 60 ms timeout: -EAGAIN", r == -EAGAIN && now_ms() - start >= 50, now_ms() - start);
    ts[1] = 1000000000;
    check("timeout with tv_nsec 1e9: -EINVAL", sc(SYS_rt_sigtimedwait, (i64)&set, 0, (i64)ts, 8) == -EINVAL, 0);
    check("sigsetsize 4: -EINVAL", sc(SYS_rt_sigtimedwait, (i64)&set, 0, 0, 4) == -EINVAL, 0);
    {
        i64 child = sc(SYS_fork, 0, 0, 0, 0);
        if (child == 0)
        {
            nap(50);
            sc(SYS_kill, self, 10, 0, 0);
            exit_now(0);
        }
        ts[0] = 3; ts[1] = 0;
        mset(info, 0, sizeof(info));
        r = sc(SYS_rt_sigtimedwait, (i64)&set, (i64)info, (i64)ts, 8);
        check("rt_sigtimedwait wakes for a kill from another process",
              r == 10 && *(int *)(info + 8) == 0 && *(int *)(info + 16) == child, r);
        wait_code(child);
    }

    /* A 10 ms periodic timer while its signal is blocked: one signal, the
     * rest counted as overruns */
    {
        u8 ev[64];
        int id = -1;
        i64 its[4] = { 0, 10000000, 0, 10000000 }, ov;
        mset(ev, 0, sizeof(ev));
        *(int *)(ev + 8) = 12;
        sc(SYS_timer_create, 1, (i64)ev, (i64)&id, 0);
        sc(SYS_timer_settime, id, 0, (i64)its, 0);
        nap(200);
        ts[0] = 1; ts[1] = 0;
        mset(info, 0, sizeof(info));
        r = sc(SYS_rt_sigtimedwait, (i64)&set, (i64)info, (i64)ts, 8);
        ov = *(int *)(info + 20);
        check("blocked periodic timer: one SI_TIMER signal", r == 12 && *(int *)(info + 8) == -2, r);
        check("... si_overrun counts the missed expirations (about 19)", ov >= 10 && ov <= 25, ov);
        r = sc(SYS_timer_getoverrun, id, 0, 0, 0);
        check("... timer_getoverrun agrees", r == ov, r);
        sc(SYS_timer_delete, id, 0, 0, 0);
        nap(30);
        ts[0] = 0;
        r = sc(SYS_rt_sigtimedwait, (i64)&set, 0, (i64)ts, 8);
        check("a deleted timer's pending signal is dropped", r == -EAGAIN, r);
    }
    block(10, 1);
    block(12, 1);
}

/* CPU-time POSIX timers *****************************************************/

static volatile int cpu_fired;
static void on_cpu(int s) { (void)s; cpu_fired++; }

static void cpu_timer_test(void)
{
    static const int clocks[2] = { 2, 3 };
    static const char *names[2] = { "timer on CLOCK_PROCESS_CPUTIME_ID fires after 100 ms of CPU",
                                    "timer on CLOCK_THREAD_CPUTIME_ID fires after 100 ms of CPU" };
    int k;

    handler(12, (void *)on_cpu, 0);
    for (k = 0; k < 2; k++)
    {
        u8 ev[64];
        int id = -1;
        i64 its[4] = { 0, 0, 0, 100000000 }, cur[4], r, start;
        volatile u64 spin = 0;
        (void)spin;
        mset(ev, 0, sizeof(ev));
        *(int *)(ev + 8) = 12;
        r = sc(SYS_timer_create, clocks[k], (i64)ev, (i64)&id, 0);
        sc(SYS_timer_settime, id, 0, (i64)its, 0);
        sc(SYS_timer_gettime, id, (i64)cur, 0, 0);
        check(k ? "timer_create CLOCK_THREAD_CPUTIME_ID, about 100 ms left"
                : "timer_create CLOCK_PROCESS_CPUTIME_ID, about 100 ms left",
              r == 0 && cur[2] == 0 && cur[3] > 50000000 && cur[3] <= 100000000, r ? r : cur[3]);
        cpu_fired = 0;
        start = now_ms();
        while (!cpu_fired && now_ms() - start < 3000) spin++;
        check(names[k], cpu_fired == 1, now_ms() - start);
        nap(200);
        check("... once, and sleeping uses no CPU", cpu_fired == 1, cpu_fired);
        sc(SYS_timer_delete, id, 0, 0, 0);
    }
    handler(12, 0, 0);
}

/* /proc/<other pid>/fd ******************************************************/

static void procfd_test(void)
{
    int p[2];
    i64 child, n, d;
    char path[64], link[128], c;
    static char dents[4096];
    int seen7 = 0;

    put("/tmp/l15fd", "x");
    sc(SYS_pipe, (i64)p, 0, 0, 0);
    child = sc(SYS_fork, 0, 0, 0, 0);
    if (child == 0)
    {
        i64 f = sc(SYS_open, (i64)"/tmp/l15fd", O_RDONLY, 0, 0);
        sc(SYS_dup2, f, 7, 0, 0);
        sc(SYS_write, p[1], (i64)"r", 1, 0);
        nap(5000);
        exit_now(0);
    }
    sc(SYS_read, p[0], (i64)&c, 1, 0);
    path[0] = 0;
    cat(path, "/proc/");
    utoa((u64)child, path + slen(path));
    cat(path, "/fd/7");
    mset(link, 0, sizeof(link));
    n = sc(SYS_readlinkat, AT_FDCWD, (i64)path, (i64)link, sizeof(link));
    check("readlink /proc/<child>/fd/7", n == 10 && mcmp(link, "/tmp/l15fd", 10) == 0, n);
    path[slen(path) - 2] = 0;
    d = sc(SYS_open, (i64)path, O_RDONLY | O_DIRECTORY, 0, 0);
    while ((n = sc(SYS_getdents64, d, (i64)dents, sizeof(dents), 0)) > 0)
    {
        i64 off = 0;
        while (off < n)
        {
            unsigned short reclen = *(unsigned short *)(dents + off + 16);
            if (scmp(dents + off + 19, "7") == 0) seen7 = 1;
            off += reclen;
        }
    }
    check("listing /proc/<child>/fd shows 7", d >= 0 && seen7, d);
    sc(SYS_close, d, 0, 0, 0);
    cat(path, "/99");
    check("a descriptor it does not have: -ENOENT",
          sc(SYS_readlinkat, AT_FDCWD, (i64)path, (i64)link, sizeof(link)) == -ENOENT, 0);
    sc(SYS_kill, child, 9, 0, 0);
    wait_code(child);
    sc(SYS_close, p[0], 0, 0, 0);
    sc(SYS_close, p[1], 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l15fd", 0, 0, 0);
}

/* extended attributes *******************************************************/

static void xattr_test(void)
{
    static char big[65537], longname[300];
    char buf[64];
    i64 r, f;
    int i;

    put("/tmp/l15x", "data");
    r = sc6(SYS_setxattr, (i64)"/tmp/l15x", (i64)"user.a", (i64)"v1", 2, 0, 0);
    check("setxattr user.a", r == 0, r);
    r = sc(SYS_getxattr, (i64)"/tmp/l15x", (i64)"user.a", 0, 0);
    check("getxattr size 0: the value's size", r == 2, r);
    mset(buf, 0, sizeof(buf));
    r = sc(SYS_getxattr, (i64)"/tmp/l15x", (i64)"user.a", (i64)buf, sizeof(buf));
    check("getxattr the value", r == 2 && mcmp(buf, "v1", 2) == 0, r);
    r = sc(SYS_getxattr, (i64)"/tmp/l15x", (i64)"user.a", (i64)buf, 1);
    check("getxattr too small a buffer: -ERANGE", r == -ERANGE, r);
    r = sc6(SYS_setxattr, (i64)"/tmp/l15x", (i64)"user.a", (i64)"v2", 2, 1 /* XATTR_CREATE */, 0);
    check("XATTR_CREATE on an existing one: -EEXIST", r == -EEXIST, r);
    r = sc6(SYS_setxattr, (i64)"/tmp/l15x", (i64)"user.b", (i64)"v2", 2, 2 /* XATTR_REPLACE */, 0);
    check("XATTR_REPLACE on a missing one: -ENODATA", r == -ENODATA, r);
    r = sc6(SYS_setxattr, (i64)"/tmp/l15x", (i64)"user.a", (i64)"v22", 3, 2, 0);
    check("XATTR_REPLACE on an existing one", r == 0, r);
    r = sc(SYS_getxattr, (i64)"/tmp/l15x", (i64)"user.a", (i64)buf, sizeof(buf));
    check("... new value", r == 3 && mcmp(buf, "v22", 3) == 0, r);
    r = sc6(SYS_setxattr, (i64)"/tmp/l15x", (i64)"user.a", (i64)"v", 1, 4, 0);
    check("setxattr unknown flag: -EINVAL", r == -EINVAL, r);
    f = sc(SYS_open, (i64)"/tmp/l15x", O_RDONLY, 0, 0);
    r = sc6(SYS_fsetxattr, f, (i64)"user.empty", (i64)"", 0, 0, 0);
    check("fsetxattr an empty value", r == 0, r);
    mset(buf, 0, sizeof(buf));
    r = sc(SYS_flistxattr, f, (i64)buf, sizeof(buf), 0);
    check("flistxattr: both names", r == 18 &&
          ((mcmp(buf, "user.a\0user.empty\0", 18) == 0) || (mcmp(buf, "user.empty\0user.a\0", 18) == 0)), r);
    r = sc(SYS_listxattr, (i64)"/tmp/l15x", 0, 0, 0);
    check("listxattr size 0: the list's size", r == 18, r);
    r = sc(SYS_listxattr, (i64)"/tmp/l15x", (i64)buf, 5, 0);
    check("listxattr too small a buffer: -ERANGE", r == -ERANGE, r);
    sc(SYS_close, f, 0, 0, 0);
    check("removexattr", sc(SYS_removexattr, (i64)"/tmp/l15x", (i64)"user.a", 0, 0) == 0, 0);
    check("removexattr again: -ENODATA", sc(SYS_removexattr, (i64)"/tmp/l15x", (i64)"user.a", 0, 0) == -ENODATA, 0);
    check("getxattr of a removed one: -ENODATA",
          sc(SYS_getxattr, (i64)"/tmp/l15x", (i64)"user.a", (i64)buf, sizeof(buf)) == -ENODATA, 0);
    r = sc6(SYS_setxattr, (i64)"/tmp/l15x", (i64)"foo.bar", (i64)"v", 1, 0, 0);
    check("unknown namespace: -EOPNOTSUPP", r == -EOPNOTSUPP, r);
    r = sc6(SYS_setxattr, (i64)"/tmp/l15x", (i64)"user.", (i64)"v", 1, 0, 0);
    check("\"user.\" alone: -EINVAL", r == -EINVAL, r);
    for (i = 0; i < 260; i++) longname[i] = 'n';
    longname[0] = 'u'; longname[1] = 's'; longname[2] = 'e'; longname[3] = 'r'; longname[4] = '.';
    longname[260] = 0;
    r = sc6(SYS_setxattr, (i64)"/tmp/l15x", (i64)longname, (i64)"v", 1, 0, 0);
    check("name over 255 bytes: -ERANGE", r == -ERANGE, r);
    r = sc6(SYS_setxattr, (i64)"/tmp/l15x", (i64)"user.big", (i64)big, sizeof(big), 0, 0);
    check("value over 64 KiB: -E2BIG", r == -E2BIG, r);
    r = sc6(SYS_setxattr, (i64)"/tmp/l15missing", (i64)"user.a", (i64)"v", 1, 0, 0);
    check("setxattr on a missing file: -ENOENT", r == -ENOENT, r);
    sc(SYS_symlink, (i64)"/tmp/l15x", (i64)"/tmp/l15xl", 0, 0);
    r = sc6(SYS_lsetxattr, (i64)"/tmp/l15xl", (i64)"user.a", (i64)"v", 1, 0, 0);
    check("lsetxattr user.* on a symlink: -EPERM", r == -EPERM, r);
    r = sc(SYS_lgetxattr, (i64)"/tmp/l15xl", (i64)"user.a", (i64)buf, sizeof(buf));
    check("lgetxattr user.* on a symlink: -ENODATA", r == -ENODATA, r);
    r = sc(SYS_getxattr, (i64)"/tmp/l15xl", (i64)"user.empty", (i64)buf, sizeof(buf));
    check("getxattr follows the symlink", r == 0, r);
    sc(SYS_unlink, (i64)"/tmp/l15xl", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l15x", 0, 0, 0);
}

/* inotify *******************************************************************/

struct ev { int wd; u32 mask, cookie; char name[32]; };

static int read_events(i64 fd, struct ev *evs, int max)
{
    static char buf[4096];
    i64 n = sc(SYS_read, fd, (i64)buf, sizeof(buf), 0), off = 0;
    int count = 0;
    if (n < 0) return (int)n;
    while (off < n && count < max)
    {
        u32 len = *(u32 *)(buf + off + 12);
        evs[count].wd = *(int *)(buf + off);
        evs[count].mask = *(u32 *)(buf + off + 4);
        evs[count].cookie = *(u32 *)(buf + off + 8);
        mset(evs[count].name, 0, 32);
        if (len) { u32 i; for (i = 0; i < len && i < 31; i++) evs[count].name[i] = buf[off + 16 + i]; }
        if (len % 16) return -1000;
        count++;
        off += 16 + len;
    }
    return count;
}

static int is(const struct ev *e, int wd, u32 mask, const char *name)
{
    return e->wd == wd && e->mask == mask && scmp(e->name, name) == 0;
}

static void inotify_test(void)
{
    struct ev e[16];
    i64 in, in2, wd, wd2, f;
    int n, queued = -1;
    char link[64], path[64];

    sc(SYS_mkdir, (i64)"/tmp/l15d", 0755, 0, 0);
    put("/tmp/l15d/h", "h");
    in = sc(SYS_inotify_init1, O_NONBLOCK, 0, 0, 0);
    check("inotify_init1(IN_NONBLOCK)", in >= 0, in);
    check("read with no events: -EAGAIN", read_events(in, e, 16) == -EAGAIN, 0);
    path[0] = 0;
    cat(path, "/proc/self/fd/");
    utoa((u64)in, path + slen(path));
    mset(link, 0, sizeof(link));
    sc(SYS_readlinkat, AT_FDCWD, (i64)path, (i64)link, sizeof(link));
    check("its /proc/self/fd link: anon_inode:inotify", scmp(link, "anon_inode:inotify") == 0, 0);
    wd = sc(SYS_inotify_add_watch, in, (i64)"/tmp/l15d",
            IN_CREATE | IN_DELETE | IN_MODIFY | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB, 0);
    check("inotify_add_watch on a directory", wd >= 1, wd);
    check("the same inode again: the same wd", sc(SYS_inotify_add_watch, in, (i64)"/tmp/l15d/", IN_CREATE |
          IN_DELETE | IN_MODIFY | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB, 0) == wd, 0);
    check("IN_MASK_CREATE on a watched inode: -EEXIST",
          sc(SYS_inotify_add_watch, in, (i64)"/tmp/l15d", IN_CREATE | IN_MASK_CREATE, 0) == -EEXIST, 0);
    check("mask 0: -EINVAL", sc(SYS_inotify_add_watch, in, (i64)"/tmp/l15d", 0, 0) == -EINVAL, 0);
    check("IN_ONLYDIR on a file: -ENOTDIR",
          sc(SYS_inotify_add_watch, in, (i64)"/tmp/l15d/h", IN_MODIFY | IN_ONLYDIR, 0) == -ENOTDIR, 0);
    check("a missing path: -ENOENT", sc(SYS_inotify_add_watch, in, (i64)"/tmp/l15nope", IN_MODIFY, 0) == -ENOENT, 0);
    check("not an inotify descriptor: -EINVAL", sc(SYS_inotify_add_watch, 1, (i64)"/tmp", IN_MODIFY, 0) == -EINVAL, 0);

    f = sc(SYS_open, (i64)"/tmp/l15d/f", O_WRONLY | O_CREAT, 0644, 0);
    sc(SYS_write, f, (i64)"x", 1, 0);
    sc(SYS_write, f, (i64)"y", 1, 0);
    sc(SYS_close, f, 0, 0, 0);
    sc(SYS_ioctl, in, 0x541B /* FIONREAD */, (i64)&queued, 0);
    check("FIONREAD: three events of 32 bytes", queued == 96, queued);
    n = read_events(in, e, 16);
    check("create, write twice, close: IN_CREATE, one merged IN_MODIFY, IN_CLOSE_WRITE",
          n == 3 && is(&e[0], (int)wd, IN_CREATE, "f") && is(&e[1], (int)wd, IN_MODIFY, "f") &&
          is(&e[2], (int)wd, IN_CLOSE_WRITE, "f"), n);
    sc(SYS_chmod, (i64)"/tmp/l15d/f", 0600, 0, 0);
    n = read_events(in, e, 16);
    check("chmod: IN_ATTRIB", n == 1 && is(&e[0], (int)wd, IN_ATTRIB, "f"), n);
    sc(SYS_rename, (i64)"/tmp/l15d/f", (i64)"/tmp/l15d/g", 0, 0);
    n = read_events(in, e, 16);
    check("rename: IN_MOVED_FROM and IN_MOVED_TO with one cookie",
          n == 2 && is(&e[0], (int)wd, IN_MOVED_FROM, "f") && is(&e[1], (int)wd, IN_MOVED_TO, "g") &&
          e[0].cookie != 0 && e[0].cookie == e[1].cookie, n);
    sc(SYS_mkdir, (i64)"/tmp/l15d/sub", 0755, 0, 0);
    sc(SYS_rmdir, (i64)"/tmp/l15d/sub", 0, 0, 0);
    n = read_events(in, e, 16);
    check("mkdir, rmdir: IN_CREATE|IN_ISDIR, IN_DELETE|IN_ISDIR",
          n == 2 && is(&e[0], (int)wd, IN_CREATE | IN_ISDIR, "sub") &&
          is(&e[1], (int)wd, IN_DELETE | IN_ISDIR, "sub"), n);
    sc(SYS_unlink, (i64)"/tmp/l15d/g", 0, 0, 0);
    n = read_events(in, e, 16);
    check("unlink: IN_DELETE", n == 1 && is(&e[0], (int)wd, IN_DELETE, "g"), n);
    {
        char tiny[8];
        put("/tmp/l15d/t", "t");
        check("a buffer too small for one event: -EINVAL", sc(SYS_read, in, (i64)tiny, sizeof(tiny), 0) == -EINVAL, 0);
        read_events(in, e, 16);
    }

    in2 = sc(SYS_inotify_init1, 0, 0, 0, 0);
    wd2 = sc(SYS_inotify_add_watch, in2, (i64)"/tmp/l15d/h", IN_ALL_EVENTS, 0);
    check("a second instance watching a file", wd2 >= 1, wd2);
    f = sc(SYS_open, (i64)"/tmp/l15d/h", O_RDWR, 0, 0);
    sc(SYS_write, f, (i64)"z", 1, 0);
    sc(SYS_lseek, f, 0, 0, 0);
    {
        char c;
        sc(SYS_read, f, (i64)&c, 1, 0);
    }
    sc(SYS_close, f, 0, 0, 0);
    n = read_events(in2, e, 16);
    check("open, write, read, close of the file: IN_OPEN IN_MODIFY IN_ACCESS IN_CLOSE_WRITE",
          n == 4 && is(&e[0], (int)wd2, IN_OPEN, "") && is(&e[1], (int)wd2, IN_MODIFY, "") &&
          is(&e[2], (int)wd2, IN_ACCESS, "") && is(&e[3], (int)wd2, IN_CLOSE_WRITE, ""), n);
    n = read_events(in, e, 16);
    check("... the directory's watch saw IN_MODIFY and IN_CLOSE_WRITE with the name",
          n == 2 && is(&e[0], (int)wd, IN_MODIFY, "h") && is(&e[1], (int)wd, IN_CLOSE_WRITE, "h"), n);
    sc(SYS_unlink, (i64)"/tmp/l15d/h", 0, 0, 0);
    n = read_events(in2, e, 16);
    check("unlink of the watched file: IN_ATTRIB IN_DELETE_SELF IN_IGNORED",
          n == 3 && is(&e[0], (int)wd2, IN_ATTRIB, "") && is(&e[1], (int)wd2, IN_DELETE_SELF, "") &&
          is(&e[2], (int)wd2, IN_IGNORED, ""), n);
    check("rm_watch of the gone watch: -EINVAL", sc(SYS_inotify_rm_watch, in2, wd2, 0, 0) == -EINVAL, 0);
    read_events(in, e, 16);

    put("/tmp/l15d/o", "o");
    wd2 = sc(SYS_inotify_add_watch, in2, (i64)"/tmp/l15d/o", IN_MODIFY | IN_ONESHOT, 0);
    put("/tmp/l15d/o", "oo");
    put("/tmp/l15d/o", "ooo");
    n = read_events(in2, e, 16);
    check("IN_ONESHOT: one IN_MODIFY then IN_IGNORED",
          n == 2 && is(&e[0], (int)wd2, IN_MODIFY, "") && is(&e[1], (int)wd2, IN_IGNORED, ""), n);
    sc(SYS_close, in2, 0, 0, 0);

    read_events(in, e, 16);
    check("inotify_rm_watch", sc(SYS_inotify_rm_watch, in, wd, 0, 0) == 0, 0);
    n = read_events(in, e, 16);
    check("... queues IN_IGNORED", n == 1 && is(&e[0], (int)wd, IN_IGNORED, ""), n);
    check("inotify_rm_watch again: -EINVAL", sc(SYS_inotify_rm_watch, in, wd, 0, 0) == -EINVAL, 0);
    sc(SYS_close, in, 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l15d/o", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l15d/t", 0, 0, 0);
    sc(SYS_rmdir, (i64)"/tmp/l15d", 0, 0, 0);
}

/* O_TRUNC, O_EXCL ***********************************************************/

static void open_flags_test(void)
{
    i64 f, r;
    u64 st[18];

    put("/tmp/l15t", "hello");
    f = sc(SYS_open, (i64)"/tmp/l15t", O_WRONLY | O_TRUNC, 0, 0);
    mset(st, 0, sizeof(st));
    sc(SYS_fstat, f, (i64)st, 0, 0);
    check("open O_TRUNC of an existing file empties it", f >= 0 && st[6] == 0, (i64)st[6]);
    sc(SYS_close, f, 0, 0, 0);
    r = sc(SYS_open, (i64)"/tmp/l15t", O_WRONLY | O_CREAT | O_EXCL, 0644, 0);
    check("open O_CREAT|O_EXCL of an existing file: -EEXIST", r == -EEXIST, r);
    put("/tmp/l15t", "hello");
    f = sc(SYS_open, (i64)"/tmp/l15t", O_RDONLY | O_TRUNC, 0, 0);
    mset(st, 0, sizeof(st));
    sc(SYS_fstat, f, (i64)st, 0, 0);
    check("O_TRUNC with O_RDONLY truncates too, as Linux does", f >= 0 && st[6] == 0, (i64)st[6]);
    sc(SYS_close, f, 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l15t", 0, 0, 0);
}

static int main_c(void)
{
    prctl_test();
    pipe_test();
    clear_sighand_test();
    sigwait_test();
    cpu_timer_test();
    procfd_test();
    xattr_test();
    inotify_test();
    open_flags_test();
    out("L15 DONE ");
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
