/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l9_sys.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of getrandom,
 *              /dev/urandom, AT_RANDOM, statx, sendfile, mremap, rseq,
 *              getcpu and sched_{get,set}affinity, the vDSO, gettimeofday and
 *              time.
 *
 * "l9sys.exe" runs every check and prints "L9 PASS <name>" or
 * "L9 FAIL <name> <value>", then "L9 DONE <failures>".
 * "l9sys.exe atrandom" prints only "L9 ATRANDOM <32 hex digits>"; run.sh runs
 * it twice and checks the two differ.
 * The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l9sys.exe l9_sys.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
typedef unsigned char u8;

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
#define SYS_read            0
#define SYS_write           1
#define SYS_open            2
#define SYS_close           3
#define SYS_lseek           8
#define SYS_mmap            9
#define SYS_mprotect        10
#define SYS_munmap          11
#define SYS_rt_sigaction    13
#define SYS_pread64         17
#define SYS_pipe            22
#define SYS_mremap          25
#define SYS_nanosleep       35
#define SYS_getpid          39
#define SYS_sendfile        40
#define SYS_fork            57
#define SYS_exit            60
#define SYS_wait4           61
#define SYS_kill            62
#define SYS_unlink          87
#define SYS_symlink         88
#define SYS_getppid         110
#define SYS_sched_setaffinity 203
#define SYS_sched_getaffinity 204
#define SYS_exit_group      231
#define SYS_newfstatat      262
#define SYS_getcpu          309
#define SYS_getrandom       318
#define SYS_statx           332
#define SYS_rseq            334

#define PROT_NONE   0
#define PROT_READ   1
#define PROT_WRITE  2
#define MAP_SHARED  0x01
#define MAP_PRIVATE 0x02
#define MAP_FIXED   0x10
#define MAP_ANON    0x20
#define MAP_FIXED_NOREPLACE 0x100000
#define MREMAP_MAYMOVE  1
#define MREMAP_FIXED    2
#define MREMAP_DONTUNMAP 4
#define AT_FDCWD        (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_EMPTY_PATH   0x1000

#define PAGE 4096UL
#define EPERM   1
#define ENOENT  2
#define ESRCH   3
#define EBADF   9
#define ENOMEM  12
#define EFAULT  14
#define EBUSY   16
#define EINVAL  22

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sc(SYS_write, 1, (i64)s, (i64)slen(s), 0); }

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
    char line[200];
    u64 n = 0, i;
    const char *p = ok ? "L9 PASS " : "L9 FAIL ";
    for (i = 0; p[i]; i++) line[n++] = p[i];
    for (i = 0; name[i] && n < 150; i++) line[n++] = name[i];
    line[n] = 0;
    out(line);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static void mset(void *d, int c, u64 n) { u8 *p = d; while (n--) *p++ = (u8)c; }
static int mcmp(const void *a, const void *b, u64 n)
{
    const u8 *x = a, *y = b;
    for (; n; n--, x++, y++) if (*x != *y) return *x < *y ? -1 : 1;
    return 0;
}

static i64 mmap(void *a, u64 l, int p, int f, int fd, i64 o) { return sc6(SYS_mmap, (i64)a, (i64)l, p, f, fd, o); }
static i64 munmap(void *a, u64 l) { return sc(SYS_munmap, (i64)a, (i64)l, 0, 0); }
static i64 mremap(void *a, u64 o, u64 n, int f, void *na) { return sc6(SYS_mremap, (i64)a, (i64)o, (i64)n, f, (i64)na, 0); }
static void nap(i64 ms) { i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 }; sc(SYS_nanosleep, (i64)ts, 0, 0, 0); }

/* --- faults: probe_read/probe_write return 0, or the SIGSEGV si_code --- */

__asm__(".text\nrestore_rt:\n    mov $15, %eax\n    syscall\n    hlt\n");
extern void restore_rt(void);
struct ksigaction { void *handler; u64 flags; void *restorer; u64 mask; };
static volatile i64 fault_code;
u64 fault_resume;
static volatile int usr1_count;

static void fault_handler(int sig, void *info, void *uc)
{
    u64 *mc = (u64 *)((char *)uc + 40);
    (void)sig;
    fault_code = *(int *)((char *)info + 8);
    mc[16] = fault_resume;
}

static void usr1_handler(int sig) { (void)sig; usr1_count++; }

static void set_handler(int sig, void *h, u64 flags)
{
    struct ksigaction act = { h, flags | 0x04000000, (void *)restore_rt, 0 };
    sc(SYS_rt_sigaction, sig, (i64)&act, 0, 8);
}

__attribute__((noinline)) static i64 probe_read(volatile u8 *p)
{
    fault_code = 0;
    __asm__ volatile("lea 1f(%%rip), %%rax\n mov %%rax, fault_resume(%%rip)\n movb (%0), %%al\n1:\n"
                     : : "r"(p) : "rax", "memory");
    return fault_code;
}

__attribute__((noinline)) static i64 probe_write(volatile u8 *p, u8 v)
{
    fault_code = 0;
    __asm__ volatile("lea 1f(%%rip), %%rax\n mov %%rax, fault_resume(%%rip)\n movb %1, (%0)\n1:\n"
                     : : "r"(p), "r"(v) : "rax", "memory");
    return fault_code;
}

/* --- randomness --- */

static u64 *auxv;

static u64 aux(u64 type)
{
    u64 *a;
    for (a = auxv; a && a[0]; a += 2) if (a[0] == type) return a[1];
    return 0;
}

static int popcount8(u8 v) { int n = 0; while (v) { n += v & 1; v >>= 1; } return n; }

