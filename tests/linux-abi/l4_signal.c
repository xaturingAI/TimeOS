/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l4_signal.c
 * PURPOSE:     Freestanding Linux x86-64 test of signal frames (no libc)
 *
 * Checks that a signal handler can run without the interrupted code noticing,
 * and that the handler sees a Linux signal frame:
 *   - every register that survives a system call (all but rax, rcx, r11)
 *     has its value back after the handler, which overwrites them all,
 *     including xmm0-xmm15 and mxcsr;
 *   - siginfo.si_signo, ucontext.uc_sigmask and uc_mcontext (rip, rsp,
 *     fpstate) hold what Linux puts there;
 *   - a handler that changes uc_mcontext.rip resumes the program there;
 *   - SIGCHLD from a child that ends runs the parent's handler;
 *   - a signal sent while the program runs a loop without system calls
 *     interrupts it, runs the handler and gives every register back (all
 *     sixteen general registers, xmm0-xmm15, mxcsr);
 *   - siginfo tells who sent a signal: kill (SI_USER, si_pid, si_uid),
 *     tgkill (SI_TKILL), SIGCHLD (CLD_EXITED / CLD_KILLED, si_status);
 *   - SIGSEGV, SIGFPE and SIGILL from the CPU run a handler with the
 *     siginfo (si_code, si_addr) and sigcontext (trapno, err, cr2) Linux
 *     gives, and the handler can skip the faulting instruction.
 *
 * Prints "L4 PASS <name>" or "L4 FAIL <name> <value>" per check, then
 * "L4 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l4signal.exe l4_signal.c
 */

typedef unsigned long u64;
typedef long i64;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

/* Linux x86-64 system call numbers (arch/x86/entry/syscalls/syscall_64.tbl) */
#define SYS_write           1
#define SYS_rt_sigaction    13
#define SYS_rt_sigprocmask  14
#define SYS_rt_sigreturn    15
#define SYS_nanosleep       35
#define SYS_getpid          39
#define SYS_getppid         110
#define SYS_getuid          102
#define SYS_gettid          186
#define SYS_tgkill          234
#define SYS_fork            57
#define SYS_wait4           61
#define SYS_kill            62
#define SYS_exit_group      231

