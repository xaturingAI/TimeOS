/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/bb_run.c
 * PURPOSE:     Freestanding Linux x86-64 launcher for the busybox shell test
 *              (no libc).
 *
 * Carries tests/linux-abi/bb_test.sh and, optionally, a static busybox, both
 * included by the assembler (run.sh passes the directory with -Wa,-I):
 *   bb_script.bin   the test script
 *   bb_busybox.bin  busybox, or an empty file to use the one in the image
 *
 * What it does:
 *   1. if /bin/busybox is missing and a busybox was included, writes it there;
 *   2. if /bin/sh is missing, runs "busybox --install /bin" (hard links);
 *   3. writes the script to /tmp/bb_test.sh;
 *   4. executes "/bin/busybox sh /tmp/bb_test.sh".
 * It prints "BBRUN ..." lines for its own steps; the script prints "BBT ...".
 * Exit: the script's status, or 100+ for a failed step here.
 */

typedef unsigned long u64;
typedef long i64;

__asm__(".section .rodata\n"
        ".globl bb_script\n"
        "bb_script:\n"
        "    .incbin \"bb_script.bin\"\n"
        ".globl bb_script_end\n"
        "bb_script_end:\n"
        ".globl bb_busybox\n"
        "bb_busybox:\n"
        "    .incbin \"bb_busybox.bin\"\n"
        ".globl bb_busybox_end\n"
        "bb_busybox_end:\n"
        ".text\n");

extern const char bb_script[], bb_script_end[], bb_busybox[], bb_busybox_end[];

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

/* Linux x86-64 system call numbers (arch/x86/entry/syscalls/syscall_64.tbl) */
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_access      21
#define SYS_fork        57
#define SYS_execve      59
#define SYS_wait4       61
#define SYS_exit_group  231

#define O_WRONLY        1
#define O_CREAT         0100
#define O_TRUNC         01000

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sc(SYS_write, 1, (i64)s, (i64)slen(s), 0); }

/* One write per line, so the line stays whole in the console log */
static void step(const char *what, i64 value)
{
    char line[160], num[24];
    u64 n = 0, i;
    int k = 23;
    int neg = value < 0;
    u64 u = neg ? (u64)(-value) : (u64)value;
    const char *prefix = "BBRUN ";

    num[k] = 0;
    do { num[--k] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) num[--k] = '-';

    for (i = 0; prefix[i]; i++) line[n++] = prefix[i];
    for (i = 0; what[i] && n < sizeof(line) - 30; i++) line[n++] = what[i];
    line[n++] = ' ';
    for (i = (u64)k; num[i]; i++) line[n++] = num[i];
    line[n++] = '\n';
    sc(SYS_write, 1, (i64)line, (i64)n, 0);
}

static i64 put_file(const char *path, const char *data, u64 size, int mode)
{
    i64 fd, n;
    u64 done = 0;

    fd = sc(SYS_open, (i64)path, O_WRONLY | O_CREAT | O_TRUNC, mode, 0);
    if (fd < 0) return fd;
    while (done < size)
    {
        u64 chunk = size - done;
        if (chunk > 65536) chunk = 65536;
        n = sc(SYS_write, fd, (i64)(data + done), (i64)chunk, 0);
        if (n <= 0) { sc(SYS_close, fd, 0, 0, 0); return n ? n : -5; }
        done += (u64)n;
    }
    sc(SYS_close, fd, 0, 0, 0);
    return 0;
}

static char *env[] = {
    "PATH=/bin:/usr/bin:/sbin:/usr/sbin", "HOME=/root", "TERM=linux", 0
};

static int main_c(void)
{
    static char *install[] = { "/bin/busybox", "--install", "/bin", 0 };
    static char *shell[] = { "sh", "/tmp/bb_test.sh", 0 };
    u64 bb_size = (u64)(bb_busybox_end - bb_busybox);
    i64 r, pid;
    int status = 0;

    if (sc(SYS_access, (i64)"/bin/busybox", 0, 0, 0) != 0)
    {
        if (bb_size == 0)
        {
            out("BBRUN no /bin/busybox in the image and none included\n");
            return 100;
        }
        r = put_file("/bin/busybox", bb_busybox, bb_size, 0755);
        step("wrote /bin/busybox", r);
        if (r != 0) return 101;
    }
    else
    {
        out("BBRUN using /bin/busybox from the image\n");
    }

    if (sc(SYS_access, (i64)"/bin/sh", 0, 0, 0) != 0)
    {
        pid = sc(SYS_fork, 0, 0, 0, 0);
        if (pid == 0)
        {
            sc(SYS_execve, (i64)"/bin/busybox", (i64)install, (i64)env, 0);
            sc(SYS_exit_group, 99, 0, 0, 0);
        }
        if (pid < 0) { step("fork failed", pid); return 102; }
        r = sc(SYS_wait4, pid, (i64)&status, 0, 0);
        step("busybox --install /bin status", r == pid ? status : r);
        if (r != pid || status != 0) return 103;
    }

    r = put_file("/tmp/bb_test.sh", bb_script, (u64)(bb_script_end - bb_script), 0644);
    if (r != 0) { step("writing the script failed", r); return 104; }

    r = sc(SYS_execve, (i64)"/bin/busybox", (i64)shell, (i64)env, 0);
    step("execve failed", r);
    return 105;
}

__attribute__((used)) static void start_c(void)
{
    sc(SYS_exit_group, main_c(), 0, 0, 0);
    for (;;) { }
}

__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xor %ebp, %ebp\n"
        "    and $-16, %rsp\n"
        "    call start_c\n"
        "    hlt\n");
