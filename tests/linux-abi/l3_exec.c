/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l3_exec.c
 * PURPOSE:     Freestanding Linux x86-64 test of execve (no libc).
 *              docs/design/linux-fork.md step 2.
 *
 * The program to execute (l3_child.c) is compiled first and included here as
 * a byte array (l3_child_blob.h, made by run.sh with xxd -i), because the
 * test has to put it into the file system itself:
 *   gcc ... -o l3child l3_child.c && xxd -i -n l3_child_blob l3child > l3_child_blob.h
 *   gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2 \
 *       -I<dir of the header> -o l3_exec.exe l3_exec.c
 *
 * Prints "L3 PASS <name>" or "L3 FAIL <name> <value>" per check, then
 * "L3 DONE <failures>". The same binary on real Linux is the reference.
 */

#include "l3_child_blob.h"

typedef unsigned long u64;
typedef long i64;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SC0(n)              sc(n, 0, 0, 0, 0)
#define SC1(n, a)           sc(n, (i64)(a), 0, 0, 0)
#define SC2(n, a, b)        sc(n, (i64)(a), (i64)(b), 0, 0)
#define SC3(n, a, b, c)     sc(n, (i64)(a), (i64)(b), (i64)(c), 0)
#define SC4(n, a, b, c, d)  sc(n, (i64)(a), (i64)(b), (i64)(c), (i64)(d))

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { SC3(1, 1, s, slen(s)); }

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
    out(ok ? "L3 PASS " : "L3 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static void fd_text(int fd, char *buf)
{
    int i = 0;
    if (fd >= 10) buf[i++] = (char)('0' + fd / 10);
    buf[i++] = (char)('0' + fd % 10);
    buf[i] = 0;
}

#define CHILD "/tmp/l3child"
#define NOTELF "/tmp/l3notelf"

static int main_c(void)
{
    char keep_text[4], cloexec_text[4];
    char *argv[5], *envp[2];
    int status;
    i64 fd, keep, cloexec, pid, r, done = 0;

    /* Put the child program into the file system */
    SC1(87 /* unlink */, CHILD);
    fd = SC3(2 /* open */, CHILD, 0101 /* O_WRONLY | O_CREAT */, 0755);
    check("create the child program file", fd >= 0, fd);
    while (done < (i64)l3_child_blob_len)
    {
        r = SC3(1, fd, l3_child_blob + done, l3_child_blob_len - done);
        if (r <= 0) break;
        done += r;
    }
    check("write the child program", done == (i64)l3_child_blob_len, done);
    SC1(3, fd);
    r = SC2(90 /* chmod */, CHILD, 0755);
    check("chmod 755", r == 0, r);

    /* Errors that must come back to the caller */
    argv[0] = "x"; argv[1] = 0; envp[0] = 0;
    r = SC3(59, "/tmp/l3-does-not-exist", argv, envp);
    check("execve of a missing file is ENOENT", r == -2, r);
    r = SC3(59, "/tmp", argv, envp);
    check("execve of a directory is EACCES", r == -13, r);
    SC1(87, NOTELF);
    fd = SC3(2, NOTELF, 0101, 0755);
    SC3(1, fd, "this is not a program, it is only text that is long enough to read a header from\n", 80);
    SC1(3, fd);
    SC2(90, NOTELF, 0755);
    r = SC3(59, NOTELF, argv, envp);
    check("execve of a text file is ENOEXEC", r == -8, r);
    SC2(90, NOTELF, 0644);
    r = SC3(59, NOTELF, argv, envp);
    check("execve without execute permission is EACCES", r == -13, r);
    SC1(87, NOTELF);
    r = SC3(59, (char *)1, argv, envp);
    check("execve with a bad path pointer is EFAULT", r == -14, r);

    /* One descriptor that must survive exec and one that must not */
    keep = SC2(2, "/dev/null", 0);
    cloexec = SC2(2, "/dev/null", 02000000 /* O_CLOEXEC */);
    check("open two descriptors", keep >= 0 && cloexec >= 0 && keep < 100 && cloexec < 100, keep);
    fd_text((int)keep, keep_text);
    fd_text((int)cloexec, cloexec_text);

    pid = SC0(57 /* fork */);
    if (pid == 0)
    {
        argv[0] = "l3child"; argv[1] = keep_text; argv[2] = cloexec_text;
        argv[3] = "beta gamma"; argv[4] = 0;
        envp[0] = "TMVAR=hello"; envp[1] = 0;
        r = SC3(59, CHILD, argv, envp);
        SC1(60, 40 + (r == -8 ? 1 : r == -2 ? 2 : r == -13 ? 3 : 0));    /* execve came back */
        for (;;) { }
    }
    check("fork", pid > 0, pid);
    status = -1;
    r = SC4(61 /* wait4 */, pid, &status, 0, 0);
    check("wait4 returns the child", r == pid, r);
    check("child program ran and saw argv, envp and descriptors", status == (21 << 8), status >> 8);

    SC1(3, keep);
    SC1(3, cloexec);
    SC1(87, CHILD);

    out("L3 DONE ");
    out_num(failures);
    out("\n");
    return failures;
}

void start_c(void)
{
    SC1(60, main_c());
    for (;;) { }
}

__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
