/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     tm-ntsession: lets Dinit own the NT session as a service
 *
 * Design: docs/design/dinit-init.md, stage 2.
 *
 * A Linux program (static, no libc) that Dinit runs as the "nt-session"
 * service when the kernel is built with TM_INIT_MODE=DINIT:
 *
 *   1. asks the kernel to start the NT session manager (smss.exe) by writing
 *      "nt-session start" to /dev/tminit;
 *   2. waits until the kernel reports "nt-session running";
 *   3. tells Dinit the service is ready (a newline on the descriptor given
 *      with -r, Dinit's "ready-notification = pipefd:N");
 *   4. stays alive for as long as the session manager does, so Dinit sees a
 *      running process. It exits with 1 if the session manager goes away.
 *
 * The kernel starts smss.exe itself, the same way as without Dinit. This
 * program only decides when, and reports the result.
 *
 * Usage: tm-ntsession [-r FD]
 * Exit:  0 never in normal use, 1 session failed or ended, 2 usage or no device
 */

#ifndef TM_NTSESSION_DEVICE
#define TM_NTSESSION_DEVICE "/dev/tminit"
#endif

#define START_TIMEOUT_MS    60000
#define POLL_STARTING_MS    100
#define POLL_RUNNING_MS     1000

/* Linux x86-64 system call numbers (arch/x86/entry/syscalls/syscall_64.tbl) */
#define SYS_read            0
#define SYS_write           1
#define SYS_open            2
#define SYS_close           3
#define SYS_lseek           8
#define SYS_nanosleep       35
#define SYS_exit_group      231

#define O_RDWR              2

static long
sys3(long n, long a, long b, long c)
{
    long ret;
    __asm__ volatile ("syscall"
                      : "=a" (ret)
                      : "a" (n), "D" (a), "S" (b), "d" (c)
                      : "rcx", "r11", "memory");
    return ret;
}

static unsigned long
len(const char *s)
{
    unsigned long n = 0;
    while (s[n] != '\0') n++;
    return n;
}

static void
say(const char *s)
{
    sys3(SYS_write, 2, (long)s, (long)len(s));
}

static void
finish(int code)
{
    for (;;) sys3(SYS_exit_group, code, 0, 0);
}

static void
sleep_ms(long ms)
{
    long ts[2];
    ts[0] = ms / 1000;
    ts[1] = (ms % 1000) * 1000000L;
    sys3(SYS_nanosleep, (long)ts, 0, 0);
}

static int
starts_with(const char *s, const char *prefix)
{
    while (*prefix != '\0')
    {
        if (*s++ != *prefix++) return 0;
    }
    return 1;
}

enum { ST_OTHER, ST_RUNNING, ST_FAILED, ST_EXITED, ST_ERROR };

/* The kernel answers every read with one line: "nt-session <state>\n" */
static int
state(int fd)
{
    char buf[64];
    long n;

    /* A device ignores the position; a regular file (host tests) needs it */
    sys3(SYS_lseek, fd, 0, 0);
    n = sys3(SYS_read, fd, (long)buf, sizeof(buf) - 1);

    if (n <= 0) return ST_ERROR;
    buf[n] = '\0';
    if (starts_with(buf, "nt-session running")) return ST_RUNNING;
    if (starts_with(buf, "nt-session failed")) return ST_FAILED;
    if (starts_with(buf, "nt-session exited")) return ST_EXITED;
    return ST_OTHER;
}

static int
run(int argc, char **argv)
{
    static const char request[] = "nt-session start\n";
    int ready_fd = -1, fd, i, st;
    long waited, n;

    for (i = 1; i < argc; i++)
    {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] == 'r' && a[2] == '\0' && i + 1 < argc)
        {
            const char *d = argv[++i];
            if (*d == '\0') goto usage;
            ready_fd = 0;
            for (; *d != '\0'; d++)
            {
                if (*d < '0' || *d > '9' || ready_fd > 1000) goto usage;
                ready_fd = ready_fd * 10 + (*d - '0');
            }
        }
        else
        {
            goto usage;
        }
    }

    fd = (int)sys3(SYS_open, (long)TM_NTSESSION_DEVICE, O_RDWR, 0);
    if (fd < 0)
    {
        say("tm-ntsession: cannot open " TM_NTSESSION_DEVICE "\n");
        return 2;
    }

    n = sys3(SYS_write, fd, (long)request, sizeof(request) - 1);
    if (n != (long)(sizeof(request) - 1))
    {
        say("tm-ntsession: the kernel refused to start the NT session\n");
        return 1;
    }

    for (waited = 0; ; waited += POLL_STARTING_MS)
    {
        st = state(fd);
        if (st == ST_RUNNING) break;
        if (st == ST_FAILED || st == ST_EXITED || st == ST_ERROR)
        {
            say("tm-ntsession: the NT session manager did not start\n");
            return 1;
        }
        if (waited >= START_TIMEOUT_MS)
        {
            say("tm-ntsession: timed out waiting for the NT session manager\n");
            return 1;
        }
        sleep_ms(POLL_STARTING_MS);
    }

    say("tm-ntsession: the NT session manager is running\n");
    if (ready_fd >= 0)
    {
        sys3(SYS_write, ready_fd, (long)"\n", 1);
        sys3(SYS_close, ready_fd, 0, 0);
    }

    for (;;)
    {
        sleep_ms(POLL_RUNNING_MS);
        st = state(fd);
        if (st != ST_RUNNING)
        {
            say("tm-ntsession: the NT session manager is gone\n");
            return 1;
        }
    }

usage:
    say("usage: tm-ntsession [-r FD]\n");
    return 2;
}

/* Entry: the kernel leaves argc at (%rsp) and argv right above it. */
__attribute__((used))
static void
start_c(long *sp)
{
    finish(run((int)sp[0], (char **)(sp + 1)));
}

__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xor %ebp, %ebp\n"
        "    mov %rsp, %rdi\n"
        "    and $-16, %rsp\n"
        "    call start_c\n"
        "    hlt\n");
