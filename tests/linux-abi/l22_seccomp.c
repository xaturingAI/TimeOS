/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l22_seccomp.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of seccomp: seccomp(2)
 *              errors and queries, classic BPF filters (arch and argument
 *              loads, ALU and memory), stacking and precedence, inheritance
 *              by fork and execve, SECCOMP_RET_KILL_PROCESS / TRAP (SIGSYS),
 *              strict mode, prctl(PR_GET/SET_SECCOMP). Every case runs in a
 *              child, since filters cannot be removed.
 *
 * Prints "L22 PASS <name>" or "L22 FAIL <name> <value>", then
 * "L22 DONE <failures>". The same binary on real Linux is the reference
 * (no privileges needed: each child sets no_new_privs first).
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l22seccomp.exe l22_seccomp.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = 0;    /* prctl checks that unused arguments are 0 */
    register i64 r9 __asm__("r9") = 0;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SYS_write       1
#define SYS_close       3
#define SYS_getpid      39
#define SYS_fork        57
#define SYS_execve      59
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_getppid     110
#define SYS_prctl       157
#define SYS_exit_group  231
#define SYS_seccomp     317

#define PR_GET_SECCOMP      21
#define PR_SET_SECCOMP      22
#define PR_SET_NO_NEW_PRIVS 38

#define SECCOMP_SET_MODE_STRICT     0
#define SECCOMP_SET_MODE_FILTER     1
#define SECCOMP_GET_ACTION_AVAIL    2
#define SECCOMP_GET_NOTIF_SIZES     3

#define RET_KILL_PROCESS    0x80000000U
#define RET_TRAP            0x00030000U
#define RET_ERRNO           0x00050000U
#define RET_LOG             0x7ffc0000U
#define RET_ALLOW           0x7fff0000U
#define AUDIT_ARCH_X86_64   0xC000003EU

struct insn { u16 code; u8 jt, jf; u32 k; };
struct prog { u16 len; struct insn *filter; };

#define LD_ABS(k)       { 0x20, 0, 0, (k) }
#define LD_IMM(k)       { 0x00, 0, 0, (k) }
#define LD_MEM(k)       { 0x60, 0, 0, (k) }
#define ST(k)           { 0x02, 0, 0, (k) }
#define TAX             { 0x07, 0, 0, 0 }
#define ADD_K(k)        { 0x04, 0, 0, (k) }
#define ADD_X           { 0x0c, 0, 0, 0 }
#define JEQ(k, t, f)    { 0x15, (t), (f), (k) }
#define RET(k)          { 0x06, 0, 0, (k) }
#define RET_A           { 0x16, 0, 0, 0 }

