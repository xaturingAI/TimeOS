/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l11_locks.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of file locks: flock,
 *              fcntl POSIX record locks (F_GETLK, F_SETLK, F_SETLKW) and open
 *              file description locks (F_OFD_*).
 *
 * Prints "L11 PASS <name>" or "L11 FAIL <name> <value>", then
 * "L11 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l11locks.exe l11_locks.c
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
#define SYS_rt_sigaction 13
#define SYS_pipe        22
#define SYS_dup         32
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_fork        57
#define SYS_wait4       61
#define SYS_kill        62
#define SYS_fcntl       72
#define SYS_flock       73
#define SYS_unlink      87
#define SYS_clock_gettime 228
#define SYS_exit_group  231

/* include/uapi/asm-generic/fcntl.h, include/uapi/linux/fcntl.h */
#define F_GETLK      5
#define F_SETLK      6
#define F_SETLKW     7
#define F_OFD_GETLK  36
#define F_OFD_SETLK  37
#define F_OFD_SETLKW 38
#define F_RDLCK 0
#define F_WRLCK 1
#define F_UNLCK 2
#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8

#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR   2
#define O_CREAT  0100
#define O_TRUNC  01000

#define EBADF   9
#define EAGAIN  11
#define EINTR   4
#define EINVAL  22
#define EDEADLK 35

struct flock { short l_type, l_whence; i64 l_start, l_len; int l_pid; };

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
    out(ok ? "L11 PASS " : "L11 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static const char *F = "/tmp/l11_lockfile";
static i64 open_f(int flags) { return sc(SYS_open, (i64)F, flags, 0644, 0); }
static void nap(i64 ms) { i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 }; sc(SYS_nanosleep, (i64)ts, 0, 0, 0); }
static i64 now_ms(void) { i64 ts[2]; sc(SYS_clock_gettime, 1, (i64)ts, 0, 0); return ts[0] * 1000 + ts[1] / 1000000; }
static i64 wait_child(i64 pid) { int st = -1; i64 r; do { r = sc(SYS_wait4, pid, (i64)&st, 0, 0); } while (r == -EINTR); return st; }
static int exit_code(i64 st) { return (st & 0x7f) == 0 ? (int)((st >> 8) & 0xff) : 200 + (int)(st & 0x7f); }
static void child_exit(int code) { sc(SYS_exit_group, code, 0, 0, 0); }

static i64 lk(int fd, int cmd, short type, i64 start, i64 len)
{
    struct flock fl = { type, 0, start, len, 0 };
    return sc(SYS_fcntl, fd, cmd, (i64)&fl, 0);
}

static struct flock getlk(int fd, int cmd, short type, i64 start, i64 len)
{
    struct flock fl = { type, 0, start, len, 0 };
    i64 r = sc(SYS_fcntl, fd, cmd, (i64)&fl, 0);
    if (r != 0) fl.l_type = (short)(100 + -r);
    return fl;
}

/* A child that runs fn and exits with its result; the parent gets the code */
static int in_child(int (*fn)(void))
{
    i64 pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0) child_exit(fn());
    return exit_code(wait_child(pid));
}

static int c_flock_ex_nb(void)
{
    int fd = (int)open_f(O_RDWR);
    i64 a = sc(SYS_flock, fd, LOCK_EX | LOCK_NB, 0, 0);
    i64 b = sc(SYS_flock, fd, LOCK_SH | LOCK_NB, 0, 0);
    return (a == -EAGAIN ? 1 : 0) | (b == -EAGAIN ? 2 : 0);
}

static int c_flock_try(void)
{
    int fd = (int)open_f(O_RDWR);
    i64 sh = sc(SYS_flock, fd, LOCK_SH | LOCK_NB, 0, 0);
    i64 ex = (sh == 0) ? sc(SYS_flock, fd, LOCK_EX | LOCK_NB, 0, 0) : sh;
    return (sh == 0 ? 1 : 0) | (ex == 0 ? 2 : 0);
}

