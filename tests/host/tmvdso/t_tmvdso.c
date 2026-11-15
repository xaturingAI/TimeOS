/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/host/tmvdso/t_tmvdso.c
 * PURPOSE:     Host test of the Linux vDSO image (ntoskrnl/tmabi/tmvdso_core.c
 *              and tmvdso_code.h).
 *
 *   t_tmvdso write FILE    writes the image (run.sh checks it with readelf)
 *   t_tmvdso run FILE      maps a fake NT shared data page at 0x7FFE0000,
 *                          loads FILE with dlopen, looks the functions up
 *                          with dlvsym(..., "LINUX_2.6") and checks them.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include "tmvdso_core.h"
#include "tmvdso_code.h"

__asm__(".section .rodata\n" TM_VDSO_ASM ".text\n");
extern const unsigned char TmVdsoCode[];
extern const unsigned int TmVdsoTable[];

static int failures;

static void check(const char *name, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) failures++;
}

static size_t build_variant(unsigned char *out, unsigned int getcpu)
{
    TM_VDSO_SYMBOL syms[2 * TM_VDSO_FUNCTIONS];
    unsigned int n = TmVdsoMakeSymbols(TmVdsoTable, getcpu, syms);
    return TmVdsoBuild(out, TM_VDSO_IMAGE_MAX, TmVdsoCode, TmVdsoTable[TM_VDSO_END],
                       syms, n, (6 << 16) | (1 << 8));
}

static size_t build(unsigned char *out) { return build_variant(out, TM_VDSO_GETCPU_SYSCALL); }

static void set_ksystime(volatile unsigned int *f, unsigned long long v)
{
    f[2] = (unsigned int)(v >> 32);
    f[0] = (unsigned int)v;
    f[1] = (unsigned int)(v >> 32);
}

#define EPOCH 116444736000000000ULL