static void random_test(void)
{
    static u8 big[65536];
    u8 a[16], b[16], buf[4096], buf2[4096];
    int seen[256], distinct = 0, i;
    i64 r, fd;
    u64 ones = 0;
    u8 *at = (u8 *)aux(25);

    mset(a, 0, 16); mset(b, 0, 16);
    r = sc(SYS_getrandom, (i64)a, 16, 0, 0);
    check("getrandom 16 bytes", r == 16, r);
    sc(SYS_getrandom, (i64)b, 16, 0, 0);
    check("getrandom: two results differ", mcmp(a, b, 16) != 0, 0);
    check("getrandom GRND_NONBLOCK, GRND_RANDOM, GRND_INSECURE",
          sc(SYS_getrandom, (i64)a, 16, 1, 0) == 16 && sc(SYS_getrandom, (i64)a, 16, 2, 0) == 16 &&
          sc(SYS_getrandom, (i64)a, 16, 4, 0) == 16, 0);
    r = sc(SYS_getrandom, (i64)a, 16, 6, 0);
    check("getrandom GRND_INSECURE | GRND_RANDOM: -EINVAL", r == -EINVAL, r);
    r = sc(SYS_getrandom, (i64)a, 16, 8, 0);
    check("getrandom unknown flag: -EINVAL", r == -EINVAL, r);
    r = sc(SYS_getrandom, (i64)a, 0, 0, 0);
    check("getrandom length 0: 0", r == 0, r);
    r = sc(SYS_getrandom, 8, 16, 0, 0);
    check("getrandom bad pointer: -EFAULT", r == -EFAULT, r);
    r = sc(SYS_getrandom, (i64)big, sizeof(big), 0, 0);
    for (i = 0; i < (int)sizeof(big); i++) ones += (u64)popcount8(big[i]);
    check("getrandom 64 KiB, bit balance within 1 percent",
          r == (i64)sizeof(big) && ones > 8 * sizeof(big) / 2 - 8 * sizeof(big) / 200 &&
          ones < 8 * sizeof(big) / 2 + 8 * sizeof(big) / 200, (i64)ones);

    fd = sc(SYS_open, (i64)"/dev/urandom", 2 /* O_RDWR */, 0, 0);
    check("/dev/urandom opened", fd >= 0, fd);
    if (fd >= 0)
    {
        r = sc(SYS_read, fd, (i64)buf, sizeof(buf), 0);
        sc(SYS_read, fd, (i64)buf2, sizeof(buf2), 0);
        for (i = 0; i < 256; i++) seen[i] = 0;
        for (i = 0; i < (int)sizeof(buf); i++) if (!seen[buf[i]]++) distinct++;
        check("/dev/urandom read 4096", r == (i64)sizeof(buf), r);
        check("/dev/urandom: at least 240 different byte values", distinct >= 240, distinct);
        check("/dev/urandom: two reads differ", mcmp(buf, buf2, sizeof(buf)) != 0, 0);
        r = sc(SYS_write, fd, (i64)"mix this in", 11, 0);
        check("/dev/urandom write", r == 11, r);
        sc(SYS_close, fd, 0, 0, 0);
    }
    check("AT_RANDOM present and not zero", at != 0 && mcmp(at, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16) != 0, 0);
}

/* --- statx --- */

static u32 major_of(u64 dev) { return (u32)(((dev >> 8) & 0xfff) | ((dev >> 32) & ~0xfffUL)); }
static u32 minor_of(u64 dev) { return (u32)((dev & 0xff) | ((dev >> 12) & ~0xffUL)); }

#define U32(b, o) (*(u32 *)((b) + (o)))
#define U64(b, o) (*(u64 *)((b) + (o)))
#define U16(b, o) (*(unsigned short *)((b) + (o)))

static void statx_test(void)
{
    static const char path[] = "/tmp/l9_statx", link[] = "/tmp/l9_statx_link";
    u8 sx[256] __attribute__((aligned(8)));
    u8 st[144] __attribute__((aligned(8)));
    static u8 data[1234];
    i64 fd, r;

    sc(SYS_unlink, (i64)path, 0, 0, 0);
    sc(SYS_unlink, (i64)link, 0, 0, 0);
    fd = sc(SYS_open, (i64)path, 0x42, 0640, 0);
    sc(SYS_write, fd, (i64)data, sizeof(data), 0);
    sc(SYS_symlink, (i64)path, (i64)link, 0, 0);

    mset(sx, 0xee, sizeof(sx));
    r = sc6(SYS_statx, AT_FDCWD, (i64)path, 0, 0x7ff, (i64)sx, 0);
    sc(SYS_newfstatat, AT_FDCWD, (i64)path, (i64)st, 0);
    check("statx of a file", r == 0, r);
    check("statx: basic stats in the mask", (U32(sx, 0) & 0x7ff) == 0x7ff, U32(sx, 0));
    check("statx: ino, size, nlink as stat", U64(sx, 32) == U64(st, 8) && U64(sx, 40) == 1234 &&
          U32(sx, 16) == U64(st, 16), (i64)U64(sx, 40));
    check("statx: mode, uid, gid as stat", U16(sx, 28) == (U32(st, 24) & 0xffff) && U32(sx, 20) == U32(st, 28) &&
          U32(sx, 24) == U32(st, 32), U16(sx, 28));
    check("statx: blocks, blksize as stat", U64(sx, 48) == U64(st, 64) && U32(sx, 4) == U64(st, 56), 0);
    check("statx: mtime and ctime as stat", U64(sx, 112) == U64(st, 88) && U64(sx, 96) == U64(st, 104), 0);
    check("statx: device as stat", U32(sx, 136) == major_of(U64(st, 0)) && U32(sx, 140) == minor_of(U64(st, 0)), 0);

    mset(sx, 0, sizeof(sx));
    r = sc6(SYS_statx, fd, (i64)"", AT_EMPTY_PATH, 0x7ff, (i64)sx, 0);
    check("statx AT_EMPTY_PATH on a descriptor", r == 0 && U64(sx, 32) == U64(st, 8), r);
    r = sc6(SYS_statx, AT_FDCWD, (i64)"/tmp", 0, 0x7ff, (i64)sx, 0);
    check("statx of a directory: S_IFDIR", r == 0 && (U16(sx, 28) & 0170000) == 0040000, U16(sx, 28));
    r = sc6(SYS_statx, AT_FDCWD, (i64)link, AT_SYMLINK_NOFOLLOW, 0x7ff, (i64)sx, 0);
    check("statx of a symlink, not followed: S_IFLNK", r == 0 && (U16(sx, 28) & 0170000) == 0120000, U16(sx, 28));
    r = sc6(SYS_statx, AT_FDCWD, (i64)link, 0, 0x7ff, (i64)sx, 0);
    check("statx of a symlink, followed: the file", r == 0 && U64(sx, 32) == U64(st, 8), r);
    r = sc6(SYS_statx, AT_FDCWD, (i64)path, 0, 0x80000000UL, (i64)sx, 0);
    check("statx reserved mask bit: -EINVAL", r == -EINVAL, r);
    r = sc6(SYS_statx, AT_FDCWD, (i64)path, 0x6000, 0x7ff, (i64)sx, 0);
    check("statx FORCE_SYNC with DONT_SYNC: -EINVAL", r == -EINVAL, r);
    r = sc6(SYS_statx, AT_FDCWD, (i64)"/tmp/no/such", 0, 0x7ff, (i64)sx, 0);
    check("statx of a missing path: -ENOENT", r == -ENOENT, r);
    r = sc6(SYS_statx, AT_FDCWD, (i64)path, 0, 0x7ff, 8, 0);
    check("statx bad buffer: -EFAULT", r == -EFAULT, r);
    sc(SYS_close, fd, 0, 0, 0);
    sc(SYS_unlink, (i64)link, 0, 0, 0);
    sc(SYS_unlink, (i64)path, 0, 0, 0);
}

/* --- sendfile --- */

