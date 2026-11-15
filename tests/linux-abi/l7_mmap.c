/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l7_mmap.c
 * PURPOSE:     Freestanding Linux x86-64 test of memory mappings (no libc)
 *
 * What a dynamic loader and a malloc rely on, at 4 KB granularity:
 *   - munmap of part of a mapping leaves the rest, and the hole faults;
 *   - MAP_FIXED into a hole, over a mapping (old contents gone), and at a
 *     free address that is not 64 KB aligned; MAP_FIXED_NOREPLACE;
 *   - a hint address is used when it is free;
 *   - mprotect of single pages (write then faults with SEGV_ACCERR), and
 *     -ENOMEM over a hole;
 *   - a private file mapping at an offset: right bytes, zero tail, the
 *     file's read position untouched, writes do not reach the file;
 *   - /proc/self/maps shows each page with its permissions, and nothing
 *     for unmapped pages;
 *   - all of it still works in a forked child, without touching the parent;
 *   - MAP_SHARED | MAP_ANONYMOUS is shared with a forked child both ways, also
 *     after the child unmaps or protects part of it, and a futex in it works
 *     between the two processes (FUTEX_WAIT in the child, FUTEX_WAKE here);
 *   - MAP_SHARED file mappings: stores reach the file (read, pread), write
 *     and pwrite reach the mapping, a forked child and a second mapping see
 *     the same pages, ftruncate growing the file under a mapping, msync,
 *     and a read-only descriptor refuses PROT_WRITE (mmap and mprotect);
 *   - madvise: MADV_DONTNEED gives zero pages for private memory and keeps
 *     shared memory, hints, MADV_FREE, bad input; sched_yield.
 *
 * Prints "L7 PASS <name>" or "L7 FAIL <name> <value>" per check, then
 * "L7 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l7mmap.exe l7_mmap.c
 */

typedef unsigned long u64;
typedef long i64;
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
#define SYS_msync           26
#define SYS_ftruncate       77
#define SYS_mmap            9
#define SYS_mprotect        10
#define SYS_munmap          11
#define SYS_rt_sigaction    13
#define SYS_sched_yield     24
#define SYS_madvise         28
#define SYS_nanosleep       35
#define SYS_pread64         17
#define SYS_pwrite64        18
#define SYS_fork            57
#define SYS_wait4           61
#define SYS_unlink          87
#define SYS_futex           202
#define SYS_exit_group      231

/* asm-generic/mman-common.h, asm-generic/mman.h */
#define PROT_NONE   0
#define PROT_READ   1
#define PROT_WRITE  2
#define PROT_EXEC   4
#define MAP_SHARED  0x01
#define MAP_PRIVATE 0x02
#define MAP_FIXED   0x10
#define MAP_ANON    0x20
#define MAP_FIXED_NOREPLACE 0x100000

