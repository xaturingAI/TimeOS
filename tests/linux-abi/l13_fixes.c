/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l13_fixes.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) for bugs found on
 *              2026-11-14: inodes and directory entries freed on unlink,
 *              rmdir and rename; a process's locks gone before its parent
 *              sees it exit (exit and signal); exact exit status; lock waits
 *              restarted under SA_RESTART; stat/lstat of /dev/stdin and
 *              /dev/fd/N; mkdir, rmdir, unlink, rename, symlink, chmod,
 *              lchown errors.
 *
 * Prints "L13 PASS <name>" or "L13 FAIL <name> <value>", then
 * "L13 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l13fixes.exe l13_fixes.c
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
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_stat        4
#define SYS_fstat       5
#define SYS_lstat       6
#define SYS_rt_sigaction 13
#define SYS_nanosleep   35
#define SYS_setitimer   38
#define SYS_getpid      39
#define SYS_fork        57
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_kill        62
#define SYS_fcntl       72
#define SYS_flock       73
#define SYS_rename      82
#define SYS_mkdir       83
#define SYS_rmdir       84
#define SYS_unlink      87
#define SYS_symlink     88
#define SYS_readlink    89
#define SYS_chmod       90
#define SYS_lchown      94
#define SYS_statfs      137
#define SYS_exit_group  231

#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_TRUNC 01000
#define F_SETLK 6
#define F_SETLKW 7
#define F_WRLCK 1
#define LOCK_EX 2
#define LOCK_NB 4

#define ENOENT 2
#define EEXIST 17
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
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
    out(ok ? "L13 PASS " : "L13 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static void nap(i64 ms) { i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 }; sc(SYS_nanosleep, (i64)ts, 0, 0, 0); }
static i64 wait_status(i64 pid) { int st = -1; i64 r; do { r = sc(SYS_wait4, pid, (i64)&st, 0, 0); } while (r == -4); return st; }
static i64 free_inodes(void) { i64 f[15]; return sc(SYS_statfs, (i64)"/dev/shm", (i64)f, 0, 0) == 0 ? f[6] : -1; }
static void name_of(char *buf, const char *prefix, int n)
{
    int i = 0, k = 0;
    char d[8];
    while (prefix[i]) { buf[i] = prefix[i]; i++; }
    do { d[k++] = (char)('0' + n % 10); n /= 10; } while (n);
    while (k) buf[i++] = d[--k];
    buf[i] = 0;
}

static void leak_test(void)
{
    i64 before, after, fd;
    char a[64], b[64];
    int i;

    for (i = 0; i < 20; i++)
    {
        name_of(a, "/dev/shm/l13w", i);
        fd = sc(SYS_open, (i64)a, O_WRONLY | O_CREAT, 0600, 0);
        sc(SYS_close, fd, 0, 0, 0);
        sc(SYS_unlink, (i64)a, 0, 0, 0);
    }
    before = free_inodes();
    for (i = 0; i < 200; i++)
    {
        name_of(a, "/dev/shm/l13a", i);
        name_of(b, "/dev/shm/l13b", i);
        fd = sc(SYS_open, (i64)a, O_WRONLY | O_CREAT | O_TRUNC, 0600, 0);
        sc(SYS_write, fd, (i64)"0123456789", 10, 0);
        sc(SYS_close, fd, 0, 0, 0);
        sc(SYS_unlink, (i64)a, 0, 0, 0);
        sc(SYS_mkdir, (i64)a, 0700, 0, 0);
        sc(SYS_rmdir, (i64)a, 0, 0, 0);
        sc(SYS_symlink, (i64)"target", (i64)a, 0, 0);
        sc(SYS_unlink, (i64)a, 0, 0, 0);
        fd = sc(SYS_open, (i64)a, O_WRONLY | O_CREAT, 0600, 0);
        sc(SYS_close, fd, 0, 0, 0);
        fd = sc(SYS_open, (i64)b, O_WRONLY | O_CREAT, 0600, 0);
        sc(SYS_close, fd, 0, 0, 0);
        sc(SYS_rename, (i64)a, (i64)b, 0, 0);
        sc(SYS_unlink, (i64)b, 0, 0, 0);
        fd = sc(SYS_open, (i64)a, O_RDWR | O_CREAT, 0600, 0);
        sc(SYS_unlink, (i64)a, 0, 0, 0);
        sc(SYS_write, fd, (i64)"x", 1, 0);
        sc(SYS_close, fd, 0, 0, 0);
    }
    after = free_inodes();
    check("200 rounds of create/unlink, mkdir/rmdir, symlink, rename-over, unlink-while-open: no inode leaked",
          before > 0 && after == before, after - before);
}

static int lockfd(void) { return (int)sc(SYS_open, (i64)"/tmp/l13lock", O_RDWR | O_CREAT, 0600, 0); }
static i64 posix_lock(int fd, int cmd) { struct { short t, w; i64 s, l; int p; } fl = { F_WRLCK, 0, 0, 1, 0 }; return sc(SYS_fcntl, fd, cmd, (i64)&fl, 0); }

static void exit_test(void)
{
    int i, ok = 1, ok2 = 1, ok3 = 1, fd = lockfd();
    i64 pid, st;

    for (i = 0; i < 30; i++)
    {
        pid = sc(SYS_fork, 0, 0, 0, 0);
        if (pid == 0)
        {
            int c = lockfd();
            posix_lock(c, F_SETLK);
            sc(SYS_exit_group, 0, 0, 0, 0);
        }
        wait_status(pid);
        if (posix_lock(fd, F_SETLK) != 0) ok = 0;
        sc(SYS_close, fd, 0, 0, 0);
        fd = lockfd();
    }
    check("POSIX lock of an exited child is gone when wait4 returns (30 times)", ok, i);
    for (i = 0; i < 30; i++)
    {
        pid = sc(SYS_fork, 0, 0, 0, 0);
        if (pid == 0)
        {
            int c = lockfd();
            posix_lock(c, F_SETLK);
            sc(SYS_kill, sc(SYS_getpid, 0, 0, 0, 0), 9, 0, 0);
            for (;;) nap(100);
        }
        wait_status(pid);
        if (posix_lock(fd, F_SETLK) != 0) ok2 = 0;
        sc(SYS_close, fd, 0, 0, 0);
        fd = lockfd();
    }
    check("... and of a child killed by SIGKILL (30 times)", ok2, 0);
    for (i = 0; i < 30; i++)
    {
        pid = sc(SYS_fork, 0, 0, 0, 0);
        if (pid == 0)
        {
            int c = lockfd();
            sc(SYS_flock, c, LOCK_EX, 0, 0);
            sc(SYS_exit_group, 0, 0, 0, 0);
        }
        wait_status(pid);
        if (sc(SYS_flock, fd, LOCK_EX | LOCK_NB, 0, 0) != 0) ok3 = 0;
        sc(SYS_close, fd, 0, 0, 0);
        fd = lockfd();
    }
    check("flock of an exited child is gone when wait4 returns (30 times)", ok3, 0);
    sc(SYS_close, fd, 0, 0, 0);

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0) sc(SYS_exit_group, 130, 0, 0, 0);
    st = wait_status(pid);
    check("exit(130) is an exit with status 130, not a signal", (st & 0x7f) == 0 && ((st >> 8) & 0xff) == 130, st);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0) { sc(SYS_kill, sc(SYS_getpid, 0, 0, 0, 0), 15, 0, 0); for (;;) nap(100); }
    st = wait_status(pid);
    check("death by SIGTERM is reported as signal 15", (st & 0x7f) == 15, st);
}

