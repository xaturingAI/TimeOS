/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l45_exitgroup.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc): a process ends
 *              completely when one of its threads ends it while the other
 *              threads sleep in the kernel: exit_group from the main thread
 *              and from another thread, a fatal signal a thread sends to
 *              itself or to its process, and exit of the main thread alone
 *              (the process lives on until another thread ends it). Each
 *              case runs in a child; the parent waits for it with a limit.
 *
 * Prints "L45 PASS <name>", "L45 FAIL <name> <value>", then "L45 DONE
 * <failures>". Same results expected on Linux 7.3 and TimeOS.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l45exitgroup.exe l45_exitgroup.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;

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

#define SYS_write       1
#define SYS_mmap        9
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_exit        60
#define SYS_fork        57
#define SYS_wait4       61
#define SYS_kill        62
#define SYS_gettid      186
#define SYS_futex       202
#define SYS_exit_group  231
#define SYS_tgkill      234

#define CLONE_VM             0x00000100
#define CLONE_FS             0x00000200
#define CLONE_FILES          0x00000400
#define CLONE_SIGHAND        0x00000800
#define CLONE_THREAD         0x00010000
#define CLONE_SYSVSEM        0x00040000
#define CLONE_SETTLS         0x00080000
#define CLONE_PARENT_SETTID  0x00100000
#define CLONE_CHILD_CLEARTID 0x00200000
#define THREAD_FLAGS (CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | \
                      CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID)
#define FUTEX_WAIT  0
#define WNOHANG     1
#define SIGTERM     15

static char line[256];
static u64 line_used;
static void out(const char *s)
{
    for (; *s; s++)
    {
        if (line_used < sizeof(line)) line[line_used++] = *s;
        if (*s == '\n') { sc(SYS_write, 1, (i64)line, (i64)line_used, 0); line_used = 0; }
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
    out(ok ? "L45 PASS " : "L45 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static void nap(long ms)
{
    struct { long s, ns; } t = { ms / 1000, (ms % 1000) * 1000000 };
    sc(SYS_nanosleep, (i64)&t, 0, 0, 0);
}

extern i64 raw_clone(u64 flags, void *stack, volatile u32 *ptid, volatile u32 *ctid, void *tls);
__asm__(".text\n"
        "raw_clone:\n"
        "    mov %rcx, %r10\n"
        "    mov $56, %eax\n"
        "    syscall\n"
        "    test %rax, %rax\n"
        "    jnz 1f\n"
        "    xor %ebp, %ebp\n"
        "    pop %rax\n"
        "    pop %rdi\n"
        "    call *%rax\n"
        "    mov $60, %eax\n"
        "    xor %edi, %edi\n"
        "    syscall\n"
        "    hlt\n"
        "1:  ret\n");

struct tls { struct tls *self; i64 pad[7]; };
struct thread { volatile u32 tid; struct tls tls; long action; };

static volatile u32 never;
static volatile u32 started;

static void sleeper(struct thread *t)
{
    __atomic_add_fetch(&started, 1, __ATOMIC_SEQ_CST);
    if (t->action == 1)
    {
        nap(300);
        sc(SYS_exit_group, 9, 0, 0, 0);
    }
    if (t->action == 2)
    {
        nap(300);
        sc(SYS_kill, sc(SYS_getpid, 0, 0, 0, 0), SIGTERM, 0, 0);
    }
    if (t->action == 3)
    {
        nap(800);
        sc(SYS_exit_group, 3, 0, 0, 0);
    }
    for (;;)
        sc6(SYS_futex, (i64)&never, FUTEX_WAIT, 0, 0, 0, 0);
}

static struct thread threads[3];

static void start(long action_of_first)
{
    int i;
    for (i = 0; i < 3; i++)
    {
        u64 size = 65536;
        char *stack = (char *)sc6(SYS_mmap, 0, (i64)size, 3, 0x22, -1, 0);
        u64 *top = (u64 *)(stack + size) - 2;
        threads[i].tls.self = &threads[i].tls;
        threads[i].action = (i == 0) ? action_of_first : 0;
        top[0] = (u64)sleeper;
        top[1] = (u64)&threads[i];
        raw_clone(THREAD_FLAGS, top, &threads[i].tid, &threads[i].tid, &threads[i].tls);
    }
    while (started < 3) nap(10);
    nap(100);
}

static void child(int which)
{
    switch (which)
    {
        case 0:
            start(0);
            sc(SYS_exit_group, 7, 0, 0, 0);
            break;
        case 1:
            start(1);
            for (;;) sc6(SYS_futex, (i64)&never, FUTEX_WAIT, 0, 0, 0, 0);
        case 2:
            start(0);
            sc(SYS_tgkill, sc(SYS_getpid, 0, 0, 0, 0), sc(SYS_gettid, 0, 0, 0, 0), SIGTERM, 0);
            break;
        case 3:
            start(2);
            for (;;) sc6(SYS_futex, (i64)&never, FUTEX_WAIT, 0, 0, 0, 0);
        case 4:
            start(3);
            sc(SYS_exit, 0, 0, 0, 0);
            break;
    }
    sc(SYS_exit_group, 99, 0, 0, 0);
}

static i64 wait_for(i64 pid, long limit_ms, int *status)
{
    long waited = 0;
    i64 r;
    *status = 0;
    for (;;)
    {
        r = sc(SYS_wait4, pid, (i64)status, WNOHANG, 0);
        if (r != 0 || waited >= limit_ms) return r;
        nap(50);
        waited += 50;
    }
}

static void run(int which, const char *name, int want_code, int want_signal)
{
    int status = 0;
    i64 pid = sc(SYS_fork, 0, 0, 0, 0), r;

    if (pid == 0)
    {
        child(which);
    }
    if (which == 4)
    {
        nap(500);
        r = sc(SYS_wait4, pid, (i64)&status, WNOHANG, 0);
        check("main thread exit alone: process still there", r == 0, r);
    }
    r = wait_for(pid, 5000, &status);
    check(name, r == pid &&
                (want_signal ? (status & 0x7f) == want_signal
                             : (status & 0x7f) == 0 && ((status >> 8) & 0xff) == want_code),
          r == pid ? status : r);
    if (r == 0)
    {
        sc(SYS_kill, pid, 9, 0, 0);
        wait_for(pid, 5000, &status);
    }
}

static int main_c(void)
{
    run(0, "exit_group from main with sleeping threads", 7, 0);
    run(1, "exit_group from another thread", 9, 0);
    run(2, "fatal signal from main to itself", 0, SIGTERM);
    run(3, "fatal signal to the process from another thread", 0, SIGTERM);
    run(4, "main exits, another thread ends the process later", 3, 0);
    out("L45 DONE ");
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
