/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l38_epoll_nest.c
 * PURPOSE:     Linux test of nested epoll (an epoll descriptor watched by
 *              another epoll, poll or select), as libinput's descriptor is
 *              inside Weston's event loop: readiness passes up, edge
 *              triggering of the outer item, loops refused with ELOOP.
 * Prints "L38 PASS <name>" or "L38 FAIL <name> <value>", then
 * "L38 DONE <failures>". The same binary on Linux is the reference.
 * Build: gcc -static -O2 -o l38epollnest.exe l38_epoll_nest.c
 */
#include <stdio.h>
#include <errno.h>
#include <poll.h>
#include <unistd.h>
#include <sys/epoll.h>
#include <sys/select.h>

static int failures;
static void check(const char *name, int ok, long value)
{
    if (ok) printf("L38 PASS %s\n", name);
    else { printf("L38 FAIL %s %ld\n", name, value); failures++; }
    fflush(stdout);
}

int main(void)
{
    int inner = epoll_create1(0), outer = epoll_create1(0), third = epoll_create1(0), p[2], r;
    struct epoll_event ev = { 0 }, got[4];
    struct pollfd pf;
    fd_set set;
    struct timeval tv = { 0, 0 };

    pipe(p);
    ev.events = EPOLLIN;
    ev.data.u32 = 7;
    r = epoll_ctl(inner, EPOLL_CTL_ADD, p[0], &ev);
    check("add pipe to inner", r == 0, r);
    ev.data.u32 = 9;
    r = epoll_ctl(outer, EPOLL_CTL_ADD, inner, &ev);
    check("add epoll to epoll", r == 0, errno);
    r = epoll_wait(outer, got, 4, 0);
    check("outer not ready while pipe empty", r == 0, r);
    pf.fd = inner; pf.events = POLLIN; pf.revents = 0;
    r = poll(&pf, 1, 0);
    check("poll on epoll fd not ready", r == 0, r);

    write(p[1], "x", 1);
    r = epoll_wait(outer, got, 4, 0);
    check("outer ready when inner has an event", r == 1 && got[0].data.u32 == 9 && got[0].events == EPOLLIN, r);
    r = poll(&pf, 1, 0);
    check("poll on epoll fd readable", r == 1 && pf.revents == POLLIN, pf.revents);
    FD_ZERO(&set); FD_SET(inner, &set);
    r = select(inner + 1, &set, NULL, NULL, &tv);
    check("select on epoll fd readable", r == 1, r);
    r = epoll_wait(inner, got, 4, 0);
    check("inner reports the pipe", r == 1 && got[0].data.u32 == 7, r);

    ev.events = EPOLLIN | EPOLLET;
    ev.data.u32 = 9;
    epoll_ctl(outer, EPOLL_CTL_MOD, inner, &ev);
    r = epoll_wait(outer, got, 4, 0);
    check("edge-triggered outer reports once", r == 1, r);
    r = epoll_wait(outer, got, 4, 0);
    check("edge-triggered outer then quiet", r == 0, r);
    char c;
    read(p[0], &c, 1);
    r = epoll_wait(outer, got, 4, 0);
    check("outer quiet after the pipe is drained", r == 0, r);

    r = epoll_ctl(inner, EPOLL_CTL_ADD, outer, &ev);
    check("loop refused ELOOP", r == -1 && errno == ELOOP, errno);
    ev.events = EPOLLIN;
    r = epoll_ctl(third, EPOLL_CTL_ADD, outer, &ev);
    check("three levels allowed", r == 0, errno);
    r = epoll_ctl(inner, EPOLL_CTL_ADD, third, &ev);
    check("longer loop refused ELOOP", r == -1 && errno == ELOOP, errno);
    printf("L38 DONE %d\n", failures);
    return failures;
}
