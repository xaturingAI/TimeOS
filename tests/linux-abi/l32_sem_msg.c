/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l32_sem_msg.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of System V
 *              semaphores (semget, semop all-or-nothing, IPC_NOWAIT, ERANGE,
 *              EFBIG, blocking and GETNCNT/GETZCNT, semtimedop timeout,
 *              SEM_UNDO at exit, GETPID, SETVAL/SETALL/GETALL, IPC_STAT,
 *              IPC_RMID waking a waiter with EIDRM) and message queues
 *              (msgget, msgsnd, msgrcv type rules, MSG_EXCEPT, E2BIG,
 *              MSG_NOERROR, ENOMSG, blocking receive, IPC_STAT counts, keys,
 *              IPC_RMID waking a waiter).
 *
 * Prints "L32 PASS <name>" or "L32 FAIL <name> <value>", then
 * "L32 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l32semmsg.exe l32_sem_msg.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned short u16;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = e;
    register i64 r9 __asm__("r9") = 0;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SYS_write       1
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_fork        57
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_semget      64
#define SYS_semop       65
#define SYS_semctl      66
#define SYS_msgget      68
#define SYS_msgsnd      69
#define SYS_msgrcv      70
#define SYS_msgctl      71
#define SYS_semtimedop  220
#define SYS_exit_group  231
#define IPC_PRIVATE     0
#define IPC_CREAT       01000
#define IPC_EXCL        02000
#define IPC_NOWAIT      04000
#define IPC_RMID        0
#define IPC_STAT        2
#define GETPID          11
#define GETVAL          12
#define GETALL          13
#define GETNCNT         14
#define GETZCNT         15
#define SETVAL          16
#define SETALL          17
#define SEM_UNDO        0x1000
#define MSG_NOERROR     010000
#define MSG_EXCEPT      020000