static void flock_test(void)
{
    int fd = (int)open_f(O_RDWR | O_CREAT | O_TRUNC), fd2, d, code;
    i64 pid;

    sc(SYS_write, fd, (i64)"0123456789", 10, 0);
    check("flock LOCK_EX", sc(SYS_flock, fd, LOCK_EX, 0, 0) == 0, 0);
    check("flock EX held: another open file gets EWOULDBLOCK for EX and SH", in_child(c_flock_ex_nb) == 3, 0);
    check("flock LOCK_UN", sc(SYS_flock, fd, LOCK_UN, 0, 0) == 0, 0);
    check("flock released: another open file gets SH then EX", in_child(c_flock_try) == 3, 0);

    sc(SYS_flock, fd, LOCK_SH, 0, 0);
    check("flock SH held: another gets SH, not EX", in_child(c_flock_try) == 1, 0);
    sc(SYS_flock, fd, LOCK_EX, 0, 0);
    check("flock converts SH to EX", in_child(c_flock_try) == 0, 0);

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        int f = (int)open_f(O_RDWR);
        i64 start = now_ms();
        i64 r = sc(SYS_flock, f, LOCK_EX, 0, 0);
        child_exit(r == 0 && now_ms() - start >= 100 ? 0 : 1);
    }
    nap(300);
    sc(SYS_flock, fd, LOCK_UN, 0, 0);
    check("flock LOCK_EX waits until the holder unlocks", exit_code(wait_child(pid)) == 0, 0);

    fd2 = (int)open_f(O_RDWR);
    sc(SYS_flock, fd2, LOCK_EX, 0, 0);
    d = (int)sc(SYS_dup, fd2, 0, 0, 0);
    sc(SYS_close, fd2, 0, 0, 0);
    check("flock lock stays while a dup of the description is open", in_child(c_flock_try) == 0, 0);
    sc(SYS_close, d, 0, 0, 0);
    check("flock lock goes with the last close of the description", in_child(c_flock_try) == 3, 0);

    sc(SYS_flock, fd, LOCK_EX, 0, 0);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        child_exit(sc(SYS_flock, fd, LOCK_UN, 0, 0) == 0 ? 0 : 1);
    }
    code = exit_code(wait_child(pid));
    check("flock lock is shared with a forked child (same description): child unlocks it",
          code == 0 && in_child(c_flock_try) == 3, code);

    check("flock bad operation: -EINVAL", sc(SYS_flock, fd, 3, 0, 0) == -EINVAL, 0);
    check("flock bad descriptor: -EBADF", sc(SYS_flock, 999, LOCK_EX, 0, 0) == -EBADF, 0);
    sc(SYS_close, fd, 0, 0, 0);
}

static int c_posix_conflicts(void)
{
    int fd = (int)open_f(O_RDWR), code = 0;
    struct flock g = getlk(fd, F_GETLK, F_WRLCK, 5, 1);
    if (g.l_type == F_WRLCK && g.l_start == 0 && g.l_len == 10 && g.l_pid == (int)sc(110 /* getppid */, 0, 0, 0, 0)) code |= 1;
    if (lk(fd, F_SETLK, F_RDLCK, 0, 1) == -EAGAIN) code |= 2;
    if (lk(fd, F_SETLK, F_WRLCK, 10, 1) == 0) code |= 4;
    g = getlk(fd, F_GETLK, F_WRLCK, 20, 5);
    if (g.l_type == F_UNLCK && g.l_start == 20 && g.l_len == 5) code |= 8;
    return code;
}

static int c_read_shared(void)
{
    int fd = (int)open_f(O_RDWR);
    return (lk(fd, F_SETLK, F_RDLCK, 0, 10) == 0 ? 1 : 0) | (lk(fd, F_SETLK, F_WRLCK, 0, 1) == -EAGAIN ? 2 : 0);
}

static i64 report_start, report_len;
static int pipefd[2];
static int c_getlk_pipe(void)
{
    int fd = (int)open_f(O_RDWR);
    struct flock g = getlk(fd, F_GETLK, F_WRLCK, report_start, report_len);
    i64 v[3] = { g.l_type, g.l_start, g.l_len };
    sc(SYS_write, pipefd[1], (i64)v, sizeof(v), 0);
    return 0;
}

static void child_getlk(i64 start, i64 len, i64 *v)
{
    report_start = start;
    report_len = len;
    in_child(c_getlk_pipe);
    sc(SYS_read, pipefd[0], (i64)v, 3 * sizeof(i64), 0);
}