__asm__(".text\nl13_restore_rt:\n    mov $15, %eax\n    syscall\n    hlt\n");
extern void l13_restore_rt(void);
static volatile int alrm;
static void on_alrm(int s) { (void)s; alrm++; }

static void restart_test(void)
{
    struct { void *h; u64 flags; void *restorer; u64 mask; } act = { (void *)on_alrm, 0x04000000 | 0x10000000, (void *)l13_restore_rt, 0 };
    i64 it[4] = { 0, 0, 0, 100000 }, pid, r;
    int fd = lockfd();
    char c;

    sc(SYS_rt_sigaction, 14, (i64)&act, 0, 8);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        int f = lockfd();
        posix_lock(f, F_SETLK);
        nap(500);
        sc(SYS_exit_group, 0, 0, 0, 0);
    }
    nap(150);
    alrm = 0;
    sc(SYS_setitimer, 0, (i64)it, 0, 0);
    r = posix_lock(fd, F_SETLKW);
    check("F_SETLKW interrupted by a SA_RESTART handler is restarted and gets the lock", r == 0 && alrm == 1, r);
    wait_status(pid);
    sc(SYS_close, fd, 0, 0, 0);
    (void)c;
}

static void devfd_test(void)
{
    i64 st[18], st2[18], r, fd;
    char buf[64];

    r = sc(SYS_lstat, (i64)"/dev/stdin", (i64)st, 0, 0);
    check("lstat /dev/stdin: a symbolic link", r == 0 && ((u32)st[3] & 0170000) == 0120000, st[3]);
    r = sc(SYS_readlink, (i64)"/dev/stdin", (i64)buf, sizeof(buf), 0);
    check("readlink /dev/stdin: /proc/self/fd/0", r == 15 && buf[0] == '/' && buf[14] == '0', r);
    r = sc(SYS_lstat, (i64)"/dev/fd", (i64)st, 0, 0);
    check("lstat /dev/fd: a symbolic link", r == 0 && ((u32)st[3] & 0170000) == 0120000, st[3]);
    fd = sc(SYS_open, (i64)"/tmp/l13s", O_RDWR | O_CREAT | O_TRUNC, 0600, 0);
    sc(SYS_fstat, fd, (i64)st2, 0, 0);
    {
        char path[32] = "/dev/fd/";
        int i = 8, k = 0;
        char d[8];
        i64 v = fd;
        do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k) path[i++] = d[--k];
        path[i] = 0;
        r = sc(SYS_stat, (i64)path, (i64)st, 0, 0);
        check("stat /dev/fd/N: the open file itself", r == 0 && st[1] == st2[1] && ((u32)st[3] & 0170000) == 0100000, st[1]);
    }
    check("stat /dev/fd/N of a closed descriptor: -ENOENT", sc(SYS_stat, (i64)"/dev/fd/987", (i64)st, 0, 0) == -ENOENT, 0);
    sc(SYS_close, fd, 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l13s", 0, 0, 0);
}

