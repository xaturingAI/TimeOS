/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/pkg_run.c
 * PURPOSE:     Runs the LinuxBase package test (pkg_test.sh, embedded as
 *              pkg_script.bin) with /usr/bin/bash from the image's packages.
 *              Exit status: the script's, or 100 when the image has no
 *              packages (not a failure: the image was built without them).
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -Wa,-I<dir with pkg_script.bin> -o pkgrun.exe pkg_run.c
 */

typedef unsigned long u64;
typedef long i64;

__asm__(".section .rodata\n"
        ".globl pkg_script\n"
        "pkg_script:\n"
        "    .incbin \"pkg_script.bin\"\n"
        ".globl pkg_script_end\n"
        "pkg_script_end:\n"
        ".text\n");

extern const char pkg_script[], pkg_script_end[];

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_access      21
#define SYS_fork        57
#define SYS_execve      59
#define SYS_wait4       61
#define SYS_exit_group  231

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sc(SYS_write, 1, (i64)s, (i64)slen(s), 0); }

static char *env[] = { "PATH=/usr/bin:/bin:/usr/sbin:/sbin", "HOME=/root", "TERM=linux", "LANG=C", 0 };

static int main_c(void)
{
    static char *argv[] = { "bash", "/tmp/pkg_test.sh", 0 };
    u64 size = (u64)(pkg_script_end - pkg_script), done = 0;
    i64 fd, pid, r;
    int status = 0;

    if (sc(SYS_access, (i64)"/usr/bin/bash", 1, 0, 0) != 0)
    {
        out("PKGRUN no /usr/bin/bash: the image has no LinuxBase packages\n");
        return 100;
    }
    fd = sc(SYS_open, (i64)"/tmp/pkg_test.sh", 01 | 0100 | 01000, 0755, 0);
    if (fd < 0)
    {
        out("PKGRUN cannot write /tmp/pkg_test.sh\n");
        return 101;
    }
    while (done < size)
    {
        r = sc(SYS_write, fd, (i64)(pkg_script + done), (i64)(size - done), 0);
        if (r <= 0) return 101;
        done += (u64)r;
    }
    sc(SYS_close, fd, 0, 0, 0);

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        sc(SYS_execve, (i64)"/usr/bin/bash", (i64)argv, (i64)env, 0);
        out("PKGRUN execve /usr/bin/bash failed\n");
        sc(SYS_exit_group, 127, 0, 0, 0);
    }
    do { r = sc(SYS_wait4, pid, (i64)&status, 0, 0); } while (r == -4);
    if ((status & 0x7f) != 0)
    {
        out("PKGRUN bash was killed by a signal\n");
        return 102;
    }
    return (status >> 8) & 0xff;
}

__attribute__((used)) static void start_c(void) { sc(SYS_exit_group, main_c(), 0, 0, 0); }

__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xor %ebp, %ebp\n"
        "    and $-16, %rsp\n"
        "    call start_c\n"
        "    hlt\n");
