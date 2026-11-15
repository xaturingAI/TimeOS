/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l14_more.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of /proc/self/mounts,
 *              /proc/self/mountinfo, /proc/mounts and statfs flags;
 *              copy_file_range; splice; renameat2(RENAME_EXCHANGE);
 *              timer_create/settime/gettime/getoverrun/delete with the
 *              SI_TIMER siginfo; ITIMER_VIRTUAL and ITIMER_PROF; listing
 *              /proc/self/fd.
 *
 * Prints "L14 PASS <name>" or "L14 FAIL <name> <value>", then
 * "L14 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l14more.exe l14_more.c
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
#define SYS_lseek       8
#define SYS_rt_sigaction 13
#define SYS_rt_sigprocmask 14
#define SYS_pread64     17
#define SYS_pipe        22
#define SYS_nanosleep   35
#define SYS_getitimer   36
#define SYS_setitimer   38
#define SYS_mkdir       83
#define SYS_rmdir       84
#define SYS_unlink      87
#define SYS_statfs      137
#define SYS_gettid      186
#define SYS_getdents64  217
#define SYS_timer_create 222
#define SYS_timer_settime 223
#define SYS_timer_gettime 224
#define SYS_timer_getoverrun 225
#define SYS_timer_delete 226
#define SYS_clock_gettime 228
#define SYS_exit_group  231
#define SYS_readlinkat  267
#define SYS_splice      275
#define SYS_renameat2   316
#define SYS_copy_file_range 326

#define AT_FDCWD (-100)
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_TRUNC 01000
#define O_APPEND 02000
#define O_DIRECTORY 0200000
#define RENAME_NOREPLACE 1
#define RENAME_EXCHANGE 2

#define ENOENT 2
#define EBADF 9
#define EISDIR 21
#define EINVAL 22
#define ESPIPE 29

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
    out(ok ? "L14 PASS " : "L14 FAIL ");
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
static int contains(const char *hay, i64 n, const char *needle)
{
    i64 k = (i64)slen(needle), i;
    for (i = 0; i + k <= n; i++) if (mcmp(hay + i, needle, (u64)k) == 0) return 1;
    return 0;
}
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

static void mounts_test(void)
{
    static char buf[65536];
    i64 n, f[15];

    n = read_all("/proc/self/mountinfo", buf, sizeof(buf));
    check("/proc/self/mountinfo readable", n > 0, n);
    check("mountinfo has a mount on /", contains(buf, n, " / rw") || contains(buf, n, " / ro"), 0);
    check("mountinfo has proc on /proc", contains(buf, n, " /proc ") && contains(buf, n, " - proc "), 0);
    n = read_all("/proc/self/mounts", buf, sizeof(buf));
    check("/proc/self/mounts has proc on /proc", n > 0 && contains(buf, n, "proc /proc proc "), n);
    n = read_all("/proc/mounts", buf, sizeof(buf));
    check("/proc/mounts readable", n > 0 && contains(buf, n, "/proc proc "), n);
    sc(SYS_statfs, (i64)"/proc", (i64)f, 0, 0);
    check("statfs /proc: nosuid, nodev, noexec", (f[10] & 0x0E) == 0x0E && (f[10] & 0x20), f[10]);
}

static void copy_test(void)
{
    i64 a, b, r, offin = 2, offout = 5;
    char buf[32];

    put("/tmp/l14a", "0123456789");
    a = sc(SYS_open, (i64)"/tmp/l14a", O_RDWR, 0, 0);
    b = sc(SYS_open, (i64)"/tmp/l14b", O_RDWR | O_CREAT | O_TRUNC, 0644, 0);
    r = sc6(SYS_copy_file_range, a, (i64)&offin, b, (i64)&offout, 4, 0);
    check("copy_file_range with offsets: 4 bytes", r == 4 && offin == 6 && offout == 9, r);
    r = sc6(SYS_pread64, b, (i64)buf, 32, 0, 0, 0);
    check("... at offset 5, the gap zero", r == 9 && buf[0] == 0 && mcmp(buf + 5, "2345", 4) == 0, r);
    check("... file positions untouched", sc(SYS_lseek, a, 0, 1, 0) == 0 && sc(SYS_lseek, b, 0, 1, 0) == 0, 0);
    r = sc6(SYS_copy_file_range, a, 0, b, 0, 100, 0);
    check("copy_file_range without offsets: to the end of the input", r == 10 &&
          sc(SYS_lseek, a, 0, 1, 0) == 10 && sc(SYS_lseek, b, 0, 1, 0) == 10, r);
    check("at the end of the input: 0", sc6(SYS_copy_file_range, a, 0, b, 0, 100, 0) == 0, 0);
    offin = 0; offout = 2;
    check("overlapping ranges in one file: -EINVAL", sc6(SYS_copy_file_range, a, (i64)&offin, a, (i64)&offout, 4, 0) == -EINVAL, 0);
    check("flags not 0: -EINVAL", sc6(SYS_copy_file_range, a, 0, b, 0, 1, 1) == -EINVAL, 0);
    {
        i64 ap = sc(SYS_open, (i64)"/tmp/l14b", O_WRONLY | O_APPEND, 0, 0);
        check("O_APPEND output: -EBADF", sc6(SYS_copy_file_range, a, 0, ap, 0, 1, 0) == -EBADF, 0);
        sc(SYS_close, ap, 0, 0, 0);
    }
    {
        i64 d = sc(SYS_open, (i64)"/tmp", O_RDONLY | O_DIRECTORY, 0, 0);
        check("a directory: -EISDIR", sc6(SYS_copy_file_range, d, 0, b, 0, 1, 0) == -EISDIR, 0);
        sc(SYS_close, d, 0, 0, 0);
    }
    sc(SYS_close, a, 0, 0, 0);
    sc(SYS_close, b, 0, 0, 0);
}

