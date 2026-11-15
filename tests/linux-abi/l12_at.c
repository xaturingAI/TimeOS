/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l12_at.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of mkdirat, unlinkat,
 *              renameat, renameat2, symlinkat, fchmodat, fsync/fdatasync/
 *              syncfs/sync, fadvise64, getresuid/getresgid, setitimer,
 *              getitimer, alarm, and opening /dev/fd/N, /dev/stdin,
 *              /proc/self/fd/N.
 *
 * Prints "L12 PASS <name>" or "L12 FAIL <name> <value>", then
 * "L12 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l12at.exe l12_at.c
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
#define SYS_lseek       8
#define SYS_rt_sigaction 13
#define SYS_pipe        22
#define SYS_pause       34
#define SYS_nanosleep   35
#define SYS_getitimer   36
#define SYS_alarm       37
#define SYS_setitimer   38
#define SYS_fsync       74
#define SYS_fdatasync   75
#define SYS_getresuid   118
#define SYS_getresgid   120
#define SYS_sync        162
#define SYS_fadvise64   221
#define SYS_openat      257
#define SYS_mkdirat     258
#define SYS_unlinkat    263
#define SYS_renameat    264
#define SYS_symlinkat   266
#define SYS_readlinkat  267
#define SYS_fchmodat    268
#define SYS_syncfs      306
#define SYS_renameat2   316
#define SYS_exit_group  231

#define AT_FDCWD        (-100)
#define AT_REMOVEDIR    0x200
#define RENAME_NOREPLACE 1
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_TRUNC 01000
#define O_DIRECTORY 0200000

#define EPERM 1
#define ENOENT 2
#define EINTR 4
#define EBADF 9
#define EBUSY 16
#define EEXIST 17
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define ESPIPE 29
#define ENOTEMPTY 39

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
    out(ok ? "L12 PASS " : "L12 FAIL ");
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
static i64 st_mode(const char *p) { i64 st[18]; return sc(SYS_stat, (i64)p, (i64)st, 0, 0) == 0 ? (i64)(u32)st[3] : -1; }
static void nap(i64 ms) { i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 }; sc(SYS_nanosleep, (i64)ts, 0, 0, 0); }

__asm__(".text\nl12_restore_rt:\n    mov $15, %eax\n    syscall\n    hlt\n");
extern void l12_restore_rt(void);
static volatile int alrm;
static void on_alrm(int s) { (void)s; alrm++; }

