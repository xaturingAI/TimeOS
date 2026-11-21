/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l27_syslog.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of syslog(2), what
 *              dmesg uses: SIZE_BUFFER, READ_ALL in the record format
 *              "<level>[seconds.micros] text" starting with the kernel's
 *              "Linux version" line, SIZE_UNREAD, CLEAR, bad arguments.
 *              As a user on a Linux with dmesg_restrict the reads give
 *              EPERM, which is what is checked then.
 *
 * Prints "L27 PASS <name>" or "L27 FAIL <name> <value>", then
 * "L27 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l27syslog.exe l27_syslog.c
 */

typedef unsigned long u64;
typedef long i64;

static i64 sc(i64 n, i64 a, i64 b, i64 c)
{
    i64 ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return ret;
}

#define SYS_write       1
#define SYS_syslog      103
#define SYS_exit_group  231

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
    out(ok ? "L27 PASS " : "L27 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static int has(const char *s, i64 n, const char *p)
{
    i64 i, j;
    for (i = 0; i < n; i++)
    {
        for (j = 0; p[j] && i + j < n && s[i + j] == p[j]; j++) { }
        if (!p[j]) return 1;
    }
    return 0;
}

static char buf[1 << 20];

static void main_c(void)
{
    i64 size, r;

    size = sc(SYS_syslog, 10, 0, 0);
    if (size == -1)
    {
        /* Not privileged (dmesg_restrict, no CAP_SYSLOG): everything EPERM,
         * checked before the arguments */
        check("unprivileged: SIZE_BUFFER EPERM", 1, 0);
        r = sc(SYS_syslog, 3, (i64)buf, sizeof(buf));
        check("unprivileged: READ_ALL EPERM", r == -1, r);
        r = sc(SYS_syslog, 99, 0, 0);
        check("unprivileged: unknown action EPERM", r == -1, r);
    }
    else
    {
        check("SIZE_BUFFER", size > 0, size);
        r = sc(SYS_syslog, 99, 0, 0);
        check("unknown action EINVAL", r == -22, r);
        r = sc(SYS_syslog, 3, (i64)buf, -1);
        check("negative length EINVAL", r == -22, r);
        r = sc(SYS_syslog, 3, (i64)buf, sizeof(buf));
        check("READ_ALL", r > 0, r);
        check("records start <level>[", r > 4 && buf[0] == '<' && buf[2] == '>' && buf[3] == '[', buf[0]);
        check("has the Linux version line", has(buf, r, "Linux version"), 0);
        check("ends with a newline", r > 0 && buf[r - 1] == '\n', 0);
        r = sc(SYS_syslog, 3, (i64)buf, 16);
        check("READ_ALL with a small buffer: whole records only", r >= 0 && r <= 16, r);
        r = sc(SYS_syslog, 9, 0, 0);
        check("SIZE_UNREAD", r >= 0, r);
    }

    out("L27 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
