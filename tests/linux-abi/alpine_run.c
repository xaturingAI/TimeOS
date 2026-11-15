/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/alpine_run.c
 * PURPOSE:     Runs the Alpine package manager test (alpine_test.sh) with
 *              the image's /bin/busybox. The script and the two Alpine files
 *              (alpine_script.bin, alpine_rootfs.bin = minirootfs tar.gz,
 *              alpine_apk.bin = apk-tools-static package) are embedded and
 *              written to /tmp first. Exit status: the script's, or 100 when
 *              the image has no busybox.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -Wa,-I<dir with the .bin files> -o alprun.exe alpine_run.c
 */

typedef unsigned long u64;
typedef long i64;

__asm__(".section .rodata\n"
        ".globl alp_script\nalp_script:\n    .incbin \"alpine_script.bin\"\n"
        ".globl alp_script_end\nalp_script_end:\n"
        ".globl alp_rootfs\nalp_rootfs:\n    .incbin \"alpine_rootfs.bin\"\n"
        ".globl alp_rootfs_end\nalp_rootfs_end:\n"
        ".globl alp_apk\nalp_apk:\n    .incbin \"alpine_apk.bin\"\n"
        ".globl alp_apk_end\nalp_apk_end:\n"
        ".text\n");

extern const char alp_script[], alp_script_end[], alp_rootfs[], alp_rootfs_end[], alp_apk[], alp_apk_end[];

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
#define SYS_mkdir       83
#define SYS_exit_group  231

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sc(SYS_write, 1, (i64)s, (i64)slen(s), 0); }

static char *env[] = { "PATH=/bin:/usr/bin:/sbin:/usr/sbin", "HOME=/root", "TERM=linux", "LANG=C",
                       "BB=/bin/busybox", "ALP_FILES=/tmp/alpine-files", "ALP_ROOT=/alpine",
                       "ALP_WORK=/tmp/alpine-work", 0 };

static int put(const char *path, const char *data, u64 size)
{
    u64 done = 0;
    i64 fd = sc(SYS_open, (i64)path, 01101, 0644, 0), r;

    if (fd < 0)
    {
        return 0;
    }
    while (done < size)
    {
        r = sc(SYS_write, fd, (i64)(data + done), (i64)(size - done), 0);
        if (r <= 0)
        {
            sc(SYS_close, fd, 0, 0, 0);
            return 0;
        }
        done += (u64)r;
    }
    sc(SYS_close, fd, 0, 0, 0);
    return 1;
}

static int main_c(void)
{
    static char *argv[] = { "sh", "/tmp/alpine_test.sh", 0 };
    i64 pid, r;
    int status = 0;

    if (sc(SYS_access, (i64)"/bin/busybox", 1, 0, 0) != 0)
    {
        out("ALPRUN no /bin/busybox in the image\n");
        return 100;
    }
    sc(SYS_mkdir, (i64)"/tmp/alpine-files", 0755, 0, 0);
    if (!put("/tmp/alpine_test.sh", alp_script, (u64)(alp_script_end - alp_script)) ||
        !put("/tmp/alpine-files/minirootfs.tar.gz", alp_rootfs, (u64)(alp_rootfs_end - alp_rootfs)) ||
        !put("/tmp/alpine-files/apk-tools-static.apk", alp_apk, (u64)(alp_apk_end - alp_apk)))
    {
        out("ALPRUN could not write the test files to /tmp\n");
        return 101;
    }
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        sc(SYS_execve, (i64)"/bin/busybox", (i64)argv, (i64)env, 0);
        out("ALPRUN execve of /bin/busybox failed\n");
        sc(SYS_exit_group, 127, 0, 0, 0);
    }
    if (pid < 0)
    {
        out("ALPRUN fork failed\n");
        return 102;
    }
    r = sc(SYS_wait4, pid, (i64)&status, 0, 0);
    if (r < 0)
    {
        return 103;
    }
    return (status & 0x7f) ? 128 + (status & 0x7f) : (status >> 8) & 0xff;
}

__attribute__((used)) static void start_c(void) { sc(SYS_exit_group, main_c(), 0, 0, 0); }

__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xor %ebp, %ebp\n"
        "    and $-16, %rsp\n"
        "    call start_c\n"
        "    hlt\n");
