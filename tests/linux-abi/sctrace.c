/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/sctrace.c
 * PURPOSE:     Host tool (real Linux, x86-64): list the system calls a program
 *              and all its children make. A small stand-in for "strace -f -c"
 *              on machines without strace. Used to make the checklist of calls
 *              the Linux personality has to provide for a test program.
 *
 * Build: gcc -O2 -static -o sctrace sctrace.c
 * Usage: sctrace PROGRAM [ARGS...]      (report goes to stderr, fd 2)
 *
 * Output, one line per distinct call:
 *   SC <number> <count> <failures>
 * and one line per distinct (number, selector argument) for calls whose
 * behaviour depends on a command or flag argument:
 *   SCARG <number> <argument index> <value in hex> <count>
 */

#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_SC   512
#define MAX_ARGS 4096
#define MAX_PIDS 4096

static unsigned long calls[MAX_SC], failures[MAX_SC];

static struct { int nr, index; unsigned long long value; unsigned long count; } args[MAX_ARGS];
static int nargs;

static struct { pid_t pid; int in_call; int nr; int started; } pids[MAX_PIDS];
static int npids;

static int slot(pid_t pid)
{
    int i;
    for (i = 0; i < npids; i++) if (pids[i].pid == pid) return i;
    if (npids == MAX_PIDS) { fprintf(stderr, "sctrace: too many processes\n"); exit(2); }
    pids[npids].pid = pid;
    pids[npids].in_call = 0;
    pids[npids].nr = -1;
    pids[npids].started = (npids == 0);     /* the first one is the program itself */
    return npids++;
}

static void note_arg(int nr, int index, unsigned long long value)
{
    int i;
    for (i = 0; i < nargs; i++)
    {
        if (args[i].nr == nr && args[i].index == index && args[i].value == value)
        {
            args[i].count++;
            return;
        }
    }
    if (nargs == MAX_ARGS) return;
    args[nargs].nr = nr; args[nargs].index = index; args[nargs].value = value;
    args[nargs].count = 1;
    nargs++;
}

/* Which argument selects the behaviour (0-based), or -1 */
static void note_selectors(const struct user_regs_struct *r)
{
    int nr = (int)r->orig_rax;
    switch (nr)
    {
        case SYS_open:          note_arg(nr, 1, r->rsi); break;
        case SYS_openat:        note_arg(nr, 2, r->rdx); break;
        case SYS_fcntl:         note_arg(nr, 1, r->rsi); break;
        case SYS_ioctl:         note_arg(nr, 1, r->rsi); break;
        case SYS_rt_sigaction:  note_arg(nr, 0, r->rdi); break;
        case SYS_rt_sigprocmask: note_arg(nr, 0, r->rdi); break;
        case SYS_kill:          note_arg(nr, 1, r->rsi); break;
        case SYS_clone:         note_arg(nr, 0, r->rdi); break;
        case SYS_wait4:         note_arg(nr, 2, r->rdx); break;
        case SYS_prctl:         note_arg(nr, 0, r->rdi); break;
        case SYS_arch_prctl:    note_arg(nr, 0, r->rdi); break;
        case SYS_mmap:          note_arg(nr, 3, r->r10); break;
        case SYS_madvise:       note_arg(nr, 2, r->rdx); break;
        case SYS_lseek:         note_arg(nr, 2, r->rdx); break;
        case SYS_newfstatat:    note_arg(nr, 3, r->r10); break;
        case SYS_unlinkat:      note_arg(nr, 2, r->rdx); break;
        case SYS_clock_gettime: note_arg(nr, 0, r->rdi); break;
        case SYS_setpgid:       note_arg(nr, 0, r->rdi ? 1 : 0); break;
        case SYS_getrlimit:     note_arg(nr, 0, r->rdi); break;
        case SYS_prlimit64:     note_arg(nr, 1, r->rsi); break;
        case SYS_unshare:       note_arg(nr, 0, r->rdi); break;
        case SYS_mount:         note_arg(nr, 3, r->r10); break;
        case SYS_umount2:       note_arg(nr, 1, r->rsi); break;
        case SYS_linkat:        note_arg(nr, 4, r->r8); break;
        default: break;
    }
}

int main(int argc, char **argv)
{
    pid_t child, pid;
    int status, i;
    const long opts = PTRACE_O_TRACESYSGOOD | PTRACE_O_TRACEFORK | PTRACE_O_TRACEVFORK |
                      PTRACE_O_TRACECLONE | PTRACE_O_TRACEEXEC;
    int exit_code = 0;

    if (argc < 2) { fprintf(stderr, "usage: sctrace PROGRAM [ARGS...]\n"); return 2; }

    child = fork();
    if (child < 0) { perror("fork"); return 2; }
    if (child == 0)
    {
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        raise(SIGSTOP);
        execv(argv[1], argv + 1);
        perror("execv");
        _exit(127);
    }

    waitpid(child, &status, 0);
    ptrace(PTRACE_SETOPTIONS, child, 0, opts);
    ptrace(PTRACE_SYSCALL, child, 0, 0);

    for (;;)
    {
        long sig = 0;

        pid = waitpid(-1, &status, __WALL);
        if (pid < 0) { if (errno == EINTR) continue; break; }

        if (WIFEXITED(status) || WIFSIGNALED(status))
        {
            if (pid == child)
                exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            continue;
        }
        if (!WIFSTOPPED(status)) continue;

        i = slot(pid);
        if (WSTOPSIG(status) == (SIGTRAP | 0x80))
        {
            struct user_regs_struct r;
            if (ptrace(PTRACE_GETREGS, pid, 0, &r) == 0)
            {
                if (!pids[i].in_call)
                {
                    pids[i].in_call = 1;
                    pids[i].nr = (int)r.orig_rax;
                    if (pids[i].nr >= 0 && pids[i].nr < MAX_SC)
                    {
                        calls[pids[i].nr]++;
                        note_selectors(&r);
                    }
                }
                else
                {
                    pids[i].in_call = 0;
                    if (pids[i].nr >= 0 && pids[i].nr < MAX_SC &&
                        (long long)r.rax < 0 && (long long)r.rax > -4096)
                    {
                        failures[pids[i].nr]++;
                    }
                }
            }
        }
        else if (WSTOPSIG(status) == SIGTRAP && (status >> 16) != 0)
        {
            /* fork, clone or exec event: nothing to pass on */
            if ((status >> 16) == PTRACE_EVENT_EXEC) pids[i].in_call = 0;
        }
        else if (WSTOPSIG(status) == SIGSTOP && !pids[i].started)
        {
            /* A new child begins life with a SIGSTOP from the tracer; it is
             * not passed on */
            pids[i].started = 1;
        }
        else
        {
            sig = WSTOPSIG(status);
        }
        ptrace(PTRACE_SYSCALL, pid, 0, sig);
    }

    for (i = 0; i < MAX_SC; i++)
    {
        if (calls[i]) fprintf(stderr, "SC %d %lu %lu\n", i, calls[i], failures[i]);
    }
    for (i = 0; i < nargs; i++)
    {
        fprintf(stderr, "SCARG %d %d 0x%llx %lu\n", args[i].nr, args[i].index, args[i].value, args[i].count);
    }
    return exit_code;
}
