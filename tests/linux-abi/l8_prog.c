/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l8_prog.c
 * PURPOSE:     Dynamically linked Linux program (PIE) for ladder L3, built
 *              twice: against musl and against glibc (L8_LOADER names the
 *              dynamic loader the maps check looks for).
 *
 * Started by l8_run.c with arguments "one" "two words" and L8VAR=hello.
 * Checks what the kernel and the dynamic loader set up together:
 *   - argv, envp and the auxiliary vector (AT_BASE is the loader, AT_ENTRY
 *     is this program's entry, AT_PHDR its program headers, AT_PAGESZ);
 *   - a DT_NEEDED library found through RUNPATH=$ORIGIN, its constructor and
 *     its thread-local variable;
 *   - dlopen, dlsym, dlclose of a second library with thread-local data;
 *   - errno, malloc (small and large), a thread, stdio;
 *   - membarrier: query, register, private expedited, invalid input;
 *   - /proc/self/maps names the loader and both libraries.
 * Prints "L8 PASS <name>" or "L8 FAIL <name> <value>", then "L8 DONE <n>";
 * the exit status is the number of failures. Real Linux is the reference.
 */

#include <cpuid.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef L8_LOADER
#define L8_LOADER "ld-musl-x86_64.so.1"
#endif

extern int l8a_constructed;
extern __thread int l8a_tls;
int l8a_add(int a, int b);
extern void _start(void);

static int failures;

static void check(const char *name, int ok, long value)
{
    if (ok)
        printf("L8 PASS %s\n", name);
    else
    {
        printf("L8 FAIL %s %ld\n", name, value);
        failures++;
    }
    fflush(stdout);
}

static void *thread_main(void *arg)
{
    l8a_tls = 500;
    return (void *)(long)(l8a_add(1, 2) + (long)arg);
}

static int maps_has(const char *text, const char *word)
{
    return strstr(text, word) != NULL;
}

int main(int argc, char **argv)
{
    static char maps[65536];
    const Elf64_Phdr *phdr = (const Elf64_Phdr *)getauxval(AT_PHDR);
    unsigned long phnum = getauxval(AT_PHNUM), i;
    int found_dynamic = 0, fd, n, total = 0;
    void *lib, *small, *big;
    long (*value)(void);
    long *tls_b;
    pthread_t thread;
    void *result = NULL;

    check("argc and argv", argc == 3 && strcmp(argv[1], "one") == 0 && strcmp(argv[2], "two words") == 0, argc);
    check("environment", getenv("L8VAR") != NULL && strcmp(getenv("L8VAR"), "hello") == 0, 0);
    check("AT_BASE is the loader, not 0", getauxval(AT_BASE) != 0, (long)getauxval(AT_BASE));
    check("AT_ENTRY is this program's entry", getauxval(AT_ENTRY) == (unsigned long)&_start,
          (long)getauxval(AT_ENTRY));
    check("AT_PAGESZ 4096", getauxval(AT_PAGESZ) == 4096, (long)getauxval(AT_PAGESZ));
    {
        const char *execfn = (const char *)getauxval(AT_EXECFN);
        unsigned int a, b, c, d;

        check("AT_EXECFN is the path given to execve",
              execfn != NULL && strncmp(execfn, "/tmp/l8", 7) == 0 && strstr(execfn, "/l8prog") != NULL, 0);
        __get_cpuid(1, &a, &b, &c, &d);
#ifndef __GLIBC__
        check("AT_HWCAP is CPUID leaf 1 EDX", getauxval(AT_HWCAP) == d, (long)getauxval(AT_HWCAP));
#else
        (void)d;
#endif
        check("AT_SECURE 0", getauxval(AT_SECURE) == 0, (long)getauxval(AT_SECURE));
    }
    for (i = 0; phdr != NULL && i < phnum; i++)
        if (phdr[i].p_type == PT_DYNAMIC) found_dynamic = 1;
    check("AT_PHDR points at this program's headers", found_dynamic, (long)phnum);
    check("position independent: loaded away from 0", (unsigned long)&main > 0x10000, (long)&main);

    check("needed library: constructor ran", l8a_constructed == 1234, l8a_constructed);
    check("needed library: function", l8a_add(2, 3) == 16, l8a_add(2, 3));
    check("needed library: thread-local initial value", l8a_tls == 11, l8a_tls);

    errno = 0;
    check("errno from a failed open", open("/no/such/file", O_RDONLY) == -1 && errno == ENOENT, errno);

    small = malloc(100);
    big = malloc(4 << 20);
    check("malloc small and large", small != NULL && big != NULL, 0);
    if (big != NULL) { memset(big, 0x5a, 4 << 20); check("large block usable", ((char *)big)[(4 << 20) - 1] == 0x5a, 0); }
    free(small);
    {
        char *grown = realloc(big, 32 << 20);
        int kept = grown != NULL && grown[0] == 0x5a && grown[(4 << 20) - 1] == 0x5a;

        if (grown != NULL)
        {
            grown[(32 << 20) - 1] = 1;
            big = grown;
        }
        check("realloc of a large block to 32 MiB keeps the data", kept, 0);
    }
    free(big);

    check("thread created", pthread_create(&thread, NULL, thread_main, (void *)1000L) == 0, 0);
    check("thread joined, its own thread-local copy",
          pthread_join(thread, &result) == 0 && (long)result == 1503 && l8a_tls == 11, (long)result);

    lib = dlopen("libl8b.so", RTLD_NOW);
    check("dlopen through RUNPATH", lib != NULL, 0);
    if (lib != NULL)
    {
        value = (long (*)(void))dlsym(lib, "l8b_value");
        tls_b = (long *)dlsym(lib, "l8b_tls");
        check("dlsym of a function", value != NULL, 0);
        check("dlopened library: constructor and thread-local data", value != NULL && value() == 77 + 122, 0);
        check("dlsym of a thread-local array", tls_b != NULL && tls_b[1] == 122 && tls_b[3] == 24,
              tls_b ? tls_b[1] : -1);
        check("dlsym of a missing name: NULL", dlsym(lib, "no_such_symbol") == NULL, 0);
        check("dlclose", dlclose(lib) == 0, 0);
    }
    check("dlopen of a missing library: NULL", dlopen("libnosuch.so", RTLD_NOW) == NULL, 0);

    {
        long query = syscall(SYS_membarrier, 0, 0, 0);

        check("membarrier query lists global and private expedited", query > 0 && (query & 0x1b) == 0x1b, query);
        check("membarrier register private expedited", syscall(SYS_membarrier, 0x10, 0, 0) == 0, errno);
        check("membarrier private expedited", syscall(SYS_membarrier, 0x08, 0, 0) == 0, errno);
        check("membarrier global", syscall(SYS_membarrier, 0x01, 0, 0) == 0, errno);
        check("membarrier registrations include private expedited",
              (syscall(SYS_membarrier, 0x200, 0, 0) & 0x10) != 0, errno);
        errno = 0;
        check("membarrier unknown command: EINVAL",
              syscall(SYS_membarrier, 1 << 20, 0, 0) == -1 && errno == EINVAL, errno);
        errno = 0;
        check("membarrier unknown flag: EINVAL", syscall(SYS_membarrier, 0x08, 2, 0) == -1 && errno == EINVAL, errno);
    }

    fd = open("/proc/self/maps", O_RDONLY);
    while (fd >= 0 && total < (int)sizeof(maps) - 1 &&
           (n = read(fd, maps + total, sizeof(maps) - 1 - total)) > 0)
        total += n;
    maps[total] = 0;
    if (fd >= 0) close(fd);
    check("/proc/self/maps names the loader",
          maps_has(maps, L8_LOADER) || maps_has(maps, "/musl/lib/libc.so"), total);
    check("/proc/self/maps names the needed library", maps_has(maps, "libl8a.so"), total);
    check("/proc/self/maps names the program", maps_has(maps, "l8prog"), total);

    printf("L8 DONE %d\n", failures);
    return failures;
}