static void sendfile_test(void)
{
    static const char path[] = "/tmp/l9_send", path2[] = "/tmp/l9_send2";
    static u8 pattern[10000], back[10000];
    int p[2];
    i64 fd, fd2, ro, ap, r, off, pos;
    u64 i;

    for (i = 0; i < sizeof(pattern); i++) pattern[i] = (u8)(i * 13 + (i >> 8));
    sc(SYS_unlink, (i64)path, 0, 0, 0);
    fd = sc(SYS_open, (i64)path, 0x42, 0644, 0);
    sc(SYS_write, fd, (i64)pattern, sizeof(pattern), 0);
    sc(SYS_pipe, (i64)p, 0, 0, 0);

    sc(SYS_lseek, fd, 5, 0, 0);
    off = 100;
    r = sc(SYS_sendfile, p[1], fd, (i64)&off, 1000);
    pos = sc(SYS_lseek, fd, 0, 1, 0);
    check("sendfile with an offset: 1000 bytes", r == 1000, r);
    check("sendfile: the offset moved, the file position did not", off == 1100 && pos == 5, off);
    mset(back, 0, sizeof(back));
    r = sc(SYS_read, p[0], (i64)back, 1000, 0);
    check("sendfile: the right bytes", r == 1000 && mcmp(back, pattern + 100, 1000) == 0, r);

    sc(SYS_lseek, fd, 9000, 0, 0);
    r = sc(SYS_sendfile, p[1], fd, 0, 5000);
    pos = sc(SYS_lseek, fd, 0, 1, 0);
    check("sendfile without an offset: stops at the end of the file", r == 1000, r);
    check("sendfile: the file position moved", pos == 10000, pos);
    r = sc(SYS_read, p[0], (i64)back, 1000, 0);
    check("sendfile: the last bytes", r == 1000 && mcmp(back, pattern + 9000, 1000) == 0, r);
    r = sc(SYS_sendfile, p[1], fd, 0, 100);
    check("sendfile at the end: 0", r == 0, r);

    r = sc(SYS_sendfile, p[1], p[0], 0, 10);
    check("sendfile from a pipe: -EINVAL", r == -EINVAL, r);
    ro = sc(SYS_open, (i64)path, 0, 0, 0);
    r = sc(SYS_sendfile, ro, fd, 0, 10);
    check("sendfile to a read-only descriptor: -EBADF", r == -EBADF, r);
    sc(SYS_unlink, (i64)path2, 0, 0, 0);
    ap = sc(SYS_open, (i64)path2, 0x42 | 02000, 0644, 0);
    off = 0;
    r = sc(SYS_sendfile, ap, fd, (i64)&off, 10);
    check("sendfile to an O_APPEND file: -EINVAL", r == -EINVAL, r);
    sc(SYS_close, ap, 0, 0, 0);

    sc(SYS_unlink, (i64)path2, 0, 0, 0);
    fd2 = sc(SYS_open, (i64)path2, 0x42, 0644, 0);
    off = 0;
    r = sc(SYS_sendfile, fd2, fd, (i64)&off, sizeof(pattern));
    mset(back, 0, sizeof(back));
    sc(SYS_pread64, fd2, (i64)back, sizeof(back), 0);
    check("sendfile file to file", r == (i64)sizeof(pattern) && mcmp(back, pattern, sizeof(pattern)) == 0, r);

    sc(SYS_close, fd2, 0, 0, 0);
    sc(SYS_close, ro, 0, 0, 0);
    sc(SYS_close, fd, 0, 0, 0);
    sc(SYS_close, p[0], 0, 0, 0);
    sc(SYS_close, p[1], 0, 0, 0);
    sc(SYS_unlink, (i64)path, 0, 0, 0);
    sc(SYS_unlink, (i64)path2, 0, 0, 0);
}

/* --- mremap --- */

static void fill(volatile u8 *p, u64 pages, u8 seed)
{
    u64 i;
    for (i = 0; i < pages; i++) p[i * PAGE] = (u8)(seed + i), p[i * PAGE + PAGE - 1] = (u8)(seed + 100 + i);
}

static int filled(volatile u8 *p, u64 pages, u8 seed)
{
    u64 i;
    for (i = 0; i < pages; i++)
        if (p[i * PAGE] != (u8)(seed + i) || p[i * PAGE + PAGE - 1] != (u8)(seed + 100 + i)) return 0;
    return 1;
}

