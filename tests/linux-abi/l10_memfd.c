/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l10_memfd.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of memfd_create, file
 *              seals (F_ADD_SEALS, F_GET_SEALS), /dev/shm as shm_open uses it,
 *              ftruncate, truncate, statfs and fstatfs.
 *
 * Prints "L10 PASS <name>" or "L10 FAIL <name> <value>", then
 * "L10 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l10memfd.exe l10_memfd.c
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
#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_fstat       5
#define SYS_lseek       8
#define SYS_mmap        9
#define SYS_mprotect    10
#define SYS_munmap      11
#define SYS_pread64     17
#define SYS_pwrite64    18
#define SYS_fork        57
#define SYS_wait4       61
#define SYS_fcntl       72
#define SYS_truncate    76
#define SYS_ftruncate   77
#define SYS_mkdir       83
#define SYS_unlink      87
#define SYS_readlink    89
#define SYS_exit_group  231
#define SYS_memfd_create 319

/* include/uapi/linux/memfd.h, include/uapi/linux/fcntl.h */
#define MFD_CLOEXEC         1
#define MFD_ALLOW_SEALING   2
#define MFD_HUGETLB         4
#define F_GETFD             1
#define F_ADD_SEALS         1033
#define F_GET_SEALS         1034
#define F_SEAL_SEAL         1
#define F_SEAL_SHRINK       2
#define F_SEAL_GROW         4
#define F_SEAL_WRITE        8
#define F_SEAL_FUTURE_WRITE 0x10

#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR   2
#define O_CREAT  0100
#define O_EXCL   0200
#define O_TRUNC  01000
#define PROT_READ  1
#define PROT_WRITE 2
#define MAP_SHARED  1
#define MAP_PRIVATE 2