#define PAGE 4096UL
#define EBADF   9
#define ENOMEM  12
#define EEXIST  17
#define EINVAL  22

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
    out(ok ? "L7 PASS " : "L7 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static i64 mmap(void *addr, u64 len, int prot, int flags, int fd, i64 off)
{
    return sc6(SYS_mmap, (i64)addr, (i64)len, prot, flags, fd, off);
}
static i64 munmap(void *addr, u64 len) { return sc(SYS_munmap, (i64)addr, (i64)len, 0, 0); }
static i64 mprotect(void *addr, u64 len, int prot) { return sc(SYS_mprotect, (i64)addr, (i64)len, prot, 0); }

/* --- probing an address: 0 it worked, else the SIGSEGV si_code (1 MAPERR, 2 ACCERR) --- */

__asm__(".text\n"
        "restore_rt:\n"
        "    mov $15, %eax\n"
        "    syscall\n"
        "    hlt\n");
extern void restore_rt(void);

struct ksigaction { void *handler; u64 flags; void *restorer; u64 mask; };

static volatile i64 fault_code;
u64 fault_resume;

static void fault_handler(int sig, void *info, void *uc)
{
    u64 *mc = (u64 *)((char *)uc + 40);
    (void)sig;
    fault_code = *(int *)((char *)info + 8);
    mc[16] = fault_resume;      /* rip */
}

static void install_handler(void)
{
    /* SA_RESTORER | SA_SIGINFO | SA_NODEFER */
    struct ksigaction act = { (void *)fault_handler, 0x04000000 | 4 | 0x40000000, (void *)restore_rt, 0 };
    sc(SYS_rt_sigaction, 11, (i64)&act, 0, 8);
    sc(SYS_rt_sigaction, 7, (i64)&act, 0, 8);
}

__attribute__((noinline)) static i64 probe_read(volatile u8 *p)
{
    fault_code = 0;
    __asm__ volatile("lea 1f(%%rip), %%rax\n mov %%rax, fault_resume(%%rip)\n"
                     "movb (%0), %%al\n"
                     "1:\n" : : "r"(p) : "rax", "memory");
    return fault_code;
}

__attribute__((noinline)) static i64 probe_write(volatile u8 *p, u8 v)
{
    fault_code = 0;
    __asm__ volatile("lea 1f(%%rip), %%rax\n mov %%rax, fault_resume(%%rip)\n"
                     "movb %1, (%0)\n"
                     "1:\n" : : "r"(p), "r"(v) : "rax", "memory");
    return fault_code;
}

/* --- /proc/self/maps: the permission string of the line that covers addr --- */

static char maps[65536];
static i64 maps_len;

static void read_maps(void)
{
    i64 fd = sc(SYS_open, (i64)"/proc/self/maps", 0, 0, 0), n;

    maps_len = 0;
    if (fd < 0) return;
    while (maps_len < (i64)sizeof(maps) - 1 &&
           (n = sc(SYS_read, fd, (i64)(maps + maps_len), (i64)sizeof(maps) - 1 - maps_len, 0)) > 0)
        maps_len += n;
    maps[maps_len] = 0;
    sc(SYS_close, fd, 0, 0, 0);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* 4 characters such as "rw-p" packed into an int, or 0 if no line covers addr.
 * *rest gets a pointer to the rest of that line. */
static int maps_perms(u64 addr, const char **rest)
{
    const char *p = maps, *end = maps + maps_len;

    while (p < end)
    {
        u64 start = 0, stop = 0;
        const char *line = p;

        while (p < end && hexval(*p) >= 0) start = start * 16 + (u64)hexval(*p++);
        if (p < end && *p == '-') p++;
        while (p < end && hexval(*p) >= 0) stop = stop * 16 + (u64)hexval(*p++);
        if (p + 5 <= end && *p == ' ' && p != line && addr >= start && addr < stop)
        {
            if (rest) *rest = p + 5;
            return (p[1] << 24) | (p[2] << 16) | (p[3] << 8) | p[4];
        }
        while (p < end && *p != '\n') p++;
        if (p < end) p++;
    }
    return 0;
}
#define PERMS(a, b, c, d) (((a) << 24) | ((b) << 16) | ((c) << 8) | (d))

static int line_has(const char *rest, const char *word)
{
    u64 n = slen(word), i;
    for (; *rest && *rest != '\n'; rest++)
    {
        for (i = 0; i < n && rest[i] == word[i]; i++) ;
        if (i == n) return 1;
    }
    return 0;
}

/* --- the tests --- */

static void fill(u8 *p, u64 pages, u8 seed)
{
    u64 i;
    for (i = 0; i < pages; i++) p[i * PAGE] = (u8)(seed + i), p[i * PAGE + PAGE - 1] = (u8)(seed + i + 100);
}

static int filled(u8 *p, u64 page, u8 seed)
{
    return p[page * PAGE] == (u8)(seed + page) && p[page * PAGE + PAGE - 1] == (u8)(seed + page + 100);
}

/* The sequence of holes, fixed mappings and protections; used by the parent
 * and again by the forked child. Returns a bit mask of what went wrong. */
static i64 layout_sequence(int report)
{
    u8 *p, *q;
    i64 r, bad = 0;
#define CHECK(name, ok, val) do { if (report) check(name, ok, val); else if (!(ok)) bad |= 1; } while (0)

    r = mmap(0, 16 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    CHECK("mmap 16 pages", r > 0 && (r & (PAGE - 1)) == 0, r);
    if (r <= 0) return bad | 2;
    p = (u8 *)r;
    CHECK("new anonymous memory is zero", p[0] == 0 && p[16 * PAGE - 1] == 0, p[0]);
    fill(p, 16, 10);

    /* a hole of 4 pages in the middle */
    r = munmap(p + 4 * PAGE, 4 * PAGE);
    CHECK("munmap of pages 4-7", r == 0, r);
    CHECK("hole: read faults, SEGV_MAPERR", probe_read(p + 5 * PAGE) == 1, fault_code);
    CHECK("hole: last page faults too", probe_read(p + 7 * PAGE + 100) == 1, fault_code);
    CHECK("page before the hole kept", probe_read(p + 3 * PAGE) == 0 && filled(p, 3, 10), p[3 * PAGE]);
    CHECK("page after the hole kept", probe_read(p + 8 * PAGE) == 0 && filled(p, 8, 10), p[8 * PAGE]);

    /* MAP_FIXED into the hole, at an address that is only 4 KB aligned */
    q = p + 5 * PAGE;
    r = mmap(q, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    CHECK("MAP_FIXED into the hole: that address", r == (i64)q, r);
    CHECK("MAP_FIXED into the hole: zero, writable", q[0] == 0 && probe_write(q + PAGE, 7) == 0 && q[PAGE] == 7,
          fault_code);
    CHECK("rest of the hole still unmapped", probe_read(p + 4 * PAGE) == 1 && probe_read(p + 7 * PAGE) == 1,
          fault_code);

    /* MAP_FIXED over mapped pages: the old contents are gone */
    r = mmap(p + 2 * PAGE, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    CHECK("MAP_FIXED over a mapping: that address", r == (i64)(p + 2 * PAGE), r);
    CHECK("MAP_FIXED over a mapping: fresh zero pages", p[2 * PAGE] == 0 && p[3 * PAGE + PAGE - 1] == 0,
          p[2 * PAGE]);
    CHECK("neighbours kept", filled(p, 1, 10) && filled(p, 8, 10), p[PAGE]);

    /* MAP_FIXED across mapped pages, a hole and mapped pages at once */
    r = mmap(p + 3 * PAGE, 6 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    CHECK("MAP_FIXED across mappings and holes", r == (i64)(p + 3 * PAGE) && p[4 * PAGE] == 0 &&
          p[6 * PAGE] == 0 && p[8 * PAGE] == 0 && probe_write(p + 7 * PAGE, 1) == 0, r);
    CHECK("page 9 kept", filled(p, 9, 10), p[9 * PAGE]);

    r = mmap(p, PAGE, PROT_READ, MAP_PRIVATE | MAP_ANON | MAP_FIXED_NOREPLACE, -1, 0);
    CHECK("MAP_FIXED_NOREPLACE over a mapping: -EEXIST", r == -EEXIST, r);

    /* mprotect of one page */
    r = mprotect(p + 10 * PAGE, PAGE, PROT_READ);
    CHECK("mprotect one page read-only", r == 0, r);
    CHECK("read-only page: read works", probe_read(p + 10 * PAGE) == 0 && filled(p, 10, 10), fault_code);
    CHECK("read-only page: write faults, SEGV_ACCERR", probe_write(p + 10 * PAGE, 1) == 2, fault_code);
    CHECK("pages around it still writable", probe_write(p + 9 * PAGE + 8, 1) == 0 &&
          probe_write(p + 11 * PAGE + 8, 1) == 0, fault_code);
    r = mprotect(p + 10 * PAGE, PAGE, PROT_NONE);
    CHECK("PROT_NONE page: read faults, SEGV_ACCERR", r == 0 && probe_read(p + 10 * PAGE) == 2, fault_code);
    r = mprotect(p + 10 * PAGE, PAGE, PROT_READ | PROT_WRITE);
    CHECK("back to read-write: data still there", r == 0 && filled(p, 10, 10), p[10 * PAGE]);

    r = munmap(p + 12 * PAGE, PAGE);
    r = mprotect(p + 11 * PAGE, 3 * PAGE, PROT_READ);
    CHECK("mprotect over a hole: -ENOMEM", r == -ENOMEM, r);

    /* everything away, holes included */
    r = munmap(p, 16 * PAGE);
    CHECK("munmap of the whole range", r == 0, r);
    CHECK("all of it faults now", probe_read(p) == 1 && probe_read(p + 6 * PAGE) == 1 &&
          probe_read(p + 15 * PAGE) == 1, fault_code);

    /* a free address as a hint is used */
    r = mmap(p + PAGE, 3 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    CHECK("hint address used when free", r == (i64)(p + PAGE), r - (i64)p);
    if (r > 0) munmap((void *)r, 3 * PAGE);

    /* the way a dynamic loader lays out a library: reserve, then fix
     * pieces over it at page-aligned addresses */
    r = mmap(0, 32 * PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    CHECK("reserve 32 pages PROT_NONE", r > 0, r);
    if (r > 0)
    {
        u8 *base = (u8 *)r;
        i64 a = mmap(base + 3 * PAGE, 5 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
        i64 b = mmap(base + 17 * PAGE, 2 * PAGE, PROT_READ, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
        CHECK("loader layout: pieces where asked", a == (i64)(base + 3 * PAGE) && b == (i64)(base + 17 * PAGE), a);
        CHECK("loader layout: piece 1 writable", probe_write(base + 7 * PAGE, 3) == 0, fault_code);
        CHECK("loader layout: piece 2 read-only", probe_read(base + 18 * PAGE) == 0 &&
              probe_write(base + 18 * PAGE, 3) == 2, fault_code);
        CHECK("loader layout: the rest PROT_NONE", probe_read(base) == 2 && probe_read(base + 10 * PAGE) == 2 &&
              probe_read(base + 31 * PAGE) == 2, fault_code);
        r = munmap(base, 32 * PAGE);
        CHECK("loader layout: unmapped in one call", r == 0 && probe_read(base + 4 * PAGE) == 1, r);
    }
#undef CHECK
    return bad;
}

static void file_test(void)
{
    static u8 buf[3 * PAGE];
    static const char path[] = "/tmp/l7_mmap_file";
    i64 fd, r, pos;
    u8 *m;
    u64 i;

    for (i = 0; i < sizeof(buf); i++) buf[i] = (u8)(i * 7 + (i >> 12));
    sc(SYS_unlink, (i64)path, 0, 0, 0);
    fd = sc(SYS_open, (i64)path, 0x42 /* O_RDWR | O_CREAT */, 0644, 0);
    check("file: created", fd >= 0, fd);
    if (fd < 0) return;
    /* 2 pages and 100 bytes: the last mapped page has a zero tail */
    r = sc(SYS_write, fd, (i64)buf, 2 * PAGE + 100, 0);
    check("file: written", r == 2 * PAGE + 100, r);
    sc(SYS_lseek, fd, 123, 0, 0);

    r = mmap(0, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE, (int)fd, PAGE);
    check("file: mmap at offset 4096", r > 0, r);
    if (r > 0)
    {
        int same = 1, zero = 1;
        u8 one;

        m = (u8 *)r;
        for (i = 0; i < PAGE + 100; i++) if (m[i] != buf[PAGE + i]) same = 0;
        for (i = PAGE + 100; i < 2 * PAGE; i++) if (m[i] != 0) zero = 0;
        check("file: bytes from the offset", same, m[0]);
        check("file: zero after the end of the file", zero, 0);
        pos = sc(SYS_lseek, fd, 0, 1 /* SEEK_CUR */, 0);
        check("file: read position not moved", pos == 123, pos);
        m[5] = (u8)(buf[PAGE + 5] + 1);
        r = sc(SYS_pread64, fd, (i64)&one, 1, PAGE + 5);
        check("file: private write does not reach the file", r == 1 && one == buf[PAGE + 5], one);
        check("file: unmapped", munmap(m, 2 * PAGE) == 0 && probe_read(m) == 1, fault_code);
    }
    r = mmap(0, PAGE, PROT_READ, MAP_PRIVATE, (int)fd, 100);
    check("file: unaligned offset: -EINVAL", r == -EINVAL, r);
    sc(SYS_close, fd, 0, 0, 0);
    r = mmap(0, PAGE, PROT_READ, MAP_PRIVATE, (int)fd, 0);
    check("closed descriptor: -EBADF", r == -EBADF, r);
    sc(SYS_unlink, (i64)path, 0, 0, 0);
}

static void maps_test(void)
{
    const char *rest = 0;
    volatile u8 on_stack = 0;
    u8 *r = (u8 *)mmap(0, 3 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    int a, b, c;

    check("maps: mapping made", (i64)r > 0, (i64)r);
    if ((i64)r <= 0) return;
    read_maps();
    check("maps: readable", maps_len > 0, maps_len);
    check("maps: 3 pages rw-p", maps_perms((u64)r, 0) == PERMS('r', 'w', '-', 'p') &&
          maps_perms((u64)r + 3 * PAGE - 1, 0) == PERMS('r', 'w', '-', 'p'), maps_perms((u64)r, 0));

    mprotect(r + PAGE, PAGE, PROT_READ);
    read_maps();
    a = maps_perms((u64)r, 0); b = maps_perms((u64)r + PAGE, 0); c = maps_perms((u64)r + 2 * PAGE, 0);
    check("maps: after mprotect rw-p, r--p, rw-p", a == PERMS('r', 'w', '-', 'p') &&
          b == PERMS('r', '-', '-', 'p') && c == PERMS('r', 'w', '-', 'p'), b);

    mprotect(r + 2 * PAGE, PAGE, PROT_NONE);
    munmap(r, PAGE);
    read_maps();
    a = maps_perms((u64)r, 0); b = maps_perms((u64)r + PAGE, 0); c = maps_perms((u64)r + 2 * PAGE, 0);
    check("maps: unmapped page gone, PROT_NONE is ---p", a == 0 && b == PERMS('r', '-', '-', 'p') &&
          c == PERMS('-', '-', '-', 'p'), a);
    munmap(r, 3 * PAGE);

    check("maps: the program's code is r-xp", maps_perms((u64)maps_test, &rest) == PERMS('r', '-', 'x', 'p'),
          maps_perms((u64)maps_test, 0));
    check("maps: the stack is rw-p and named [stack]",
          maps_perms((u64)&on_stack, &rest) == PERMS('r', 'w', '-', 'p') && line_has(rest, "[stack]"),
          maps_perms((u64)&on_stack, 0));
}

static void nap(i64 ms)
{
    i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 };
    sc(SYS_nanosleep, (i64)ts, 0, 0, 0);
}

static i64 madvise(void *addr, u64 len, int advice) { return sc(SYS_madvise, (i64)addr, (i64)len, advice, 0); }

static void madvise_test(void)
{
    volatile u8 *p, *s;
    i64 r;

    check("sched_yield", sc(SYS_sched_yield, 0, 0, 0, 0) == 0, 0);
    r = mmap(0, 4 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    check("madvise: private mapping made", r > 0, r);
    if (r <= 0) return;
    p = (volatile u8 *)r;
    p[0] = 1; p[PAGE] = 2; p[2 * PAGE] = 3; p[3 * PAGE] = 4;
    r = madvise((u8 *)p + PAGE, 2 * PAGE, 4 /* MADV_DONTNEED */);
    check("madvise DONTNEED", r == 0, r);
    check("DONTNEED: private pages read zero", p[PAGE] == 0 && p[2 * PAGE] == 0, p[PAGE]);
    check("DONTNEED: pages around it kept", p[0] == 1 && p[3 * PAGE] == 4, p[0]);
    check("DONTNEED: still writable", probe_write(p + PAGE, 9) == 0 && p[PAGE] == 9, fault_code);
    mprotect((u8 *)p + 3 * PAGE, PAGE, PROT_READ);
    r = madvise((u8 *)p + 3 * PAGE, PAGE, 4);
    check("DONTNEED keeps the protection", r == 0 && p[3 * PAGE] == 0 && probe_write(p + 3 * PAGE, 1) == 2,
          fault_code);
    check("madvise NORMAL, WILLNEED, SEQUENTIAL", madvise((u8 *)p, 4 * PAGE, 0) == 0 &&
          madvise((u8 *)p, 4 * PAGE, 3) == 0 && madvise((u8 *)p, 4 * PAGE, 2) == 0, 0);
    check("madvise FREE on private memory", madvise((u8 *)p, PAGE, 8) == 0, 0);
    check("madvise length 0: 0", madvise((u8 *)p, 0, 4) == 0, 0);
    r = madvise((u8 *)p + 1, PAGE, 0);
    check("madvise unaligned: -EINVAL", r == -EINVAL, r);
    r = madvise((u8 *)p, PAGE, 999);
    check("madvise unknown advice: -EINVAL", r == -EINVAL, r);
    munmap((u8 *)p + PAGE, PAGE);
    r = madvise((u8 *)p, 3 * PAGE, 0);
    check("madvise over a hole: -ENOMEM", r == -ENOMEM, r);
    munmap((u8 *)p, 4 * PAGE);

    r = mmap(0, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (r > 0)
    {
        s = (volatile u8 *)r;
        s[0] = 7; s[PAGE] = 8;
        r = madvise((u8 *)s, 2 * PAGE, 4);
        check("DONTNEED on shared memory keeps the data", r == 0 && s[0] == 7 && s[PAGE] == 8, s[0]);
        munmap((u8 *)s, 2 * PAGE);
    }
}

static void shared_file_test(void)
{
    static const char path[] = "/tmp/l7_mmap_shared";
    static u8 buf[2 * PAGE];
    i64 fd, ro, r, pid;
    int status = -1;
    volatile u8 *m, *m2;
    u8 one = 0;
    u64 i;

    sc(SYS_unlink, (i64)path, 0, 0, 0);
    fd = sc(SYS_open, (i64)path, 0x42 /* O_RDWR | O_CREAT */, 0644, 0);
    check("shared file: created", fd >= 0, fd);
    if (fd < 0) return;
    for (i = 0; i < sizeof(buf); i++) buf[i] = (u8)(i * 3 + 1);
    r = sc(SYS_write, fd, (i64)buf, sizeof(buf), 0);
    check("shared file: 2 pages written", r == (i64)sizeof(buf), r);

    r = mmap(0, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, (int)fd, 0);
    check("shared file: mmap MAP_SHARED, PROT_WRITE", r > 0, r);
    if (r <= 0) { sc(SYS_close, fd, 0, 0, 0); return; }
    m = (volatile u8 *)r;
    check("shared file: the file's bytes", m[0] == buf[0] && m[PAGE + 7] == buf[PAGE + 7], m[0]);

    m[10] = 0xAB;
    r = sc(SYS_pread64, fd, (i64)&one, 1, 10);
    check("shared file: a store reaches the file (pread)", r == 1 && one == 0xAB, one);
    one = 0xCD;
    r = sc(SYS_pwrite64, fd, (i64)&one, 1, PAGE + 3);
    check("shared file: pwrite reaches the mapping", r == 1 && m[PAGE + 3] == 0xCD, m[PAGE + 3]);
    sc(SYS_lseek, fd, 20, 0, 0);
    one = 0xEF;
    r = sc(SYS_write, fd, (i64)&one, 1, 0);
    check("shared file: write reaches the mapping", r == 1 && m[20] == 0xEF, m[20]);

    r = mmap(0, PAGE, PROT_READ, MAP_SHARED, (int)fd, PAGE);
    check("shared file: second mapping at offset 4096", r > 0, r);
    m2 = (volatile u8 *)r;
    if (r > 0)
    {
        m[PAGE + 9] = 0x5A;
        check("shared file: the second mapping sees the first", m2[9] == 0x5A && m2[3] == 0xCD, m2[9]);
    }

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        i64 bad = 0;
        if (m[10] != 0xAB) bad |= 1;
        m[30] = 0x77;
        sc(SYS_exit_group, bad, 0, 0, 0);
    }
    do { r = sc(SYS_wait4, pid, (i64)&status, 0, 0); } while (r == -4);
    r = sc(SYS_pread64, fd, (i64)&one, 1, 30);
    check("shared file: a forked child's store reaches the file and the parent",
          status == 0 && m[30] == 0x77 && r == 1 && one == 0x77, status);

    r = sc(SYS_msync, (i64)m, 2 * PAGE, 4 /* MS_SYNC */, 0);
    check("shared file: msync MS_SYNC", r == 0, r);
    r = sc(SYS_msync, (i64)m, PAGE, 5, 0);
    check("shared file: msync MS_ASYNC | MS_SYNC: -EINVAL", r == -EINVAL, r);

    r = sc(SYS_ftruncate, fd, 4 * PAGE, 0, 0);
    check("shared file: ftruncate to 4 pages", r == 0, r);
    check("shared file: the mapping kept its data after growth", m[10] == 0xAB && m2[9] == 0x5A, m[10]);
    r = sc(SYS_pread64, fd, (i64)&one, 1, 3 * PAGE + 5);
    check("shared file: the grown part reads zero", r == 1 && one == 0, one);
    one = 0x99;
    sc(SYS_pwrite64, fd, (i64)&one, 1, 8);
    check("shared file: still coherent after growth", m[8] == 0x99, m[8]);

    munmap((u8 *)m2, PAGE);
    r = munmap((u8 *)m + PAGE, PAGE);
    m[11] = 0x12;
    r = sc(SYS_pread64, fd, (i64)&one, 1, 11);
    check("shared file: partial munmap keeps the rest shared", r == 1 && one == 0x12, one);
    read_maps();
    check("shared file: maps shows rw-s", maps_perms((u64)m, 0) == PERMS('r', 'w', '-', 's'), maps_perms((u64)m, 0));
    munmap((u8 *)m, 2 * PAGE);

    ro = sc(SYS_open, (i64)path, 0 /* O_RDONLY */, 0, 0);
    r = mmap(0, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, (int)ro, 0);
    check("shared file: read-only descriptor, PROT_WRITE: -EACCES", r == -13, r);
    r = mmap(0, PAGE, PROT_READ, MAP_SHARED, (int)ro, 0);
    check("shared file: read-only descriptor, PROT_READ", r > 0 && ((volatile u8 *)r)[11] == 0x12, r);
    if (r > 0)
    {
        i64 p = mprotect((void *)r, PAGE, PROT_READ | PROT_WRITE);
        check("shared file: mprotect PROT_WRITE of it: -EACCES", p == -13, p);
        munmap((void *)r, PAGE);
    }
    sc(SYS_close, ro, 0, 0, 0);
    sc(SYS_close, fd, 0, 0, 0);
    sc(SYS_unlink, (i64)path, 0, 0, 0);
}

static void shared_test(void)
{
    i64 r, pid, woken = -1, waited;
    int status = -1, i;
    volatile u8 *s;
    volatile unsigned *word, *ready;

    r = mmap(0, 4 * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    check("shared: mmap MAP_SHARED | MAP_ANONYMOUS", r > 0 && (r & (PAGE - 1)) == 0, r);
    if (r <= 0) return;
    s = (volatile u8 *)r;
    word = (volatile unsigned *)(s + 64);
    ready = (volatile unsigned *)(s + 128);
    check("shared: zero and writable", s[0] == 0 && s[4 * PAGE - 1] == 0 && probe_write((u8 *)s + 8, 5) == 0,
          fault_code);
    s[2 * PAGE] = 0x11;
    read_maps();
    check("shared: maps shows rw-s", maps_perms((u64)s, 0) == PERMS('r', 'w', '-', 's'), maps_perms((u64)s, 0));

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        i64 bad = 0, ts[2] = { 5, 0 };

        if (s[8] != 5 || s[2 * PAGE] != 0x11) bad |= 1;
        s[PAGE] = 0x22;
        if (munmap((u8 *)s + PAGE, PAGE) != 0 || probe_read(s + PAGE) != 1) bad |= 2;
        s[2 * PAGE + 1] = 0x33;
        if (mprotect((u8 *)s + 3 * PAGE, PAGE, PROT_READ) != 0 || probe_write(s + 3 * PAGE, 1) != 2) bad |= 4;
        *ready = 1;
        waited = sc6(SYS_futex, (i64)word, 0 /* FUTEX_WAIT */, 0, (i64)ts, 0, 0);
        if (waited != 0 || *word != 1) bad |= 8;
        sc(SYS_exit_group, bad | (waited == -110 ? 16 : 0), 0, 0, 0);
    }
    for (i = 0; i < 5000 && *ready == 0; i++) nap(1);
    nap(200);
    *word = 1;
    woken = sc6(SYS_futex, (i64)word, 1 /* FUTEX_WAKE */, 1, 0, 0, 0);
    do { r = sc(SYS_wait4, pid, (i64)&status, 0, 0); } while (r == -4);
    check("shared: the child saw the parent's data", (status & 0x100) == 0 && status != -1, status);
    check("shared: the child's writes are seen here", s[PAGE] == 0x22 && s[2 * PAGE + 1] == 0x33, s[PAGE]);
    check("shared: the child's munmap and mprotect stay in the child",
          (status & 0x600) == 0 && probe_read(s + PAGE) == 0 && probe_write(s + 3 * PAGE, 7) == 0, status);
    check("shared: FUTEX_WAKE here woke the waiter in the child", woken == 1, woken);
    check("shared: the child's FUTEX_WAIT returned 0", (status & 0x1800) == 0, status);

    r = munmap((u8 *)s + PAGE, PAGE);
    check("shared: munmap of one page here", r == 0 && probe_read(s + PAGE) == 1, r);
    check("shared: the pages around it kept", s[2 * PAGE] == 0x11 && s[8] == 5 && s[3 * PAGE] == 7, s[2 * PAGE]);
    r = mprotect((u8 *)s, PAGE, PROT_NONE);
    check("shared: PROT_NONE page faults", r == 0 && probe_read(s) == 2, fault_code);
    r = mprotect((u8 *)s, PAGE, PROT_READ | PROT_WRITE);
    check("shared: back to read-write, data kept", r == 0 && s[8] == 5, s[8]);
    read_maps();
    check("shared: maps after munmap: rw-s, nothing, rw-s",
          maps_perms((u64)s, 0) == PERMS('r', 'w', '-', 's') && maps_perms((u64)s + PAGE, 0) == 0 &&
          maps_perms((u64)s + 2 * PAGE, 0) == PERMS('r', 'w', '-', 's'), maps_perms((u64)s + PAGE, 0));
    r = munmap((u8 *)s, 4 * PAGE);
    check("shared: unmapped", r == 0 && probe_read(s + 2 * PAGE) == 1, r);
}

static int main_c(void)
{
    i64 r, pid;
    int status = -1;
    u8 *keep;

    install_handler();
    layout_sequence(1);

    r = mmap(0, 0, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
    check("length 0: -EINVAL", r == -EINVAL, r);
    r = munmap((void *)0x10001, PAGE);
    check("munmap of an unaligned address: -EINVAL", r == -EINVAL, r);
    r = mmap(0, PAGE, PROT_READ, MAP_PRIVATE, -1, 0);
    check("no descriptor and not anonymous: -EBADF", r == -EBADF, r);
    r = munmap((void *)0x7000000000UL, 16 * PAGE);
    check("munmap of nothing: 0", r == 0, r);

    file_test();
    maps_test();
    shared_test();
    shared_file_test();
    madvise_test();

    /* fork: the child has the same layout and can go on changing it */
    keep = (u8 *)mmap(0, 8 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    fill(keep, 8, 50);
    munmap(keep + 2 * PAGE, 2 * PAGE);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        i64 bad = 0;

        if (!filled(keep, 1, 50) || !filled(keep, 4, 50)) bad |= 4;
        if (probe_read(keep + 2 * PAGE) != 1) bad |= 8;
        if (mmap(keep + 3 * PAGE, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) !=
            (i64)(keep + 3 * PAGE) || probe_write(keep + 3 * PAGE, 9) != 0) bad |= 16;
        keep[PAGE] = 99;
        if (munmap(keep + 5 * PAGE, PAGE) != 0 || probe_read(keep + 5 * PAGE) != 1) bad |= 32;
        bad |= layout_sequence(0);
        sc(SYS_exit_group, bad, 0, 0, 0);
    }
    do { r = sc(SYS_wait4, pid, (i64)&status, 0, 0); } while (r == -4);
    check("fork: the child's mappings work", status == 0, status);
    check("fork: the parent's memory untouched", filled(keep, 1, 50) && filled(keep, 5, 50) &&
          probe_read(keep + 3 * PAGE) == 1, keep[PAGE]);
    munmap(keep, 8 * PAGE);

    out("L7 DONE ");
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