static void mremap_test(void)
{
    volatile u8 *a, *n, *t, *s, *d;
    i64 r;

    r = mmap(0, 4 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    a = (volatile u8 *)r;
    munmap((u8 *)a + 2 * PAGE, 2 * PAGE);
    fill(a, 2, 10);
    r = mremap((void *)a, 2 * PAGE, 4 * PAGE, 0, 0);
    check("mremap grows in place", r == (i64)a, r);
    check("mremap in place: data kept, new pages zero and writable",
          filled(a, 2, 10) && a[2 * PAGE] == 0 && a[4 * PAGE - 1] == 0 && probe_write(a + 3 * PAGE, 1) == 0, 0);

    r = mmap((void *)(a + 4 * PAGE), PAGE, PROT_READ, MAP_PRIVATE | MAP_ANON | MAP_FIXED_NOREPLACE, -1, 0);
    r = mremap((void *)a, 4 * PAGE, 8 * PAGE, 0, 0);
    check("mremap cannot grow in place and may not move: -ENOMEM", r == -ENOMEM, r);
    fill(a, 4, 30);
    r = mremap((void *)a, 4 * PAGE, 8 * PAGE, MREMAP_MAYMOVE, 0);
    n = (volatile u8 *)r;
    check("mremap MAYMOVE: moved", r > 0 && n != a, r);
    check("mremap MAYMOVE: data moved, the rest zero", r > 0 && filled(n, 4, 30) && n[5 * PAGE] == 0, 0);
    check("mremap MAYMOVE: the old range is gone", probe_read(a) == 1 && probe_read(a + 3 * PAGE) == 1, fault_code);
    munmap((u8 *)a + 4 * PAGE, PAGE);

    r = mremap((void *)n, 8 * PAGE, 3 * PAGE, 0, 0);
    check("mremap shrinks in place", r == (i64)n && filled(n, 3, 30), r);
    check("mremap shrink: the tail is gone", probe_read(n + 3 * PAGE) == 1 && probe_read(n + 7 * PAGE) == 1,
          fault_code);

    r = mmap(0, 3 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    t = (volatile u8 *)r;
    munmap((u8 *)t, 3 * PAGE);
    r = mremap((void *)n, 3 * PAGE, 3 * PAGE, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)t);
    check("mremap FIXED: at the address asked for", r == (i64)t && filled(t, 3, 30), r);
    check("mremap FIXED: the old range is gone", probe_read(n) == 1, fault_code);
    sc(SYS_mprotect, (i64)t, 3 * PAGE, PROT_READ, 0);
    r = mremap((void *)t, 3 * PAGE, 3 * PAGE, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)n);
    check("mremap keeps the protection", r == (i64)n && probe_read(n) == 0 && probe_write(n, 1) == 2, fault_code);
    munmap((u8 *)n, 3 * PAGE);

    r = mmap(0, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    a = (volatile u8 *)r;
    fill(a, 2, 50);
    r = mremap((void *)a, 2 * PAGE, 2 * PAGE, MREMAP_MAYMOVE | MREMAP_DONTUNMAP, 0);
    n = (volatile u8 *)r;
    check("mremap DONTUNMAP: data at the new place", r > 0 && filled(n, 2, 50), r);
    check("mremap DONTUNMAP: the old range stays, empty",
          probe_read(a) == 0 && a[0] == 0 && a[PAGE] == 0 && probe_write(a, 3) == 0, fault_code);
    r = mremap((void *)a, 2 * PAGE, 3 * PAGE, MREMAP_MAYMOVE | MREMAP_DONTUNMAP, 0);
    check("mremap DONTUNMAP with a new size: -EINVAL", r == -EINVAL, r);
    munmap((u8 *)a, 2 * PAGE);
    munmap((u8 *)n, 2 * PAGE);

    r = mmap(0, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    s = (volatile u8 *)r;
    fill(s, 2, 70);
    r = mremap((void *)s, 0, 2 * PAGE, MREMAP_MAYMOVE, 0);
    d = (volatile u8 *)r;
    check("mremap old size 0 on shared memory: a second mapping", r > 0 && d != s && filled(d, 2, 70), r);
    if (r > 0)
    {
        d[8] = 0x5a;
        check("mremap old size 0: both share the pages", s[8] == 0x5a, s[8]);
        r = mremap((void *)s, 2 * PAGE, 2 * PAGE, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)(d + 16 * PAGE));
        if (r > 0)
        {
            ((volatile u8 *)r)[9] = 0x6b;
            check("mremap of shared memory: still shared after the move", d[9] == 0x6b, d[9]);
            munmap((void *)r, 2 * PAGE);
        }
        munmap((u8 *)d, 2 * PAGE);
    }
    munmap((u8 *)s, 2 * PAGE);

    r = mmap(0, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    a = (volatile u8 *)r;
    check("mremap old size 0 on private memory: -EINVAL", mremap((void *)a, 0, PAGE, MREMAP_MAYMOVE, 0) == -EINVAL, 0);
    check("mremap unknown flag: -EINVAL", mremap((void *)a, PAGE, PAGE, 8, 0) == -EINVAL, 0);
    check("mremap FIXED without MAYMOVE: -EINVAL", mremap((void *)a, PAGE, PAGE, MREMAP_FIXED, (void *)0x700000000UL) == -EINVAL, 0);
    check("mremap unaligned: -EINVAL", mremap((void *)(a + 1), PAGE, PAGE, 0, 0) == -EINVAL, 0);
    check("mremap new size 0: -EINVAL", mremap((void *)a, PAGE, 0, 0, 0) == -EINVAL, 0);
    munmap((u8 *)a, PAGE);
    r = mremap((void *)a, PAGE, 2 * PAGE, MREMAP_MAYMOVE, 0);
    check("mremap of nothing: -EFAULT", r == -EFAULT, r);

    {
        static u8 page[PAGE];
        i64 fd = sc(SYS_open, (i64)"/tmp/l9_mremap_file", 0102 | 01000, 0600, 0), m, n, hole;
        int k, ok;
        for (k = 0; k < 3; k++)
        {
            mset(page, 'A' + k, PAGE);
            sc(SYS_write, fd, (i64)page, PAGE, 0);
        }
        hole = mmap(0, 3 * PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
        munmap((void *)(hole + PAGE), 2 * PAGE);
        m = mmap((void *)hole, PAGE, PROT_READ, MAP_PRIVATE | MAP_FIXED, (int)fd, 0);
        n = mremap((void *)m, PAGE, 3 * PAGE, 0, 0);
        ok = n == m;
        for (k = 0; ok && k < 3; k++) ok = ((volatile u8 *)n)[k * PAGE] == 'A' + k && ((volatile u8 *)n)[k * PAGE + PAGE - 1] == 'A' + k;
        check("mremap grows a private file mapping in place: the next file pages", ok, n);
        check("mremap private file grow: still read-only", probe_write((volatile u8 *)n + 2 * PAGE, 1) == 2, fault_code);
        munmap((void *)n, 3 * PAGE);

        m = mmap(0, PAGE, PROT_READ, MAP_PRIVATE, (int)fd, PAGE);
        mmap((void *)(m + PAGE), PAGE, PROT_READ, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
        n = mremap((void *)m, PAGE, 2 * PAGE, MREMAP_MAYMOVE, 0);
        ok = n > 0 && n != m && ((volatile u8 *)n)[0] == 'B' && ((volatile u8 *)n)[PAGE] == 'C';
        check("mremap grows a private file mapping by moving it: file offset kept", ok, n);
        munmap((void *)n, 2 * PAGE);
        munmap((void *)(m + PAGE), PAGE);
        sc(SYS_close, fd, 0, 0, 0);
        sc(SYS_unlink, (i64)"/tmp/l9_mremap_file", 0, 0, 0);
    }
}

/* --- rseq --- */

#define RSEQ_SIG 0x53053053
#define RSEQ_SIG_OTHER 0x12345678

struct rseq_area { u32 cpu_id_start, cpu_id; u64 rseq_cs; u32 flags, node_id, mm_cid, pad; } __attribute__((aligned(32)));
static struct rseq_area area;

/* l9_rseq_spin(cycles): loops inside the critical section until "cycles"
 * time-stamp-counter ticks have passed; returns 0 then, or 1 when the kernel
 * aborted it (the abort handler follows the signature) */
extern i64 l9_rseq_spin(u64 cycles);
extern char l9_cs_start[], l9_cs_post[], l9_cs_abort[];
__asm__(".text\n"
        ".globl l9_rseq_spin\n"
        "l9_rseq_spin:\n"
        "    rdtsc\n"
        "    shl $32, %rdx\n"
        "    or %rdx, %rax\n"
        "    mov %rax, %r8\n"
        ".globl l9_cs_start\n"
        "l9_cs_start:\n"
        "    rdtsc\n"
        "    shl $32, %rdx\n"
        "    or %rdx, %rax\n"
        "    sub %r8, %rax\n"
        "    cmp %rdi, %rax\n"
        "    jb l9_cs_start\n"
        ".globl l9_cs_post\n"
        "l9_cs_post:\n"
        "    xor %eax, %eax\n"
        "    ret\n"
        "    .long 0x53053053\n"
        ".globl l9_cs_abort\n"
        "l9_cs_abort:\n"
        "    mov $1, %eax\n"
        "    ret\n");

struct rseq_cs { u32 version, flags; u64 start_ip, post_commit_offset, abort_ip; } __attribute__((aligned(32)));
static struct rseq_cs cs;

static i64 rseq(void *a, u32 len, int flags, u32 sig) { return sc(SYS_rseq, (i64)a, len, flags, sig); }

static i64 run_cs(u64 cycles)
{
    cs.version = 0;
    cs.flags = 0;
    cs.start_ip = (u64)l9_cs_start;
    cs.post_commit_offset = (u64)(l9_cs_post - l9_cs_start);
    cs.abort_ip = (u64)l9_cs_abort;
    area.rseq_cs = (u64)&cs;
    return l9_rseq_spin(cycles);
}

static i64 wait_child(i64 pid)
{
    int status = -1;
    i64 r;
    do { r = sc(SYS_wait4, pid, (i64)&status, 0, 0); } while (r == -4);
    return status;
}

static void rseq_test(void)
{
    static struct rseq_area other;
    u64 mask = 0, cpu0;
    i64 r, pid, status;
    u32 cpu = 99999;

    r = rseq(&area, 32, 0, RSEQ_SIG);
    check("rseq register", r == 0, r);
    check("rseq: cpu_id set, equal to cpu_id_start", area.cpu_id == area.cpu_id_start && area.cpu_id < 4096,
          area.cpu_id);
    check("rseq: register again: -EBUSY", rseq(&area, 32, 0, RSEQ_SIG) == -EBUSY, 0);
    check("rseq: another area while registered: -EINVAL", rseq(&other, 32, 0, RSEQ_SIG) == -EINVAL, 0);
    check("rseq: other signature while registered: -EPERM", rseq(&area, 32, 0, RSEQ_SIG_OTHER) == -EPERM, 0);
    check("rseq: unregister with another signature: -EPERM", rseq(&area, 32, 1, RSEQ_SIG_OTHER) == -EPERM, 0);

    usr1_count = 0;
    set_handler(10, (void *)usr1_handler, 0);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        nap(200);
        sc(SYS_kill, sc(SYS_getppid, 0, 0, 0, 0), 10, 0, 0);
        sc(SYS_exit_group, 0, 0, 0, 0);
    }
    r = run_cs(20000000000UL);
    wait_child(pid);
    check("rseq: a signal in the critical section aborts it", r == 1 && usr1_count == 1, r);
    check("rseq: the kernel cleared rseq_cs", area.rseq_cs == 0, (i64)area.rseq_cs);

    r = sc(SYS_sched_getaffinity, 0, 8, (i64)&mask, 0);
    check("sched_getaffinity", r == 8 && mask != 0, r);
    cpu0 = mask & -mask;
    r = sc(SYS_sched_setaffinity, 0, 8, (i64)&cpu0, 0);
    check("sched_setaffinity to one processor", r == 0, r);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        sc(SYS_sched_setaffinity, 0, 8, (i64)&cpu0, 0);
        l9_rseq_spin(30000000000UL);
        sc(SYS_exit_group, 0, 0, 0, 0);
    }
    r = run_cs(30000000000UL);
    sc(SYS_kill, pid, 9, 0, 0);
    wait_child(pid);
    check("rseq: preemption by a thread on the same processor aborts it", r == 1, r);
    sc(SYS_getcpu, (i64)&cpu, 0, 0, 0);
    check("getcpu on the pinned processor", (1UL << cpu) == cpu0, cpu);
    check("rseq: cpu_id follows the processor", area.cpu_id == cpu, area.cpu_id);
    sc(SYS_sched_setaffinity, 0, 8, (i64)&mask, 0);

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        set_handler(11, 0, 0);
        rseq(&area, 32, 1, RSEQ_SIG);
        rseq(&area, 32, 0, RSEQ_SIG_OTHER);
        run_cs(30000000000UL);
        sc(SYS_exit_group, 0, 0, 0, 0);
    }
    nap(200);
    sc(SYS_kill, pid, 10, 0, 0);
    status = wait_child(pid);
    check("rseq: wrong signature at the abort handler kills with SIGSEGV", (status & 0x7f) == 11, status);

    r = rseq(&area, 32, 1, RSEQ_SIG);
    check("rseq unregister", r == 0 && area.cpu_id == 0xffffffffU, r);
    check("rseq unregister again: -EINVAL", rseq(&area, 32, 1, RSEQ_SIG) == -EINVAL, 0);
    check("rseq misaligned area: -EINVAL", rseq((u8 *)&area + 4, 32, 0, RSEQ_SIG) == -EINVAL, 0);
    check("rseq length 16: -EINVAL", rseq(&area, 16, 0, RSEQ_SIG) == -EINVAL, 0);
    check("rseq unknown flag: -EINVAL", rseq(&area, 32, 0x40000000, RSEQ_SIG) == -EINVAL, 0);

    mask = 0;
    check("sched_setaffinity empty mask: -EINVAL", sc(SYS_sched_setaffinity, 0, 8, (i64)&mask, 0) == -EINVAL, 0);
    check("sched_getaffinity length 4: -EINVAL", sc(SYS_sched_getaffinity, 0, 4, (i64)&mask, 0) == -EINVAL, 0);
    check("sched_getaffinity of a missing thread: -ESRCH",
          sc(SYS_sched_getaffinity, 999999, 8, (i64)&mask, 0) == -ESRCH, 0);
}

/* --- vDSO: found and parsed the way libc does it --- */

struct vdso_info { u8 *strings; u8 *syms; u32 *hash; unsigned short *versym; u8 *verdef; u64 base; };

static int str_eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

static int vdso_parse(u8 *eh, struct vdso_info *v)
{
    u64 phoff = *(u64 *)(eh + 32), *dyn = 0, i;
    unsigned short phnum = *(unsigned short *)(eh + 56);
    int have_base = 0;
    mset(v, 0, sizeof(*v));
    for (i = 0; i < phnum; i++)
    {
        u8 *ph = eh + phoff + i * 56;
        u32 type = *(u32 *)ph;
        u64 off = *(u64 *)(ph + 8), vaddr = *(u64 *)(ph + 16);
        if (type == 1 && !have_base) { v->base = (u64)eh + off - vaddr; have_base = 1; }
        if (type == 2) dyn = (u64 *)(eh + off);
    }
    if (!dyn || !have_base) return 0;
    for (; dyn[0]; dyn += 2)
    {
        u8 *p = (u8 *)(v->base + dyn[1]);
        if (dyn[0] == 4) v->hash = (u32 *)p;
        if (dyn[0] == 5) v->strings = p;
        if (dyn[0] == 6) v->syms = p;
        if (dyn[0] == 0x6ffffff0) v->versym = (unsigned short *)p;
        if (dyn[0] == 0x6ffffffc) v->verdef = p;
    }
    return v->strings && v->syms && v->hash && v->versym && v->verdef;
}

static int vdso_version_ok(struct vdso_info *v, unsigned short ndx, const char *want)
{
    u8 *d = v->verdef;
    ndx &= 0x7fff;
    for (;;)
    {
        unsigned short flags = *(unsigned short *)(d + 2), vndx = *(unsigned short *)(d + 4);
        if (!(flags & 1) && vndx == ndx)
        {
            u8 *auxp = d + *(u32 *)(d + 12);
            return str_eq((char *)v->strings + *(u32 *)auxp, want);
        }
        if (*(u32 *)(d + 16) == 0) return 0;
        d += *(u32 *)(d + 16);
    }
}

static void *vdso_sym(struct vdso_info *v, const char *name)
{
    u32 n = v->hash[1], i;
    for (i = 1; i < n; i++)
    {
        u8 *s = v->syms + 24 * i;
        u8 info = s[4];
        if ((info & 0xf) != 2 || ((info >> 4) != 1 && (info >> 4) != 2) || *(unsigned short *)(s + 6) == 0) continue;
        if (!str_eq((char *)v->strings + *(u32 *)s, name)) continue;
        if (!vdso_version_ok(v, v->versym[i], "LINUX_2.6")) continue;
        return (void *)(v->base + *(u64 *)(s + 8));
    }
    return 0;
}

static i64 ts_ns(const i64 *ts) { return ts[0] * 1000000000L + ts[1]; }

typedef i64 (*vdso_cg_t)(i64, i64 *);
typedef i64 (*vdso_gtod_t)(i64 *, int *);
typedef i64 (*vdso_time_t)(i64 *);
typedef i64 (*vdso_getcpu_t)(u32 *, u32 *, void *);

static int find_vdso_in_maps(u64 base)
{
    static char buf[32768];
    i64 fd = sc(SYS_open, (i64)"/proc/self/maps", 0, 0, 0), n = 0, r;
    u64 i, start;
    if (fd < 0) return 0;
    while ((r = sc(SYS_read, fd, (i64)buf + n, (i64)sizeof(buf) - 1 - n, 0)) > 0) n += r;
    sc(SYS_close, fd, 0, 0, 0);
    buf[n] = 0;
    for (i = 0; i < (u64)n; )
    {
        u64 line = i, j;
        int found = 0;
        for (j = i; j < (u64)n && buf[j] != '\n'; j++)
            if (buf[j] == '[' && j + 6 <= (u64)n && mcmp(buf + j, "[vdso]", 6) == 0) found = 1;
        if (found)
        {
            start = 0;
            for (j = line; buf[j] != '-'; j++)
                start = start * 16 + (u64)(buf[j] <= '9' ? buf[j] - '0' : buf[j] - 'a' + 10);
            while (buf[j] != ' ') j++;
            return start == base && buf[j + 1] == 'r' && buf[j + 2] == '-' && buf[j + 3] == 'x' ? 1 : 2;
        }
        i = j + 1;
    }
    return 0;
}

static void vdso_test(void)
{
    u8 *eh = (u8 *)aux(33);
    struct vdso_info v;
    i64 a[2], b[2], c[2], r, r2, t1, t2, t3, tv[2];
    int tz[2] = { 77, 77 }, ok, i, status;
    u32 cpu = 9999, scpu = 9999;
    static const int clocks[] = { 0, 1, 4, 5, 6, 7 };

    check("vdso: AT_SYSINFO_EHDR is set", eh != 0, 0);
    if (!eh) return;
    check("vdso: ELF shared object for x86-64",
          eh[0] == 0x7f && eh[1] == 'E' && eh[2] == 'L' && eh[3] == 'F' && eh[4] == 2 &&
          *(unsigned short *)(eh + 16) == 3 && *(unsigned short *)(eh + 18) == 62, eh[4]);
    check("vdso: dynamic, hash, symbol and version tables", vdso_parse(eh, &v), 0);
    if (!v.hash) return;
    vdso_cg_t cg = (vdso_cg_t)vdso_sym(&v, "__vdso_clock_gettime");
    vdso_gtod_t gtod = (vdso_gtod_t)vdso_sym(&v, "__vdso_gettimeofday");
    vdso_time_t tm = (vdso_time_t)vdso_sym(&v, "__vdso_time");
    vdso_getcpu_t gc = (vdso_getcpu_t)vdso_sym(&v, "__vdso_getcpu");
    vdso_cg_t gr = (vdso_cg_t)vdso_sym(&v, "__vdso_clock_getres");
    check("vdso: __vdso_clock_gettime@LINUX_2.6", cg != 0, 0);
    check("vdso: __vdso_gettimeofday@LINUX_2.6", gtod != 0, 0);
    check("vdso: __vdso_time@LINUX_2.6", tm != 0, 0);
    check("vdso: __vdso_getcpu@LINUX_2.6", gc != 0, 0);
    check("vdso: __vdso_clock_getres@LINUX_2.6", gr != 0, 0);
    if (!cg || !gtod || !tm || !gc || !gr) return;

    ok = 1;
    for (i = 0; i < 6; i++)
    {
        r = cg(clocks[i], a);
        r2 = sc(228, clocks[i], (i64)b, 0, 0);
        cg(clocks[i], c);
        if (r != 0 || r2 != 0 || a[1] < 0 || a[1] >= 1000000000L) { ok = 0; continue; }
        if (clocks[i] != 0 && clocks[i] != 5 && (ts_ns(a) > ts_ns(b) || ts_ns(b) > ts_ns(c))) ok = 0;
        if ((clocks[i] == 0 || clocks[i] == 5) && (ts_ns(b) - ts_ns(a) > 1000000000L || ts_ns(a) - ts_ns(b) > 1000000000L)) ok = 0;
    }
    check("vdso: clock_gettime agrees with the system call (monotonic order kept)", ok, 0);
    r = cg(2, a); r2 = sc(228, 2, (i64)b, 0, 0);
    check("vdso: clock_gettime(CLOCK_PROCESS_CPUTIME_ID) same result as the system call", r == r2, r);
    check("vdso: clock_gettime(bad clock) same result as the system call",
          cg(-99, a) == sc(228, -99, (i64)b, 0, 0) && cg(-99, a) == -EINVAL, cg(-99, a));
    for (ok = 1, i = 0; i < 3000 && ok; i++)
    {
        cg(1, a); cg(1, b);
        if (ts_ns(b) < ts_ns(a)) ok = 0;
    }
    check("vdso: CLOCK_MONOTONIC never goes back (3000 pairs)", ok, 0);
    cg(1, a); nap(50); cg(1, b);
    check("vdso: CLOCK_MONOTONIC advances over a 50 ms sleep",
          ts_ns(b) - ts_ns(a) >= 30000000L && ts_ns(b) - ts_ns(a) < 2000000000L, ts_ns(b) - ts_ns(a));

    tv[0] = tv[1] = -1;
    r = gtod(tv, 0);
    sc(228, 0, (i64)a, 0, 0);
    check("vdso: gettimeofday", r == 0 && tv[1] >= 0 && tv[1] < 1000000 && tv[0] - a[0] <= 1 && a[0] - tv[0] <= 1, r);
    check("vdso: gettimeofday(NULL, NULL)", gtod(0, 0) == 0, 0);
    check("vdso: gettimeofday with a timezone", gtod(tv, tz) == 0 && tz[0] != 77 && tz[1] != 77, tz[0]);
    t1 = 0;
    t2 = tm(&t1);
    t3 = sc(201, 0, 0, 0, 0);
    check("vdso: time returns and stores, agrees with the system call",
          t2 == t1 && t3 - t2 >= 0 && t3 - t2 <= 1 && t2 > 1600000000L, t2);
    check("vdso: time(NULL)", tm(0) >= t2, 0);
    r = gc(&cpu, 0, 0);
    sc(SYS_getcpu, (i64)&scpu, 0, 0, 0);
    check("vdso: getcpu", r == 0 && cpu < 4096, r);
    {
        u64 mask = 0, one, k;
        int same = 1, tried = 0;
        sc(SYS_sched_getaffinity, 0, 8, (i64)&mask, 0);
        for (k = 0; k < 64; k++)
        {
            u32 v = 9999, s2 = 8888, node = 77;
            if (!(mask & (1UL << k))) continue;
            one = 1UL << k;
            if (sc(SYS_sched_setaffinity, 0, 8, (i64)&one, 0) != 0) continue;
            tried++;
            gc(&v, &node, 0);
            sc(SYS_getcpu, (i64)&s2, 0, 0, 0);
            if (v != k || s2 != k || node != 0) same = 0;
        }
        sc(SYS_sched_setaffinity, 0, 8, (i64)&mask, 0);
        check("vdso: getcpu matches the processor on every CPU, node 0", same && tried > 0, tried);
    }
    check("vdso: clock_getres(CLOCK_MONOTONIC)", gr(1, a) == 0 && a[0] == 0 && a[1] > 0, a[1]);

    tv[0] = tv[1] = -1;
    check("gettimeofday system call", sc(96, (i64)tv, 0, 0, 0) == 0 && tv[0] > 1600000000L && tv[1] >= 0 && tv[1] < 1000000, tv[1]);
    check("gettimeofday system call, bad tv: -EFAULT", sc(96, 16, 0, 0, 0) == -EFAULT, 0);
    check("gettimeofday system call, bad tz: -EFAULT", sc(96, (i64)tv, 16, 0, 0) == -EFAULT, 0);
    t1 = 0;
    t2 = sc(201, (i64)&t1, 0, 0, 0);
    check("time system call returns and stores", t2 == t1 && t2 > 1600000000L, t2);
    check("time system call, bad pointer: -EFAULT", sc(201, 16, 0, 0, 0) == -EFAULT, 0);

    r = find_vdso_in_maps((u64)eh);
    check("vdso: [vdso] in /proc/self/maps at AT_SYSINFO_EHDR, r-x", r == 1, r);
    check("vdso: the page is not writable (SEGV_ACCERR)", probe_write(eh + 8, 0) == 2, fault_code);
    check("vdso: still readable", probe_read(eh) == 0, fault_code);

    r = sc(SYS_fork, 0, 0, 0, 0);
    if (r == 0)
    {
        i64 x[2];
        sc(SYS_exit_group, cg(1, x) == 0 && tm(0) > 1600000000L && aux(33) == (u64)eh ? 0 : 1, 0, 0, 0);
    }
    status = (int)wait_child(r);
    check("vdso: works in a forked child", status == 0, status);
}

/* --- clocks: precision, ordering, resolution, CPU time --- */

#define SYS_clock_gettime 228
#define SYS_clock_getres  229
#define SYS_membarrier    324
#define SYS_clone         56

static i64 cgt(int clk, i64 *ts) { return sc(SYS_clock_gettime, clk, (i64)ts, 0, 0); }
static i64 ns_of(const i64 *ts) { return ts[0] * 1000000000L + ts[1]; }

static int distinct_in_2ms(int clk)
{
    i64 ts[2], first, last = -1;
    int n = 0, i;
    cgt(clk, ts);
    first = ns_of(ts);
    for (i = 0; i < 2000000; i++)
    {
        cgt(clk, ts);
        if (ns_of(ts) != last) { n++; last = ns_of(ts); }
        if (last - first >= 2000000) break;
    }
    return n;
}

static void busy_ms(i64 ms)
{
    i64 ts[2], end;
    cgt(1, ts);
    end = ns_of(ts) + ms * 1000000L;
    do cgt(1, ts); while (ns_of(ts) < end);
}

static void clock_test(void)
{
    static const int precise[] = { 0, 1, 7 };
    static const char *const pname[] = { "REALTIME", "MONOTONIC", "BOOTTIME" };
    i64 a[2], b[2], r, pid, status;
    int i, ok;
    char name[80];

    for (i = 0; i < 3; i++)
    {
        int n = distinct_in_2ms(precise[i]), k = 0;
        const char *p = "clock_gettime(CLOCK_";
        while (*p) name[k++] = *p++;
        p = pname[i];
        while (*p) name[k++] = *p++;
        p = "): finer than the clock tick";
        while (*p) name[k++] = *p++;
        name[k] = 0;
        check(name, n >= 20, n);
    }
    for (ok = 1, i = 0; i < 2000; i++)
    {
        cgt(6, a); cgt(1, b);
        if (ns_of(a) > ns_of(b)) ok = 0;
        cgt(5, a); cgt(0, b);
        if (ns_of(a) > ns_of(b)) ok = 0;
    }
    check("coarse clocks never ahead of the precise ones", ok, 0);
    cgt(1, a); cgt(7, b);
    check("CLOCK_BOOTTIME not behind CLOCK_MONOTONIC", ns_of(b) >= ns_of(a), ns_of(b) - ns_of(a));
    cgt(0, a); r = cgt(11, b);
    check("CLOCK_TAI: realtime plus the TAI offset (0 to 40 s)",
          r == 0 && ns_of(b) - ns_of(a) >= 0 && ns_of(b) - ns_of(a) < 41000000000L, r);

    r = sc(SYS_clock_getres, 1, (i64)a, 0, 0);
    check("clock_getres(CLOCK_MONOTONIC): at most 1 us", r == 0 && a[0] == 0 && a[1] > 0 && a[1] <= 1000, a[1]);
    r = sc(SYS_clock_getres, 6, (i64)a, 0, 0);
    check("clock_getres(CLOCK_MONOTONIC_COARSE): a clock tick, 1 to 20 ms",
          r == 0 && a[0] == 0 && a[1] >= 1000000 && a[1] <= 20000000, a[1]);
    check("clock_getres with NULL", sc(SYS_clock_getres, 0, 0, 0, 0) == 0, 0);
    check("clock_getres bad clock: -EINVAL", sc(SYS_clock_getres, 10, (i64)a, 0, 0) == -EINVAL, 0);
    check("clock_gettime bad clock: -EINVAL", cgt(10, a) == -EINVAL, 0);

    cgt(2, a);
    busy_ms(300);
    cgt(2, b);
    check("CLOCK_PROCESS_CPUTIME_ID counts a 300 ms busy loop",
          ns_of(b) - ns_of(a) >= 150000000L && ns_of(b) - ns_of(a) <= 600000000L, ns_of(b) - ns_of(a));
    cgt(3, a);
    busy_ms(300);
    cgt(3, b);
    check("CLOCK_THREAD_CPUTIME_ID counts it too",
          ns_of(b) - ns_of(a) >= 150000000L && ns_of(b) - ns_of(a) <= 600000000L, ns_of(b) - ns_of(a));
    r = cgt((int)((~0U << 3) | 2), a);
    check("CPU clock of pid 0 (this process), as clock_getcpuclockid makes it", r == 0 && ns_of(a) >= 300000000L, r);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0) { busy_ms(600); sc(SYS_exit_group, 0, 0, 0, 0); }
    nap(100);
    r = cgt((int)((~(u32)pid << 3) | 2), a);
    nap(300);
    cgt((int)((~(u32)pid << 3) | 2), b);
    check("CPU clock of another process grows while it runs", r == 0 && ns_of(b) - ns_of(a) >= 100000000L, r);
    status = wait_child(pid);
    check("CPU clock of a missing process: -EINVAL", cgt((int)((~(u32)999999 << 3) | 2), a) == -EINVAL, status);
}