int main(int argc, char **argv)
{
    unsigned char image[TM_VDSO_IMAGE_MAX];
    size_t size;

    if (argc != 3)
    {
        fprintf(stderr, "usage: t_tmvdso write|run FILE\n");
        return 2;
    }
    size = build(image);
    if (strcmp(argv[1], "write") == 0)
    {
        FILE *f = fopen(argv[2], "wb");
        if (size == 0 || f == NULL || fwrite(image, 1, size, f) != size || fclose(f) != 0)
        {
            fprintf(stderr, "cannot build or write the image (size %zu)\n", size);
            return 1;
        }
        printf("image %zu bytes, code %u bytes\n", size, TmVdsoTable[TM_VDSO_FUNCTIONS]);
        return 0;
    }

    {
        unsigned char small[256];
        check("a buffer too small is refused", TmVdsoBuild(small, sizeof(small), TmVdsoCode, 64,
              &(TM_VDSO_SYMBOL){ "x", 0, 1, 0 }, 1, 0) == 0);
        check("a symbol outside the code is refused", TmVdsoBuild(image, sizeof(image), TmVdsoCode, 16,
              &(TM_VDSO_SYMBOL){ "x", 8, 16, 0 }, 1, 0) == 0);
        check("ELF hash of LINUX_2.6", TmVdsoElfHash("LINUX_2.6") == 0x3ae75f6);
        size = build(image);
    }

    void *page = mmap((void *)0x7FFE0000, 4096, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (page != (void *)0x7FFE0000)
    {
        printf("FAIL cannot map the fake shared data page at 0x7FFE0000\n");
        return 1;
    }
    volatile unsigned int *interrupt = (volatile unsigned int *)((char *)page + 8);
    volatile unsigned int *systime = (volatile unsigned int *)((char *)page + 0x14);

    void *h = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    check("dlopen", h != NULL);
    if (h == NULL)
    {
        printf("  %s\n", dlerror());
        return 1;
    }
    int (*cg)(int, struct timespec *) = dlvsym(h, "__vdso_clock_gettime", "LINUX_2.6");
    int (*gtod)(struct timeval *, void *) = dlvsym(h, "__vdso_gettimeofday", "LINUX_2.6");
    long (*tm)(long *) = dlvsym(h, "__vdso_time", "LINUX_2.6");
    int (*gc)(unsigned *, unsigned *, void *) = dlvsym(h, "__vdso_getcpu", "LINUX_2.6");
    int (*gr)(int, struct timespec *) = dlvsym(h, "__vdso_clock_getres", "LINUX_2.6");
    check("dlvsym finds all five __vdso_ functions at LINUX_2.6", cg && gtod && tm && gc && gr);
    check("unprefixed weak aliases resolve to the same code",
          dlvsym(h, "clock_gettime", "LINUX_2.6") == (void *)cg && dlsym(h, "time") == (void *)tm);
    check("a wrong version is not found", dlvsym(h, "__vdso_time", "LINUX_2.5") == NULL);
    if (!(cg && gtod && tm && gc && gr))
    {
        return 1;
    }

    unsigned long long mono = 123456789012345ULL;
    unsigned long long real = EPOCH + 17631234567891234ULL;
    set_ksystime(interrupt, mono);
    set_ksystime(systime, real);

    volatile unsigned long long *bias = (volatile unsigned long long *)((char *)page + 0x3b0);
    *bias = 5000000ULL;

    struct timespec ts, before, after;
    memset(&ts, 0x55, sizeof(ts));
    check("CLOCK_REALTIME_COARSE from SystemTime",
          cg(5, &ts) == 0 && ts.tv_sec == 1763123456 && ts.tv_nsec == 789123400);
    memset(&ts, 0x55, sizeof(ts));
    check("CLOCK_MONOTONIC_COARSE from InterruptTime minus the suspend bias",
          cg(6, &ts) == 0 && ts.tv_sec == 12345678 && ts.tv_nsec == 401234500);
    {
        static const int precise[] = { 0, 1, 4, 7 };
        int ok = 1;
        for (unsigned i = 0; i < 4; i++)
        {
            clock_gettime(precise[i], &before);
            ok &= cg(precise[i], &ts) == 0;
            clock_gettime(precise[i], &after);
            ok &= (ts.tv_sec > before.tv_sec || (ts.tv_sec == before.tv_sec && ts.tv_nsec >= before.tv_nsec)) &&
                  (ts.tv_sec < after.tv_sec || (ts.tv_sec == after.tv_sec && ts.tv_nsec <= after.tv_nsec));
        }
        check("precise clocks (REALTIME, MONOTONIC, RAW, BOOTTIME) go to the system call", ok);
    }
    struct timespec want;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &want);
    check("CPU-time clocks go to the system call",
          cg(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0 && ts.tv_sec <= want.tv_sec + 1);
    check("clock_gettime bad clock gives -EINVAL from the system call", cg(-100, &ts) == -22);

    struct timeval tv, tvb;
    gettimeofday(&tvb, NULL);
    memset(&tv, 0x55, sizeof(tv));
    check("gettimeofday goes to the system call", gtod(&tv, NULL) == 0 && tv.tv_sec - tvb.tv_sec <= 1 && tv.tv_sec >= tvb.tv_sec);
    check("gettimeofday(NULL, NULL)", gtod(NULL, NULL) == 0);

    long t = 0;
    check("time returns and stores the seconds", tm(&t) == 1763123456 && t == 1763123456);
    check("time(NULL)", tm(NULL) == 1763123456);

    unsigned cpu = 999;
    check("getcpu (syscall variant) goes to the system call", gc(&cpu, NULL, NULL) == 0 && cpu < 4096);
    check("clock_getres goes to the system call", gr(CLOCK_MONOTONIC, &ts) == 0);

    {
        static const unsigned int variants[2] = { TM_VDSO_GETCPU_RDPID, TM_VDSO_GETCPU_RDTSCP };
        static const char *const vname[2] = { "rdpid", "rdtscp" };
        unsigned int a, bb, c, d, have[2];
        __asm__ volatile("cpuid" : "=a"(a), "=b"(bb), "=c"(c), "=d"(d) : "a"(7), "c"(0));
        have[0] = (c >> 22) & 1;
        __asm__ volatile("cpuid" : "=a"(a), "=b"(bb), "=c"(c), "=d"(d) : "a"(0x80000001), "c"(0));
        have[1] = (d >> 27) & 1;
        for (unsigned v = 0; v < 2; v++)
        {
            char path[600], name[120];
            unsigned char img[TM_VDSO_IMAGE_MAX];
            size_t n = build_variant(img, variants[v]);
            snprintf(path, sizeof(path), "%s.%s", argv[2], vname[v]);
            FILE *f = fopen(path, "wb");
            fwrite(img, 1, n, f);
            fclose(f);
            void *hv = dlopen(path, RTLD_NOW | RTLD_LOCAL);
            int (*g)(unsigned *, unsigned *, void *) = hv ? dlvsym(hv, "__vdso_getcpu", "LINUX_2.6") : NULL;
            snprintf(name, sizeof(name), "getcpu %s variant: matches the processor on every CPU, node 0", vname[v]);
            if (!have[v])
            {
                printf("SKIP %s (CPU lacks it)\n", name);
                continue;
            }
            int ok = g != NULL;
            long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
            for (long k = 0; ok && k < ncpu && k < 64; k++)
            {
                cpu_set_t set;
                unsigned got = 9999, node = 77;
                CPU_ZERO(&set);
                CPU_SET(k, &set);
                if (sched_setaffinity(0, sizeof(set), &set) != 0) continue;
                ok &= g(&got, &node, NULL) == 0 && got == (unsigned)k && node == 0 && sched_getcpu() == (int)k;
            }
            {
                cpu_set_t all;
                CPU_ZERO(&all);
                for (long k = 0; k < ncpu && k < CPU_SETSIZE; k++) CPU_SET(k, &all);
                sched_setaffinity(0, sizeof(all), &all);
            }
            check(name, ok);
        }
    }

    interrupt[0] = 0;
    interrupt[1] = 7;
    interrupt[2] = 8;
    {
        pid_t pid = fork();
        if (pid == 0)
        {
            alarm(2);
            cg(6, &ts);
            _exit(0);
        }
        usleep(200000);
        set_ksystime(interrupt, (8ULL << 32) | 10000000ULL);
        int status = 0;
        waitpid(pid, &status, 0);
        check("a torn High1Time/High2Time read waits (shared page is private here: child exits by alarm)",
              WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM);
    }
    set_ksystime(interrupt, (8ULL << 32) | 10000000ULL);
    check("high word is used after a consistent read",
          cg(6, &ts) == 0 && ts.tv_sec == (long)((((8ULL << 32) | 10000000ULL) - 5000000ULL) / 10000000ULL));

    printf("DONE %d\n", failures);
    return failures ? 1 : 0;
}
