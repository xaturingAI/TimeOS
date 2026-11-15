/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l2_fork.c
 * PURPOSE:     Freestanding Linux x86-64 test of fork, clone-as-fork, wait4
 *              and exit status (no libc). docs/design/linux-fork.md step 1.
 *
 * Build on any Linux host:
 *   gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
 *       -o l2_fork.exe l2_fork.c
 *
 * Prints one "L2 PASS <name>" or "L2 FAIL <name> <value>" line per check,
 * then "L2 DONE <failures>", and exits with the number of failures. The same
 * binary run on real Linux is the reference: every check passes there.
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
#define SC5(n, a, b, c, d, e) sc(n, (i64)(a), (i64)(b), (i64)(c), (i64)(d), (i64)(e), 0)

#define NR_read 0
#define NR_write 1
#define NR_close 3
#define NR_pipe 22
#define NR_nanosleep 35
#define NR_getpid 39
#define NR_clone 56
#define NR_fork 57
#define NR_vfork 58
#define NR_exit 60
#define NR_wait4 61
#define NR_getppid 110
#define NR_gettid 186

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { SC3(NR_write, 1, s, slen(s)); }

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
    out(ok ? "L2 PASS " : "L2 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static void child_exit(int code) { SC1(NR_exit, code); for (;;) { } }

/*
 * fork with known values in every callee-saved register and one SSE
 * register. The child exits 42 if all of them survived, 43 if only the SSE
 * register was lost, or 1..6 naming the first integer register that was.
 * The parent gets the child's pid back.
 */
extern i64 fork_check_registers(void);
__asm__(
    ".text\n"
    "fork_check_registers:\n"
    " push %rbx\n push %rbp\n push %r12\n push %r13\n push %r14\n push %r15\n"
    " mov $0x1111111111111111, %rbx\n"
    " mov $0x2222222222222222, %rbp\n"
    " mov $0x3333333333333333, %r12\n"
    " mov $0x4444444444444444, %r13\n"
    " mov $0x5555555555555555, %r14\n"
    " mov $0x6666666666666666, %r15\n"
    " mov $0x7777777777777777, %rax\n"
    " movq %rax, %xmm7\n"
    " mov $57, %eax\n"
    " syscall\n"
    " test %rax, %rax\n"
    " jnz 9f\n"
    /* child */
    " mov $1, %edi\n mov $0x1111111111111111, %rax\n cmp %rax, %rbx\n jne 8f\n"
    " mov $2, %edi\n mov $0x2222222222222222, %rax\n cmp %rax, %rbp\n jne 8f\n"
    " mov $3, %edi\n mov $0x3333333333333333, %rax\n cmp %rax, %r12\n jne 8f\n"
    " mov $4, %edi\n mov $0x4444444444444444, %rax\n cmp %rax, %r13\n jne 8f\n"
    " mov $5, %edi\n mov $0x5555555555555555, %rax\n cmp %rax, %r14\n jne 8f\n"
    " mov $6, %edi\n mov $0x6666666666666666, %rax\n cmp %rax, %r15\n jne 8f\n"
    " mov $43, %edi\n movq %xmm7, %rdx\n mov $0x7777777777777777, %rax\n cmp %rax, %rdx\n jne 8f\n"
    " mov $42, %edi\n"
    "8:\n"
    " mov $60, %eax\n"
    " syscall\n"
    " hlt\n"
    "9:\n"
    " pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rbp\n pop %rbx\n"
    " ret\n");

/*
 * A plain syscall (getpid) must leave the SSE registers alone. Returns 0 if
 * xmm0-xmm7 kept their values, or 1 + the number of the first that changed.
 */
extern i64 syscall_keeps_xmm(void);
__asm__(
    ".text\n"
    "syscall_keeps_xmm:\n"
    " mov $0x0102030405060708, %rax\n"
    " movq %rax, %xmm0\n movq %rax, %xmm1\n movq %rax, %xmm2\n movq %rax, %xmm3\n"
    " movq %rax, %xmm4\n movq %rax, %xmm5\n movq %rax, %xmm6\n movq %rax, %xmm7\n"
    " mov $39, %eax\n"
    " syscall\n"
    " mov $0x0102030405060708, %rdx\n"
    " mov $1, %eax\n movq %xmm0, %rcx\n cmp %rdx, %rcx\n jne 1f\n"
    " mov $2, %eax\n movq %xmm1, %rcx\n cmp %rdx, %rcx\n jne 1f\n"
    " mov $3, %eax\n movq %xmm2, %rcx\n cmp %rdx, %rcx\n jne 1f\n"
    " mov $4, %eax\n movq %xmm3, %rcx\n cmp %rdx, %rcx\n jne 1f\n"
    " mov $5, %eax\n movq %xmm4, %rcx\n cmp %rdx, %rcx\n jne 1f\n"
    " mov $6, %eax\n movq %xmm5, %rcx\n cmp %rdx, %rcx\n jne 1f\n"
    " mov $7, %eax\n movq %xmm6, %rcx\n cmp %rdx, %rcx\n jne 1f\n"
    " mov $8, %eax\n movq %xmm7, %rcx\n cmp %rdx, %rcx\n jne 1f\n"
    " xor %eax, %eax\n"
    "1:\n"
    " ret\n");

static volatile int shared_value = 5;

static int main_c(void)
{
    int fds[2];
    int status;
    char byte;
    i64 pid, r, self = SC0(NR_getpid);
    long ts[2];
    int tid_word;

    /* No children yet */
    r = SC4(NR_wait4, -1, &status, 0, 0);
    check("wait4 without children is ECHILD", r == -10, r);

    /* fork, pipe from child to parent, exit status */
    r = SC1(NR_pipe, fds);
    check("pipe", r == 0, r);
    pid = SC0(NR_fork);
    if (pid == 0)
    {
        SC1(NR_close, fds[0]);
        shared_value = 99;                      /* must not reach the parent */
        byte = (SC0(NR_getppid) == self) ? 'p' : '?';
        SC3(NR_write, fds[1], &byte, 1);
        child_exit(7);
    }
    check("fork returns a child pid", pid > 0 && pid != self, pid);
    SC1(NR_close, fds[1]);
    byte = 0;
    r = SC3(NR_read, fds[0], &byte, 1);
    check("child wrote to the pipe", r == 1, r);
    check("child saw the parent as getppid", byte == 'p', byte);
    r = SC3(NR_read, fds[0], &byte, 1);
    check("pipe reaches EOF when the child is gone", r == 0, r);
    SC1(NR_close, fds[0]);
    status = -1;
    r = SC4(NR_wait4, pid, &status, 0, 0);
    check("wait4 returns the child pid", r == pid, r);
    check("exit status is 7 << 8", status == (7 << 8), status);
    check("child memory writes are private", shared_value == 5, shared_value);
    r = SC4(NR_wait4, pid, &status, 0, 0);
    check("a reaped child is gone", r == -10, r);

    /* Every register survives into the child */
    pid = fork_check_registers();
    check("register fork returns a pid", pid > 0, pid);
    status = -1;
    r = SC4(NR_wait4, -1, &status, 0, 0);
    check("wait4(-1) reaps it", r == pid, r);
    check("child kept rbx rbp r12-r15", status == (42 << 8) || status == (43 << 8), status >> 8);
    check("child kept xmm7", status == (42 << 8), status >> 8);

    r = syscall_keeps_xmm();
    check("a syscall keeps xmm0-xmm7", r == 0, r);

    /* A child killed by a signal: its files close and the status says so */
    r = SC1(NR_pipe, fds);
    pid = SC0(NR_fork);
    if (pid == 0)
    {
        SC1(NR_close, fds[0]);
        SC2(62 /* kill */, SC0(NR_getpid), 15 /* SIGTERM, default action */);
        child_exit(1);                          /* not reached */
    }
    SC1(NR_close, fds[1]);
    r = SC3(NR_read, fds[0], &byte, 1);
    check("pipe reaches EOF when a child is killed", r == 0, r);
    SC1(NR_close, fds[0]);
    status = -1;
    r = SC4(NR_wait4, pid, &status, 0, 0);
    check("killed child reports signal 15", r == pid && status == 15, status);

    /* WNOHANG while the child is still running */
    pid = SC0(NR_fork);
    if (pid == 0)
    {
        ts[0] = 0; ts[1] = 300000000;
        SC2(NR_nanosleep, ts, 0);
        child_exit(3);
    }
    r = SC4(NR_wait4, pid, &status, 1 /* WNOHANG */, 0);
    check("WNOHANG returns 0 for a running child", r == 0, r);
    r = SC4(NR_wait4, pid, &status, 0, 0);
    check("blocking wait4 gets it later", r == pid && status == (3 << 8), status);

    /* waitid, the way Dinit reaps: WNOHANG | WEXITED, then for real */
    {
        int info[32];
        int i;

        pid = SC0(NR_fork);
        if (pid == 0)
        {
            ts[0] = 0; ts[1] = 300000000;
            SC2(NR_nanosleep, ts, 0);
            child_exit(6);
        }
        for (i = 0; i < 32; i++) info[i] = -1;
        r = SC5(247 /* waitid */, 1 /* P_PID */, pid, info, 5 /* WNOHANG | WEXITED */, 0);
        check("waitid WNOHANG on a running child returns 0, si_pid 0", r == 0 && info[4] == 0, info[4]);
        r = SC5(247, 0 /* P_ALL */, 0, info, 4 /* WEXITED */, 0);
        check("waitid returns 0", r == 0, r);
        check("waitid si_signo is SIGCHLD", info[0] == 17, info[0]);
        check("waitid si_code is CLD_EXITED", info[2] == 1, info[2]);
        check("waitid si_pid is the child", info[4] == (int)pid, info[4]);
        check("waitid si_status is the exit code", info[6] == 6, info[6]);
        r = SC5(247, 0, 0, info, 5, 0);
        check("waitid with no children is ECHILD", r == -10, r);
    }

    /* clone() the way glibc's fork() calls it */
    tid_word = 0;
    pid = SC5(NR_clone, 0x01200011 /* CHILD_SETTID | CHILD_CLEARTID | SIGCHLD */, 0, 0, &tid_word, 0);
    if (pid == 0)
    {
        child_exit(tid_word == (int)SC0(NR_gettid) ? 11 : 12);
    }
    check("clone as fork returns a pid", pid > 0, pid);
    check("CLONE_CHILD_SETTID does not write in the parent", tid_word == 0, tid_word);
    r = SC4(NR_wait4, pid, &status, 0, 0);
    check("clone child saw its tid word", r == pid && status == (11 << 8), status >> 8);

    /* vfork from a function that returns is undefined; only check it forks */
    pid = SC0(NR_vfork);
    if (pid == 0)
    {
        child_exit(9);
    }
    r = SC4(NR_wait4, pid, &status, 0, 0);
    check("vfork child exits 9", r == pid && status == (9 << 8), status);

    out("L2 DONE ");
    out_num(failures);
    out("\n");
    return failures;
}

void start_c(void)
{
    child_exit(main_c());
}

__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