/* --- membarrier with rseq: another thread's critical section is aborted --- */

extern i64 l9_clone_thread(u64 flags, void *stack_top, void (*fn)(void));
__asm__(".text\n"
        ".globl l9_clone_thread\n"
        "l9_clone_thread:\n"
        "    mov %rdx, %r9\n"
        "    mov $56, %eax\n"
        "    xor %edx, %edx\n"
        "    xor %r10d, %r10d\n"
        "    xor %r8d, %r8d\n"
        "    syscall\n"
        "    test %rax, %rax\n"
        "    jnz 1f\n"
        "    xor %ebp, %ebp\n"
        "    and $-16, %rsp\n"
        "    call *%r9\n"
        "    mov $60, %eax\n"
        "    xor %edi, %edi\n"
        "    syscall\n"
        "    hlt\n"
        "1:  ret\n");

static struct rseq_area thread_area;
static volatile int thread_ready, thread_done;
static volatile i64 thread_result;
static volatile u64 thread_cycles;
static u8 thread_stack[65536] __attribute__((aligned(16)));

static void cs_thread(void)
{
    sc(SYS_rseq, (i64)&thread_area, 32, 0, RSEQ_SIG);
    thread_area.rseq_cs = (u64)&cs;
    thread_ready = 1;
    thread_result = l9_rseq_spin(thread_cycles);
    sc(SYS_rseq, (i64)&thread_area, 32, 1, RSEQ_SIG);
    thread_done = 1;
}

