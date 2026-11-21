/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l28_caps_mlock.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of capget/capset
 *              (versions, probing, dropping a capability as root and its
 *              inheritance by fork; raising one is EPERM) and of mlock,
 *              mlock2, munlock, mlockall, munlockall.
 *
 * Prints "L28 PASS <name>" or "L28 FAIL <name> <value>", then
 * "L28 DONE <failures>". The same binary on real Linux is the reference
 * (as a user there; root on TimeOS takes the root branch).
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l28capsmlock.exe l28_caps_mlock.c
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
#define SYS_mmap        9
#define SYS_munmap      11
#define SYS_fork        57
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_geteuid     107
#define SYS_capget      125
#define SYS_capset      126
#define SYS_mlock       149
#define SYS_munlock     150
#define SYS_mlockall    151
#define SYS_munlockall  152
#define SYS_exit_group  231
#define SYS_mlock2      325
#define CAP_V3          0x20080522
#define CAP_NET_RAW     13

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
    out(ok ? "L28 PASS " : "L28 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

struct header { u32 version; int pid; };
struct data { u32 effective, permitted, inheritable; };

static void main_c(void)
{
    struct header h;
    struct data d[2];
    i64 r, root = sc(SYS_geteuid, 0, 0, 0) == 0, pid;
    int status = -1;
    char *page;

    h.version = 0x12345678; h.pid = 0;
    r = sc(SYS_capget, (i64)&h, (i64)d, 0);
    check("capget bad version EINVAL", r == -22, r);
    check("and the preferred version written back", h.version == CAP_V3, h.version);
    h.version = CAP_V3; h.pid = 0;
    check("capget version probe (no data)", sc(SYS_capget, (i64)&h, 0, 0) == 0, 0);
    r = sc(SYS_capget, (i64)&h, (i64)d, 0);
    check("capget", r == 0, r);
    if (root)
    {
        check("root: all capabilities effective", d[0].effective == 0xffffffff && (d[1].effective & 1), d[0].effective);
        d[0].effective &= ~(1u << CAP_NET_RAW);
        d[0].permitted &= ~(1u << CAP_NET_RAW);
        r = sc(SYS_capset, (i64)&h, (i64)d, 0);
        check("capset drops CAP_NET_RAW", r == 0, r);
        sc(SYS_capget, (i64)&h, (i64)d, 0);
        check("capget shows it dropped", !(d[0].effective & (1u << CAP_NET_RAW)) &&
              !(d[0].permitted & (1u << CAP_NET_RAW)), d[0].permitted);
        pid = sc(SYS_fork, 0, 0, 0);
        if (pid == 0)
        {
            struct header ch = { CAP_V3, 0 };
            struct data cd[2];
            sc(SYS_capget, (i64)&ch, (i64)cd, 0);
            sc(SYS_exit, (cd[0].permitted & (1u << CAP_NET_RAW)) ? 1 : 0, 0, 0);
        }
        sc(SYS_wait4, pid, (i64)&status, 0);
        check("a forked child has the dropped set", status == 0, status);
        d[0].effective |= 1u << CAP_NET_RAW;
        d[0].permitted |= 1u << CAP_NET_RAW;
        r = sc(SYS_capset, (i64)&h, (i64)d, 0);
        check("capset cannot raise it again: EPERM", r == -1, r);
    }
    else
    {
        d[0].permitted |= 1u << CAP_NET_RAW;
        d[0].effective |= 1u << CAP_NET_RAW;
        r = sc(SYS_capset, (i64)&h, (i64)d, 0);
        check("user: capset raising a capability EPERM", r == -1, r);
    }

    {
        /* mmap needs 6 arguments: flags MAP_PRIVATE|MAP_ANONYMOUS, fd -1 */
        register i64 r10 __asm__("r10") = 0x22;
        register i64 r8 __asm__("r8") = -1;
        register i64 r9 __asm__("r9") = 0;
        i64 ret;
        __asm__ volatile("syscall" : "=a"(ret) : "a"(SYS_mmap), "D"(0), "S"(16384), "d"(3), "r"(r10), "r"(r8), "r"(r9)
                         : "rcx", "r11", "memory");
        page = (char *)ret;
    }
    check("mmap 4 pages", (i64)page > 0, (i64)page);
    page[0] = 1;
    r = sc(SYS_mlock, (i64)page, 16384, 0);
    check("mlock", r == 0, r);
    r = sc(SYS_munlock, (i64)page, 16384, 0);
    check("munlock", r == 0, r);
    r = sc(SYS_munlock, (i64)page, 4096, 0);
    check("munlock of pages not locked", r == 0, r);
    r = sc(SYS_mlock2, (i64)page, 4096, 1 /* MLOCK_ONFAULT */);
    check("mlock2 MLOCK_ONFAULT", r == 0, r);
    r = sc(SYS_mlock2, (i64)page, 4096, 2);
    check("mlock2 unknown flag EINVAL", r == -22, r);
    sc(SYS_munlock, (i64)page, 4096, 0);
    sc(SYS_munmap, (i64)page, 16384, 0);
    r = sc(SYS_mlock, (i64)page, 4096, 0);
    check("mlock of unmapped memory ENOMEM", r == -12, r);
    r = sc(SYS_mlockall, 0, 0, 0);
    check("mlockall(0) EINVAL", r == -22, r);
    r = sc(SYS_mlockall, 2 /* MCL_FUTURE */, 0, 0);
    check("mlockall(MCL_FUTURE)", r == 0, r);
    r = sc(SYS_munlockall, 0, 0, 0);
    check("munlockall", r == 0, r);

    out("L28 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