static void splice_test(void)
{
    int p[2];
    i64 f, g, r, off = 3;
    char buf[32];

    sc(SYS_pipe, (i64)p, 0, 0, 0);
    put("/tmp/l14s", "abcdefghij");
    f = sc(SYS_open, (i64)"/tmp/l14s", O_RDWR, 0, 0);
    r = sc6(SYS_splice, f, (i64)&off, p[1], 0, 4, 0);
    check("splice file -> pipe with an offset", r == 4 && off == 7 && sc(SYS_lseek, f, 0, 1, 0) == 0, r);
    r = sc(SYS_read, p[0], (i64)buf, 32, 0);
    check("... the pipe holds those bytes", r == 4 && mcmp(buf, "defg", 4) == 0, r);
    sc(SYS_write, p[1], (i64)"XYZ", 3, 0);
    g = sc(SYS_open, (i64)"/tmp/l14t", O_RDWR | O_CREAT | O_TRUNC, 0644, 0);
    r = sc6(SYS_splice, p[0], 0, g, 0, 100, 0);
    check("splice pipe -> file at the file position", r == 3 && sc(SYS_lseek, g, 0, 1, 0) == 3, r);
    r = sc6(SYS_pread64, g, (i64)buf, 32, 0, 0, 0);
    check("... the file holds them", r == 3 && mcmp(buf, "XYZ", 3) == 0, r);
    check("splice between two files: -EINVAL", sc6(SYS_splice, f, 0, g, 0, 1, 0) == -EINVAL, 0);
    off = 0;
    check("splice with an offset on the pipe side: -ESPIPE", sc6(SYS_splice, p[0], (i64)&off, g, 0, 1, 0) == -ESPIPE, 0);
    check("splice from the write end: -EBADF", sc6(SYS_splice, p[1], 0, g, 0, 1, 0) == -EBADF, 0);
    sc(SYS_close, p[1], 0, 0, 0);
    check("splice from a pipe with no writer: 0", sc6(SYS_splice, p[0], 0, g, 0, 10, 0) == 0, 0);
    sc(SYS_close, p[0], 0, 0, 0);
    sc(SYS_close, f, 0, 0, 0);
    sc(SYS_close, g, 0, 0, 0);
}

static void exchange_test(void)
{
    char buf[16];
    i64 r;

    put("/tmp/l14x", "XX");
    put("/tmp/l14y", "YYY");
    r = sc6(SYS_renameat2, AT_FDCWD, (i64)"/tmp/l14x", AT_FDCWD, (i64)"/tmp/l14y", RENAME_EXCHANGE, 0);
    check("RENAME_EXCHANGE of two files", r == 0, r);
    check("... the names swapped their contents",
          read_all("/tmp/l14x", buf, sizeof(buf)) == 3 && read_all("/tmp/l14y", buf, sizeof(buf)) == 2, 0);
    sc(SYS_mkdir, (i64)"/tmp/l14dir", 0755, 0, 0);
    put("/tmp/l14dir/in", "i");
    r = sc6(SYS_renameat2, AT_FDCWD, (i64)"/tmp/l14x", AT_FDCWD, (i64)"/tmp/l14dir", RENAME_EXCHANGE, 0);
    check("RENAME_EXCHANGE of a file and a directory", r == 0 &&
          read_all("/tmp/l14x/in", buf, sizeof(buf)) == 1 && read_all("/tmp/l14dir", buf, sizeof(buf)) == 3, r);
    check("RENAME_EXCHANGE with a missing name: -ENOENT",
          sc6(SYS_renameat2, AT_FDCWD, (i64)"/tmp/l14x", AT_FDCWD, (i64)"/tmp/l14none", RENAME_EXCHANGE, 0) == -ENOENT, 0);
    check("RENAME_EXCHANGE with RENAME_NOREPLACE: -EINVAL",
          sc6(SYS_renameat2, AT_FDCWD, (i64)"/tmp/l14x", AT_FDCWD, (i64)"/tmp/l14y", RENAME_EXCHANGE | RENAME_NOREPLACE, 0) == -EINVAL, 0);
    check("RENAME_EXCHANGE of a directory into itself: -EINVAL",
          sc6(SYS_renameat2, AT_FDCWD, (i64)"/tmp/l14x", AT_FDCWD, (i64)"/tmp/l14x/in", RENAME_EXCHANGE, 0) == -EINVAL, 0);
    sc(SYS_unlink, (i64)"/tmp/l14x/in", 0, 0, 0);
    sc(SYS_rmdir, (i64)"/tmp/l14x", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l14dir", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l14y", 0, 0, 0);
}