static u64 rdtsc_now(void) { u32 lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return ((u64)hi << 32) | lo; }

static void membarrier_rseq_test(void)
{
    i64 q = sc(SYS_membarrier, 0, 0, 0, 0), r, t0[2], t1[2];
    u64 c0, per_ms;
    int attempt, aborted = 0, tries;

    check("membarrier QUERY lists the rseq commands", q > 0 && (q & 0x80) && (q & 0x100), q);
    check("membarrier PRIVATE_EXPEDITED_RSEQ before registering: -EPERM", sc(SYS_membarrier, 0x80, 0, 0, 0) == -EPERM, 0);
    check("membarrier REGISTER_PRIVATE_EXPEDITED_RSEQ", sc(SYS_membarrier, 0x100, 0, 0, 0) == 0, 0);
    check("membarrier GET_REGISTRATIONS shows it", (sc(SYS_membarrier, 0x200, 0, 0, 0) & 0x100) != 0, 0);
    check("membarrier PRIVATE_EXPEDITED_RSEQ with no other thread", sc(SYS_membarrier, 0x80, 0, 0, 0) == 0, 0);
    check("membarrier FLAG_CPU on another command: -EINVAL", sc(SYS_membarrier, 0x8, 1, 0, 0) == -EINVAL, 0);
    r = sc(SYS_membarrier, 0x80, 1, 99999, 0);
    check("membarrier PRIVATE_EXPEDITED_RSEQ, FLAG_CPU, no such processor: 0", r == 0, r);
    r = sc(SYS_membarrier, 0x80, 1, -1, 0);
    check("membarrier PRIVATE_EXPEDITED_RSEQ, FLAG_CPU -1: 0", r == 0, r);

    c0 = rdtsc_now();
    nap(100);
    per_ms = (rdtsc_now() - c0) / 100;
    cs.version = 0;
    cs.flags = 0;
    cs.start_ip = (u64)l9_cs_start;
    cs.post_commit_offset = (u64)(l9_cs_post - l9_cs_start);
    cs.abort_ip = (u64)l9_cs_abort;
    for (attempt = 0; attempt < 20 && !aborted; attempt++)
    {
        thread_ready = 0;
        thread_done = 0;
        thread_result = -1;
        thread_cycles = per_ms * 5000;
        r = l9_clone_thread(0x50f00, thread_stack + sizeof(thread_stack), cs_thread);
        if (r <= 0) { check("clone a thread", 0, r); return; }
        for (tries = 0; !thread_ready && tries < 3000; tries++) nap(1);
        nap(10);
        if (thread_done) { while (!thread_done) nap(1); continue; }
        cgt(1, t0);
        sc(SYS_membarrier, 0x80, 0, 0, 0);
        for (tries = 0; !thread_done && tries < 6000; tries++) nap(1);
        cgt(1, t1);
        if (thread_done && thread_result == 1 && ns_of(t1) - ns_of(t0) < 1000000000L) aborted = 1;
        else while (!thread_done) nap(1);
        nap(20);
    }
    check("membarrier PRIVATE_EXPEDITED_RSEQ aborts another thread's critical section at once", aborted, attempt);
}

