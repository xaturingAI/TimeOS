/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l5_pthread.c
 * PURPOSE:     Static glibc program using POSIX threads
 *
 * The library's own thread code on top of clone, futex, TLS and signals:
 * pthread_create and pthread_join (return values), __thread variables,
 * mutex, condition variable, barrier, pthread_kill, pthread_sigmask,
 * pthread_once, and a timed condition wait. Also: a robust mutex whose
 * owner thread ends (EOWNERDEAD), /proc/self/task, and sigaltstack (a
 * handler on its own stack, and a stack overflow caught there).
 *
 * Prints "L5G PASS <name>" or "L5G FAIL <name> <value>", then
 * "L5G DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -static -O2 -pthread -o l5pthread.exe l5_pthread.c
 */

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <setjmp.h>
#include <unistd.h>
#include <sys/syscall.h>

static int failures;

static void check(const char *name, int ok, long value)
{
    if (ok)
        printf("L5G PASS %s\n", name);
    else
    {
        printf("L5G FAIL %s %ld\n", name, value);
        failures++;
    }
    fflush(stdout);
}

static __thread long tls_value = 7;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static long shared_counter;
static int ready;

static void *adder(void *arg)
{
    long id = (long)arg, i;

    tls_value = id * 100;
    for (i = 0; i < 10000; i++)
    {
        pthread_mutex_lock(&mutex);
        shared_counter++;
        pthread_mutex_unlock(&mutex);
    }
    return (void *)(tls_value + 1);
}

static void *waiter(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&mutex);
    while (!ready)
        pthread_cond_wait(&cond, &mutex);
    pthread_mutex_unlock(&mutex);
    return (void *)42;
}

static pthread_barrier_t barrier;
static int barrier_serial;

