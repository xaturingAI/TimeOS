/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l3_child.c
 * PURPOSE:     Program started by l3_exec.c through execve (no libc).
 *
 * Called as:  l3child <open fd> <closed fd> "beta gamma"   with TMVAR=hello
 * Exits 21 when everything it was given is right, otherwise 31..37 naming
 * the first thing that was wrong.
 */

typedef long i64;

static i64 sc(i64 n, i64 a, i64 b, i64 c)
{
    i64 ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return ret;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int number(const char *s)
{
    int v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return v;
}

static int main_c(i64 *sp)
{
    i64 argc = sp[0];
    char **argv = (char **)(sp + 1);
    char **envp = argv + argc + 1;

    if (argc != 4) return 31;
    if (!same(argv[0], "l3child")) return 32;
    if (!same(argv[3], "beta gamma")) return 33;
    if (argv[4] != 0) return 34;
    if (envp[0] == 0 || !same(envp[0], "TMVAR=hello") || envp[1] != 0) return 35;
    if (sc(72 /* fcntl */, number(argv[1]), 1 /* F_GETFD */, 0) < 0) return 36;   /* inherited */
    if (sc(72, number(argv[2]), 1, 0) != -9) return 37;                           /* close-on-exec */
    sc(1, 1, (i64)"L3 child ran\n", 13);
    return 21;
}

void start_c(i64 *sp)
{
    sc(60, main_c(sp), 0, 0);
    for (;;) { }
}

__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n mov %rsp, %rdi\n and $-16, %rsp\n call start_c\n hlt\n");
