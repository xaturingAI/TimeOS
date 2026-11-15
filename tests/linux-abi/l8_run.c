/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l8_run.c
 * PURPOSE:     Freestanding launcher for the dynamic linking test (ladder L3).
 *
 * Carries these files, included by the assembler (run.sh passes the folder
 * with -Wa,-I); each may be empty:
 *   l8_ldmusl.bin    musl's libc.so, which is also its dynamic loader
 *   l8_prog.bin      l8_prog.c, dynamically linked (PIE, RUNPATH=$ORIGIN)
 *   l8_liba.bin      libl8a.so (needed by l8prog)
 *   l8_libb.bin      libl8b.so (dlopen)
 *   l8_noint.bin     l8prog linked with a loader that does not exist
 *   l8_busybox.bin   busybox linked dynamically against musl
 *   l8_script.bin    tests/linux-abi/bb_test.sh
 *   l8_gprog.bin, l8_gliba.bin, l8_glibb.bin   the same program and
 *                    libraries built against glibc
 *   l8_ldglibc.bin   glibc's loader (ld-linux-x86-64.so.2)
 *   l8_libc6.bin     glibc's libc.so.6
 *
 * Steps:
 *   1. /lib/ld-musl-x86_64.so.1 is written if it is missing (real Linux with
 *      musl installed already has it);
 *   2. the program and the libraries go to /tmp/l8, and l8prog runs;
 *   3. execve of a program whose loader is missing fails with -ENOENT, and
 *      the caller goes on;
 *   4. if the glibc files are included: /lib64/ld-linux-x86-64.so.2 is written
 *      if missing, the glibc program, its libraries and libc.so.6 go to
 *      /tmp/l8g, and it runs with the same arguments;
 *   5. the dynamic busybox goes to /tmp/l8/bin, "busybox --install" makes
 *      its applets there, and bb_test.sh runs with BBT_BIN=/tmp/l8/bin and
 *      BBT_TAG=BBD.
 * Prints "L8RUN ..." lines. Exit: number of failed steps.
 */

typedef unsigned long u64;
typedef long i64;

#define BLOB(name, file) \
    ".globl " #name "\n" #name ":\n    .incbin \"" file "\"\n.globl " #name "_end\n" #name "_end:\n"

__asm__(".section .rodata\n"
        BLOB(l8_ldmusl, "l8_ldmusl.bin")
        BLOB(l8_prog, "l8_prog.bin")
        BLOB(l8_liba, "l8_liba.bin")
        BLOB(l8_libb, "l8_libb.bin")
        BLOB(l8_noint, "l8_noint.bin")
        BLOB(l8_busybox, "l8_busybox.bin")
        BLOB(l8_script, "l8_script.bin")
        BLOB(l8_gprog, "l8_gprog.bin")
        BLOB(l8_gliba, "l8_gliba.bin")
        BLOB(l8_glibb, "l8_glibb.bin")
        BLOB(l8_ldglibc, "l8_ldglibc.bin")
        BLOB(l8_libc6, "l8_libc6.bin")
        ".text\n");

extern const char l8_ldmusl[], l8_ldmusl_end[], l8_prog[], l8_prog_end[], l8_liba[], l8_liba_end[];
extern const char l8_libb[], l8_libb_end[], l8_noint[], l8_noint_end[], l8_busybox[], l8_busybox_end[];
extern const char l8_script[], l8_script_end[];
extern const char l8_gprog[], l8_gprog_end[], l8_gliba[], l8_gliba_end[], l8_glibb[], l8_glibb_end[];
extern const char l8_ldglibc[], l8_ldglibc_end[], l8_libc6[], l8_libc6_end[];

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
#define SYS_exit_group  231
#define SYS_wait4       61
#define SYS_mkdir       83

#define O_WRONLY        1
#define O_CREAT         0100
#define O_TRUNC         01000

static int failed;

/* The size of an included file; through a register so the compiler cannot
 * reason about the two symbols as separate arrays */
static u64 blob_size(const char *start, const char *end)
{
    u64 a = (u64)start, b = (u64)end;
    __asm__("" : "+r"(a), "+r"(b));
    return b - a;
}

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }

/* One write per line, so the line stays whole in the console log */
static void step(const char *what, i64 value, int ok)
{
    char line[200], num[24];
    u64 n = 0, i;
    int k = 23;
    int neg = value < 0;
    u64 u = neg ? (u64)(-value) : (u64)value;
    const char *prefix = ok ? "L8RUN ok " : "L8RUN FAIL ";

    num[k] = 0;
    do { num[--k] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) num[--k] = '-';
    for (i = 0; prefix[i]; i++) line[n++] = prefix[i];
    for (i = 0; what[i] && n < sizeof(line) - 30; i++) line[n++] = what[i];
    line[n++] = ' ';
    for (i = (u64)k; num[i]; i++) line[n++] = num[i];
    line[n++] = '\n';
    sc(SYS_write, 1, (i64)line, (i64)n, 0);
    if (!ok) failed++;
}