/* --- getrandom: large requests, signals --- */

static void getrandom_big_test(void)
{
    u64 len = 64UL << 20;
    i64 buf = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0), r, pid;

    if (buf < 0) { check("mmap 64 MiB", 0, buf); return; }
    r = sc(SYS_getrandom, buf, (i64)len, 0, 0);
    check("getrandom 64 MiB in one call", r == (i64)len, r);
    munmap((void *)buf, len);

    {
        int go[2];
        char c = 'g';
        sc(SYS_pipe, (i64)go, 0, 0, 0);
        usr1_count = 0;
        set_handler(10, (void *)usr1_handler, 0x10000000);
        pid = sc(SYS_fork, 0, 0, 0, 0);
        if (pid == 0)
        {
            sc(SYS_read, go[0], (i64)&c, 1, 0);
            nap(20);
            sc(SYS_kill, sc(SYS_getppid, 0, 0, 0, 0), 10, 0, 0);
            sc(SYS_exit_group, 0, 0, 0, 0);
        }
        if (pid < 0)
        {
            check("fork for the getrandom signal test", 0, pid);
            return;
        }
        len = 256UL << 20;
        buf = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        sc(SYS_write, go[1], (i64)&c, 1, 0);
        r = (buf < 0) ? buf : sc(SYS_getrandom, buf, (i64)len, 0, 0);
        wait_child(pid);
        sc(SYS_close, go[0], 0, 0, 0);
        sc(SYS_close, go[1], 0, 0, 0);
        check("getrandom interrupted by a signal: a partial count, whole pages",
              r > 0 && r < (i64)len && (r % 4096) == 0 && usr1_count == 1, r);
    }
    munmap((void *)buf, len);
}