static void old_calls_test(void)
{
    i64 fd;

    sc(SYS_rmdir, (i64)"/tmp/l13d/x", 0, 0, 0);
    sc(SYS_unlink, (i64)"/tmp/l13d/f", 0, 0, 0);
    sc(SYS_rmdir, (i64)"/tmp/l13d", 0, 0, 0);
    check("mkdir", sc(SYS_mkdir, (i64)"/tmp/l13d", 0755, 0, 0) == 0, 0);
    check("mkdir existing: -EEXIST", sc(SYS_mkdir, (i64)"/tmp/l13d", 0755, 0, 0) == -EEXIST, 0);
    check("mkdir in a missing directory: -ENOENT", sc(SYS_mkdir, (i64)"/tmp/l13none/x", 0755, 0, 0) == -ENOENT, 0);
    fd = sc(SYS_open, (i64)"/tmp/l13d/f", O_WRONLY | O_CREAT, 0644, 0);
    sc(SYS_close, fd, 0, 0, 0);
    check("mkdir under a file: -ENOTDIR", sc(SYS_mkdir, (i64)"/tmp/l13d/f/x", 0755, 0, 0) == -ENOTDIR, 0);
    check("rmdir of a non-empty directory: -ENOTEMPTY", sc(SYS_rmdir, (i64)"/tmp/l13d", 0, 0, 0) == -ENOTEMPTY, 0);
    check("rmdir of a file: -ENOTDIR", sc(SYS_rmdir, (i64)"/tmp/l13d/f", 0, 0, 0) == -ENOTDIR, 0);
    check("unlink of a directory: -EISDIR", sc(SYS_unlink, (i64)"/tmp/l13d", 0, 0, 0) == -EISDIR, 0);
    check("symlink", sc(SYS_symlink, (i64)"f", (i64)"/tmp/l13d/ln", 0, 0) == 0, 0);
    check("lchown of the link", sc(SYS_lchown, (i64)"/tmp/l13d/ln", -1, -1, 0) == 0, 0);
    check("chmod of a missing file: -ENOENT", sc(SYS_chmod, (i64)"/tmp/l13d/none", 0600, 0, 0) == -ENOENT, 0);
    check("rename the link", sc(SYS_rename, (i64)"/tmp/l13d/ln", (i64)"/tmp/l13d/ln2", 0, 0) == 0, 0);
    check("rename of a missing name: -ENOENT", sc(SYS_rename, (i64)"/tmp/l13d/none", (i64)"/tmp/l13d/x", 0, 0) == -ENOENT, 0);
    check("unlink the link and the file", sc(SYS_unlink, (i64)"/tmp/l13d/ln2", 0, 0, 0) == 0 &&
          sc(SYS_unlink, (i64)"/tmp/l13d/f", 0, 0, 0) == 0, 0);
    check("rmdir the empty directory", sc(SYS_rmdir, (i64)"/tmp/l13d", 0, 0, 0) == 0, 0);
    check("rmdir again: -ENOENT", sc(SYS_rmdir, (i64)"/tmp/l13d", 0, 0, 0) == -ENOENT, 0);
}

static int main_c(void)
{
    leak_test();
    exit_test();
    restart_test();
    devfd_test();
    old_calls_test();
    sc(SYS_unlink, (i64)"/tmp/l13lock", 0, 0, 0);
    out("L13 DONE ");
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