static void at_test(void)
{
    i64 d, r, fd;
    char buf[64];

    sc(SYS_unlinkat, AT_FDCWD, (i64)"/tmp/l12/sub/f", 0, 0);
    sc(SYS_unlinkat, AT_FDCWD, (i64)"/tmp/l12/sub", AT_REMOVEDIR, 0);
    sc(SYS_unlinkat, AT_FDCWD, (i64)"/tmp/l12", AT_REMOVEDIR, 0);

    check("mkdirat AT_FDCWD", sc(SYS_mkdirat, AT_FDCWD, (i64)"/tmp/l12", 0755, 0) == 0, 0);
    check("mkdirat existing: -EEXIST", sc(SYS_mkdirat, AT_FDCWD, (i64)"/tmp/l12", 0755, 0) == -EEXIST, 0);
    check("mkdirat with a trailing slash", sc(SYS_mkdirat, AT_FDCWD, (i64)"/tmp/l12/t/", 0700, 0) == 0, 0);
    check("mkdirat in a missing directory: -ENOENT", sc(SYS_mkdirat, AT_FDCWD, (i64)"/tmp/l12/no/x", 0700, 0) == -ENOENT, 0);
    d = sc(SYS_openat, AT_FDCWD, (i64)"/tmp/l12", O_RDONLY | O_DIRECTORY, 0);
    check("open the directory", d >= 0, d);
    check("mkdirat relative to a directory descriptor", sc(SYS_mkdirat, d, (i64)"sub", 0750, 0) == 0, 0);
    check("the mode keeps 0750 (umask 022)", (st_mode("/tmp/l12/sub") & 07777) == 0750, st_mode("/tmp/l12/sub"));
    fd = sc(SYS_openat, d, (i64)"sub/f", O_WRONLY | O_CREAT, 0644);
    sc(SYS_write, fd, (i64)"data", 4, 0);
    sc(SYS_close, fd, 0, 0, 0);
    check("mkdirat with a file descriptor as dirfd: -ENOTDIR",
          sc(SYS_mkdirat, (i64)sc(SYS_openat, d, (i64)"sub/f", O_RDONLY, 0), (i64)"x", 0700, 0) == -ENOTDIR, 0);
    check("mkdirat bad dirfd: -EBADF", sc(SYS_mkdirat, 999, (i64)"x", 0700, 0) == -EBADF, 0);

    check("unlinkat a directory without AT_REMOVEDIR: -EISDIR", sc(SYS_unlinkat, d, (i64)"sub", 0, 0) == -EISDIR, 0);
    check("unlinkat AT_REMOVEDIR of a file: -ENOTDIR", sc(SYS_unlinkat, d, (i64)"sub/f", AT_REMOVEDIR, 0) == -ENOTDIR, 0);
    check("unlinkat AT_REMOVEDIR of a non-empty directory: -ENOTEMPTY",
          sc(SYS_unlinkat, d, (i64)"sub", AT_REMOVEDIR, 0) == -ENOTEMPTY, 0);
    check("unlinkat bad flag: -EINVAL", sc(SYS_unlinkat, d, (i64)"sub", 1, 0) == -EINVAL, 0);
    check("unlinkat of a missing name: -ENOENT", sc(SYS_unlinkat, d, (i64)"none", 0, 0) == -ENOENT, 0);
    check("unlinkat AT_REMOVEDIR of \".\": -EINVAL", sc(SYS_unlinkat, d, (i64)".", AT_REMOVEDIR, 0) == -EINVAL, 0);

    check("symlinkat", sc(SYS_symlinkat, (i64)"sub/f", d, (i64)"ln", 0) == 0, 0);
    r = sc(SYS_readlinkat, d, (i64)"ln", (i64)buf, sizeof(buf));
    check("readlinkat reads it back", r == 5 && mcmp(buf, "sub/f", 5) == 0, r);
    check("symlinkat over an existing name: -EEXIST", sc(SYS_symlinkat, (i64)"x", d, (i64)"ln", 0) == -EEXIST, 0);
    check("symlinkat empty target: -ENOENT", sc(SYS_symlinkat, (i64)"", d, (i64)"ln2", 0) == -ENOENT, 0);

    check("fchmodat follows the link to the file",
          sc(SYS_fchmodat, d, (i64)"ln", 0600, 0) == 0 && (st_mode("/tmp/l12/sub/f") & 07777) == 0600, st_mode("/tmp/l12/sub/f"));
    check("fchownat to the same owner", sc6(260, d, (i64)"sub/f", -1, -1, 0, 0) == 0, 0);
    check("fchownat AT_SYMLINK_NOFOLLOW on the link", sc6(260, d, (i64)"ln", -1, -1, 0x100, 0) == 0, 0);
    check("fchownat bad flag: -EINVAL", sc6(260, d, (i64)"ln", -1, -1, 1, 0) == -EINVAL, 0);
    check("fchmodat of a missing file: -ENOENT", sc(SYS_fchmodat, d, (i64)"none", 0600, 0) == -ENOENT, 0);

    fd = sc(SYS_openat, d, (i64)"g", O_WRONLY | O_CREAT, 0644);
    sc(SYS_close, fd, 0, 0, 0);
    check("renameat2 RENAME_NOREPLACE onto an existing name: -EEXIST",
          sc6(SYS_renameat2, d, (i64)"g", d, (i64)"sub/f", RENAME_NOREPLACE, 0) == -EEXIST, 0);
    check("renameat replaces a file", sc(SYS_renameat, d, (i64)"g", d, (i64)"sub/f") == 0 &&
          st_mode("/tmp/l12/g") == -1, 0);
    check("renameat of a file onto a directory: -EISDIR", sc(SYS_renameat, d, (i64)"sub/f", d, (i64)"t") == -EISDIR, 0);
    check("renameat of a directory onto a file: -ENOTDIR", sc(SYS_renameat, d, (i64)"t", d, (i64)"sub/f") == -ENOTDIR, 0);
    check("renameat of a directory into itself: -EINVAL", sc(SYS_renameat, d, (i64)"sub", d, (i64)"sub/inner") == -EINVAL, 0);
    check("renameat onto itself: 0", sc(SYS_renameat, d, (i64)"sub/f", d, (i64)"sub/f") == 0, 0);
    check("renameat of a missing name: -ENOENT", sc(SYS_renameat, d, (i64)"none", d, (i64)"x") == -ENOENT, 0);
    check("renameat2 RENAME_NOREPLACE to a free name", sc6(SYS_renameat2, d, (i64)"t", d, (i64)"t2", RENAME_NOREPLACE, 0) == 0, 0);
    check("renameat2 unknown flag: -EINVAL", sc6(SYS_renameat2, d, (i64)"t2", d, (i64)"t3", 64, 0) == -EINVAL, 0);
    check("renameat of \".\": -EBUSY", sc(SYS_renameat, d, (i64)".", d, (i64)"x") == -EBUSY, 0);

    check("unlinkat the link", sc(SYS_unlinkat, d, (i64)"ln", 0, 0) == 0, 0);
    check("unlinkat the file", sc(SYS_unlinkat, d, (i64)"sub/f", 0, 0) == 0, 0);
    check("unlinkat AT_REMOVEDIR now that it is empty", sc(SYS_unlinkat, d, (i64)"sub", AT_REMOVEDIR, 0) == 0 &&
          sc(SYS_unlinkat, d, (i64)"t2", AT_REMOVEDIR, 0) == 0, 0);
    sc(SYS_close, d, 0, 0, 0);
    check("remove the test directory", sc(SYS_unlinkat, AT_FDCWD, (i64)"/tmp/l12", AT_REMOVEDIR, 0) == 0, 0);
}