static int main_c(int argc, char **argv)
{
    if (argc > 1 && argv[1][0] == 'a')
    {
        static const char hexd[] = "0123456789abcdef";
        char line[64];
        u8 *at = (u8 *)aux(25);
        int i, n = 0;
        const char *p = "L9 ATRANDOM ";
        for (i = 0; p[i]; i++) line[n++] = p[i];
        for (i = 0; i < 16; i++) { line[n++] = hexd[at ? at[i] >> 4 : 0]; line[n++] = hexd[at ? at[i] & 15 : 0]; }
        line[n++] = '\n';
        sc(SYS_write, 1, (i64)line, n, 0);
        return 0;
    }
    set_handler(11, (void *)fault_handler, 4 | 0x40000000);
    set_handler(7, (void *)fault_handler, 4 | 0x40000000);
    random_test();
    statx_test();
    sendfile_test();
    mremap_test();
    rseq_test();
    vdso_test();
    clock_test();
    membarrier_rseq_test();
    getrandom_big_test();
    out("L9 DONE ");
    out_num(failures);
    out("\n");
    return failures;
}

__attribute__((used)) static void start_c(u64 *sp)
{
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    u64 *e = sp + 1 + argc + 1;
    while (*e) e++;
    auxv = e + 1;
    sc(SYS_exit_group, main_c(argc, argv), 0, 0, 0);
}

__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xor %ebp, %ebp\n"
        "    mov %rsp, %rdi\n"
        "    and $-16, %rsp\n"
        "    call start_c\n"
        "    hlt\n");
