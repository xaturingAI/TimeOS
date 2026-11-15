/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l5_threads.c
 * PURPOSE:     Freestanding Linux x86-64 test of threads and futex (no libc)
 *
 * Threads are made with clone() using the flags glibc and musl use for
 * pthread_create, and joined through CLONE_CHILD_CLEARTID and futex, as
 * pthread_join does. Checks:
 *   - thread ids: clone's result, the parent tid word, gettid in the thread,
 *     getpid shared, gettid == getpid in the first thread;
 *   - TLS: each thread has its own FS base (the one clone gave it);
 *   - futex: WAIT (value changed, timeout), WAKE counts, a mutex under
 *     contention from four threads, CMP_REQUEUE, WAKE_OP, WAIT_BITSET with
 *     an absolute deadline;
 *   - signals: tgkill reaches the named thread; a process-directed signal is
 *     taken by the thread that does not block it; masks are per thread and
 *     a new thread starts with its creator's mask;
 *   - exit_group from a thread ends the process with its status;
 *   - fork in a threaded process: the child has one thread.
 *
 * Prints "L5 PASS <name>" or "L5 FAIL <name> <value>" per check, then
 * "L5 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l5threads.exe l5_threads.c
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

/* Linux x86-64 system call numbers (arch/x86/entry/syscalls/syscall_64.tbl) */
#define SYS_write           1
#define SYS_mmap            9
#define SYS_rt_sigaction    13
#define SYS_rt_sigprocmask  14
#define SYS_sched_yield     24
#define SYS_nanosleep       35
#define SYS_getpid          39
#define SYS_clone           56
#define SYS_fork            57
#define SYS_exit            60
#define SYS_wait4           61
#define SYS_kill            62
#define SYS_arch_prctl      158
#define SYS_gettid          186
#define SYS_futex           202
#define SYS_clock_gettime   228
#define SYS_exit_group      231
#define SYS_tgkill          234

/* include/uapi/linux/sched.h */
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

/* include/uapi/linux/futex.h */
#define FUTEX_WAIT          0
#define FUTEX_WAKE          1
#define FUTEX_REQUEUE       3
#define FUTEX_CMP_REQUEUE   4
#define FUTEX_WAKE_OP       5
#define FUTEX_WAIT_BITSET   9
#define FUTEX_PRIVATE       128
#define FUTEX_OP_SET        0
#define FUTEX_OP_CMP_EQ     0
#define FUTEX_OP(op, oparg, cmp, cmparg) \
    ((((op) & 0xf) << 28) | (((cmp) & 0xf) << 24) | (((oparg) & 0xfff) << 12) | ((cmparg) & 0xfff))

#define SIGUSR1     10
#define SIGUSR2     12
#define SA_RESTORER 0x04000000
#define SA_SIGINFO  0x00000004

#define EAGAIN      11
#define EINTR       4
#define ETIMEDOUT   110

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
    out(ok ? "L5 PASS " : "L5 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static i64 futex(volatile u32 *addr, int op, u32 val, const void *ts, volatile u32 *addr2, u32 val3)
{
    return sc6(SYS_futex, (i64)addr, op, val, (i64)ts, (i64)addr2, val3);
}

static void sleep_ms(i64 ms)
{
    i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 };
    sc(SYS_nanosleep, (i64)ts, 0, 0, 0);
}

static i64 gettid(void) { return sc(SYS_gettid, 0, 0, 0, 0); }
static i64 getpid(void) { return sc(SYS_getpid, 0, 0, 0, 0); }

/* --- threads --------------------------------------------------------------- */

/* raw_clone(flags, stack, ptid, ctid, tls): the child pops fn and arg from
 * its new stack, calls fn(arg) and ends with exit(0) */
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

/* The TLS block a thread's FS base points at; its first word points at itself */
struct tls { struct tls *self; i64 tid; i64 pad[6]; };

struct thread
{
    volatile u32 tid;       /* CLONE_PARENT_SETTID, cleared at exit (CHILD_CLEARTID) */
    i64 clone_result;
    struct tls tls;
    void (*fn)(struct thread *);
    volatile i64 seen_tid, seen_pid;
    volatile u64 seen_fs;
    volatile u32 go;
};

static void *alloc_stack(u64 size)
{
    /* PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS */
    i64 p = sc6(SYS_mmap, 0, (i64)size, 3, 0x22, -1, 0);
    return p < 0 ? 0 : (void *)p;
}

static void start_thread(struct thread *t, void (*fn)(struct thread *))
{
    u64 size = 65536;
    char *stack = alloc_stack(size);
    u64 *top = (u64 *)(stack + size) - 2;

    t->fn = fn;
    t->tls.self = &t->tls;
    top[0] = (u64)fn;
    top[1] = (u64)t;
    t->clone_result = raw_clone(THREAD_FLAGS, top, &t->tid, &t->tid, &t->tls);
}

