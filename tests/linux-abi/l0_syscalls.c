/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l0_syscalls.c
 * PURPOSE:     Freestanding Linux x86-64 syscall smoke test (no libc)
 *
 * Build on any Linux host:
 *   gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
 *       -o l0_syscalls.exe l0_syscalls.c
 *
 * Prints one "L0 PASS <name>" or "L0 FAIL <name> <value>" line per check,
 * then "L0 DONE <failures>", and exits with the number of failures.
 */

typedef unsigned long u64;
typedef long i64;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e, i64 f)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = e;
    register i64 r9 __asm__("r9") = f;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SC0(n)              sc(n, 0, 0, 0, 0, 0, 0)
#define SC1(n, a)           sc(n, (i64)(a), 0, 0, 0, 0, 0)
#define SC2(n, a, b)        sc(n, (i64)(a), (i64)(b), 0, 0, 0, 0)
#define SC3(n, a, b, c)     sc(n, (i64)(a), (i64)(b), (i64)(c), 0, 0, 0)
#define SC4(n, a, b, c, d)  sc(n, (i64)(a), (i64)(b), (i64)(c), (i64)(d), 0, 0)

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { SC3(1, 1, s, slen(s)); }

static void out_num(i64 v)
{
    char buf[24];
    int i = 23;
    int neg = v < 0;
    u64 u = neg ? (u64)(-v) : (u64)v;
    buf[i] = 0;
    do { buf[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) buf[--i] = '-';
    out(buf + i);
}

static int failures;

static void check(const char *name, int ok, i64 value)
{
    out(ok ? "L0 PASS " : "L0 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static volatile int got_signal;
static void handler(int sig) { got_signal = sig; }
extern void restorer(void);
__asm__(".text\nrestorer:\n mov $15, %eax\n syscall\n hlt\n");

struct ksigaction { void *handler; u64 flags; void *restorer; u64 mask; };

static int main_c(int argc, char **argv)
{
    i64 r;
    char buf[512];
    u64 st[18];

    out("L0 hello from a static Linux ELF on TimeOS\n");

    check("argc>=1", argc >= 1, argc);
    for (int i = 0; i < argc; i++) { out("L0 argv: "); out(argv[i]); out("\n"); }

    r = SC0(39);
    check("getpid", r > 0, r);

    r = SC1(63, buf);
    check("uname", r == 0, r);
    if (r == 0) { out("L0 sysname: "); out(buf); out("\n"); }

    r = SC2(4, "/", st);
    check("stat /", r == 0 && (st[3] & 0170000) == 0040000, r ? r : (i64)st[3]);

    r = SC2(4, "/no/such/path", st);
    check("stat ENOENT", r == -2, r);

    r = SC2(5, 1, st);
    check("fstat stdout", r == 0, r);

    r = SC2(21, "/System", 0);
    check("access /System", r == 0, r);

    {
        struct { const char *b; u64 l; } iov[2] = { { "L0 writev ", 10 }, { "works\n", 6 } };
        r = SC3(20, 1, iov, 2);
        check("writev", r == 16, r);
    }

    r = SC2(79, buf, sizeof(buf));
    check("getcwd", r > 0, r);

    r = SC1(80, "/System");
    check("chdir /System", r == 0, r);
    r = SC2(4, "Generations", st);
    check("stat relative to cwd", r == 0, r);

    r = SC3(8, 1, 0, 0);
    check("lseek tty ESPIPE", r == -29, r);

    r = SC2(72, 1, 1);
    check("fcntl F_GETFD", r == 0, r);

    {
        i64 ts[2] = { 0, 50000000 };
        r = SC2(35, ts, 0);
        check("nanosleep 50ms", r == 0, r);
    }

    {
        struct ksigaction sa = { (void *)handler, 0x04000000, (void *)restorer, 0 };
        r = SC4(13, 10, &sa, 0, 8);
        check("rt_sigaction SIGUSR1", r == 0, r);
        r = SC2(62, SC0(39), 10);
        check("kill self", r == 0, r);
        check("handler ran", got_signal == 10, got_signal);
    }

    /* fork, clone and wait4 are covered by l2_fork.c */

    out("L0 DONE ");
    out_num(failures);
    out("\n");
    return failures;
}

__attribute__((noreturn, used)) void start_c(u64 *sp)
{
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    SC1(231, main_c(argc, argv));
    for (;;) { }
}

__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n mov %rsp, %rdi\n and $-16, %rsp\n call start_c\n hlt\n");