static void posix_test(void)
{
    int fd = (int)open_f(O_RDWR | O_CREAT | O_TRUNC), fd2, ro, wo, code;
    i64 v[3], pid;

    sc(SYS_pipe, (i64)pipefd, 0, 0, 0);
    check("F_SETLK F_WRLCK [0,10)", lk(fd, F_SETLK, F_WRLCK, 0, 10) == 0, 0);
    code = in_child(c_posix_conflicts);
    check("F_GETLK from another process: the holder's type, range and pid", code & 1, code);
    check("F_SETLK over it: -EAGAIN", code & 2, code);
    check("F_SETLK next to it: allowed", code & 4, code);
    check("F_GETLK on a free range: F_UNLCK, rest unchanged", code & 8, code);
    check("own lock does not conflict with itself", lk(fd, F_SETLK, F_WRLCK, 5, 2) == 0, 0);
    lk(fd, F_SETLK, F_UNLCK, 0, 0);

    lk(fd, F_SETLK, F_RDLCK, 0, 10);
    code = in_child(c_read_shared);
    check("read locks are shared, a write lock is refused", code == 3, code);
    lk(fd, F_SETLK, F_UNLCK, 0, 0);

    lk(fd, F_SETLK, F_WRLCK, 0, 100);
    lk(fd, F_SETLK, F_UNLCK, 40, 20);
    child_getlk(0, 100, v);
    check("unlocking the middle splits the lock (first piece [0,40))", v[0] == F_WRLCK && v[1] == 0 && v[2] == 40, v[2]);
    child_getlk(40, 20, v);
    check("the unlocked middle is free", v[0] == F_UNLCK, v[0]);
    child_getlk(50, 100, v);
    check("second piece [60,100)", v[0] == F_WRLCK && v[1] == 60 && v[2] == 40, v[1]);
    lk(fd, F_SETLK, F_UNLCK, 0, 0);

    lk(fd, F_SETLK, F_WRLCK, 0, 10);
    lk(fd, F_SETLK, F_WRLCK, 10, 10);
    child_getlk(0, 100, v);
    check("adjacent locks of one owner merge ([0,20))", v[0] == F_WRLCK && v[1] == 0 && v[2] == 20, v[2]);
    lk(fd, F_SETLK, F_RDLCK, 5, 5);
    child_getlk(0, 100, v);
    check("downgrading the middle splits by type", v[0] == F_WRLCK && v[1] == 0 && v[2] == 5, v[2]);
    lk(fd, F_SETLK, F_UNLCK, 0, 0);

    lk(fd, F_SETLK, F_WRLCK, 100, 0);
    child_getlk(1000000, 1, v);
    check("length 0 locks to the end of the file and beyond", v[0] == F_WRLCK && v[1] == 100 && v[2] == 0, v[1]);
    lk(fd, F_SETLK, F_UNLCK, 0, 0);
    lk(fd, F_SETLK, F_WRLCK, 50, -10);
    child_getlk(45, 1, v);
    check("negative length locks before the start ([40,50))", v[0] == F_WRLCK && v[1] == 40 && v[2] == 10, v[1]);
    lk(fd, F_SETLK, F_UNLCK, 0, 0);

    lk(fd, F_SETLK, F_WRLCK, 0, 10);
    fd2 = (int)open_f(O_RDWR);
    sc(SYS_close, fd2, 0, 0, 0);
    child_getlk(0, 10, v);
    check("closing any descriptor of the file drops the process's locks", v[0] == F_UNLCK, v[0]);

    lk(fd, F_SETLK, F_WRLCK, 0, 10);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        child_exit(lk(fd, F_SETLK, F_WRLCK, 0, 10) == -EAGAIN ? 0 : 1);
    }
    check("locks are not inherited: a forked child is another owner", exit_code(wait_child(pid)) == 0, 0);

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        int f = (int)open_f(O_RDWR);
        i64 start = now_ms();
        i64 r = lk(f, F_SETLKW, F_WRLCK, 0, 10);
        child_exit(r == 0 && now_ms() - start >= 100 ? 0 : 1);
    }
    nap(300);
    lk(fd, F_SETLK, F_UNLCK, 0, 10);
    check("F_SETLKW waits until the holder unlocks", exit_code(wait_child(pid)) == 0, 0);

    lk(fd, F_SETLK, F_WRLCK, 0, 1);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        int f = (int)open_f(O_RDWR);
        lk(f, F_SETLK, F_WRLCK, 1, 1);
        sc(SYS_write, pipefd[1], (i64)"r", 1, 0);
        child_exit(lk(f, F_SETLKW, F_WRLCK, 0, 1) == 0 ? 0 : 1);
    }
    {
        char c;
        sc(SYS_read, pipefd[0], (i64)&c, 1, 0);
    }
    nap(200);
    check("F_SETLKW that would deadlock: -EDEADLK", lk(fd, F_SETLKW, F_WRLCK, 1, 1) == -EDEADLK, 0);
    lk(fd, F_SETLK, F_UNLCK, 0, 0);
    check("the other side then gets its lock", exit_code(wait_child(pid)) == 0, 0);

    ro = (int)open_f(O_RDONLY);
    wo = (int)open_f(O_WRONLY);
    check("F_WRLCK on a read-only descriptor: -EBADF", lk(ro, F_SETLK, F_WRLCK, 0, 1) == -EBADF, 0);
    check("F_RDLCK on a write-only descriptor: -EBADF", lk(wo, F_SETLK, F_RDLCK, 0, 1) == -EBADF, 0);
    check("F_GETLK with F_UNLCK: -EINVAL", lk(fd, F_GETLK, F_UNLCK, 0, 1) == -EINVAL, 0);
    check("bad l_type: -EINVAL", lk(fd, F_SETLK, 7, 0, 1) == -EINVAL, 0);
    {
        struct flock fl = { F_WRLCK, 9, 0, 1, 0 };
        check("bad l_whence: -EINVAL", sc(SYS_fcntl, fd, F_SETLK, (i64)&fl, 0) == -EINVAL, 0);
    }
    check("negative start: -EINVAL", lk(fd, F_SETLK, F_WRLCK, -5, 1) == -EINVAL, 0);
    check("bad flock pointer: -EFAULT", sc(SYS_fcntl, fd, F_SETLK, 16, 0) == -14, 0);
    sc(SYS_close, ro, 0, 0, 0);
    sc(SYS_close, wo, 0, 0, 0);
    sc(SYS_close, fd, 0, 0, 0);
}