static char line[256];
static u64 line_len;
static void out(const char *s)
{
    while (*s)
    {
        if (line_len < sizeof(line) - 1) line[line_len++] = *s;
        if (*s++ == '\n') { sc(SYS_write, 1, (i64)line, (i64)line_len, 0); line_len = 0; }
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
    out(ok ? "L22 PASS " : "L22 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static i64 install(struct insn *code, u16 len, u32 flags)
{
    struct prog p;
    p.len = len;
    p.filter = code;
    return sc(SYS_seccomp, SECCOMP_SET_MODE_FILTER, flags, (i64)&p, 0);
}

/* Run fn in a child; its wait status */
static int child(int (*fn)(void))
{
    int status = -1;
    i64 pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        sc(SYS_prctl, PR_SET_NO_NEW_PRIVS, 1, 0, 0);
        sc(SYS_exit_group, fn(), 0, 0, 0);
    }
    sc(SYS_wait4, pid, (i64)&status, 0, 0);
    return status;
}
#define EXITED(s, code)     (((s) & 0x7f) == 0 && (((s) >> 8) & 0xff) == (code))
#define SIGNALED(s, sig)    (((s) & 0x7f) == (sig))

/* Arch check, then getpid -> ERRNO(1234), everything else allowed */
static struct insn getpid_errno[] = {
    LD_ABS(4), JEQ(AUDIT_ARCH_X86_64, 1, 0), RET(RET_KILL_PROCESS),
    LD_ABS(0), JEQ(SYS_getpid, 0, 1), RET(RET_ERRNO | 1234), RET(RET_ALLOW),
};

/* Children return 0 when everything they check holds; otherwise a code */
static int c_basic(void)
{
    i64 r;
    if (sc(SYS_prctl, PR_GET_SECCOMP, 0, 0, 0) != 0) return 1;
    if (install(getpid_errno, 7, 0) != 0) return 2;
    if ((r = sc(SYS_getpid, 0, 0, 0, 0)) != -1234) return 3;
    if (sc(SYS_getppid, 0, 0, 0, 0) <= 0) return 4;
    if (sc(SYS_prctl, PR_GET_SECCOMP, 0, 0, 0) != 2) return 5;
    return 0;
}

static int c_fork_inherit(void)
{
    int status = -1;
    i64 pid;
    if (install(getpid_errno, 7, 0) != 0) return 2;
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0) sc(SYS_exit_group, sc(SYS_getpid, 0, 0, 0, 0) == -1234 ? 0 : 7, 0, 0, 0);
    if (pid < 0) return 3;  /* getpid is filtered, fork is not */
    sc(SYS_wait4, pid, (i64)&status, 0, 0);
    return EXITED(status, 0) ? 0 : 4;
}

/* execve keeps the filter: kill on exit_group, then run /bin/true (on Linux
 * and on TimeOS): it dies by SIGSYS when it exits. Had execve dropped the
 * filter, it would exit 0. (Not a self-exec: on TimeOS a program started
 * from cmd has no Linux path, so no /proc/self/exe.) */
static int c_exec_inherit(void)
{
    struct insn code[] = { LD_ABS(0), JEQ(SYS_exit_group, 0, 1), RET(RET_KILL_PROCESS), RET(RET_ALLOW) };
    char *argv[] = { "true", 0 };
    char *envp[] = { 0 };
    if (install(code, 4, 0) != 0) sc(SYS_exit, 2, 0, 0, 0);
    sc(SYS_execve, (i64)"/bin/true", (i64)argv, (i64)envp, 0);
    sc(SYS_exit, 3, 0, 0, 0);   /* execve failed; exit, since exit_group is filtered */
    return 3;
}

/* The upper half of a 64-bit argument: close(0x1_0000_0005) -> ERRNO(33) */
static int c_arg_high(void)
{
    struct insn code[] = {
        LD_ABS(0), JEQ(SYS_close, 0, 3), LD_ABS(20), JEQ(1, 0, 1), RET(RET_ERRNO | 33), RET(RET_ALLOW),
    };
    i64 r;
    if (install(code, 6, 0) != 0) return 2;
    if ((r = sc(SYS_close, 0x100000005L, 0, 0, 0)) != -33) return 3;
    if ((r = sc(SYS_close, 1000, 0, 0, 0)) != -9) return 4;    /* low half 1000, high 0: allowed, EBADF */
    return 0;
}

/* ALU and memory: A = nr; M[3] = A; X = A; A = A + X + 2; getpid (39) -> 80 */
static int c_alu_mem(void)
{
    struct insn code2[] = {
        LD_ABS(0), ST(3), TAX, ADD_X, ADD_K(2), JEQ(80, 0, 1), RET(RET_ERRNO | 44), RET(RET_ALLOW),
    };
    if (install(code2, 8, 0) != 0) return 2;
    if (sc(SYS_getpid, 0, 0, 0, 0) != -44) return 3;
    if (sc(SYS_getppid, 0, 0, 0, 0) <= 0) return 4;
    return 0;
}

/* A later, looser filter does not lift an earlier one; equal actions: the newest's data */
static int c_stack(void)
{
    struct insn deny_ppid[] = { LD_ABS(0), JEQ(SYS_getppid, 0, 1), RET(RET_ERRNO | 5), RET(RET_ALLOW) };
    struct insn allow_all[] = { RET(RET_ALLOW) };
    struct insn deny_ppid9[] = { LD_ABS(0), JEQ(SYS_getppid, 0, 1), RET(RET_ERRNO | 9), RET(RET_ALLOW) };
    struct insn log_ppid[] = { LD_ABS(0), JEQ(SYS_getppid, 0, 1), RET(RET_LOG), RET(RET_ALLOW) };
    if (install(deny_ppid, 4, 0) != 0) return 2;
    if (install(allow_all, 1, 0) != 0) return 3;
    if (sc(SYS_getppid, 0, 0, 0, 0) != -5) return 4;
    if (install(log_ppid, 4, 0) != 0) return 5;
    if (sc(SYS_getppid, 0, 0, 0, 0) != -5) return 6;
    if (install(deny_ppid9, 4, 0) != 0) return 7;
    if (sc(SYS_getppid, 0, 0, 0, 0) != -9) return 8;
    return 0;
}

static int c_kill(void)
{
    struct insn code[] = { LD_ABS(0), JEQ(SYS_getpid, 0, 1), RET(RET_KILL_PROCESS), RET(RET_ALLOW) };
    if (install(code, 4, 0) != 0) return 2;
    sc(SYS_getpid, 0, 0, 0, 0);
    return 3;
}

static int c_trap_default(void)
{
    struct insn code[] = { LD_ABS(0), JEQ(SYS_getpid, 0, 1), RET(RET_TRAP | 7), RET(RET_ALLOW) };
    if (install(code, 4, 0) != 0) return 2;
    sc(SYS_getpid, 0, 0, 0, 0);
    return 3;
}

static int c_strict_write(void)
{
    if (sc(SYS_seccomp, SECCOMP_SET_MODE_STRICT, 0, 0, 0) != 0) return 2;
    sc(SYS_write, 1, (i64)"", 0, 0);
    sc(SYS_exit, 0, 0, 0, 0);       /* exit is allowed */
    return 3;
}

static int c_strict_getpid(void)
{
    if (sc(SYS_seccomp, SECCOMP_SET_MODE_STRICT, 0, 0, 0) != 0) return 2;
    sc(SYS_getpid, 0, 0, 0, 0);
    sc(SYS_exit, 3, 0, 0, 0);
    return 3;
}

static int c_strict_exit_group(void)
{
    if (sc(SYS_prctl, PR_SET_SECCOMP, 1, 0, 0) != 0) return 2;
    sc(SYS_exit_group, 0, 0, 0, 0);     /* not allowed in strict mode */
    sc(SYS_exit, 4, 0, 0, 0);
    return 3;
}

static struct insn big[4096];
static int c_path_limit(void)
{
    int i;
    i64 r = 0;
    for (i = 0; i < 4095; i++) { big[i].code = 0x20; big[i].k = 0; }
    big[4095].code = 0x06; big[4095].k = RET_ALLOW;
    for (i = 0; i < 7; i++)
        if ((r = install(big, 4096, 0)) != 0) return 10 + i;
    r = install(big, 4096, 0);
    return r == -12 ? 0 : 2;    /* ENOMEM: more than 32768 instructions on the path */
}

static void errors(void)
{
    struct insn ok_prog[] = { RET(RET_ALLOW) };
    struct insn bad_op[] = { { 0x28, 0, 0, 0 }, RET(RET_ALLOW) };     /* BPF_LD|BPF_H|BPF_ABS: not allowed in seccomp */
    struct insn bad_jump[] = { JEQ(1, 5, 0), RET(RET_ALLOW) };
    struct insn no_ret[] = { LD_ABS(0) };
    struct insn bad_load[] = { LD_ABS(64), RET(RET_ALLOW) };
    struct insn odd_load[] = { LD_ABS(2), RET(RET_ALLOW) };
    struct insn div_zero[] = { { 0x34, 0, 0, 0 }, RET(RET_ALLOW) };
    u32 action;
    u16 sizes[3] = { 0, 0, 0 };
    i64 r;

    r = sc(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, 8, 0);
    check("filter bad pointer EFAULT", r == -14, r);
    r = install(ok_prog, 0, 0);
    check("filter length 0 EINVAL", r == -22, r);
    r = install(bad_op, 2, 0);
    check("unknown instruction EINVAL", r == -22, r);
    r = install(bad_jump, 2, 0);
    check("jump out of the program EINVAL", r == -22, r);
    r = install(no_ret, 1, 0);
    check("last instruction not a return EINVAL", r == -22, r);
    r = install(bad_load, 2, 0);
    check("load past seccomp_data EINVAL", r == -22, r);
    r = install(odd_load, 2, 0);
    check("unaligned load EINVAL", r == -22, r);
    r = install(div_zero, 2, 0);
    check("division by constant 0 EINVAL", r == -22, r);
    r = install(ok_prog, 1, 1U << 30);
    check("unknown flag EINVAL", r == -22, r);
    r = sc(SYS_seccomp, 99, 0, 0, 0);
    check("unknown operation EINVAL", r == -22, r);
    r = sc(SYS_seccomp, SECCOMP_SET_MODE_STRICT, 1, 0, 0);
    check("strict with flags EINVAL", r == -22, r);
    action = RET_ALLOW;
    r = sc(SYS_seccomp, SECCOMP_GET_ACTION_AVAIL, 0, (i64)&action, 0);
    check("action ALLOW available", r == 0, r);
    action = RET_KILL_PROCESS;
    r = sc(SYS_seccomp, SECCOMP_GET_ACTION_AVAIL, 0, (i64)&action, 0);
    check("action KILL_PROCESS available", r == 0, r);
    action = RET_ERRNO;
    r = sc(SYS_seccomp, SECCOMP_GET_ACTION_AVAIL, 0, (i64)&action, 0);
    check("action ERRNO available", r == 0, r);
    action = 0x12340000;
    r = sc(SYS_seccomp, SECCOMP_GET_ACTION_AVAIL, 0, (i64)&action, 0);
    check("unknown action EOPNOTSUPP", r == -95, r);
    r = sc(SYS_seccomp, SECCOMP_GET_ACTION_AVAIL, 0, 8, 0);
    check("action bad pointer EFAULT", r == -14, r);
    r = sc(SYS_seccomp, SECCOMP_GET_NOTIF_SIZES, 0, (i64)sizes, 0);
    check("notif sizes", r == 0 && sizes[0] == 80 && sizes[1] == 24 && sizes[2] == 64, sizes[0]);
    r = sc(SYS_prctl, PR_GET_SECCOMP, 0, 0, 0);
    check("prctl GET_SECCOMP 0", r == 0, r);
}

static void main_c(void)
{
    int s;

    /* Without no_new_privs (or root), Linux refuses filters with EACCES
     * before checking them; set it so the checks below are reached */
    s = (int)sc(SYS_prctl, PR_SET_NO_NEW_PRIVS, 1, 0, 0);
    check("no_new_privs set", s == 0, s);
    errors();
    s = child(c_basic);           check("filter: arch check, ERRNO data, others allowed", EXITED(s, 0), s);
    s = child(c_fork_inherit);    check("fork keeps the filter", EXITED(s, 0), s);
    s = child(c_exec_inherit);    check("execve keeps the filter", SIGNALED(s, 31), s);
    s = child(c_arg_high);        check("upper half of a 64-bit argument", EXITED(s, 0), s);
    s = child(c_alu_mem);         check("ALU, memory and X register", EXITED(s, 0), s);
    s = child(c_stack);           check("stacked filters: strictest wins, newest on a tie", EXITED(s, 0), s);
    s = child(c_kill);            check("KILL_PROCESS: killed by SIGSYS", SIGNALED(s, 31), s);
    s = child(c_trap_default);    check("TRAP without a handler: killed by SIGSYS", SIGNALED(s, 31), s);
    s = child(c_strict_write);    check("strict: write and exit allowed", EXITED(s, 0), s);
    s = child(c_strict_getpid);   check("strict: getpid kills (SIGKILL)", SIGNALED(s, 9), s);
    s = child(c_strict_exit_group); check("strict: exit_group kills (SIGKILL)", SIGNALED(s, 9), s);
    s = child(c_path_limit);      check("more than 32768 instructions ENOMEM", EXITED(s, 0), s);
    out("L22 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