#define SIGUSR1     10
#define SIGUSR2     12
#define SIGCHLD     17
#define SA_RESTORER 0x04000000
#define SA_SIGINFO  0x00000004

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sc(SYS_write, 1, (i64)s, (i64)slen(s), 0); }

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
    out(ok ? "L4 PASS " : "L4 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

/* The trampoline a handler returns to (libc's __restore_rt) */
__asm__(".text\n"
        "restore_rt:\n"
        "    mov $15, %eax\n"
        "    syscall\n"
        "    hlt\n");
extern void restore_rt(void);

struct ksigaction { void *handler; u64 flags; void *restorer; u64 mask; };

static void set_handler(int sig, void *handler)
{
    struct ksigaction act = { handler, SA_RESTORER | SA_SIGINFO, (void *)restore_rt, 0 };
    sc(SYS_rt_sigaction, sig, (i64)&act, 0, 8);
}

/* What the handler saw */
static volatile int seen_signo, seen_count, chld_count;
static volatile u64 seen_rip, seen_rsp, seen_mask, seen_fpstate, seen_stack_align;

/* ucontext: uc_flags 8, uc_link 8, uc_stack 24, then sigcontext (256),
 * then uc_sigmask (asm-generic/ucontext.h, asm/sigcontext.h) */
#define UC_MCONTEXT 40
#define SC_RSP      15
#define SC_RIP      16
#define SC_FPSTATE  23
#define UC_SIGMASK  296

/* The handler wrecks every register it is allowed to */
static void handler(int sig, void *info, void *uc)
{
    u64 *mc = (u64 *)((char *)uc + UC_MCONTEXT);

    /* The frame starts with the return address, the ucontext follows it.
     * At entry (rsp + 8) % 16 == 0, so the ucontext is 16-byte aligned. */
    seen_stack_align = (u64)uc & 15;
    seen_signo = *(int *)info;
    seen_rip = mc[SC_RIP];
    seen_rsp = mc[SC_RSP];
    seen_fpstate = mc[SC_FPSTATE];
    seen_mask = *(u64 *)((char *)uc + UC_SIGMASK);
    seen_count++;
    (void)sig;

    __asm__ volatile(
        "mov $0x1111, %%rbx\n mov $0x2222, %%r12\n mov $0x3333, %%r13\n"
        "mov $0x4444, %%r14\n mov $0x5555, %%r15\n"
        "pcmpeqd %%xmm0, %%xmm0\n movdqa %%xmm0, %%xmm1\n movdqa %%xmm0, %%xmm2\n"
        "movdqa %%xmm0, %%xmm3\n movdqa %%xmm0, %%xmm4\n movdqa %%xmm0, %%xmm5\n"
        "movdqa %%xmm0, %%xmm6\n movdqa %%xmm0, %%xmm7\n movdqa %%xmm0, %%xmm8\n"
        "movdqa %%xmm0, %%xmm9\n movdqa %%xmm0, %%xmm10\n movdqa %%xmm0, %%xmm11\n"
        "movdqa %%xmm0, %%xmm12\n movdqa %%xmm0, %%xmm13\n movdqa %%xmm0, %%xmm14\n"
        "movdqa %%xmm0, %%xmm15\n"
        "sub $8, %%rsp\n stmxcsr (%%rsp)\n orl $0x6000, (%%rsp)\n ldmxcsr (%%rsp)\n add $8, %%rsp\n"
        ::: "rbx", "r12", "r13", "r14", "r15", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4",
            "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13",
            "xmm14", "xmm15", "memory");
}

/* Load known values, kill(self, SIGUSR1) (the handler runs on the way out
 * of that system call), then store what the registers hold afterwards. */
/* [0..4] rbx r12-r15, [5] rbp, [6..21] xmm0-xmm15 (low halves), [22] mxcsr,
 * after[23]: 1 if rdx, r8, r9, r10 survived */
u64 before[23], after[24], test_pid;

static void registers_round_trip(void)
{
    int i;

    test_pid = (u64)sc(SYS_getpid, 0, 0, 0, 0);
    for (i = 0; i < 22; i++) before[i] = 0x0101010101010101ULL * (u64)(i + 1);
    before[22] = 0x1f80 | 0x0040;   /* mxcsr: default plus DAZ */

    __asm__ volatile(
        /* save callee-saved registers of this function */
        "push %%rbx\n push %%rbp\n push %%r12\n push %%r13\n push %%r14\n push %%r15\n"
        "push %%rsi\n"
        "lea before(%%rip), %%rsi\n"
        "mov 0(%%rsi), %%rbx\n mov 8(%%rsi), %%r12\n mov 16(%%rsi), %%r13\n"
        "mov 24(%%rsi), %%r14\n mov 32(%%rsi), %%r15\n"
        "movq 48(%%rsi), %%xmm0\n movq 56(%%rsi), %%xmm1\n movq 64(%%rsi), %%xmm2\n"
        "movq 72(%%rsi), %%xmm3\n movq 80(%%rsi), %%xmm4\n movq 88(%%rsi), %%xmm5\n"
        "movq 96(%%rsi), %%xmm6\n movq 104(%%rsi), %%xmm7\n movq 112(%%rsi), %%xmm8\n"
        "movq 120(%%rsi), %%xmm9\n movq 128(%%rsi), %%xmm10\n movq 136(%%rsi), %%xmm11\n"
        "movq 144(%%rsi), %%xmm12\n movq 152(%%rsi), %%xmm13\n movq 160(%%rsi), %%xmm14\n"
        "movq 168(%%rsi), %%xmm15\n"
        "ldmxcsr 176(%%rsi)\n"
        "mov 40(%%rsi), %%rbp\n"            /* rbp too */
        /* kill(pid, SIGUSR1) */
        "mov $62, %%eax\n mov test_pid(%%rip), %%rdi\n mov $10, %%esi\n"
        "mov $0x7777, %%rdx\n mov $0x8888, %%r8\n mov $0x9999, %%r9\n mov $0xaaaa, %%r10\n"
        "syscall\n"
        /* store what came back */
        "lea after(%%rip), %%rax\n"
        "mov %%rbx, 0(%%rax)\n mov %%r12, 8(%%rax)\n mov %%r13, 16(%%rax)\n"
        "mov %%r14, 24(%%rax)\n mov %%r15, 32(%%rax)\n mov %%rbp, 40(%%rax)\n"
        "movq %%xmm0, 48(%%rax)\n movq %%xmm1, 56(%%rax)\n movq %%xmm2, 64(%%rax)\n"
        "movq %%xmm3, 72(%%rax)\n movq %%xmm4, 80(%%rax)\n movq %%xmm5, 88(%%rax)\n"
        "movq %%xmm6, 96(%%rax)\n movq %%xmm7, 104(%%rax)\n movq %%xmm8, 112(%%rax)\n"
        "movq %%xmm9, 120(%%rax)\n movq %%xmm10, 128(%%rax)\n movq %%xmm11, 136(%%rax)\n"
        "movq %%xmm12, 144(%%rax)\n movq %%xmm13, 152(%%rax)\n movq %%xmm14, 160(%%rax)\n"
        "movq %%xmm15, 168(%%rax)\n"
        "stmxcsr 176(%%rax)\n"
        "mov %%rdx, %%rcx\n"                /* rdx, r8-r10 survive a syscall */
        "cmp $0x7777, %%rcx\n jne 1f\n cmp $0x8888, %%r8\n jne 1f\n"
        "cmp $0x9999, %%r9\n jne 1f\n cmp $0xaaaa, %%r10\n jne 1f\n"
        "movq $1, 184(%%rax)\n jmp 2f\n"
        "1: movq $0, 184(%%rax)\n"
        "2:\n"
        "mov $0x1f80, %%ecx\n push %%rcx\n ldmxcsr (%%rsp)\n pop %%rcx\n"
        "pop %%rsi\n pop %%r15\n pop %%r14\n pop %%r13\n pop %%r12\n pop %%rbp\n pop %%rbx\n"
        :
        :
        : "rax", "rcx", "rdx", "rdi", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2",
          "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12",
          "xmm13", "xmm14", "xmm15", "memory");
}

/* Resume somewhere else: the handler moves rip to resume_here */
extern char resume_here[];

static void redirect_handler(int sig, void *info, void *uc)
{
    u64 *mc = (u64 *)((char *)uc + UC_MCONTEXT);
    (void)sig; (void)info;
    mc[SC_RIP] = (u64)resume_here;
}

static void chld_handler(int sig, void *info, void *uc)
{
    (void)sig; (void)info; (void)uc;
    chld_count++;
}

/* --- A signal that arrives while user code runs without system calls --- */

#define SPIN_LIMIT 1500000000
/* [0..14] rax rbx rcx rdx rsi rdi rbp r8 r9 r10 r11 r12 r13 r14 r15 */
u64 agb[15], aga[15], axb[32], axa[32], amx[2], arsp[2];
volatile u64 async_flag, async_spin, async_rip, async_signo;
extern char async_loop[], async_loop_end[];

static void async_handler(int sig, void *info, void *uc)
{
    u64 *mc = (u64 *)((char *)uc + UC_MCONTEXT);

    async_signo = *(int *)info;
    async_rip = mc[SC_RIP];
    async_flag = 1;
    (void)sig;
    __asm__ volatile(
        "mov $-1, %%rax\n mov %%rax, %%rcx\n mov %%rax, %%rdx\n mov %%rax, %%rsi\n"
        "mov %%rax, %%rdi\n mov %%rax, %%r8\n mov %%rax, %%r9\n mov %%rax, %%r10\n"
        "mov %%rax, %%r11\n mov %%rax, %%rbx\n mov %%rax, %%r12\n mov %%rax, %%r13\n"
        "mov %%rax, %%r14\n mov %%rax, %%r15\n"
        "pcmpeqd %%xmm0, %%xmm0\n movdqa %%xmm0, %%xmm1\n movdqa %%xmm0, %%xmm2\n"
        "movdqa %%xmm0, %%xmm3\n movdqa %%xmm0, %%xmm4\n movdqa %%xmm0, %%xmm5\n"
        "movdqa %%xmm0, %%xmm6\n movdqa %%xmm0, %%xmm7\n movdqa %%xmm0, %%xmm8\n"
        "movdqa %%xmm0, %%xmm9\n movdqa %%xmm0, %%xmm10\n movdqa %%xmm0, %%xmm11\n"
        "movdqa %%xmm0, %%xmm12\n movdqa %%xmm0, %%xmm13\n movdqa %%xmm0, %%xmm14\n"
        "movdqa %%xmm0, %%xmm15\n"
        "sub $8, %%rsp\n stmxcsr (%%rsp)\n orl $0x6000, (%%rsp)\n ldmxcsr (%%rsp)\n add $8, %%rsp\n"
        ::: "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13",
            "r14", "r15", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
            "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15", "memory");
}

/* Load every register, spin on a memory flag (no register changes, no
 * system call) until the handler sets it, store every register */
__attribute__((noinline)) static void async_spin_test(void)
{
    __asm__ volatile(
        "push %%rbx\n push %%rbp\n push %%r12\n push %%r13\n push %%r14\n push %%r15\n"
        "mov %%rsp, arsp(%%rip)\n"
        "ldmxcsr amx(%%rip)\n"
        "lea axb(%%rip), %%rax\n"
        "movdqu 0(%%rax), %%xmm0\n movdqu 16(%%rax), %%xmm1\n movdqu 32(%%rax), %%xmm2\n"
        "movdqu 48(%%rax), %%xmm3\n movdqu 64(%%rax), %%xmm4\n movdqu 80(%%rax), %%xmm5\n"
        "movdqu 96(%%rax), %%xmm6\n movdqu 112(%%rax), %%xmm7\n movdqu 128(%%rax), %%xmm8\n"
        "movdqu 144(%%rax), %%xmm9\n movdqu 160(%%rax), %%xmm10\n movdqu 176(%%rax), %%xmm11\n"
        "movdqu 192(%%rax), %%xmm12\n movdqu 208(%%rax), %%xmm13\n movdqu 224(%%rax), %%xmm14\n"
        "movdqu 240(%%rax), %%xmm15\n"
        "lea agb(%%rip), %%rax\n"
        "mov 8(%%rax), %%rbx\n mov 16(%%rax), %%rcx\n mov 24(%%rax), %%rdx\n"
        "mov 32(%%rax), %%rsi\n mov 40(%%rax), %%rdi\n mov 48(%%rax), %%rbp\n"
        "mov 56(%%rax), %%r8\n mov 64(%%rax), %%r9\n mov 72(%%rax), %%r10\n"
        "mov 80(%%rax), %%r11\n mov 88(%%rax), %%r12\n mov 96(%%rax), %%r13\n"
        "mov 104(%%rax), %%r14\n mov 112(%%rax), %%r15\n mov 0(%%rax), %%rax\n"
        ".globl async_loop\n"
        "async_loop:\n"
        "incq async_spin(%%rip)\n"
        "cmpq $" "1500000000" ", async_spin(%%rip)\n"
        "jae 9f\n"
        "cmpq $0, async_flag(%%rip)\n"
        "je async_loop\n"
        ".globl async_loop_end\n"
        "async_loop_end:\n"
        "9:\n"
        "mov %%rax, aga(%%rip)\n"
        "lea aga(%%rip), %%rax\n"
        "mov %%rbx, 8(%%rax)\n mov %%rcx, 16(%%rax)\n mov %%rdx, 24(%%rax)\n"
        "mov %%rsi, 32(%%rax)\n mov %%rdi, 40(%%rax)\n mov %%rbp, 48(%%rax)\n"
        "mov %%r8, 56(%%rax)\n mov %%r9, 64(%%rax)\n mov %%r10, 72(%%rax)\n"
        "mov %%r11, 80(%%rax)\n mov %%r12, 88(%%rax)\n mov %%r13, 96(%%rax)\n"
        "mov %%r14, 104(%%rax)\n mov %%r15, 112(%%rax)\n"
        "lea axa(%%rip), %%rax\n"
        "movdqu %%xmm0, 0(%%rax)\n movdqu %%xmm1, 16(%%rax)\n movdqu %%xmm2, 32(%%rax)\n"
        "movdqu %%xmm3, 48(%%rax)\n movdqu %%xmm4, 64(%%rax)\n movdqu %%xmm5, 80(%%rax)\n"
        "movdqu %%xmm6, 96(%%rax)\n movdqu %%xmm7, 112(%%rax)\n movdqu %%xmm8, 128(%%rax)\n"
        "movdqu %%xmm9, 144(%%rax)\n movdqu %%xmm10, 160(%%rax)\n movdqu %%xmm11, 176(%%rax)\n"
        "movdqu %%xmm12, 192(%%rax)\n movdqu %%xmm13, 208(%%rax)\n movdqu %%xmm14, 224(%%rax)\n"
        "movdqu %%xmm15, 240(%%rax)\n"
        "stmxcsr amx+8(%%rip)\n"
        "mov %%rsp, arsp+8(%%rip)\n"
        "movl $0x1f80, -8(%%rsp)\n ldmxcsr -8(%%rsp)\n"
        "pop %%r15\n pop %%r14\n pop %%r13\n pop %%r12\n pop %%rbp\n pop %%rbx\n"
        :
        :
        : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "xmm0", "xmm1",
          "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11",
          "xmm12", "xmm13", "xmm14", "xmm15", "memory");
}

static void async_test(void)
{
    static const char *gnames[15] = {
        "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "r8", "r9", "r10", "r11",
        "r12", "r13", "r14", "r15" };
    i64 child, r;
    int i, status = 0, gbad = 0, xbad = 0;

    for (i = 0; i < 15; i++) agb[i] = 0x1000000000000001ULL * (u64)(i + 3) + (u64)i;
    for (i = 0; i < 32; i++) axb[i] = 0x0202020202020202ULL * (u64)(i + 1) + 7;
    amx[0] = 0x1f80 | 0x0040;   /* default plus DAZ */
    set_handler(SIGUSR1, (void *)async_handler);

    child = sc(SYS_fork, 0, 0, 0, 0);
    if (child == 0)
    {
        u64 ts[2] = { 0, 100000000 };
        sc(SYS_nanosleep, (i64)ts, 0, 0, 0);
        sc(SYS_kill, sc(SYS_getppid, 0, 0, 0, 0), SIGUSR1, 0, 0);
        sc(SYS_exit_group, 0, 0, 0, 0);
    }
    async_spin_test();
    do { r = sc(SYS_wait4, child, (i64)&status, 0, 0); } while (r == -4);

    check("async: handler ran during the loop", async_flag == 1 && async_spin < SPIN_LIMIT,
          (i64)async_spin);
    check("async: si_signo", async_signo == SIGUSR1, (i64)async_signo);
    check("async: uc rip inside the loop",
          async_rip >= (u64)async_loop && async_rip <= (u64)async_loop_end, (i64)async_rip);
    for (i = 0; i < 15; i++)
    {
        if (aga[i] != agb[i])
        {
            char name[40] = "async: kept ";
            u64 n = 12, j = 0;
            while (gnames[i][j]) name[n++] = gnames[i][j++];
            name[n] = 0;
            check(name, 0, (i64)aga[i]);
            gbad++;
        }
    }
    check("async: kept all 15 general registers", gbad == 0, gbad);
    for (i = 0; i < 32; i++) if (axa[i] != axb[i]) xbad++;
    check("async: kept xmm0-xmm15 (all 128 bits)", xbad == 0, xbad);
    check("async: kept mxcsr", (amx[1] & 0xffff) == 0x1fc0, (i64)(amx[1] & 0xffff));
    check("async: kept rsp", arsp[0] == arsp[1], (i64)(arsp[1] - arsp[0]));
}

/* --- Faults: the handler records what it got and skips the instruction --- */

#define SIGILL      4
#define SIGFPE      8
#define SIGSEGV     11
#define SC_ERR      19
#define SC_TRAPNO   20
#define SC_CR2      22

volatile u64 f_signo, f_code, f_addr, f_trapno, f_err, f_cr2, f_rip, f_count;
u64 fault_at, fault_resume;

static void fault_handler(int sig, void *info, void *uc)
{
    u64 *mc = (u64 *)((char *)uc + UC_MCONTEXT);

    f_signo = (u64)sig;
    f_code = (u64)*(int *)((char *)info + 8);
    f_addr = *(u64 *)((char *)info + 16);
    f_trapno = mc[SC_TRAPNO];
    f_err = mc[SC_ERR];
    f_cr2 = mc[SC_CR2];
    f_rip = mc[SC_RIP];
    f_count++;
    mc[SC_RIP] = fault_resume;
}

static void fault_test(void)
{
    set_handler(SIGSEGV, (void *)fault_handler);
    set_handler(SIGFPE, (void *)fault_handler);
    set_handler(SIGILL, (void *)fault_handler);

    /* read of an unmapped address */
    f_count = 0;
    __asm__ volatile("lea 0f(%%rip), %%rax\n mov %%rax, fault_at(%%rip)\n"
                     "lea 1f(%%rip), %%rax\n mov %%rax, fault_resume(%%rip)\n"
                     "0: movl 0x10, %%eax\n"
                     "1:\n" ::: "rax", "memory");
    check("segv: handler ran, resumed after", f_count == 1, (i64)f_count);
    check("segv: si_signo", f_signo == SIGSEGV, (i64)f_signo);
    check("segv: si_code SEGV_MAPERR", f_code == 1, (i64)f_code);
    check("segv: si_addr", f_addr == 0x10, (i64)f_addr);
    check("segv: trapno 14", f_trapno == 14, (i64)f_trapno);
    check("segv: err user read not present", f_err == 4, (i64)f_err);
    check("segv: cr2", f_cr2 == 0x10, (i64)f_cr2);
    check("segv: rip is the instruction", f_rip == fault_at, (i64)f_rip);

    /* write to a read-only page (the code) */
    f_count = 0;
    __asm__ volatile("lea 0f(%%rip), %%rax\n mov %%rax, fault_at(%%rip)\n"
                     "lea 1f(%%rip), %%rax\n mov %%rax, fault_resume(%%rip)\n"
                     "lea fault_handler(%%rip), %%rcx\n"
                     "0: movb $0, (%%rcx)\n"
                     "1:\n" ::: "rax", "rcx", "memory");
    check("segv write: handler ran", f_count == 1, (i64)f_count);
    check("segv write: si_code SEGV_ACCERR", f_code == 2, (i64)f_code);
    check("segv write: si_addr", f_addr == (u64)fault_handler, (i64)f_addr);
    check("segv write: err user write present", f_err == 7, (i64)f_err);

    /* integer division by zero */
    f_count = 0;
    __asm__ volatile("lea 0f(%%rip), %%rax\n mov %%rax, fault_at(%%rip)\n"
                     "lea 1f(%%rip), %%rax\n mov %%rax, fault_resume(%%rip)\n"
                     "xor %%ecx, %%ecx\n mov $1, %%eax\n cdq\n"
                     "0: idiv %%ecx\n"
                     "1:\n" ::: "rax", "rcx", "rdx", "memory");
    check("fpe: handler ran", f_count == 1, (i64)f_count);
    check("fpe: si_signo", f_signo == SIGFPE, (i64)f_signo);
    check("fpe: si_code FPE_INTDIV", f_code == 1, (i64)f_code);
    check("fpe: si_addr is the instruction", f_addr == fault_at, (i64)f_addr);
    check("fpe: trapno 0", f_trapno == 0, (i64)f_trapno);

    /* undefined instruction */
    f_count = 0;
    __asm__ volatile("lea 0f(%%rip), %%rax\n mov %%rax, fault_at(%%rip)\n"
                     "lea 1f(%%rip), %%rax\n mov %%rax, fault_resume(%%rip)\n"
                     "0: ud2\n"
                     "1:\n" ::: "rax", "memory");
    check("ill: handler ran", f_count == 1, (i64)f_count);
    check("ill: si_signo", f_signo == SIGILL, (i64)f_signo);
    check("ill: si_code ILL_ILLOPN", f_code == 2, (i64)f_code);
    check("ill: si_addr is the instruction", f_addr == fault_at, (i64)f_addr);
    check("ill: trapno 6", f_trapno == 6, (i64)f_trapno);
}

/* --- Who sent it: si_code, si_pid, si_uid, si_status --- */

static volatile i64 s_signo, s_code, s_pid, s_uid, s_status, s_count;

static void sender_handler(int sig, void *info, void *uc)
{
    (void)uc;
    s_signo = sig;
    s_code = *(int *)((char *)info + 8);
    s_pid = *(int *)((char *)info + 16);
    s_uid = *(unsigned *)((char *)info + 20);
    s_status = *(int *)((char *)info + 24);
    s_count++;
}

static void wait_for_signal(void)
{
    int i;
    u64 ts[2] = { 0, 10000000 };
    for (i = 0; i < 300 && s_count == 0; i++)
        sc(SYS_nanosleep, (i64)ts, 0, 0, 0);
}

static void sender_test(void)
{
    i64 self = sc(SYS_getpid, 0, 0, 0, 0), uid = sc(SYS_getuid, 0, 0, 0, 0);
    i64 child, r;
    int status;

    set_handler(SIGUSR2, (void *)sender_handler);
    set_handler(SIGCHLD, (void *)sender_handler);

    /* kill from another process */
    s_count = 0;
    child = sc(SYS_fork, 0, 0, 0, 0);
    if (child == 0)
    {
        sc(SYS_kill, sc(SYS_getppid, 0, 0, 0, 0), SIGUSR2, 0, 0);
        u64 ts[2] = { 0, 200000000 };
        sc(SYS_nanosleep, (i64)ts, 0, 0, 0);
        sc(SYS_exit_group, 3, 0, 0, 0);
    }
    wait_for_signal();
    check("kill: si_code SI_USER", s_signo == SIGUSR2 && s_code == 0, s_code);
    check("kill: si_pid is the sender", s_pid == child, s_pid);
    check("kill: si_uid is the sender's uid", s_uid == uid, s_uid);

    /* SIGCHLD when that child exits with 3 */
    s_count = 0;
    wait_for_signal();
    check("SIGCHLD: si_code CLD_EXITED", s_signo == SIGCHLD && s_code == 1, s_code);
    check("SIGCHLD: si_pid is the child", s_pid == child, s_pid);
    check("SIGCHLD: si_status is the exit code", s_status == 3, s_status);
    do { r = sc(SYS_wait4, child, (i64)&status, 0, 0); } while (r == -4);

    /* SIGCHLD when a child is killed by SIGTERM */
    s_count = 0;
    child = sc(SYS_fork, 0, 0, 0, 0);
    if (child == 0)
    {
        u64 ts[2] = { 5, 0 };
        sc(SYS_nanosleep, (i64)ts, 0, 0, 0);
        sc(SYS_exit_group, 0, 0, 0, 0);
    }
    {
        u64 ts[2] = { 0, 50000000 };
        sc(SYS_nanosleep, (i64)ts, 0, 0, 0);
    }
    sc(SYS_kill, child, 15, 0, 0);
    wait_for_signal();
    check("SIGCHLD: si_code CLD_KILLED", s_signo == SIGCHLD && s_code == 2, s_code);
    check("SIGCHLD: si_status is the signal", s_status == 15, s_status);
    do { r = sc(SYS_wait4, child, (i64)&status, 0, 0); } while (r == -4);

    /* tgkill to ourselves */
    s_count = 0;
    sc(SYS_tgkill, self, sc(SYS_gettid, 0, 0, 0, 0), SIGUSR2, 0);
    check("tgkill: si_code SI_TKILL", s_count == 1 && s_code == -6, s_code);
    check("tgkill: si_pid is us", s_pid == self, s_pid);
}

static int main_c(void)
{
    static const char *names[22] = {
        "rbx", "r12", "r13", "r14", "r15", "rbp",
        "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
        "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15" };
    i64 pid = sc(SYS_getpid, 0, 0, 0, 0);
    int i, status = 0;

    set_handler(SIGUSR1, (void *)handler);
    registers_round_trip();

    check("handler ran once", seen_count == 1, seen_count);
    check("siginfo si_signo", seen_signo == SIGUSR1, seen_signo);
    check("frame aligned as after a call", seen_stack_align == 0, (i64)seen_stack_align);
    check("uc_mcontext.rip is user code", seen_rip > 0x400000 && seen_rip < 0x800000, (i64)seen_rip);
    check("uc_mcontext.rsp is the stack", seen_rsp > 0x10000, (i64)seen_rsp);
    check("uc_mcontext.fpstate set", seen_fpstate != 0, (i64)seen_fpstate);
    check("uc_sigmask is the old mask", seen_mask == 0, (i64)seen_mask);
    for (i = 0; i < 22; i++)
    {
        char name[40] = "kept ";
        u64 n = 5, j = 0;
        while (names[i][j]) name[n++] = names[i][j++];
        name[n] = 0;
        check(name, after[i] == before[i], (i64)after[i]);
    }
    check("kept mxcsr", (after[22] & 0xffff) == 0x1fc0, (i64)(after[22] & 0xffff));
    check("kept rdx r8 r9 r10", after[23] == 1, (i64)after[23]);

    /* A handler that changes where the program goes on: the code right after
     * the kill gives 1, the code at resume_here gives 2 */
    set_handler(SIGUSR2, (void *)redirect_handler);
    {
        i64 which;

        __asm__ volatile("mov $62, %%eax\n mov %[pid], %%rdi\n mov $12, %%esi\n syscall\n"
                         "mov $1, %%eax\n jmp 2f\n"
                         ".globl resume_here\n"
                         "resume_here:\n"
                         "mov $2, %%eax\n"
                         "2:\n"
                         : "=a"(which) : [pid] "r"(pid) : "rcx", "rdi", "rsi", "r11", "memory");
        check("resume where uc_mcontext.rip points", which == 2, which);
    }

    /* SIGCHLD runs the handler while the parent waits */
    set_handler(SIGCHLD, (void *)chld_handler);
    if (sc(SYS_fork, 0, 0, 0, 0) == 0)
    {
        u64 ts[2] = { 0, 50000000 };
        sc(SYS_nanosleep, (i64)ts, 0, 0, 0);
        sc(SYS_exit_group, 3, 0, 0, 0);
    }
    {
        i64 r;
        do { r = sc(SYS_wait4, -1, (i64)&status, 0, 0); } while (r == -4);
        check("wait4 status after SIGCHLD", r > 0 && ((status >> 8) & 0xff) == 3, status);
    }
    check("SIGCHLD handler ran", chld_count == 1, chld_count);

    async_test();
    fault_test();
    sender_test();

    out("L4 DONE ");
    out_num(failures);
    out("\n");
    return failures;
}

__attribute__((used)) static void start_c(void)
{
    sc(SYS_exit_group, main_c(), 0, 0, 0);
}

__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xor %ebp, %ebp\n"
        "    and $-16, %rsp\n"
        "    call start_c\n"
        "    hlt\n");