static void misc_test(void)
{
    int p[2];
    i64 fd = sc(SYS_open, (i64)"/tmp/l12s", O_RDWR | O_CREAT | O_TRUNC, 0644, 0), r;
    u32 ids[3] = { 9, 9, 9 };

    sc(SYS_pipe, (i64)p, 0, 0, 0);
    check("fsync of a file", sc(SYS_fsync, fd, 0, 0, 0) == 0, 0);
    check("fdatasync of a file", sc(SYS_fdatasync, fd, 0, 0, 0) == 0, 0);
    check("fsync of a pipe: -EINVAL", sc(SYS_fsync, p[0], 0, 0, 0) == -EINVAL, 0);
    check("fsync bad descriptor: -EBADF", sc(SYS_fsync, 999, 0, 0, 0) == -EBADF, 0);
    check("syncfs", sc(SYS_syncfs, fd, 0, 0, 0) == 0, 0);
    check("sync", sc(SYS_sync, 0, 0, 0, 0) == 0, 0);
    check("fadvise64 POSIX_FADV_SEQUENTIAL", sc(SYS_fadvise64, fd, 0, 0, 2) == 0, 0);
    check("fadvise64 on a pipe: -ESPIPE", sc(SYS_fadvise64, p[0], 0, 0, 2) == -ESPIPE, 0);
    check("fadvise64 bad advice: -EINVAL", sc(SYS_fadvise64, fd, 0, 0, 99) == -EINVAL, 0);
    r = sc(SYS_getresuid, (i64)&ids[0], (i64)&ids[1], (i64)&ids[2], 0);
    {
        i64 uid = sc(102 /* getuid */, 0, 0, 0, 0);
        check("getresuid: real, effective, saved all the getuid() value",
              r == 0 && ids[0] == (u32)uid && ids[1] == (u32)uid && ids[2] == (u32)uid, r);
    }
    check("getresgid bad pointer: -EFAULT", sc(SYS_getresgid, 16, 16, 16, 0) == -14, 0);

    sc(SYS_write, fd, (i64)"0123456789", 10, 0);
    {
        char path[40] = "/dev/fd/", c = 0;
        int n = 8;
        i64 g, v = fd;
        char digits[8];
        int k = 0;
        do { digits[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k) path[n++] = digits[--k];
        path[n] = 0;
        g = sc(SYS_open, (i64)path, O_RDONLY, 0, 0);
        check("open /dev/fd/N of a file", g >= 0, g);
        sc(SYS_read, g, (i64)&c, 1, 0);
        check("it is a new open file: its own offset at 0", c == '0' && sc(SYS_lseek, fd, 0, 1, 0) == 10, c);
        sc(SYS_close, g, 0, 0, 0);
    }
    sc(SYS_write, p[1], (i64)"P", 1, 0);
    {
        char path[40] = "/proc/self/fd/", c = 0;
        int n = 14;
        i64 g, v = p[0];
        char digits[8];
        int k = 0;
        do { digits[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k) path[n++] = digits[--k];
        path[n] = 0;
        g = sc(SYS_open, (i64)path, O_RDONLY, 0, 0);
        check("open /proc/self/fd/N of a pipe reads the same pipe", g >= 0 && sc(SYS_read, g, (i64)&c, 1, 0) == 1 && c == 'P', g);
        sc(SYS_close, g, 0, 0, 0);
    }
    check("open /dev/fd/ of a closed descriptor: -ENOENT", sc(SYS_open, (i64)"/dev/fd/987", O_RDONLY, 0, 0) == -ENOENT, 0);
    r = sc(SYS_open, (i64)"/dev/stdout", O_WRONLY, 0, 0);
    check("open /dev/stdout", r >= 0, r);
    sc(SYS_close, r, 0, 0, 0);
    sc(SYS_close, p[0], 0, 0, 0);
    sc(SYS_close, p[1], 0, 0, 0);
    sc(SYS_close, fd, 0, 0, 0);
    sc(87 /* unlink */, (i64)"/tmp/l12s", 0, 0, 0);
}

static void timer_test(void)
{
    struct { void *h; u64 flags; void *restorer; u64 mask; } act = { (void *)on_alrm, 0x04000000, (void *)l12_restore_rt, 0 };
    i64 it[4] = { 0, 0, 0, 200000 }, old[4], cur[4], r;
    int i;

    sc(SYS_rt_sigaction, 14, (i64)&act, 0, 8);
    alrm = 0;
    r = sc(SYS_setitimer, 0, (i64)it, (i64)old, 0);
    check("setitimer ITIMER_REAL 200 ms", r == 0 && old[2] == 0 && old[3] == 0, r);
    sc(SYS_getitimer, 0, (i64)cur, 0, 0);
    check("getitimer: some of it left, no interval",
          cur[0] == 0 && cur[1] == 0 && cur[2] == 0 && cur[3] > 0 && cur[3] <= 200000, cur[3]);
    for (i = 0; i < 100 && !alrm; i++) nap(10);
    check("SIGALRM arrives", alrm == 1, alrm);
    sc(SYS_getitimer, 0, (i64)cur, 0, 0);
    check("getitimer after it fired: zero", cur[2] == 0 && cur[3] == 0, cur[3]);

    i64 per[4] = { 0, 50000, 0, 50000 };
    alrm = 0;
    sc(SYS_setitimer, 0, (i64)per, 0, 0);
    for (i = 0; i < 200 && alrm < 3; i++) nap(10);
    check("periodic ITIMER_REAL fires again and again", alrm >= 3, alrm);
    i64 zero[4] = { 0, 0, 0, 0 };
    r = sc(SYS_setitimer, 0, (i64)zero, (i64)old, 0);
    check("setitimer zero stops it and returns the old interval", r == 0 && old[1] == 50000, old[1]);
    alrm = 0;
    nap(150);
    check("no SIGALRM after stopping", alrm == 0, alrm);

    check("alarm(5) with none set returns 0", sc(SYS_alarm, 5, 0, 0, 0) == 0, 0);
    r = sc(SYS_alarm, 0, 0, 0, 0);
    check("alarm(0) cancels and returns the seconds left (5)", r == 5, r);
    i64 bad[4] = { 0, 0, 0, 1000000 };
    check("setitimer bad usec: -EINVAL", sc(SYS_setitimer, 0, (i64)bad, 0, 0) == -EINVAL, 0);
    check("setitimer bad which: -EINVAL", sc(SYS_setitimer, 9, (i64)zero, 0, 0) == -EINVAL, 0);
}

static int main_c(void)
{
    at_test();
    misc_test();
    timer_test();
    out("L12 DONE ");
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
