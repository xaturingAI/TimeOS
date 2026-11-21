/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l24_sysctl.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of /proc/sys and the
 *              host name: kernel/{hostname,domainname,ostype,osrelease,
 *              pid_max}, kernel/random/{uuid,boot_id,entropy_avail},
 *              fs/nr_open against RLIMIT_NOFILE, read-only /proc files
 *              refuse writes (EACCES), sethostname/setdomainname and writes
 *              to kernel/hostname as root (EPERM as another user).
 *
 * Prints "L24 PASS <name>" or "L24 FAIL <name> <value>", then
 * "L24 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l24sysctl.exe l24_sysctl.c
 */

typedef unsigned long u64;
typedef long i64;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = 0;
    register i64 r9 __asm__("r9") = 0;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_getpid      39
#define SYS_uname       63
#define SYS_getrlimit   97
#define SYS_geteuid     107
#define SYS_setrlimit   160
#define SYS_sethostname 170
#define SYS_setdomainname 171
#define SYS_exit_group  231
#define O_RDONLY 0
#define O_WRONLY 1
#define O_TRUNC  01000

static char line[256];
static unsigned long line_len;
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
    out(ok ? "L24 PASS " : "L24 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static int same(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

/* Whole file into buf, NUL-terminated, without the final newline; length or -errno */
static i64 slurp(const char *path, char *buf, i64 size)
{
    i64 fd = sc(SYS_open, (i64)path, O_RDONLY, 0, 0), n, total = 0;
    if (fd < 0) return fd;
    while ((n = sc(SYS_read, fd, (i64)(buf + total), size - 1 - total, 0)) > 0) total += n;
    sc(SYS_close, fd, 0, 0, 0);
    if (total > 0 && buf[total - 1] == '\n') total--;
    buf[total] = 0;
    return n < 0 ? n : total;
}
static i64 number(const char *s)
{
    i64 v = 0;
    if (*s < '0' || *s > '9') return -1;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return *s == 0 ? v : -1;
}
static int uuid_shape(const char *s)
{
    int i;
    for (i = 0; i < 36; i++)
    {
        char c = s[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return 0; }
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return s[36] == 0;
}
static i64 write_file(const char *path, const char *text)
{
    i64 fd = sc(SYS_open, (i64)path, O_WRONLY | O_TRUNC, 0, 0), r;
    if (fd < 0) return fd;
    r = sc(SYS_write, fd, (i64)text, (i64)slen(text), 0);
    sc(SYS_close, fd, 0, 0, 0);
    return r;
}

static char uts[390], a[128], b[128], saved_host[80], saved_domain[80];

static void main_c(void)
{
    i64 r, v, root = sc(SYS_geteuid, 0, 0, 0, 0) == 0;
    u64 lim[2];

    check("uname", sc(SYS_uname, (i64)uts, 0, 0, 0) == 0, 0);
    r = slurp("/proc/sys/kernel/hostname", saved_host, sizeof(saved_host));
    check("kernel/hostname is uname's nodename", r >= 0 && same(saved_host, uts + 65), r);
    r = slurp("/proc/sys/kernel/domainname", saved_domain, sizeof(saved_domain));
    check("kernel/domainname is uname's domainname", r >= 0 && same(saved_domain, uts + 325), r);
    r = slurp("/proc/sys/kernel/ostype", a, sizeof(a));
    check("kernel/ostype Linux", r >= 0 && same(a, "Linux"), r);
    r = slurp("/proc/sys/kernel/osrelease", a, sizeof(a));
    check("kernel/osrelease is uname's release", r >= 0 && same(a, uts + 130), r);
    r = slurp("/proc/sys/kernel/pid_max", a, sizeof(a));
    v = number(a);
    check("kernel/pid_max above our pid", r >= 0 && v > sc(SYS_getpid, 0, 0, 0, 0), v);

    r = slurp("/proc/sys/kernel/random/uuid", a, sizeof(a));
    check("random/uuid is a UUID", r == 36 && uuid_shape(a), r);
    slurp("/proc/sys/kernel/random/uuid", b, sizeof(b));
    check("random/uuid differs per read", !same(a, b) && uuid_shape(b), 0);
    r = slurp("/proc/sys/kernel/random/boot_id", a, sizeof(a));
    slurp("/proc/sys/kernel/random/boot_id", b, sizeof(b));
    check("random/boot_id stays the same", r == 36 && uuid_shape(a) && same(a, b), r);
    r = slurp("/proc/sys/kernel/random/entropy_avail", a, sizeof(a));
    check("random/entropy_avail a number", r > 0 && number(a) > 0, r);

    r = slurp("/proc/sys/fs/nr_open", a, sizeof(a));
    v = number(a);
    check("fs/nr_open a number", r > 0 && v > 0, v);
    check("RLIMIT_NOFILE hard limit within nr_open",
          sc(SYS_getrlimit, 7, (i64)lim, 0, 0) == 0 && lim[1] <= (u64)v, (i64)lim[1]);
    lim[0] = lim[1] = (u64)v + 1;
    r = sc(SYS_setrlimit, 7, (i64)lim, 0, 0);
    check("RLIMIT_NOFILE above nr_open EPERM", r == -1, r);

    r = sc(SYS_open, (i64)"/proc/meminfo", O_WRONLY, 0, 0);
    check("read-only /proc file: open for writing EACCES", r == -13, r);
    r = sc(SYS_open, (i64)"/proc/sys/kernel/ostype", O_WRONLY, 0, 0);
    check("read-only sysctl: open for writing EACCES", r == -13, r);

    if (!root)
    {
        r = sc(SYS_sethostname, (i64)"x", 1, 0, 0);
        check("sethostname as a user EPERM", r == -1, r);
        r = write_file("/proc/sys/kernel/hostname", "x\n");
        check("kernel/hostname write as a user EACCES", r == -13, r);
    }
    else
    {
        r = sc(SYS_sethostname, (i64)"tm-l24-host", 11, 0, 0);
        sc(SYS_uname, (i64)uts, 0, 0, 0);
        slurp("/proc/sys/kernel/hostname", a, sizeof(a));
        check("sethostname shows in uname and kernel/hostname",
              r == 0 && same(uts + 65, "tm-l24-host") && same(a, "tm-l24-host"), r);
        r = sc(SYS_sethostname, (i64)"0123456789012345678901234567890123456789012345678901234567890123456789",
               65, 0, 0);
        check("sethostname longer than 64 EINVAL", r == -22, r);
        r = write_file("/proc/sys/kernel/hostname", "tm-via-proc\n");
        sc(SYS_uname, (i64)uts, 0, 0, 0);
        check("writing kernel/hostname renames the host", r == 12 && same(uts + 65, "tm-via-proc"), r);
        r = write_file("/proc/sys/kernel/hostname", "ab");
        sc(SYS_uname, (i64)uts, 0, 0, 0);
        check("a shorter name without newline replaces it", r == 2 && same(uts + 65, "ab"), r);
        r = sc(SYS_setdomainname, (i64)"tm.example", 10, 0, 0);
        sc(SYS_uname, (i64)uts, 0, 0, 0);
        check("setdomainname", r == 0 && same(uts + 325, "tm.example"), r);
        sc(SYS_sethostname, (i64)saved_host, (i64)slen(saved_host), 0, 0);
        sc(SYS_setdomainname, (i64)saved_domain, (i64)slen(saved_domain), 0, 0);
        sc(SYS_uname, (i64)uts, 0, 0, 0);
        check("names restored", same(uts + 65, saved_host) && same(uts + 325, saved_domain), 0);
    }

    out("L24 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
