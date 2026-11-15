/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l6_spawn.c
 * PURPOSE:     Static glibc program: vfork, posix_spawn, system, popen
 *
 * glibc's posix_spawn, system and popen use clone(CLONE_VM | CLONE_VFORK):
 * the child borrows the parent's memory until it execs, and reports a
 * failed exec through that memory. Checks:
 *   - vfork: the parent waits until the child exits, and sees what the
 *     child wrote; a failed execve's errno reaches the parent;
 *   - posix_spawn: exit status, ENOENT for a missing program, file actions;
 *   - system and popen.
 * Programs are run through /bin/sh; without one those checks are skipped
 * (printed as SKIP).
 *
 * Prints "L6 PASS <name>" or "L6 FAIL <name> <value>", then "L6 DONE <n>".
 * Build: gcc -static -O2 -o l6spawn.exe l6_spawn.c
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

extern char **environ;
static int failures;

static void check(const char *name, int ok, long value)
{
    if (ok)
        printf("L6 PASS %s\n", name);
    else
    {
        printf("L6 FAIL %s %ld\n", name, value);
        failures++;
    }
    fflush(stdout);
}

static volatile int shared_value;
static volatile int exec_errno;

int main(void)
{
    struct stat st;
    int have_sh = stat("/bin/sh", &st) == 0;
    pid_t pid;
    int status, rc;

    setvbuf(stdout, NULL, _IOLBF, 0);

    /* vfork: the child's writes are the parent's; the parent waits */
    shared_value = 0;
    pid = vfork();
    if (pid == 0)
    {
        usleep(50000);
        shared_value = 42;
        _exit(5);
    }
    check("vfork: parent sees the child's write", shared_value == 42, shared_value);
    status = 0;
    waitpid(pid, &status, 0);
    check("vfork: child exit status", WIFEXITED(status) && WEXITSTATUS(status) == 5, status);

    /* vfork + a failed execve: errno comes back through shared memory */
    exec_errno = 0;
    pid = vfork();
    if (pid == 0)
    {
        char *argv[] = { "nothing", NULL };
        execve("/nonexistent/program", argv, environ);
        exec_errno = errno;
        _exit(127);
    }
    waitpid(pid, &status, 0);
    check("vfork: failed execve reports ENOENT", exec_errno == ENOENT, exec_errno);

    /* posix_spawn of a missing program fails with ENOENT */
    {
        char *argv[] = { "nothing", NULL };
        rc = posix_spawn(&pid, "/nonexistent/program", NULL, NULL, argv, environ);
        check("posix_spawn missing program: ENOENT", rc == ENOENT, rc);
    }

    if (!have_sh)
    {
        printf("L6 SKIP no /bin/sh: posix_spawn, system, popen\n");
    }
    else
    {
        /* posix_spawn: exit status */
        {
            char *argv[] = { "sh", "-c", "exit 7", NULL };
            rc = posix_spawn(&pid, "/bin/sh", NULL, NULL, argv, environ);
            status = 0;
            if (rc == 0)
                waitpid(pid, &status, 0);
            check("posix_spawn: exit status 7", rc == 0 && WEXITSTATUS(status) == 7, rc ? rc : status);
        }

        /* posix_spawnp with a file action: stdout into a file */
        {
            posix_spawn_file_actions_t fa;
            char *argv[] = { "sh", "-c", "echo spawned", NULL };
            char buf[64] = "";
            int fd, n;

            unlink("/tmp/l6out");
            posix_spawn_file_actions_init(&fa);
            posix_spawn_file_actions_addopen(&fa, 1, "/tmp/l6out", O_WRONLY | O_CREAT | O_TRUNC, 0644);
            rc = posix_spawnp(&pid, "sh", &fa, NULL, argv, environ);
            posix_spawn_file_actions_destroy(&fa);
            if (rc == 0)
                waitpid(pid, &status, 0);
            fd = open("/tmp/l6out", O_RDONLY);
            n = fd >= 0 ? (int)read(fd, buf, sizeof(buf) - 1) : -1;
            if (fd >= 0) close(fd);
            if (n > 0) buf[n] = 0;
            check("posix_spawnp with file actions", rc == 0 && strcmp(buf, "spawned\n") == 0, rc ? rc : n);
            unlink("/tmp/l6out");
        }

        /* system */
        rc = system("exit 3");
        check("system: status 3", rc != -1 && WIFEXITED(rc) && WEXITSTATUS(rc) == 3, rc);

        /* popen */
        {
            char buf[64] = "";
            FILE *f = popen("echo hello", "r");
            int closed = -1;

            if (f != NULL)
            {
                if (fgets(buf, sizeof(buf), f) == NULL)
                    buf[0] = 0;
                closed = pclose(f);
            }
            check("popen: output", strcmp(buf, "hello\n") == 0, (long)strlen(buf));
            check("pclose: status 0", closed == 0, closed);
        }
    }

    /* the same, many times: races between the parent and the child */
    if (have_sh)
    {
        int round, bad = 0;

        for (round = 0; round < 20; round++)
        {
            char *argv[] = { "sh", "-c", "exit 4", NULL };
            char buf[16] = "";
            FILE *f;

            rc = posix_spawn(&pid, "/bin/sh", NULL, NULL, argv, environ);
            status = 0;
            if (rc != 0 || waitpid(pid, &status, 0) != pid || WEXITSTATUS(status) != 4)
                bad++;
            rc = system("exit 2");
            if (rc == -1 || WEXITSTATUS(rc) != 2)
                bad++;
            f = popen("echo x", "r");
            if (f == NULL || fgets(buf, sizeof(buf), f) == NULL || strcmp(buf, "x\n") != 0)
                bad++;
            if (f != NULL && pclose(f) != 0)
                bad++;
        }
        check("20 rounds of posix_spawn, system, popen", bad == 0, bad);
    }

    printf("L6 DONE %d\n", failures);
    return failures;
}
