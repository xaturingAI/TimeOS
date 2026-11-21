/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l29_exec_mmsg.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of execveat (an open
 *              file with AT_EMPTY_PATH, a path relative to a directory,
 *              AT_SYMLINK_NOFOLLOW on a link, bad flags) and of sendmmsg /
 *              recvmmsg on a datagram socketpair (lengths, EAGAIN,
 *              MSG_WAITFORONE).
 *
 * Prints "L29 PASS <name>" or "L29 FAIL <name> <value>", then
 * "L29 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l29execmmsg.exe l29_exec_mmsg.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = e;
    register i64 r9 __asm__("r9") = 0;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_socketpair  53
#define SYS_fork        57
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_unlink      87
#define SYS_symlink     88
#define SYS_exit_group  231
#define SYS_recvmmsg    299
#define SYS_sendmmsg    307
#define SYS_execveat    322
#define O_RDONLY        0
#define O_PATH          010000000
#define O_DIRECTORY     0200000
#define AT_EMPTY_PATH   0x1000
#define AT_SYMLINK_NOFOLLOW 0x100
#define MSG_DONTWAIT    0x40
#define MSG_WAITFORONE  0x10000

static char line[256];
static unsigned long line_len;
static void out(const char *s)
{
    while (*s)
    {
        if (line_len < sizeof(line) - 1) line[line_len++] = *s;
        if (*s++ == '\n') { sc(SYS_write, 1, (i64)line, (i64)line_len, 0, 0); line_len = 0; }
    }
}
static void out_num(i64 v)
{
    char buf[24];
    int i = 23, neg = v < 0;
    u64 u = neg ? (u64)(-v) : (u64)v;
    buf[i] = 0;
    do { buf[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) buf[--i] = '-';
    out(buf + i);
}
static int failures;
static void check(const char *name, int ok, i64 value)
{
    out(ok ? "L29 PASS " : "L29 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static char *argv_true[] = { "true", 0 };
static char *envp_none[] = { 0 };

/* execveat in a child; its wait status, or 0x7f00 | -errno if it returned */
static int exec_child(i64 dfd, const char *path, i64 flags)
{
    int status = -1;
    i64 pid = sc(SYS_fork, 0, 0, 0, 0, 0);
    if (pid == 0)
    {
        i64 r = sc(SYS_execveat, dfd, (i64)path, (i64)argv_true, (i64)envp_none, flags);
        sc(SYS_exit, 100 + (-r & 0x7f), 0, 0, 0, 0);
    }
    sc(SYS_wait4, pid, (i64)&status, 0, 0, 0);
    return status;
}
#define EXITED(s, c)  (((s) & 0x7f) == 0 && (((s) >> 8) & 0xff) == (c))

struct iov { void *base; u64 len; };
struct msghdr { void *name; u32 namelen; struct iov *iov; u64 iovlen; void *control; u64 controllen; int flags; };
struct mmsghdr { struct msghdr hdr; u32 len; };

static void main_c(void)
{
    i64 fd, dir, r;
    int s;
    int sv[2];
    char data[3][8] = { "one", "two!", "three" }, back[5][16];
    struct iov iov[5];
    struct mmsghdr m[5];
    int i;

    fd = sc(SYS_open, (i64)"/bin/true", O_RDONLY, 0, 0, 0);
    check("open /bin/true", fd >= 0, fd);
    s = exec_child(fd, "", AT_EMPTY_PATH);
    check("execveat AT_EMPTY_PATH (fexecve)", EXITED(s, 0), s);
    s = exec_child(fd, "", 0);
    check("empty path without AT_EMPTY_PATH: ENOENT", EXITED(s, 100 + 2), s);
    dir = sc(SYS_open, (i64)"/bin", O_RDONLY | O_DIRECTORY, 0, 0, 0);
    s = exec_child(dir, "true", 0);
    check("execveat relative to a directory", EXITED(s, 0), s);
    sc(SYS_unlink, (i64)"/tmp/l29-link", 0, 0, 0, 0);
    sc(SYS_symlink, (i64)"/bin/true", (i64)"/tmp/l29-link", 0, 0, 0);
    s = exec_child(-100, "/tmp/l29-link", AT_SYMLINK_NOFOLLOW);
    check("AT_SYMLINK_NOFOLLOW on a link: ELOOP", EXITED(s, 100 + 40), s);
    s = exec_child(-100, "/tmp/l29-link", 0);
    check("through the link", EXITED(s, 0), s);
    sc(SYS_unlink, (i64)"/tmp/l29-link", 0, 0, 0, 0);
    r = sc(SYS_execveat, fd, (i64)"", (i64)argv_true, (i64)envp_none, 0x4);
    check("execveat bad flag EINVAL", r == -22, r);
    sc(SYS_close, fd, 0, 0, 0, 0);
    sc(SYS_close, dir, 0, 0, 0, 0);

    r = sc(SYS_socketpair, 1 /* AF_UNIX */, 2 /* SOCK_DGRAM */, 0, (i64)sv, 0);
    check("socketpair", r == 0, r);
    for (i = 0; i < 3; i++)
    {
        iov[i].base = data[i];
        iov[i].len = (i == 0) ? 3 : (i == 1) ? 4 : 5;
        m[i].hdr = (struct msghdr){ 0, 0, &iov[i], 1, 0, 0, 0 };
        m[i].len = 0;
    }
    r = sc(SYS_sendmmsg, sv[0], (i64)m, 3, 0, 0);
    check("sendmmsg 3 messages", r == 3, r);
    check("msg_len of each", m[0].len == 3 && m[1].len == 4 && m[2].len == 5, m[1].len);
    for (i = 0; i < 5; i++)
    {
        iov[i].base = back[i];
        iov[i].len = sizeof(back[i]);
        m[i].hdr = (struct msghdr){ 0, 0, &iov[i], 1, 0, 0, 0 };
        m[i].len = 0;
    }
    r = sc(SYS_recvmmsg, sv[1], (i64)m, 5, MSG_DONTWAIT, 0);
    check("recvmmsg gets the 3", r == 3, r);
    check("their lengths", m[0].len == 3 && m[1].len == 4 && m[2].len == 5, m[2].len);
    check("their data", back[0][0] == 'o' && back[1][3] == '!' && back[2][4] == 'e', back[1][3]);
    r = sc(SYS_recvmmsg, sv[1], (i64)m, 5, MSG_DONTWAIT, 0);
    check("recvmmsg on nothing: EAGAIN", r == -11, r);
    iov[0].base = data[0]; iov[0].len = 3;
    m[0].hdr = (struct msghdr){ 0, 0, &iov[0], 1, 0, 0, 0 };
    sc(SYS_sendmmsg, sv[0], (i64)m, 1, 0, 0);
    for (i = 0; i < 5; i++) { iov[i].base = back[i]; iov[i].len = sizeof(back[i]); m[i].hdr = (struct msghdr){ 0, 0, &iov[i], 1, 0, 0, 0 }; }
    r = sc(SYS_recvmmsg, sv[1], (i64)m, 5, MSG_WAITFORONE, 0);
    check("MSG_WAITFORONE returns after the first", r == 1, r);

    out("L29 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