__asm__(".text\nl14_restore_rt:\n    mov $15, %eax\n    syscall\n    hlt\n");
extern void l14_restore_rt(void);
static volatile int got_sig, got_code, got_tid;
static volatile u64 got_value;
static void on_info(int sig, void *info, void *uc)
{
    (void)uc;
    got_sig = sig;
    got_code = *(int *)((char *)info + 8);
    got_tid = *(int *)((char *)info + 16);
    got_value = *(u64 *)((char *)info + 24);
}
static volatile int vt, pr;
static void on_vt(int s) { (void)s; vt++; }
static void on_pr(int s) { (void)s; pr++; }

static void handler(int sig, void *fn, u64 flags)
{
    struct { void *h; u64 flags; void *restorer; u64 mask; } act = { fn, 0x04000000 | flags, (void *)l14_restore_rt, 0 };
    sc(SYS_rt_sigaction, sig, (i64)&act, 0, 8);
}

static void timer_test(void)
{
    u8 ev[64];
    int id = -1, id2 = -1, i;
    i64 r, its[4], cur[4];

    handler(10, (void *)on_info, 4 /* SA_SIGINFO */);
    for (i = 0; i < 64; i++) ev[i] = 0;
    *(u64 *)ev = 0x123456789abcULL;
    *(int *)(ev + 8) = 10;
    *(int *)(ev + 12) = 0;
    r = sc(SYS_timer_create, 1, (i64)ev, (i64)&id, 0);
    check("timer_create CLOCK_MONOTONIC, SIGEV_SIGNAL SIGUSR1", r == 0 && id >= 0, r);
    its[0] = 0; its[1] = 0; its[2] = 0; its[3] = 50000000;
    got_sig = 0;
    r = sc(SYS_timer_settime, id, 0, (i64)its, 0);
    check("timer_settime 50 ms", r == 0, r);
    sc(SYS_timer_gettime, id, (i64)cur, 0, 0);
    check("timer_gettime: some time left", cur[2] == 0 && cur[3] > 0 && cur[3] <= 50000000, cur[3]);
    for (i = 0; i < 200 && !got_sig; i++) nap(5);
    check("the signal arrives with si_code SI_TIMER", got_sig == 10 && got_code == -2, got_code);
    check("si_value is the sigev_value (64 bits)", got_value == 0x123456789abcULL, (i64)got_value);
    check("si_timerid is the timer", got_tid == id, got_tid);
    check("timer_getoverrun", sc(SYS_timer_getoverrun, id, 0, 0, 0) >= 0, 0);

    {
        i64 ts[2];
        sc(SYS_clock_gettime, 1, (i64)ts, 0, 0);
        its[0] = 0; its[1] = 0; its[2] = ts[0]; its[3] = ts[1] + 30000000;
        if (its[3] >= 1000000000) { its[2]++; its[3] -= 1000000000; }
        got_sig = 0;
        r = sc(SYS_timer_settime, id, 1 /* TIMER_ABSTIME */, (i64)its, 0);
        for (i = 0; i < 200 && !got_sig; i++) nap(5);
        check("TIMER_ABSTIME 30 ms from now", r == 0 && got_sig == 10, r);
    }
    for (i = 0; i < 64; i++) ev[i] = 0;
    *(int *)(ev + 12) = 1;
    r = sc(SYS_timer_create, 0, (i64)ev, (i64)&id2, 0);
    its[0] = 0; its[1] = 0; its[2] = 10; its[3] = 0;
    sc(SYS_timer_settime, id2, 0, (i64)its, 0);
    sc(SYS_timer_gettime, id2, (i64)cur, 0, 0);
    check("SIGEV_NONE timer counts down without a signal", r == 0 && id2 != id && cur[2] >= 9 && cur[2] <= 10, cur[2]);
    check("timer_delete", sc(SYS_timer_delete, id2, 0, 0, 0) == 0, 0);
    check("timer_delete again: -EINVAL", sc(SYS_timer_delete, id2, 0, 0, 0) == -EINVAL, 0);
    check("timer_settime of a deleted timer: -EINVAL", sc(SYS_timer_settime, id2, 0, (i64)its, 0) == -EINVAL, 0);
    *(int *)(ev + 12) = 77;
    check("timer_create unknown sigev_notify: -EINVAL", sc(SYS_timer_create, 0, (i64)ev, (i64)&id2, 0) == -EINVAL, 0);
    check("timer_create unknown clock: -EINVAL", sc(SYS_timer_create, 99, 0, (i64)&id2, 0) == -EINVAL, 0);
    sc(SYS_timer_delete, id, 0, 0, 0);
}