/* pthread_join: wait until the kernel clears the tid word */
static void join_thread(struct thread *t)
{
    u32 v;
    while ((v = t->tid) != 0)
        futex(&t->tid, FUTEX_WAIT, v, 0, 0, 0);
}

static u64 read_fs0(void)
{
    u64 v;
    __asm__ volatile("mov %%fs:0, %0" : "=r"(v));
    return v;
}

static void ids_thread(struct thread *t)
{
    t->seen_tid = gettid();
    t->seen_pid = getpid();
    t->seen_fs = read_fs0();
}

/* --- a futex mutex (three states: 0 free, 1 locked, 2 locked with waiters) - */

static volatile u32 mutex;
static volatile i64 counter;

static void lock(volatile u32 *m)
{
    u32 c = 0;
    if (__atomic_compare_exchange_n(m, &c, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
    if (c != 2)
        c = __atomic_exchange_n(m, 2, __ATOMIC_ACQUIRE);
    while (c != 0)
    {
        futex(m, FUTEX_WAIT | FUTEX_PRIVATE, 2, 0, 0, 0);
        c = __atomic_exchange_n(m, 2, __ATOMIC_ACQUIRE);
    }
}

static void unlock(volatile u32 *m)
{
    if (__atomic_fetch_sub(m, 1, __ATOMIC_RELEASE) != 1)
    {
        __atomic_store_n(m, 0, __ATOMIC_RELEASE);
        futex(m, FUTEX_WAKE | FUTEX_PRIVATE, 1, 0, 0, 0);
    }
}

static void counter_thread(struct thread *t)
{
    int i;
    (void)t;
    for (i = 0; i < 20000; i++)
    {
        lock(&mutex);
        counter = counter + 1;
        if ((i & 1023) == 0) sc(SYS_sched_yield, 0, 0, 0, 0);
        unlock(&mutex);
    }
}

/* --- waiters for WAKE, REQUEUE and WAKE_OP --------------------------------- */

static volatile u32 word_a, word_b, waiting;
static volatile i64 wait_results[4];

static void wait_a_thread(struct thread *t)
{
    i64 r;
    __atomic_fetch_add(&waiting, 1, __ATOMIC_SEQ_CST);
    r = futex(&word_a, FUTEX_WAIT | FUTEX_PRIVATE, 0, 0, 0, 0);
    t->seen_tid = r;
}

/* wake until `want` waiters were woken (they may not be asleep yet) */
static i64 wake_all(volatile u32 *w, i64 want)
{
    i64 woken = 0, tries;
    for (tries = 0; tries < 2000 && woken < want; tries++)
    {
        i64 r = futex(w, FUTEX_WAKE | FUTEX_PRIVATE, (u32)(want - woken), 0, 0, 0);
        if (r > 0) woken += r; else sleep_ms(1);
    }
    return woken;
}

/* --- signals -------------------------------------------------------------- */

struct ksigaction { void *handler; u64 flags; void *restorer; u64 mask; };

__asm__(".text\n"
        "restore_rt:\n"
        "    mov $15, %eax\n"
        "    syscall\n"
        "    hlt\n");
extern void restore_rt(void);

static void set_handler(int sig, void *handler)
{
    struct ksigaction act = { handler, SA_RESTORER | SA_SIGINFO, (void *)restore_rt, 0 };
    sc(SYS_rt_sigaction, sig, (i64)&act, 0, 8);
}

static volatile i64 handler_tid;
static volatile u32 sig_flag;

static void record_handler(int sig, void *info, void *uc)
{
    (void)sig; (void)info; (void)uc;
    handler_tid = gettid();
    __atomic_store_n(&sig_flag, 1, __ATOMIC_SEQ_CST);
    futex(&sig_flag, FUTEX_WAKE | FUTEX_PRIVATE, 10, 0, 0, 0);
}

/* waits (bounded) for sig_flag; records its own mask as seen by the kernel */
static volatile u64 thread_mask_seen;

static void signal_wait_thread(struct thread *t)
{
    int i;
    i64 ts[2] = { 0, 20000000 };
    t->seen_tid = gettid();
    __atomic_store_n(&t->go, 1, __ATOMIC_SEQ_CST);
    for (i = 0; i < 250 && !sig_flag; i++)
        futex(&sig_flag, FUTEX_WAIT | FUTEX_PRIVATE, 0, ts, 0, 0);
}

static void block_usr1_thread(struct thread *t)
{
    u64 set = 1ULL << (SIGUSR1 - 1), old = 0;
    sc(SYS_rt_sigprocmask, 0 /* SIG_BLOCK */, (i64)&set, 0, 8);
    sc(SYS_rt_sigprocmask, 0, 0, (i64)&old, 8);
    thread_mask_seen = old;
    (void)t;
}

static void exit_group_thread(struct thread *t)
{
    (void)t;
    sleep_ms(20);
    sc(SYS_exit_group, 7, 0, 0, 0);
}

static void sleeper_thread(struct thread *t)
{
    int i;
    i64 ts[2] = { 0, 20000000 };
    for (i = 0; i < 250 && !t->go; i++)
        futex(&t->go, FUTEX_WAIT | FUTEX_PRIVATE, 0, ts, 0, 0);
}

static struct tls main_tls;
static struct thread th[8];

static int main_c(void)
{
    i64 pid = getpid(), r;
    int i, status;

    main_tls.self = &main_tls;
    sc(SYS_arch_prctl, 0x1002 /* ARCH_SET_FS */, (i64)&main_tls, 0, 0);
    check("main thread: gettid == getpid", gettid() == pid, gettid());

    /* ids and TLS */
    start_thread(&th[0], ids_thread);
    join_thread(&th[0]);
    check("clone returns a thread id", th[0].clone_result > 0, th[0].clone_result);
    check("thread: gettid is clone's result", th[0].seen_tid == th[0].clone_result, th[0].seen_tid);
    check("thread: gettid differs from getpid", th[0].seen_tid != pid, th[0].seen_tid);
    check("thread: getpid is the process", th[0].seen_pid == pid, th[0].seen_pid);
    check("thread: own FS base (TLS)", th[0].seen_fs == (u64)&th[0].tls, (i64)th[0].seen_fs);
    check("join: tid word cleared at exit", th[0].tid == 0, th[0].tid);
    check("main: FS base kept", read_fs0() == (u64)&main_tls, (i64)read_fs0());

    /* futex basics */
    word_a = 5;
    r = futex(&word_a, FUTEX_WAIT | FUTEX_PRIVATE, 4, 0, 0, 0);
    check("futex WAIT on a changed value: -EAGAIN", r == -EAGAIN, r);
    {
        i64 ts[2] = { 0, 30000000 };
        r = futex(&word_a, FUTEX_WAIT | FUTEX_PRIVATE, 5, ts, 0, 0);
        check("futex WAIT timeout: -ETIMEDOUT", r == -ETIMEDOUT, r);
    }
    r = futex(&word_a, FUTEX_WAKE | FUTEX_PRIVATE, 10, 0, 0, 0);
    check("futex WAKE with no waiters: 0", r == 0, r);

    /* WAIT_BITSET with an absolute CLOCK_MONOTONIC deadline 40 ms ahead */
    {
        i64 now[2], later[2], dl[2];
        sc(SYS_clock_gettime, 1, (i64)now, 0, 0);
        dl[0] = now[0]; dl[1] = now[1] + 40000000;
        if (dl[1] >= 1000000000) { dl[0]++; dl[1] -= 1000000000; }
        r = futex(&word_a, FUTEX_WAIT_BITSET | FUTEX_PRIVATE, 5, dl, 0, 0xffffffff);
        sc(SYS_clock_gettime, 1, (i64)later, 0, 0);
        check("futex WAIT_BITSET absolute deadline: -ETIMEDOUT", r == -ETIMEDOUT, r);
        check("futex WAIT_BITSET waited until the deadline",
              later[0] > dl[0] || (later[0] == dl[0] && later[1] >= dl[1]), later[1]);
    }

    /* WAKE wakes a waiting thread, which sees 0 */
    word_a = 0; waiting = 0;
    start_thread(&th[1], wait_a_thread);
    r = wake_all(&word_a, 1);
    join_thread(&th[1]);
    check("futex WAKE woke the waiter", r == 1, r);
    check("futex WAIT returned 0 when woken", th[1].seen_tid == 0, th[1].seen_tid);

    /* mutex under contention */
    counter = 0; mutex = 0;
    for (i = 2; i < 6; i++) start_thread(&th[i], counter_thread);
    for (i = 2; i < 6; i++) join_thread(&th[i]);
    check("futex mutex: 4 threads x 20000 increments", counter == 80000, counter);

    /* CMP_REQUEUE: two waiters on A move to B, then B is woken */
    word_a = 0; word_b = 0; waiting = 0;
    start_thread(&th[1], wait_a_thread);
    start_thread(&th[2], wait_a_thread);
    while (waiting < 2) sleep_ms(1);
    sleep_ms(30);   /* both are asleep in the kernel by now */
    r = futex(&word_a, FUTEX_CMP_REQUEUE | FUTEX_PRIVATE, 0, (void *)2, &word_b, 1);
    check("futex CMP_REQUEUE value mismatch: -EAGAIN", r == -EAGAIN, r);
    r = futex(&word_a, FUTEX_CMP_REQUEUE | FUTEX_PRIVATE, 0, (void *)2, &word_b, 0);
    check("futex CMP_REQUEUE moved 2", r == 2, r);
    r = futex(&word_a, FUTEX_WAKE | FUTEX_PRIVATE, 10, 0, 0, 0);
    check("futex nobody left on A", r == 0, r);
    r = wake_all(&word_b, 2);
    join_thread(&th[1]);
    join_thread(&th[2]);
    check("futex woke 2 on B", r == 2, r);

    /* WAKE_OP: wake A, set B to 1, and wake B too if B was 0 */
    word_a = 0; word_b = 0; waiting = 0;
    start_thread(&th[1], wait_a_thread);
    while (waiting < 1) sleep_ms(1);
    sleep_ms(30);
    r = futex(&word_a, FUTEX_WAKE_OP | FUTEX_PRIVATE, 1, (void *)1, &word_b,
              FUTEX_OP(FUTEX_OP_SET, 1, FUTEX_OP_CMP_EQ, 0));
    join_thread(&th[1]);
    check("futex WAKE_OP woke 1", r == 1, r);
    check("futex WAKE_OP set the second word", word_b == 1, word_b);

    /* signals: tgkill to one thread */
    set_handler(SIGUSR1, (void *)record_handler);
    set_handler(SIGUSR2, (void *)record_handler);
    sig_flag = 0; handler_tid = 0; th[1].go = 0;
    start_thread(&th[1], signal_wait_thread);
    while (!th[1].go) sleep_ms(1);
    r = sc(SYS_tgkill, pid, th[1].seen_tid, SIGUSR1, 0);
    join_thread(&th[1]);
    check("tgkill: 0", r == 0, r);
    check("tgkill: the handler ran in that thread", handler_tid == th[1].seen_tid, handler_tid);

    /* process-directed: main blocks SIGUSR2, so the worker must take it */
    {
        u64 set = 1ULL << (SIGUSR2 - 1), old = 0;
        sig_flag = 0; handler_tid = 0; th[1].go = 0;
        /* a new thread starts with its creator's mask: block after the start */
        start_thread(&th[1], signal_wait_thread);
        while (!th[1].go) sleep_ms(1);
        sc(SYS_rt_sigprocmask, 0, (i64)&set, 0, 8);
        sc(SYS_kill, pid, SIGUSR2, 0, 0);
        join_thread(&th[1]);
        check("kill: taken by the thread that does not block it",
              handler_tid == th[1].seen_tid, handler_tid);
        sc(SYS_rt_sigprocmask, 1 /* SIG_UNBLOCK */, (i64)&set, (i64)&old, 8);
        check("main mask still had SIGUSR2 blocked", old == set, (i64)old);
    }

    /* masks are per thread */
    {
        u64 old = 0;
        thread_mask_seen = 0;
        start_thread(&th[1], block_usr1_thread);
        join_thread(&th[1]);
        sc(SYS_rt_sigprocmask, 0, 0, (i64)&old, 8);
        check("thread blocked SIGUSR1 in its own mask", thread_mask_seen == (1ULL << (SIGUSR1 - 1)),
              (i64)thread_mask_seen);
        check("main mask unchanged", old == 0, (i64)old);
    }

    /* exit_group from a thread ends the whole process */
    if (sc(SYS_fork, 0, 0, 0, 0) == 0)
    {
        start_thread(&th[6], exit_group_thread);
        sleep_ms(3000);
        sc(SYS_exit_group, 99, 0, 0, 0);
    }
    status = 0;
    do { r = sc(SYS_wait4, -1, (i64)&status, 0, 0); } while (r == -EINTR);
    check("exit_group in a thread: process status 7", ((status >> 8) & 0xff) == 7, status);

    /* fork while another thread exists: the child has only the caller */
    th[7].go = 0;
    start_thread(&th[7], sleeper_thread);
    if (sc(SYS_fork, 0, 0, 0, 0) == 0)
    {
        sc(SYS_exit_group, gettid() == getpid() ? 0 : 1, 0, 0, 0);
    }
    status = 0;
    do { r = sc(SYS_wait4, -1, (i64)&status, 0, 0); } while (r == -EINTR);
    check("fork in a threaded process: child gettid == getpid", status == 0, status);
    th[7].go = 1;
    futex(&th[7].go, FUTEX_WAKE | FUTEX_PRIVATE, 1, 0, 0, 0);
    join_thread(&th[7]);
    check("sleeper joined", th[7].tid == 0, th[7].tid);

    out("L5 DONE ");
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