static void *barrier_thread(void *arg)
{
    (void)arg;
    if (pthread_barrier_wait(&barrier) == PTHREAD_BARRIER_SERIAL_THREAD)
        __atomic_fetch_add(&barrier_serial, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static volatile pid_t handler_tid;
static volatile sig_atomic_t got_signal;

static void on_usr1(int sig)
{
    (void)sig;
    handler_tid = (pid_t)syscall(SYS_gettid);
    got_signal = 1;
}

static volatile pid_t target_tid;

static void *signal_target(void *arg)
{
    int i;
    (void)arg;
    target_tid = (pid_t)syscall(SYS_gettid);
    for (i = 0; i < 300 && !got_signal; i++)
        usleep(10000);
    return NULL;
}

static int once_count;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static void once_fn(void) { once_count++; }
static void *once_thread(void *arg) { (void)arg; pthread_once(&once, once_fn); return NULL; }

static pthread_mutex_t robust;
static void *die_holding(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&robust);
    return NULL;     /* ends without unlocking */
}

static volatile int task_go;
static void *task_sleeper(void *arg)
{
    (void)arg;
    while (!task_go)
        usleep(5000);
    return NULL;
}

static int count_tasks(void)
{
    DIR *d = opendir("/proc/self/task");
    struct dirent *e;
    int n = 0;

    if (d == NULL)
        return -1;
    while ((e = readdir(d)) != NULL)
        if (e->d_name[0] != '.')
            n++;
    closedir(d);
    return n;
}

static char altstack[65536] __attribute__((aligned(16)));
static volatile long alt_seen_flags = -1, alt_on;
static void on_alt(int sig)
{
    stack_t now;
    char here;
    (void)sig;
    sigaltstack(NULL, &now);
    alt_seen_flags = now.ss_flags;
    alt_on = (&here >= altstack && &here < altstack + sizeof(altstack));
}

static sigjmp_buf overflow_jump;
static volatile int overflow_caught;
static void on_overflow(int sig)
{
    (void)sig;
    overflow_caught = 1;
    siglongjmp(overflow_jump, 1);
}

/* recurses until the stack runs out, on purpose */
#pragma GCC diagnostic ignored "-Winfinite-recursion"
static int deep(int n)
{
    volatile char pad[4096];
    pad[0] = (char)n;
    return deep(n + 1) + pad[0];
}

int main(void)
{
    pthread_t t[8];
    void *ret;
    long i, sum = 0;
    int rc;

    setvbuf(stdout, NULL, _IOLBF, 0);

    /* create, join, return values, TLS */
    for (i = 0; i < 4; i++)
        pthread_create(&t[i], NULL, adder, (void *)(i + 1));
    for (i = 0; i < 4; i++)
    {
        pthread_join(t[i], &ret);
        sum += (long)ret;
    }
    check("4 threads joined with their return values", sum == 101 + 201 + 301 + 401, sum);
    check("mutex: 40000 increments", shared_counter == 40000, shared_counter);
    check("__thread value of main untouched", tls_value == 7, tls_value);

    /* condition variable */
    rc = pthread_create(&t[0], NULL, waiter, NULL);
    usleep(20000);
    pthread_mutex_lock(&mutex);
    ready = 1;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&mutex);
    pthread_join(t[0], &ret);
    check("condition variable wait and broadcast", rc == 0 && (long)ret == 42, (long)ret);

    /* timed wait that times out */
    {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 30000000;
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_mutex_lock(&mutex);
        rc = pthread_cond_timedwait(&cond, &mutex, &ts);
        pthread_mutex_unlock(&mutex);
        check("pthread_cond_timedwait times out", rc == ETIMEDOUT, rc);
    }

    /* barrier */
    pthread_barrier_init(&barrier, NULL, 4);
    for (i = 0; i < 3; i++)
        pthread_create(&t[i], NULL, barrier_thread, NULL);
    barrier_thread(NULL);
    for (i = 0; i < 3; i++)
        pthread_join(t[i], NULL);
    check("barrier: exactly one serial thread", barrier_serial == 1, barrier_serial);

    /* pthread_kill to one thread; main blocks the signal */
    {
        struct sigaction sa;
        sigset_t set;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_usr1;
        sigaction(SIGUSR1, &sa, NULL);
        pthread_create(&t[0], NULL, signal_target, NULL);
        while (target_tid == 0)
            usleep(1000);
        sigemptyset(&set);
        sigaddset(&set, SIGUSR1);
        pthread_sigmask(SIG_BLOCK, &set, NULL);
        rc = pthread_kill(t[0], SIGUSR1);
        pthread_join(t[0], NULL);
        check("pthread_kill: handler ran in the target thread",
              rc == 0 && handler_tid == target_tid, handler_tid);
        pthread_sigmask(SIG_UNBLOCK, &set, NULL);
    }

    /* pthread_once from several threads */
    for (i = 0; i < 4; i++)
        pthread_create(&t[i], NULL, once_thread, NULL);
    for (i = 0; i < 4; i++)
        pthread_join(t[i], NULL);
    check("pthread_once ran once", once_count == 1, once_count);

    /* robust mutex: the owner ends, the next locker gets EOWNERDEAD */
    {
        pthread_mutexattr_t a;
        pthread_mutexattr_init(&a);
        pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST);
        pthread_mutex_init(&robust, &a);
        pthread_create(&t[0], NULL, die_holding, NULL);
        pthread_join(t[0], NULL);
        rc = pthread_mutex_lock(&robust);
        check("robust mutex: EOWNERDEAD after the owner ended", rc == EOWNERDEAD, rc);
        if (rc == EOWNERDEAD)
            pthread_mutex_consistent(&robust);
        pthread_mutex_unlock(&robust);
    }

    /* /proc/self/task lists every thread */
    task_go = 0;
    pthread_create(&t[0], NULL, task_sleeper, NULL);
    pthread_create(&t[1], NULL, task_sleeper, NULL);
    rc = count_tasks();
    task_go = 1;
    pthread_join(t[0], NULL);
    pthread_join(t[1], NULL);
    check("/proc/self/task: 3 threads", rc == 3, rc);
    rc = count_tasks();
    check("/proc/self/task: 1 after join", rc == 1, rc);

    /* sigaltstack: an SA_ONSTACK handler runs there and sees SS_ONSTACK */
    {
        stack_t ss = { altstack, 0, sizeof(altstack) }, old;
        struct sigaction sa;

        rc = sigaltstack(&ss, NULL);
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_alt;
        sa.sa_flags = SA_ONSTACK;
        sigaction(SIGUSR2, &sa, NULL);
        raise(SIGUSR2);
        check("sigaltstack: handler ran on the alternate stack", rc == 0 && alt_on == 1, alt_on);
        check("sigaltstack: SS_ONSTACK inside the handler", alt_seen_flags == SS_ONSTACK, alt_seen_flags);
        sigaltstack(NULL, &old);
        check("sigaltstack: flags 0 outside", old.ss_flags == 0 && old.ss_sp == altstack, old.ss_flags);

        /* the classic use: a stack overflow handled on the alternate stack */
        sa.sa_handler = on_overflow;
        sa.sa_flags = SA_ONSTACK | SA_NODEFER;
        sigaction(SIGSEGV, &sa, NULL);
        if (sigsetjmp(overflow_jump, 1) == 0)
            deep(0);
        check("stack overflow caught on the alternate stack", overflow_caught == 1, overflow_caught);
    }

    printf("L5G DONE %d\n", failures);
    return failures;
}
