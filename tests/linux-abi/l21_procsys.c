/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l21_procsys.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of the system-wide
 *              /proc files and /sys/devices/system/cpu: meminfo, cpuinfo,
 *              stat, uptime, loadavg, filesystems, cpu online/possible/
 *              present. Checks formats (as Linux prints them) and that the
 *              values agree with each other and with sched_getaffinity,
 *              sysinfo and a forked child; not the values themselves.
 *
 * Prints "L21 PASS <name>" or "L21 FAIL <name> <value>", then
 * "L21 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l21procsys.exe l21_procsys.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned char u8;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_fork        57
#define SYS_wait4       61
#define SYS_sysinfo     99
#define SYS_sched_getaffinity 204
#define SYS_exit_group  231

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
    out(ok ? "L21 PASS " : "L21 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static char buf[65536];

/* Whole file into buf, NUL-terminated; length or -errno */
static i64 slurp(const char *path)
{
    i64 fd = sc(SYS_open, (i64)path, 0, 0, 0), n, total = 0;
    if (fd < 0) return fd;
    while ((n = sc(SYS_read, fd, (i64)(buf + total), (i64)(sizeof(buf) - 1 - total), 0)) > 0)
        total += n;
    sc(SYS_close, fd, 0, 0, 0);
    buf[total] = 0;
    return n < 0 ? n : total;
}

static int starts(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static const char *find(const char *s, const char *p)
{
    for (; *s; s++) if (starts(s, p)) return s;
    return 0;
}
static int count(const char *s, const char *p)
{
    int n = 0;
    while ((s = find(s, p)) != 0) { n++; s++; }
    return n;
}
/* Decimal number at *s, advancing past it; -1 if none */
static i64 num(const char **s)
{
    i64 v = 0;
    int any = 0;
    while (**s == ' ' || **s == '\t') (*s)++;
    while (**s >= '0' && **s <= '9') { v = v * 10 + (**s - '0'); (*s)++; any = 1; }
    return any ? v : -1;
}
/* Value after "Key:" in meminfo-style text */
static i64 field(const char *text, const char *key)
{
    const char *p = find(text, key);
    if (!p || (p != text && p[-1] != '\n')) return -1;
    p += slen(key);
    return num(&p);
}

static int cpus(void)
{
    u8 mask[128];
    int i, n = 0;
    i64 r = sc(SYS_sched_getaffinity, 0, sizeof(mask), (i64)mask, 0);
    for (i = 0; i < r; i++) { u8 b = mask[i]; while (b) { n += b & 1; b >>= 1; } }
    return n;
}

static void meminfo_test(void)
{
    i64 r = slurp("/proc/meminfo");
    i64 total, free, avail;
    u64 info[14];

    check("meminfo readable", r > 0, r);
    if (r <= 0) return;
    check("meminfo starts with MemTotal", starts(buf, "MemTotal:"), 0);
    /* "MemTotal:" padded to 16 columns, the number 8 wide, then " kB" */
    check("meminfo column layout", buf[16 + 8] == ' ' && starts(buf + 25, "kB\n"), buf[24]);
    total = field(buf, "MemTotal:");
    free = field(buf, "MemFree:");
    avail = field(buf, "MemAvailable:");
    check("MemTotal positive", total > 0, total);
    check("MemFree <= MemTotal", free >= 0 && free <= total, free);
    check("MemAvailable present", avail >= 0 && avail <= total, avail);
    check("SwapTotal present", field(buf, "SwapTotal:") >= 0, 0);
    check("Committed_AS present", field(buf, "Committed_AS:") >= 0, 0);
    check("HugePages_Total without kB", find(buf, "HugePages_Total:") && !starts(find(buf, "HugePages_Total:") + 24, " kB"), 0);
    check("Hugepagesize present", field(buf, "Hugepagesize:") > 0, 0);
    r = sc(SYS_sysinfo, (i64)info, 0, 0, 0);
    /* sysinfo totalram (bytes, mem_unit 1 here or larger) against MemTotal */
    if (r == 0)
    {
        u64 unit = info[13] & 0xffffffffUL;  /* mem_unit, first 4 bytes */
        u64 ram = info[4] * (unit ? unit : 1) / 1024;
        i64 diff = (i64)ram - total;
        if (diff < 0) diff = -diff;
        check("MemTotal matches sysinfo", diff <= total / 50 + 1024, diff);
    }
}

static void cpuinfo_test(void)
{
    i64 r = slurp("/proc/cpuinfo");
    int n = cpus();

    check("cpuinfo readable", r > 0, r);
    if (r <= 0) return;
    check("cpuinfo starts with processor 0", starts(buf, "processor\t: 0\n"), 0);
    check("one block per CPU", count(buf, "processor\t: ") == n, count(buf, "processor\t: "));
    check("vendor_id line", find(buf, "\nvendor_id\t: ") != 0, 0);
    check("model name line", find(buf, "\nmodel name\t: ") != 0, 0);
    check("flags line with fpu", find(buf, "\nflags\t\t: fpu ") != 0, 0);
    check("flags has sse2 and lm", find(buf, " sse2 ") && find(buf, " lm "), 0);
    check("bogomips line", find(buf, "\nbogomips\t: ") != 0, 0);
    check("address sizes line", find(buf, "\naddress sizes\t: ") != 0, 0);
    check("blocks end with a blank line", buf[r - 1] == '\n' && buf[r - 2] == '\n', 0);
}

static i64 stat_total(void)
{
    const char *p = buf + 4;
    i64 v, total = 0;
    int i;
    for (i = 0; i < 10; i++) { v = num(&p); if (v < 0) return -1; total += v; }
    return total;
}

static void stat_test(void)
{
    i64 r = slurp("/proc/stat"), t1, t2, processes;
    const char *p;
    int n = cpus();
    check("stat readable", r > 0, r);
    if (r <= 0) return;
    check("stat starts with 'cpu  '", starts(buf, "cpu  "), 0);
    t1 = stat_total();
    check("cpu line has 10 numbers", t1 >= 0, t1);
    check("one cpuN line per CPU", count(buf, "\ncpu") == n, count(buf, "\ncpu"));
    check("cpu0 line", find(buf, "\ncpu0 ") != 0, 0);
    check("intr line", find(buf, "\nintr ") != 0, 0);
    check("ctxt line", find(buf, "\nctxt ") != 0, 0);
    p = find(buf, "\nbtime ");
    check("btime after 2020", p && (p += 7, num(&p) > 1577836800), 0);
    p = find(buf, "\nprocesses ");
    processes = p ? (p += 11, num(&p)) : -1;
    check("processes line", processes >= 0, processes);
    p = find(buf, "\nprocs_running ");
    check("procs_running >= 1", p && (p += 15, num(&p) >= 1), 0);
    check("procs_blocked line", find(buf, "\nprocs_blocked ") != 0, 0);

    /* A fork is counted, and CPU time never goes backwards */
    {
        i64 pid = sc(SYS_fork, 0, 0, 0, 0);
        int status;
        if (pid == 0) sc(SYS_exit_group, 0, 0, 0, 0);
        sc(SYS_wait4, pid, (i64)&status, 0, 0);
    }
    { volatile u64 spin; for (spin = 0; spin < 50000000; spin++) { } }
    slurp("/proc/stat");
    t2 = stat_total();
    check("cpu time does not go backwards", t2 >= t1, t2 - t1);
    p = find(buf, "\nprocesses ");
    check("fork counted in processes", p && (p += 11, num(&p) > processes), 0);
}

static void uptime_loadavg_test(void)
{
    i64 r = slurp("/proc/uptime"), up1, up2, idle;
    const char *p = buf;

    check("uptime readable", r > 0, r);
    up1 = num(&p);
    check("uptime has hundredths", *p == '.' && p[1] >= '0' && p[3] == ' ', *p);
    p += 4;
    idle = num(&p);
    check("idle seconds", idle >= 0 && *p == '.', idle);
    check("uptime ends with newline", buf[r - 1] == '\n', 0);
    { volatile u64 spin; for (spin = 0; spin < 20000000; spin++) { } }
    slurp("/proc/uptime");
    p = buf;
    up2 = num(&p);
    check("uptime does not go backwards", up2 >= up1 && up1 >= 0, up2 - up1);

    r = slurp("/proc/loadavg");
    check("loadavg readable", r > 0, r);
    p = buf;
    {
        int i, ok = 1;
        for (i = 0; i < 3; i++)
        {
            if (num(&p) < 0 || *p != '.' || p[3] != ' ') ok = 0;
            p += 3;
            if (*p == ' ') p++;
        }
        check("three load averages", ok, 0);
        ok = num(&p) >= 1 && *p == '/';
        p++;
        ok = ok && num(&p) >= 1 && *p == ' ';
        check("running/total", ok, 0);
        ok = num(&p) >= 0 && *p == '\n';
        check("last pid", ok, 0);
    }
}

static void filesystems_test(void)
{
    i64 r = slurp("/proc/filesystems");
    check("filesystems readable", r > 0, r);
    check("filesystems has nodev proc", find(buf, "nodev\tproc\n") != 0, 0);
    check("filesystems has nodev tmpfs", find(buf, "nodev\ttmpfs\n") != 0, 0);
    check("filesystems has nodev sysfs", find(buf, "nodev\tsysfs\n") != 0, 0);
}

static void sys_cpu_test(void)
{
    static const char *files[] = { "/sys/devices/system/cpu/online", "/sys/devices/system/cpu/possible",
                                    "/sys/devices/system/cpu/present" };
    int n = cpus(), i;

    for (i = 0; i < 3; i++)
    {
        i64 r = slurp(files[i]);
        const char *p = buf;
        i64 first = num(&p), last = first;
        if (*p == '-') { p++; last = num(&p); }
        /* online lists the CPUs this process may use; possible and present
         * can be larger on Linux (hotplug), never smaller */
        check(files[i], r > 0 && first == 0 && *p == '\n' && (i == 0 ? last + 1 == n : last + 1 >= n), last);
    }
    check("cpu0 directory", sc(SYS_open, (i64)"/sys/devices/system/cpu/cpu0", 0200000, 0, 0) >= 0, 0);
}

static int main_c(void)
{
    meminfo_test();
    cpuinfo_test();
    stat_test();
    uptime_loadavg_test();
    filesystems_test();
    sys_cpu_test();
    out("L21 DONE ");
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
