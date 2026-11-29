/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l41_pipe_cloexec.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of pipe2 flags:
 *              O_CLOEXEC marks both ends close-on-exec (FD_CLOEXEC), pipe and
 *              pipe2(0) do not, unknown flags are -EINVAL, and the write end
 *              of an O_CLOEXEC pipe is closed by execve, so the reader sees
 *              end of file (how Dinit learns that a service's exec worked).
 *              Prints "L41 PASS/FAIL <name>" and "L41 DONE <failures>".
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l41pipe.exe l41_pipe_cloexec.c
 */

typedef long i64;
typedef unsigned long u64;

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
#define SYS_read 0
#define SYS_write 1
#define SYS_close 3
#define SYS_pipe 22
#define SYS_fork 57
#define SYS_execve 59
#define SYS_exit 60
#define SYS_wait4 61
#define SYS_fcntl 72
#define SYS_exit_group 231
#define SYS_pipe2 293
#define F_GETFD 1
#define FD_CLOEXEC 1
#define O_CLOEXEC 0x80000
#define O_NONBLOCK 0x800
#define F_GETFL 3
#define EINVAL 22

static char line[256];
static u64 used;
static void out(const char *s)
{
    for (; *s; s++)
    {
        if (used < sizeof(line)) line[used++] = *s;
        if (*s == '\n') { sc(SYS_write, 1, (i64)line, (i64)used, 0); used = 0; }
    }
}
static void num(i64 v)
{
    char b[24];
    int i = 23, n = v < 0;
    u64 u = n ? (u64)-v : (u64)v;
    b[i] = 0;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (n) b[--i] = '-';
    out(b + i);
}
static int failures;
static void check(const char *name, int ok, i64 v)
{
    out(ok ? "L41 PASS " : "L41 FAIL ");
    out(name);
    if (!ok) { out(" "); num(v); failures++; }
    out("\n");
}

__attribute__((used)) void start_c(void)
{
    int p[2] = { -1, -1 }, q[2] = { -1, -1 };
    i64 r, a, b;
    char c;
    int status = 0;

    r = sc(SYS_pipe2, (i64)p, O_CLOEXEC, 0, 0);
    check("pipe2 cloexec", r == 0, r);
    a = sc(SYS_fcntl, p[0], F_GETFD, 0, 0);
    b = sc(SYS_fcntl, p[1], F_GETFD, 0, 0);
    check("read end FD_CLOEXEC", a == FD_CLOEXEC, a);
    check("write end FD_CLOEXEC", b == FD_CLOEXEC, b);
    r = sc(SYS_pipe2, (i64)q, 0, 0, 0);
    a = sc(SYS_fcntl, q[0], F_GETFD, 0, 0);
    b = sc(SYS_fcntl, q[1], F_GETFD, 0, 0);
    check("pipe2 0 not cloexec", r == 0 && a == 0 && b == 0, a * 10 + b);
    sc(SYS_close, q[0], 0, 0, 0);
    sc(SYS_close, q[1], 0, 0, 0);
    r = sc(SYS_pipe, (i64)q, 0, 0, 0);
    a = sc(SYS_fcntl, q[0], F_GETFD, 0, 0);
    b = sc(SYS_fcntl, q[1], F_GETFD, 0, 0);
    check("pipe not cloexec", r == 0 && a == 0 && b == 0, a * 10 + b);
    sc(SYS_close, q[0], 0, 0, 0);
    sc(SYS_close, q[1], 0, 0, 0);
    r = sc(SYS_pipe2, (i64)q, O_NONBLOCK, 0, 0);
    a = sc(SYS_fcntl, q[0], F_GETFL, 0, 0);
    check("pipe2 nonblock", r == 0 && (a & O_NONBLOCK), a);
    sc(SYS_close, q[0], 0, 0, 0);
    sc(SYS_close, q[1], 0, 0, 0);
    r = sc(SYS_pipe2, (i64)q, 0x1, 0, 0);
    check("pipe2 unknown flag EINVAL", r == -EINVAL, r);

    r = sc(SYS_fork, 0, 0, 0, 0);
    if (r == 0)
    {
        static char *argv[] = { "/bin/sh", "-c", "exit 0", 0 };
        static char *envp[] = { 0 };
        sc(SYS_close, p[0], 0, 0, 0);
        sc(SYS_execve, (i64)"/bin/sh", (i64)argv, (i64)envp, 0);
        sc(SYS_write, p[1], (i64)"x", 1, 0);
        sc(SYS_exit, 127, 0, 0, 0);
    }
    sc(SYS_close, p[1], 0, 0, 0);
    a = sc(SYS_read, p[0], (i64)&c, 1, 0);
    check("exec closes the cloexec write end (EOF)", a == 0, a);
    sc(SYS_wait4, r, (i64)&status, 0, 0);
    check("child exited 0", ((status >> 8) & 0xff) == 0, status);
    out("L41 DONE ");
    num(failures);
    out("\n");
    sc(SYS_exit_group, failures != 0, 0, 0, 0);
}

__asm__(".text\n.globl _start\n_start:\n xor %ebp,%ebp\n and $-16,%rsp\n call start_c\n hlt\n");
