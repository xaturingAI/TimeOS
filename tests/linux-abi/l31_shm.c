/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l31_shm.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of System V shared
 *              memory: shmget (private and keyed, EEXIST, ENOENT, EINVAL),
 *              shmat (sharing with a forked child both ways, two
 *              attachments in one process, SHM_RDONLY faults on write,
 *              alignment), shmdt, shmctl IPC_STAT (size, attachments,
 *              creator, mode) and IPC_RMID with attachments left.
 *
 * Prints "L31 PASS <name>" or "L31 FAIL <name> <value>", then
 * "L31 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l31shm.exe l31_shm.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;

static i64 sc(i64 n, i64 a, i64 b, i64 c)
{
    i64 ret;
    register i64 r10 __asm__("r10") = 0;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
    return ret;
}

#define SYS_write       1
#define SYS_shmget      29
#define SYS_shmat       30
#define SYS_shmctl      31
#define SYS_getpid      39
#define SYS_fork        57
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_shmdt       67
#define SYS_exit_group  231
#define IPC_PRIVATE     0
#define IPC_CREAT       01000
#define IPC_EXCL        02000
#define IPC_RMID        0
#define IPC_STAT        2
#define SHM_RDONLY      010000
#define SHM_DEST        01000

static char line[256];
static unsigned long line_len;
static void out(const char *s)
{
    while (*s)
    {
        if (line_len < sizeof(line) - 1) line[line_len++] = *s;
        if (*s++ == '\n') { sc(SYS_write, 1, (i64)line, (i64)line_len); line_len = 0; }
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
    out(ok ? "L31 PASS " : "L31 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

/* struct shmid64_ds (x86-64) */
struct ds {
    u32 key, uid, gid, cuid, cgid, mode;
    unsigned short seq, pad2; u32 pad3; u64 unused1, unused2;
    u64 segsz; i64 atime, dtime, ctime; int cpid, lpid; u64 nattch, unused4, unused5;
};

static int wait_child(i64 pid) { int s = -1; sc(SYS_wait4, pid, (i64)&s, 0); return s; }

static void main_c(void)
{
    i64 id, id2, r, pid, me = sc(SYS_getpid, 0, 0, 0);
    volatile char *a, *b;
    struct ds ds;
    int s;
    i64 key = 0x4c330000 + (me & 0xffff);

    id = sc(SYS_shmget, IPC_PRIVATE, 8192, IPC_CREAT | 0600);
    check("shmget IPC_PRIVATE", id >= 0, id);
    a = (char *)sc(SYS_shmat, id, 0, 0);
    check("shmat", (i64)a > 0, (i64)a);
    a[0] = 'p';
    a[8191] = 'q';
    pid = sc(SYS_fork, 0, 0, 0);
    if (pid == 0)
    {
        int ok = a[0] == 'p' && a[8191] == 'q';
        a[1] = 'c';
        sc(SYS_exit, ok ? 0 : 1, 0, 0);
    }
    s = wait_child(pid);
    check("a forked child sees the segment", s == 0, s);
    check("and its write reaches the parent", a[1] == 'c', a[1]);
    b = (char *)sc(SYS_shmat, id, 0, 0);
    check("second attachment, same pages", (i64)b > 0 && b != a && b[0] == 'p' && b[1] == 'c', (i64)b);
    r = sc(SYS_shmctl, id, IPC_STAT, (i64)&ds);
    check("IPC_STAT", r == 0, r);
    check("shm_segsz", ds.segsz == 8192, (i64)ds.segsz);
    check("shm_nattch counts both", ds.nattch == 2, (i64)ds.nattch);
    check("shm_cpid", ds.cpid == (int)me, ds.cpid);
    check("mode", (ds.mode & 0777) == 0600, ds.mode);
    check("shmdt", sc(SYS_shmdt, (i64)b, 0, 0) == 0, 0);
    sc(SYS_shmctl, id, IPC_STAT, (i64)&ds);
    check("shm_nattch after shmdt", ds.nattch == 1, (i64)ds.nattch);
    r = sc(SYS_shmdt, (i64)b, 0, 0);
    check("shmdt of no attachment EINVAL", r == -22, r);

    pid = sc(SYS_fork, 0, 0, 0);
    if (pid == 0)
    {
        volatile char *ro = (char *)sc(SYS_shmat, id, 0, SHM_RDONLY);
        if ((i64)ro <= 0 || ro[0] != 'p') sc(SYS_exit, 2, 0, 0);
        ro[0] = 'x';        /* faults */
        sc(SYS_exit, 3, 0, 0);
    }
    s = wait_child(pid);
    check("SHM_RDONLY: a write faults (SIGSEGV)", (s & 0x7f) == 11, s);

    r = sc(SYS_shmctl, id, IPC_RMID, 0);
    check("IPC_RMID while attached", r == 0, r);
    r = sc(SYS_shmctl, id, IPC_STAT, (i64)&ds);
    check("still there, marked SHM_DEST", r == 0 && (ds.mode & SHM_DEST), ds.mode);
    check("the memory still works", a[0] == 'p', a[0]);
    sc(SYS_shmdt, (i64)a, 0, 0);
    r = sc(SYS_shmctl, id, IPC_STAT, (i64)&ds);
    check("gone with the last shmdt", r == -22, r);

    id2 = sc(SYS_shmget, key, 4096, IPC_CREAT | 0640);
    check("shmget with a key", id2 >= 0, id2);
    r = sc(SYS_shmget, key, 0, 0);
    check("the same key gives the same id", r == id2, r);
    r = sc(SYS_shmget, key, 4096, IPC_CREAT | IPC_EXCL | 0640);
    check("IPC_EXCL on an existing key EEXIST", r == -17, r);
    r = sc(SYS_shmget, key, 8192, 0);
    check("larger than the segment EINVAL", r == -22, r);
    sc(SYS_shmctl, id2, IPC_RMID, 0);
    r = sc(SYS_shmget, key, 4096, 0);
    check("removed: the key is gone (ENOENT)", r == -2, r);
    r = sc(SYS_shmat, 0x7ffffff0, 0, 0);
    check("shmat of no segment EINVAL", r == -22, r);
    id = sc(SYS_shmget, IPC_PRIVATE, 4096, 0600);
    r = sc(SYS_shmat, id, 0x10000001, 0);
    check("unaligned address without SHM_RND EINVAL", r == -22, r);
    sc(SYS_shmctl, id, IPC_RMID, 0);

    out("L31 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