static i64 put_file(const char *path, const char *data, const char *end, int mode)
{
    u64 size = blob_size(data, end), done = 0;
    i64 fd, n;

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

/* fork, execve, wait: the exit status, or -1000 - errno if execve failed */
static i64 run(const char *path, char **argv, char **envp)
{
    i64 pid = sc(SYS_fork, 0, 0, 0, 0), r;
    int status = 0;

    if (pid == 0)
    {
        r = sc(SYS_execve, (i64)path, (i64)argv, (i64)envp, 0);
        sc(SYS_exit_group, 200 + (r < 0 && r > -50 ? -r : 0), 0, 0, 0);
    }
    if (pid < 0) return pid;
    do { r = sc(SYS_wait4, pid, (i64)&status, 0, 0); } while (r == -4);
    if (r != pid) return r;
    if ((status & 0x7f) != 0) return -2000 - (status & 0x7f);
    return (status >> 8) & 0xff;
}

static char *env[] = { "PATH=/bin:/usr/bin", "L8VAR=hello", "HOME=/root", "TERM=linux", 0 };

static int main_c(void)
{
    static char *prog_argv[] = { "l8prog", "one", "two words", 0 };
    static char *noint_argv[] = { "l8noint", 0 };
    static char *install_argv[] = { "busybox", "--install", "/tmp/l8/bin", 0 };
    static char *shell_argv[] = { "sh", "/tmp/l8/bb_test.sh", 0 };
    static char *bbd_env[] = { "PATH=/tmp/l8/bin", "HOME=/root", "TERM=linux",
                               "BBT_BIN=/tmp/l8/bin", "BBT_TAG=BBD", 0 };
    i64 r, pid;
    int status = 0;

    sc(SYS_mkdir, (i64)"/tmp", 01777, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l8", 0755, 0, 0);
    if (sc(SYS_access, (i64)"/lib/ld-musl-x86_64.so.1", 0, 0, 0) != 0)
    {
        sc(SYS_mkdir, (i64)"/lib", 0755, 0, 0);
        r = put_file("/lib/ld-musl-x86_64.so.1", l8_ldmusl, l8_ldmusl_end, 0755);
        step("wrote /lib/ld-musl-x86_64.so.1", r, r == 0);
    }
    else
    {
        step("/lib/ld-musl-x86_64.so.1 already there", 0, 1);
    }
    r = put_file("/tmp/l8/l8prog", l8_prog, l8_prog_end, 0755);
    r |= put_file("/tmp/l8/libl8a.so", l8_liba, l8_liba_end, 0755);
    r |= put_file("/tmp/l8/libl8b.so", l8_libb, l8_libb_end, 0755);
    r |= put_file("/tmp/l8/l8noint", l8_noint, l8_noint_end, 0755);
    step("wrote the program and its libraries", r, r == 0);

    r = run("/tmp/l8/l8prog", prog_argv, env);
    step("l8prog exit status (its failures)", r, r == 0);

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        r = sc(SYS_execve, (i64)"/tmp/l8/l8noint", (i64)noint_argv, (i64)env, 0);
        sc(SYS_exit_group, r == -2 ? 0 : 1, 0, 0, 0);
    }
    do { r = sc(SYS_wait4, pid, (i64)&status, 0, 0); } while (r == -4);
    step("execve with a missing loader: -ENOENT, caller goes on", status, r == pid && status == 0);

    if (blob_size(l8_gprog, l8_gprog_end) == 0)
    {
        step("no glibc program included, glibc part not run", 0, 1);
    }
    else
    {
        static char *gprog_argv[] = { "l8prog", "one", "two words", 0 };

        if (sc(SYS_access, (i64)"/lib64/ld-linux-x86-64.so.2", 0, 0, 0) != 0)
        {
            sc(SYS_mkdir, (i64)"/lib64", 0755, 0, 0);
            r = put_file("/lib64/ld-linux-x86-64.so.2", l8_ldglibc, l8_ldglibc_end, 0755);
            step("wrote /lib64/ld-linux-x86-64.so.2", r, r == 0);
        }
        else
        {
            step("/lib64/ld-linux-x86-64.so.2 already there", 0, 1);
        }
        sc(SYS_mkdir, (i64)"/tmp/l8g", 0755, 0, 0);
        r = put_file("/tmp/l8g/l8prog", l8_gprog, l8_gprog_end, 0755);
        r |= put_file("/tmp/l8g/libl8a.so", l8_gliba, l8_gliba_end, 0755);
        r |= put_file("/tmp/l8g/libl8b.so", l8_glibb, l8_glibb_end, 0755);
        r |= put_file("/tmp/l8g/libc.so.6", l8_libc6, l8_libc6_end, 0755);
        step("wrote the glibc program, its libraries and libc.so.6", r, r == 0);
        r = run("/tmp/l8g/l8prog", gprog_argv, env);
        step("glibc l8prog exit status (its failures)", r, r == 0);
    }

    if (blob_size(l8_busybox, l8_busybox_end) == 0)
    {
        step("no dynamic busybox included, busybox part not run", 0, 1);
        return failed;
    }
    sc(SYS_mkdir, (i64)"/tmp/l8/bin", 0755, 0, 0);
    r = put_file("/tmp/l8/bin/busybox", l8_busybox, l8_busybox_end, 0755);
    r |= put_file("/tmp/l8/bb_test.sh", l8_script, l8_script_end, 0644);
    step("wrote the dynamic busybox and the script", r, r == 0);
    r = run("/tmp/l8/bin/busybox", install_argv, bbd_env);
    step("dynamic busybox --install /tmp/l8/bin", r, r == 0);
    r = run("/tmp/l8/bin/busybox", shell_argv, bbd_env);
    step("dynamic busybox shell test (BBD lines)", r, r == 0);
    return failed;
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