#define EPERM  1
#define ENOENT 2
#define EBADF  9
#define EACCES 13
#define EFAULT 14
#define EBUSY  16
#define EISDIR 21
#define EINVAL 22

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
    out(ok ? "L10 PASS " : "L10 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static int mcmp(const void *a, const void *b, u64 n)
{
    const u8 *x = a, *y = b;
    for (; n; n--, x++, y++) if (*x != *y) return 1;
    return 0;
}

static i64 mmap(void *a, u64 l, int p, int f, int fd, i64 o) { return sc6(SYS_mmap, (i64)a, (i64)l, p, f, fd, o); }
static i64 seals(int fd) { return sc(SYS_fcntl, fd, F_GET_SEALS, 0, 0); }
static i64 add_seals(int fd, i64 s) { return sc(SYS_fcntl, fd, F_ADD_SEALS, s, 0); }
static i64 fsize(int fd) { i64 st[18]; return sc(SYS_fstat, fd, (i64)st, 0, 0) == 0 ? st[6] : -1; }
static i64 wait_child(i64 pid) { int status = -1; i64 r; do { r = sc(SYS_wait4, pid, (i64)&status, 0, 0); } while (r == -4); return status; }

static void memfd_basic(void)
{
    i64 st[18], r;
    char buf[64], link[128];
    int fd = (int)sc(SYS_memfd_create, (i64)"l10 test", 0, 0, 0);

    check("memfd_create", fd >= 0, fd);
    if (fd < 0) return;
    r = sc(SYS_fstat, fd, (i64)st, 0, 0);
    check("fstat: regular file, empty", r == 0 && ((u32)st[3] & 0170000) == 0100000 && st[6] == 0, st[3]);
    check("not close-on-exec without MFD_CLOEXEC", sc(SYS_fcntl, fd, F_GETFD, 0, 0) == 0, 0);
    r = sc(SYS_write, fd, (i64)"hello memfd", 11, 0);
    check("write", r == 11, r);
    check("size follows writes", fsize(fd) == 11, fsize(fd));
    r = sc(SYS_pread64, fd, (i64)buf, 64, 0);
    check("pread back", r == 11 && mcmp(buf, "hello memfd", 11) == 0, r);
    r = sc(SYS_readlink, (i64)"/proc/self/fd/3", (i64)link, sizeof(link), 0);
    if (fd == 3)
        check("readlink /proc/self/fd: /memfd:<name> (deleted)",
              r == 25 && mcmp(link, "/memfd:l10 test (deleted)", 25) == 0, r);
    check("F_GET_SEALS without MFD_ALLOW_SEALING: F_SEAL_SEAL", seals(fd) == F_SEAL_SEAL, seals(fd));
    check("F_ADD_SEALS without MFD_ALLOW_SEALING: -EPERM", add_seals(fd, F_SEAL_GROW) == -EPERM, 0);

    r = sc(SYS_ftruncate, fd, 3 * 4096, 0, 0);
    check("ftruncate grows", r == 0 && fsize(fd) == 3 * 4096, r);
    r = sc(SYS_pread64, fd, (i64)buf, 4, 4096);
    check("grown part reads zero", r == 4 && buf[0] == 0 && buf[3] == 0, r);
    check("ftruncate negative: -EINVAL", sc(SYS_ftruncate, fd, -1, 0, 0) == -EINVAL, 0);

    volatile u8 *m = (volatile u8 *)mmap(0, 3 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check("mmap MAP_SHARED", (i64)m > 0, (i64)m);
    if ((i64)m > 0)
    {
        check("mapping shows the written bytes", mcmp((void *)m, "hello memfd", 11) == 0, m[0]);
        m[8192] = 'Z';
        r = sc(SYS_pread64, fd, (i64)buf, 1, 8192);
        check("store in the mapping is seen by read", r == 1 && buf[0] == 'Z', buf[0]);
        i64 pid = sc(SYS_fork, 0, 0, 0, 0);
        if (pid == 0)
        {
            m[1] = 'A';
            sc(SYS_pwrite64, fd, (i64)"B", 1, 2);
            sc(SYS_exit_group, 0, 0, 0, 0);
        }
        wait_child(pid);
        check("forked child's store and write seen by the parent", m[1] == 'A' && m[2] == 'B', m[1]);
        sc(SYS_munmap, (i64)m, 3 * 4096, 0, 0);
    }
    sc(SYS_close, fd, 0, 0, 0);

    fd = (int)sc(SYS_memfd_create, (i64)"x", MFD_CLOEXEC, 0, 0);
    check("MFD_CLOEXEC sets close-on-exec", fd >= 0 && sc(SYS_fcntl, fd, F_GETFD, 0, 0) == 1, 0);
    sc(SYS_close, fd, 0, 0, 0);
    check("unknown flag: -EINVAL", sc(SYS_memfd_create, (i64)"x", 0x100, 0, 0) == -EINVAL, 0);
    {
        static char longname[260];
        int i;
        for (i = 0; i < 249; i++) longname[i] = 'n';
        longname[249] = 0;
        fd = (int)sc(SYS_memfd_create, (i64)longname, 0, 0, 0);
        check("name of 249 bytes is accepted", fd >= 0, fd);
        sc(SYS_close, fd, 0, 0, 0);
        longname[249] = 'n';
        longname[250] = 0;
        check("name of 250 bytes: -EINVAL", sc(SYS_memfd_create, (i64)longname, 0, 0, 0) == -EINVAL, 0);
    }
    check("bad name pointer: -EFAULT", sc(SYS_memfd_create, 16, 0, 0, 0) == -EFAULT, 0);
}

static void memfd_seals(void)
{
    i64 r;
    char buf[16];
    int fd = (int)sc(SYS_memfd_create, (i64)"sealed", MFD_ALLOW_SEALING, 0, 0);

    check("memfd_create(MFD_ALLOW_SEALING)", fd >= 0, fd);
    if (fd < 0) return;
    check("no seals at first", seals(fd) == 0, seals(fd));
    sc(SYS_ftruncate, fd, 8192, 0, 0);

    check("F_SEAL_SHRINK", add_seals(fd, F_SEAL_SHRINK) == 0 && seals(fd) == F_SEAL_SHRINK, seals(fd));
    check("shrink refused: -EPERM", sc(SYS_ftruncate, fd, 4096, 0, 0) == -EPERM && fsize(fd) == 8192, fsize(fd));
    check("grow still allowed", sc(SYS_ftruncate, fd, 3 * 4096, 0, 0) == 0 && fsize(fd) == 3 * 4096, fsize(fd));

    check("F_SEAL_GROW", add_seals(fd, F_SEAL_GROW) == 0 && seals(fd) == (F_SEAL_SHRINK | F_SEAL_GROW), seals(fd));
    check("grow refused: -EPERM", sc(SYS_ftruncate, fd, 4 * 4096, 0, 0) == -EPERM, 0);
    check("same size is allowed", sc(SYS_ftruncate, fd, 3 * 4096, 0, 0) == 0, 0);
    r = sc(SYS_pwrite64, fd, (i64)"inside", 6, 100);
    check("write inside the file", r == 6, r);
    r = sc(SYS_pwrite64, fd, (i64)"x", 1, 3 * 4096);
    check("write at the end: -EPERM", r == -EPERM && fsize(fd) == 3 * 4096, r);
    {
        static char big[8192];
        r = sc(SYS_pwrite64, fd, (i64)big, 8192, 2 * 4096 + 100);
        check("write across the end: -EPERM, nothing grows", r == -EPERM && fsize(fd) == 3 * 4096, r);
        r = sc(SYS_pwrite64, fd, (i64)big, 4096, 2 * 4096);
        check("write ending exactly at the end", r == 4096 && fsize(fd) == 3 * 4096, r);
    }

    volatile u8 *w = (volatile u8 *)mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check("writable shared mapping", (i64)w > 0, (i64)w);
    check("F_SEAL_WRITE with a writable shared mapping: -EBUSY", add_seals(fd, F_SEAL_WRITE) == -EBUSY, 0);
    check("seals unchanged after -EBUSY", seals(fd) == (F_SEAL_SHRINK | F_SEAL_GROW), seals(fd));
    check("the mapping stays writable after -EBUSY",
          sc(SYS_mprotect, (i64)w, 4096, PROT_READ | PROT_WRITE, 0) == 0, 0);
    w[0] = 'w';
    sc(SYS_munmap, (i64)w, 4096, 0, 0);

    volatile u8 *ro = (volatile u8 *)mmap(0, 4096, PROT_READ, MAP_SHARED, fd, 0);
    check("read-only shared mapping", (i64)ro > 0, (i64)ro);
    check("F_SEAL_WRITE with a read-only shared mapping: -EBUSY too", add_seals(fd, F_SEAL_WRITE) == -EBUSY, 0);
    sc(SYS_munmap, (i64)ro, 4096, 0, 0);
    check("F_SEAL_WRITE with no shared mapping", add_seals(fd, F_SEAL_WRITE) == 0 &&
          seals(fd) == (F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE), seals(fd));
    check("write refused: -EPERM", sc(SYS_pwrite64, fd, (i64)"y", 1, 0) == -EPERM, 0);
    r = sc(SYS_pread64, fd, (i64)buf, 1, 0);
    check("content kept", r == 1 && buf[0] == 'w', buf[0]);
    check("new writable shared mapping: -EPERM",
          mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == -EPERM, 0);
    ro = (volatile u8 *)mmap(0, 4096, PROT_READ, MAP_SHARED, fd, 0);
    check("new read-only shared mapping is allowed", (i64)ro > 0 && ro[0] == 'w', (i64)ro);
    check("mprotect of it to writable: -EACCES",
          sc(SYS_mprotect, (i64)ro, 4096, PROT_READ | PROT_WRITE, 0) == -EACCES, 0);
    volatile u8 *pr = (volatile u8 *)mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    check("writable private mapping is still allowed", (i64)pr > 0, (i64)pr);
    if ((i64)pr > 0)
    {
        pr[0] = 'p';
        r = sc(SYS_pread64, fd, (i64)buf, 1, 0);
        check("private store does not reach the file", r == 1 && buf[0] == 'w', buf[0]);
    }
    {
        i64 pid = sc(SYS_fork, 0, 0, 0, 0);
        if (pid == 0)
        {
            int bad = sc(SYS_mprotect, (i64)ro, 4096, PROT_READ | PROT_WRITE, 0) != -EACCES ||
                      sc(SYS_pwrite64, fd, (i64)"c", 1, 0) != -EPERM;
            sc(SYS_exit_group, bad, 0, 0, 0);
        }
        check("seals hold in a forked child", wait_child(pid) == 0, 0);
    }

    check("F_SEAL_SEAL", add_seals(fd, F_SEAL_SEAL) == 0, 0);
    check("then any F_ADD_SEALS: -EPERM", add_seals(fd, F_SEAL_FUTURE_WRITE) == -EPERM, 0);
    check("unknown seal bit: -EINVAL", add_seals(fd, 0x1000) == -EINVAL, 0);
    sc(SYS_close, fd, 0, 0, 0);

    fd = (int)sc(SYS_memfd_create, (i64)"future", MFD_ALLOW_SEALING, 0, 0);
    sc(SYS_ftruncate, fd, 4096, 0, 0);
    w = (volatile u8 *)mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check("F_SEAL_FUTURE_WRITE with a writable mapping", add_seals(fd, F_SEAL_FUTURE_WRITE) == 0, 0);
    w[5] = 'f';
    r = sc(SYS_pread64, fd, (i64)buf, 1, 5);
    check("the existing mapping still writes", r == 1 && buf[0] == 'f', buf[0]);
    check("write(): -EPERM", sc(SYS_pwrite64, fd, (i64)"y", 1, 0) == -EPERM, 0);
    check("new writable shared mapping: -EPERM",
          mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == -EPERM, 0);
    sc(SYS_close, fd, 0, 0, 0);

    fd = (int)sc(SYS_open, (i64)"/dev/shm/l10_plain", O_RDWR | O_CREAT | O_TRUNC, 0600, 0);
    check("F_GET_SEALS on a plain tmpfs file: F_SEAL_SEAL", seals(fd) == F_SEAL_SEAL, seals(fd));
    check("F_ADD_SEALS on it: -EPERM", add_seals(fd, F_SEAL_GROW) == -EPERM, 0);
    sc(SYS_close, fd, 0, 0, 0);
    sc(SYS_unlink, (i64)"/dev/shm/l10_plain", 0, 0, 0);
    {
        int p[2];
        sc(22 /* pipe */, (i64)p, 0, 0, 0);
        check("F_GET_SEALS on a pipe: -EINVAL", seals(p[0]) == -EINVAL, seals(p[0]));
        sc(SYS_close, p[0], 0, 0, 0);
        sc(SYS_close, p[1], 0, 0, 0);
    }
}

static void dev_shm(void)
{
    i64 st[18], r;
    int fd;

    r = sc(4 /* stat */, (i64)"/dev/shm", (i64)st, 0, 0);
    check("/dev/shm is a directory, mode 1777",
          r == 0 && ((u32)st[3] & 0170000) == 0040000 && ((u32)st[3] & 07777) == 01777, st[3]);
    sc(SYS_unlink, (i64)"/dev/shm/l10.shm", 0, 0, 0);
    fd = (int)sc(SYS_open, (i64)"/dev/shm/l10.shm", O_RDWR | O_CREAT | O_EXCL, 0600, 0);
    check("shm_open: O_CREAT|O_EXCL in /dev/shm", fd >= 0, fd);
    if (fd < 0) return;
    check("ftruncate", sc(SYS_ftruncate, fd, 2 * 4096, 0, 0) == 0 && fsize(fd) == 2 * 4096, fsize(fd));
    volatile u32 *m = (volatile u32 *)mmap(0, 2 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check("mmap MAP_SHARED", (i64)m > 0, (i64)m);
    if ((i64)m <= 0) return;
    m[0] = 0;
    i64 pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        int other = (int)sc(SYS_open, (i64)"/dev/shm/l10.shm", O_RDWR, 0, 0);
        volatile u32 *c = (volatile u32 *)mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, other, 0);
        if ((i64)c > 0) c[0] = 0x1234;
        sc(SYS_exit_group, (i64)c > 0 ? 0 : 1, 0, 0, 0);
    }
    check("child opened by name and mapped", wait_child(pid) == 0, 0);
    check("parent sees the child's store", m[0] == 0x1234, m[0]);
    check("shm_unlink", sc(SYS_unlink, (i64)"/dev/shm/l10.shm", 0, 0, 0) == 0, 0);
    check("gone after unlink", sc(SYS_open, (i64)"/dev/shm/l10.shm", O_RDWR, 0, 0) == -ENOENT, 0);
    m[1] = 7;
    check("mapping survives the unlink", m[1] == 7, 0);
    sc(SYS_close, fd, 0, 0, 0);
}

static void truncates(void)
{
    char buf[8];
    i64 r;
    int fd = (int)sc(SYS_open, (i64)"/tmp/l10_t", O_RDWR | O_CREAT | O_TRUNC, 0600, 0);

    sc(SYS_write, fd, (i64)"0123456789", 10, 0);
    check("truncate by path shrinks", sc(SYS_truncate, (i64)"/tmp/l10_t", 4, 0, 0) == 0 && fsize(fd) == 4, fsize(fd));
    check("truncate by path grows", sc(SYS_truncate, (i64)"/tmp/l10_t", 6, 0, 0) == 0 && fsize(fd) == 6, fsize(fd));
    r = sc(SYS_pread64, fd, (i64)buf, 8, 0);
    check("content after shrink and grow", r == 6 && mcmp(buf, "0123\0\0", 6) == 0, r);
    check("truncate of a missing file: -ENOENT", sc(SYS_truncate, (i64)"/tmp/l10_none", 0, 0, 0) == -ENOENT, 0);
    check("truncate of a directory: -EISDIR", sc(SYS_truncate, (i64)"/tmp", 0, 0, 0) == -EISDIR, 0);
    check("truncate negative: -EINVAL", sc(SYS_truncate, (i64)"/tmp/l10_t", -1, 0, 0) == -EINVAL, 0);
    check("truncate bad path pointer: -EFAULT", sc(SYS_truncate, 16, 0, 0, 0) == -EFAULT, 0);
    sc(SYS_close, fd, 0, 0, 0);
    fd = (int)sc(SYS_open, (i64)"/tmp/l10_t", O_RDONLY, 0, 0);
    check("ftruncate of a read-only descriptor: -EINVAL", sc(SYS_ftruncate, fd, 0, 0, 0) == -EINVAL, 0);
    sc(SYS_close, fd, 0, 0, 0);
    fd = (int)sc(SYS_open, (i64)"/tmp", O_RDONLY, 0, 0);
    check("ftruncate of a directory: -EINVAL", sc(SYS_ftruncate, fd, 0, 0, 0) == -EINVAL, 0);
    sc(SYS_close, fd, 0, 0, 0);
    check("ftruncate of a closed descriptor: -EBADF", sc(SYS_ftruncate, 999, 0, 0, 0) == -EBADF, 0);
    sc(SYS_unlink, (i64)"/tmp/l10_t", 0, 0, 0);
}

/* struct statfs on x86-64 (asm-generic/statfs.h): 15 longs */
#define SYS_statfs  137
#define SYS_fstatfs 138
#define TMPFS_MAGIC 0x01021994
#define PROC_SUPER_MAGIC 0x9fa0
#define PIPEFS_MAGIC 0x50495045

static void statfs_test(void)
{
    i64 f[15], r;
    int p[2], fd;

    for (r = 0; r < 15; r++) f[r] = -7;
    r = sc(SYS_statfs, (i64)"/dev/shm", (i64)f, 0, 0);
    check("statfs /dev/shm: tmpfs, 4 KiB blocks", r == 0 && f[0] == TMPFS_MAGIC && f[1] == 4096 && f[9] == 4096, f[0]);
    check("statfs: blocks, free and available are consistent",
          f[2] > 0 && f[3] >= 0 && f[3] <= f[2] && f[4] <= f[3], f[3]);
    check("statfs: name length 255, ST_VALID set", f[8] == 255 && (f[10] & 0x20), f[8]);
    check("statfs: spare words zero", f[11] == 0 && f[12] == 0 && f[13] == 0 && f[14] == 0, f[11]);
    r = sc(SYS_statfs, (i64)"/proc/self", (i64)f, 0, 0);
    check("statfs /proc/self: proc", r == 0 && f[0] == PROC_SUPER_MAGIC, f[0]);
    check("statfs of a missing path: -ENOENT", sc(SYS_statfs, (i64)"/tmp/l10_no/such", (i64)f, 0, 0) == -ENOENT, 0);
    check("statfs bad buffer: -EFAULT", sc(SYS_statfs, (i64)"/dev/shm", 16, 0, 0) == -EFAULT, 0);
    check("statfs bad path pointer: -EFAULT", sc(SYS_statfs, 16, (i64)f, 0, 0) == -EFAULT, 0);
    fd = (int)sc(SYS_memfd_create, (i64)"statfs", 0, 0, 0);
    r = sc(SYS_fstatfs, fd, (i64)f, 0, 0);
    check("fstatfs of a memfd: tmpfs", r == 0 && f[0] == TMPFS_MAGIC, f[0]);
    sc(SYS_close, fd, 0, 0, 0);
    sc(22 /* pipe */, (i64)p, 0, 0, 0);
    r = sc(SYS_fstatfs, p[0], (i64)f, 0, 0);
    check("fstatfs of a pipe: pipefs", r == 0 && f[0] == PIPEFS_MAGIC, f[0]);
    sc(SYS_close, p[0], 0, 0, 0);
    sc(SYS_close, p[1], 0, 0, 0);
    check("fstatfs bad descriptor: -EBADF", sc(SYS_fstatfs, 999, (i64)f, 0, 0) == -EBADF, 0);
}

static int main_c(void)
{
    statfs_test();
    memfd_basic();
    memfd_seals();
    dev_shm();
    truncates();
    out("L10 DONE ");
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