static char line[256];
static unsigned long line_len;
static void out(const char *s)
{
    while (*s)
    {
        if (line_len < sizeof(line) - 1) line[line_len++] = *s;
        if (*s++ == '\n') { sc(SYS_write, 1, (i64)line, (i64)line_len, 0, 0); line_len = 0; }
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
    out(ok ? "L32 PASS " : "L32 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static void sleep_ms(long ms) { i64 ts[2] = { 0, ms * 1000000 }; sc(SYS_nanosleep, (i64)ts, 0, 0, 0, 0); }
static int wait_child(i64 pid) { int s = -1; sc(SYS_wait4, pid, (i64)&s, 0, 0, 0); return s; }
#define EXITED(s, c) (((s) & 0x7f) == 0 && (((s) >> 8) & 0xff) == (c))

struct sembuf { u16 num; short op; short flg; };
static i64 semop1(i64 id, int num, int op, int flg)
{
    struct sembuf b = { (u16)num, (short)op, (short)flg };
    return sc(SYS_semop, id, (i64)&b, 1, 0, 0);
}

struct msg { long type; char text[16]; };

static void semaphores(void)
{
    i64 id, r, pid, me = sc(SYS_getpid, 0, 0, 0, 0, 0);
    u16 all[3] = { 5, 0, 2 }, got[3] = { 9, 9, 9 };
    struct sembuf two[2];
    i64 ts[2] = { 0, 100000000 };
    u64 ds[13];
    int s;

    id = sc(SYS_semget, IPC_PRIVATE, 3, IPC_CREAT | 0600, 0, 0);
    check("semget 3 semaphores", id >= 0, id);
    check("SETVAL", sc(SYS_semctl, id, 0, SETVAL, 1, 0) == 0, 0);
    check("GETVAL", sc(SYS_semctl, id, 0, GETVAL, 0, 0) == 1, 0);
    check("SETALL", sc(SYS_semctl, id, 0, SETALL, (i64)all, 0) == 0, 0);
    r = sc(SYS_semctl, id, 0, GETALL, (i64)got, 0);
    check("GETALL", r == 0 && got[0] == 5 && got[1] == 0 && got[2] == 2, got[0]);
    check("semop -2", semop1(id, 0, -2, 0) == 0 && sc(SYS_semctl, id, 0, GETVAL, 0, 0) == 3, 0);
    check("GETPID is the last operator", sc(SYS_semctl, id, 0, GETPID, 0, 0) == me, 0);
    r = semop1(id, 1, -1, IPC_NOWAIT);
    check("IPC_NOWAIT on 0: EAGAIN", r == -11, r);
    two[0] = (struct sembuf){ 0, -1, 0 };
    two[1] = (struct sembuf){ 1, -1, IPC_NOWAIT };
    r = sc(SYS_semop, id, (i64)two, 2, 0, 0);
    check("all or nothing: EAGAIN", r == -11, r);
    check("and the first one was not applied", sc(SYS_semctl, id, 0, GETVAL, 0, 0) == 3, 0);
    r = semop1(id, 0, 32767, 0);
    check("above SEMVMX: ERANGE", r == -34, r);
    r = semop1(id, 7, 1, 0);
    check("semaphore number out of range: EFBIG", r == -27, r);
    r = sc(SYS_semtimedop, id, (i64)&(struct sembuf){ 1, -1, 0 }, 1, (i64)ts, 0);
    check("semtimedop times out: EAGAIN", r == -11, r);

    pid = sc(SYS_fork, 0, 0, 0, 0, 0);
    if (pid == 0) sc(SYS_exit, semop1(id, 1, -1, 0) == 0 ? 0 : 1, 0, 0, 0, 0);
    sleep_ms(300);
    check("a waiter is counted (GETNCNT)", sc(SYS_semctl, id, 1, GETNCNT, 0, 0) == 1, 0);
    semop1(id, 1, 1, 0);
    s = wait_child(pid);
    check("semop +1 releases the waiter", EXITED(s, 0), s);

    pid = sc(SYS_fork, 0, 0, 0, 0, 0);
    if (pid == 0) sc(SYS_exit, semop1(id, 2, 0, 0) == 0 ? 0 : 1, 0, 0, 0, 0);
    sleep_ms(300);
    check("waiting for zero (GETZCNT)", sc(SYS_semctl, id, 2, GETZCNT, 0, 0) == 1, 0);
    semop1(id, 2, -2, 0);
    s = wait_child(pid);
    check("reaching zero releases it", EXITED(s, 0), s);

    pid = sc(SYS_fork, 0, 0, 0, 0, 0);
    if (pid == 0)
    {
        semop1(id, 0, 4, SEM_UNDO);
        sc(SYS_exit, sc(SYS_semctl, id, 0, GETVAL, 0, 0) == 7 ? 0 : 1, 0, 0, 0, 0);
    }
    s = wait_child(pid);
    check("SEM_UNDO: +4 inside the child", EXITED(s, 0), s);
    check("and undone when it exits", sc(SYS_semctl, id, 0, GETVAL, 0, 0) == 3, 0);

    r = sc(SYS_semctl, id, 0, IPC_STAT, (i64)ds, 0);
    check("IPC_STAT sem_nsems", r == 0 && ds[10] == 3, (i64)ds[10]);

    pid = sc(SYS_fork, 0, 0, 0, 0, 0);
    if (pid == 0) sc(SYS_exit, semop1(id, 1, -1, 0) == -43 ? 0 : 1, 0, 0, 0, 0);
    sleep_ms(300);
    check("IPC_RMID", sc(SYS_semctl, id, 0, IPC_RMID, 0, 0) == 0, 0);
    s = wait_child(pid);
    check("a waiter gets EIDRM", EXITED(s, 0), s);
    r = sc(SYS_semctl, id, 0, GETVAL, 0, 0);
    check("removed: EINVAL", r == -22, r);
}

static void queues(void)
{
    i64 id, r, pid, key = 0x4d320000 + (sc(SYS_getpid, 0, 0, 0, 0, 0) & 0xffff);
    struct msg m;
    u64 ds[15];
    int s;

    id = sc(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0600, 0, 0, 0);
    check("msgget", id >= 0, id);
    m.type = 2; m.text[0] = 'b';
    check("msgsnd type 2", sc(SYS_msgsnd, id, (i64)&m, 1, 0, 0) == 0, 0);
    m.type = 1; m.text[0] = 'a';
    sc(SYS_msgsnd, id, (i64)&m, 1, 0, 0);
    m.type = 3; m.text[0] = 'c'; m.text[1] = 'c'; m.text[2] = 'c';
    sc(SYS_msgsnd, id, (i64)&m, 3, 0, 0);
    r = sc(SYS_msgctl, id, IPC_STAT, (i64)ds, 0, 0);
    check("IPC_STAT msg_qnum and msg_cbytes", r == 0 && ds[10] == 3 && ds[9] == 5, (i64)ds[10]);
    r = sc(SYS_msgrcv, id, (i64)&m, sizeof(m.text), 0, 0);
    check("type 0: the first", r == 1 && m.type == 2 && m.text[0] == 'b', m.type);
    r = sc(SYS_msgrcv, id, (i64)&m, sizeof(m.text), -3, 0);
    check("type -3: the lowest type", r == 1 && m.type == 1, m.type);
    r = sc(SYS_msgrcv, id, (i64)&m, 1, 3, 0);
    check("too long: E2BIG", r == -7, r);
    r = sc(SYS_msgrcv, id, (i64)&m, 1, 3, MSG_NOERROR);
    check("MSG_NOERROR cuts it", r == 1 && m.type == 3, r);
    r = sc(SYS_msgrcv, id, (i64)&m, sizeof(m.text), 0, IPC_NOWAIT);
    check("empty with IPC_NOWAIT: ENOMSG", r == -42, r);
    m.type = 5; sc(SYS_msgsnd, id, (i64)&m, 1, 0, 0);
    m.type = 6; sc(SYS_msgsnd, id, (i64)&m, 1, 0, 0);
    r = sc(SYS_msgrcv, id, (i64)&m, sizeof(m.text), 5, MSG_EXCEPT);
    check("MSG_EXCEPT", r == 1 && m.type == 6, m.type);
    sc(SYS_msgrcv, id, (i64)&m, sizeof(m.text), 0, 0);
    m.type = 0;
    r = sc(SYS_msgsnd, id, (i64)&m, 1, 0, 0);
    check("type 0: EINVAL", r == -22, r);

    pid = sc(SYS_fork, 0, 0, 0, 0, 0);
    if (pid == 0)
    {
        struct msg c;
        r = sc(SYS_msgrcv, id, (i64)&c, sizeof(c.text), 9, 0);
        sc(SYS_exit, (r == 2 && c.text[0] == 'h') ? 0 : 1, 0, 0, 0, 0);
    }
    sleep_ms(300);
    m.type = 9; m.text[0] = 'h'; m.text[1] = 'i';
    sc(SYS_msgsnd, id, (i64)&m, 2, 0, 0);
    s = wait_child(pid);
    check("a blocked msgrcv gets the message", EXITED(s, 0), s);

    pid = sc(SYS_fork, 0, 0, 0, 0, 0);
    if (pid == 0)
    {
        struct msg c;
        sc(SYS_exit, sc(SYS_msgrcv, id, (i64)&c, sizeof(c.text), 0, 0) == -43 ? 0 : 1, 0, 0, 0, 0);
    }
    sleep_ms(300);
    check("IPC_RMID", sc(SYS_msgctl, id, IPC_RMID, 0, 0, 0) == 0, 0);
    s = wait_child(pid);
    check("a waiter gets EIDRM", EXITED(s, 0), s);

    id = sc(SYS_msgget, key, IPC_CREAT | 0600, 0, 0, 0);
    r = sc(SYS_msgget, key, 0, 0, 0, 0);
    check("the same key, the same queue", id >= 0 && r == id, r);
    r = sc(SYS_msgget, key, IPC_CREAT | IPC_EXCL, 0, 0, 0);
    check("IPC_EXCL: EEXIST", r == -17, r);
    sc(SYS_msgctl, id, IPC_RMID, 0, 0, 0);
    r = sc(SYS_msgget, key, 0, 0, 0, 0);
    check("removed key: ENOENT", r == -2, r);
}

static void main_c(void)
{
    semaphores();
    queues();
    out("L32 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