static void cpu_itimer_test(void)
{
    i64 it[4] = { 0, 0, 0, 100000 }, cur[4], start;
    volatile u64 spin = 0;
    (void)spin;

    handler(26, (void *)on_vt, 0);
    handler(27, (void *)on_pr, 0);
    vt = 0;
    check("setitimer ITIMER_VIRTUAL 100 ms", sc(SYS_setitimer, 1, (i64)it, 0, 0) == 0, 0);
    sc(SYS_getitimer, 1, (i64)cur, 0, 0);
    check("getitimer ITIMER_VIRTUAL: about 100 ms left", cur[2] == 0 && cur[3] > 0 && cur[3] <= 120000, cur[3]);
    start = now_ms();
    while (!vt && now_ms() - start < 3000) spin++;
    check("SIGVTALRM after about 100 ms of CPU", vt == 1, now_ms() - start);
    nap(300);
    check("sleeping uses no CPU: no second SIGVTALRM", vt == 1, vt);
    pr = 0;
    check("setitimer ITIMER_PROF 100 ms", sc(SYS_setitimer, 2, (i64)it, 0, 0) == 0, 0);
    start = now_ms();
    while (!pr && now_ms() - start < 3000) spin++;
    check("SIGPROF after about 100 ms of CPU", pr == 1, now_ms() - start);
}

static void procfd_test(void)
{
    static char buf[8192];
    int p[2];
    i64 d, n, pos;
    int seen0 = 0, seen1 = 0, seen2 = 0, seenpipe = 0, seendir = 0;
    char pname[8], dname[8], link[64];

    sc(SYS_pipe, (i64)p, 0, 0, 0);
    d = sc(SYS_open, (i64)"/proc/self/fd", O_RDONLY | O_DIRECTORY, 0, 0);
    check("open /proc/self/fd", d >= 0, d);
    {
        int k = 0, v = p[0];
        char t[8];
        do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        for (v = 0; k; v++) pname[v] = t[--k];
        pname[v] = 0;
        k = 0; v = (int)d;
        do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        for (v = 0; k; v++) dname[v] = t[--k];
        dname[v] = 0;
    }
    while ((n = sc(SYS_getdents64, d, (i64)buf, sizeof(buf), 0)) > 0)
    {
        for (pos = 0; pos < n; )
        {
            unsigned short reclen = *(unsigned short *)(buf + pos + 16);
            char *name = buf + pos + 19;
            if (name[0] == '0' && name[1] == 0) seen0 = 1;
            if (name[0] == '1' && name[1] == 0) seen1 = 1;
            if (name[0] == '2' && name[1] == 0) seen2 = 1;
            if (mcmp(name, pname, slen(pname) + 1) == 0) seenpipe = 1;
            if (mcmp(name, dname, slen(dname) + 1) == 0) seendir = 1;
            pos += reclen;
        }
    }
    check("/proc/self/fd lists 0, 1, 2", seen0 && seen1 && seen2, seen0 * 100 + seen1 * 10 + seen2);
    check("... the pipe just made", seenpipe, 0);
    check("... and the directory's own descriptor", seendir, 0);
    n = sc(SYS_readlinkat, d, (i64)pname, (i64)link, sizeof(link));
    check("readlinkat in it: pipe:[...]", n > 6 && mcmp(link, "pipe:[", 6) == 0, n);
    sc(SYS_close, d, 0, 0, 0);
    sc(SYS_close, p[0], 0, 0, 0);
    sc(SYS_close, p[1], 0, 0, 0);
}

static int main_c(void)
{
    mounts_test();
    copy_test();
    splice_test();
    exchange_test();
    timer_test();
    cpu_itimer_test();
    procfd_test();
    sc(SYS_unlink, (i64)"/tmp/l14a", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l14b", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l14s", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l14t", 0, 0, 0);
    out("L14 DONE ");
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