__asm__(".text\nl11_restore_rt:\n    mov $15, %eax\n    syscall\n    hlt\n");
extern void l11_restore_rt(void);
static void on_usr1(int sig) { (void)sig; }

static void eintr_test(void)
{
    int fd = (int)open_f(O_RDWR);
    i64 pid;

    lk(fd, F_SETLK, F_WRLCK, 0, 1);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        struct { void *h; u64 flags; void *restorer; u64 mask; } act = { (void *)on_usr1, 0x04000000, (void *)l11_restore_rt, 0 };
        int f = (int)open_f(O_RDWR);
        sc(SYS_rt_sigaction, 10, (i64)&act, 0, 8);
        sc(SYS_write, pipefd[1], (i64)"r", 1, 0);
        child_exit(lk(f, F_SETLKW, F_WRLCK, 0, 1) == -EINTR ? 0 : 1);
    }
    {
        char c;
        sc(SYS_read, pipefd[0], (i64)&c, 1, 0);
    }
    nap(200);
    sc(SYS_kill, pid, 10, 0, 0);
    check("F_SETLKW interrupted by a signal: -EINTR", exit_code(wait_child(pid)) == 0, 0);
    sc(SYS_close, fd, 0, 0, 0);
}

static void ofd_test(void)
{
    int a = (int)open_f(O_RDWR), b = (int)open_f(O_RDWR), c;
    struct flock g;

    check("F_OFD_SETLK", lk(a, F_OFD_SETLK, F_WRLCK, 0, 10) == 0, 0);
    check("another description in the same process: -EAGAIN", lk(b, F_OFD_SETLK, F_WRLCK, 0, 1) == -EAGAIN, 0);
    g = getlk(b, F_OFD_GETLK, F_WRLCK, 0, 1);
    check("F_OFD_GETLK reports the lock, l_pid -1", g.l_type == F_WRLCK && g.l_start == 0 && g.l_len == 10 && g.l_pid == -1, g.l_pid);
    check("a POSIX lock of the same process conflicts with it", lk(b, F_SETLK, F_WRLCK, 0, 1) == -EAGAIN, 0);
    c = (int)open_f(O_RDWR);
    sc(SYS_close, c, 0, 0, 0);
    check("closing another descriptor of the file keeps it", lk(b, F_OFD_SETLK, F_WRLCK, 0, 1) == -EAGAIN, 0);
    {
        struct flock fl = { F_WRLCK, 0, 0, 1, 1 };
        check("F_OFD_SETLK with l_pid not 0: -EINVAL", sc(SYS_fcntl, b, F_OFD_SETLK, (i64)&fl, 0) == -EINVAL, 0);
    }
    sc(SYS_close, a, 0, 0, 0);
    check("closing its description releases it", lk(b, F_OFD_SETLK, F_WRLCK, 0, 1) == 0, 0);
    sc(SYS_close, b, 0, 0, 0);
}

static int main_c(void)
{
    flock_test();
    posix_test();
    eintr_test();
    ofd_test();
    sc(SYS_unlink, (i64)F, 0, 0, 0);
    out("L11 DONE ");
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
