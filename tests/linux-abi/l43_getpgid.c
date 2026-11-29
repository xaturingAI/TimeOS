/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l43_getpgid.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of getpgid and
 *              getsid for another process: a child that called setsid is in
 *              its own group and session, not the caller's (Dinit signals a
 *              service's group with kill(-getpgid(pid)); with the caller's
 *              group it signalled itself). Unknown pids give -ESRCH.
 *              Prints "L43 PASS/FAIL <name>" and "L43 DONE <failures>".
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l43pgid.exe l43_getpgid.c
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
#define SYS_nanosleep 35
#define SYS_getpid 39
#define SYS_fork 57
#define SYS_exit 60
#define SYS_wait4 61
#define SYS_kill 62
#define SYS_setpgid 109
#define SYS_getpgid 121
#define SYS_setsid 112
#define SYS_getsid 124
#define SYS_exit_group 231
#define ESRCH 3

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
    out(ok ? "L43 PASS " : "L43 FAIL ");
    out(name);
    if (!ok) { out(" "); num(v); failures++; }
    out("\n");
}

__attribute__((used)) void start_c(void)
{
    int p[2], q[2];
    i64 self = sc(SYS_getpid, 0, 0, 0, 0), mygrp = sc(SYS_getpgid, 0, 0, 0, 0), child, r;
    char c = 0;
    int status;

    check("getpgid 0 is own group", mygrp > 0 && mygrp == sc(SYS_getpgid, self, 0, 0, 0), mygrp);
    check("getsid 0 is own session", sc(SYS_getsid, 0, 0, 0, 0) == sc(SYS_getsid, self, 0, 0, 0), 0);
    sc(SYS_pipe, (i64)p, 0, 0, 0);
    sc(SYS_pipe, (i64)q, 0, 0, 0);
    child = sc(SYS_fork, 0, 0, 0, 0);
    if (child == 0)
    {
        sc(SYS_setsid, 0, 0, 0, 0);
        sc(SYS_write, p[1], (i64)"x", 1, 0);
        sc(SYS_read, q[0], (i64)&c, 1, 0);
        sc(SYS_exit, 0, 0, 0, 0);
    }
    sc(SYS_read, p[0], (i64)&c, 1, 0);
    r = sc(SYS_getpgid, child, 0, 0, 0);
    check("getpgid of child after its setsid is the child", r == child, r);
    r = sc(SYS_getsid, child, 0, 0, 0);
    check("getsid of child after its setsid is the child", r == child, r);
    check("own group unchanged", sc(SYS_getpgid, 0, 0, 0, 0) == mygrp, sc(SYS_getpgid, 0, 0, 0, 0));
    r = sc(SYS_getpgid, 4000000, 0, 0, 0);
    check("getpgid unknown pid ESRCH", r == -ESRCH, r);
    r = sc(SYS_getsid, 4000000, 0, 0, 0);
    check("getsid unknown pid ESRCH", r == -ESRCH, r);
    sc(SYS_write, q[1], (i64)"x", 1, 0);
    sc(SYS_wait4, child, (i64)&status, 0, 0);
    out("L43 DONE ");
    num(failures);
    out("\n");
    sc(SYS_exit_group, failures != 0, 0, 0, 0);
}

__asm__(".text\n.globl _start\n_start:\n xor %ebp,%ebp\n and $-16,%rsp\n call start_c\n hlt\n");
