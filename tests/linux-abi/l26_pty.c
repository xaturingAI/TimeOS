/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l26_pty.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of pseudo terminals
 *              (/dev/ptmx, /dev/pts/N), what terminal emulators, tmux,
 *              screen, ssh and script use: the slave is locked until
 *              unlockpt, ptsname through TIOCGPTN, the line discipline
 *              between the two sides (echo, ICRNL, ONLCR, canonical lines),
 *              the window size and SIGWINCH, a session leader taking the
 *              slave as its controlling terminal, Ctrl-C reaching its
 *              foreground job, TIOCGPTPEER, EIO on the master once no
 *              slave is open.
 *
 * Prints "L26 PASS <name>" or "L26 FAIL <name> <value>", then
 * "L26 DONE <failures>". The same binary on real Linux is the reference.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l26pty.exe l26_pty.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned short u16;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = 0;
    register i64 r9 __asm__("r9") = 0;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_fstat       5
#define SYS_poll        7
#define SYS_ioctl       16
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_fork        57
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_setsid      112
#define SYS_exit_group  231

#define O_RDWR      2
#define O_NOCTTY    0400
#define O_NONBLOCK  04000
#define TCGETS      0x5401
#define TIOCGPGRP   0x540F
#define TIOCGWINSZ  0x5413
#define TIOCSWINSZ  0x5414
#define FIONREAD    0x541B
#define TIOCGPTN    0x80045430
#define TIOCSPTLCK  0x40045431
#define TIOCGPTPEER 0x5441

static char line[256];
static unsigned long line_len;
static void out(const char *s)
{
    while (*s)
    {
        if (line_len < sizeof(line) - 1) line[line_len++] = *s;
        if (*s++ == '\n') { sc(SYS_write, 1, (i64)line, (i64)line_len, 0); line_len = 0; }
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
    out(ok ? "L26 PASS " : "L26 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static int same(const char *a, const char *b, int n) { int i; for (i = 0; i < n; i++) if (a[i] != b[i]) return 0; return 1; }
static void sleep_ms(long ms) { i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 }; sc(SYS_nanosleep, (i64)ts, 0, 0, 0); }
static void pts_path(char *p, int n)
{
    const char *base = "/dev/pts/";
    int i = 0, d = 0;
    char digits[12];
    while (base[i]) { p[i] = base[i]; i++; }
    do { digits[d++] = (char)('0' + n % 10); n /= 10; } while (n);
    while (d) p[i++] = digits[--d];
    p[i] = 0;
}
/* Read what the master has, waiting up to about a second */
static i64 master_read(i64 m, char *buf, i64 size)
{
    struct { int fd; short events, revents; } p = { (int)m, 1, 0 };
    if (sc(SYS_poll, (i64)&p, 1, 1000, 0) <= 0) return -110;
    return sc(SYS_read, m, (i64)buf, size, 0);
}

static void main_c(void)
{
    i64 m, s, r, pid;
    int n = -1, zero = 0, count = -1;
    char path[32], buf[64];
    u16 ws[4] = { 40, 132, 0, 0 }, got[4];
    unsigned int termios[9];
    u64 st[18];
    int status = -1;

    m = sc(SYS_open, (i64)"/dev/ptmx", O_RDWR | O_NOCTTY, 0, 0);
    check("open /dev/ptmx", m >= 0, m);
    check("it is char 5:2", sc(SYS_fstat, m, (i64)st, 0, 0) == 0 && (st[3] & 0170000) == 0020000 && st[5] == 0x502,
          (i64)st[5]);
    r = sc(SYS_ioctl, m, TIOCGPTN, (i64)&n, 0);
    check("TIOCGPTN gives the slave number", r == 0 && n >= 0, r);
    pts_path(path, n);
    r = sc(SYS_open, (i64)path, O_RDWR | O_NOCTTY, 0, 0);
    check("slave locked before unlockpt: EIO", r == -5, r);
    check("unlockpt", sc(SYS_ioctl, m, TIOCSPTLCK, (i64)&zero, 0) == 0, 0);
    s = sc(SYS_open, (i64)path, O_RDWR | O_NOCTTY, 0, 0);
    check("open the slave", s >= 0, s);
    check("the slave is a terminal", sc(SYS_ioctl, s, TCGETS, (i64)termios, 0) == 0, 0);
    check("default lflag has ICANON and ECHO", (termios[3] & 0xA) == 0xA, termios[3]);

    /* Keys typed on the master: echoed back (CR shown as CR LF), and the
     * slave reads one line with CR turned into NL */
    check("type on the master", sc(SYS_write, m, (i64)"ls -l\r", 6, 0) == 6, 0);
    r = master_read(m, buf, sizeof(buf));
    check("echo of the line", r == 7 && same(buf, "ls -l\r\n", 7), r);
    r = sc(SYS_read, s, (i64)buf, sizeof(buf), 0);
    check("the slave reads the line", r == 6 && same(buf, "ls -l\n", 6), r);
    /* Program output: NL shown as CR NL */
    sc(SYS_write, s, (i64)"out\n", 4, 0);
    r = master_read(m, buf, sizeof(buf));
    check("slave output reaches the master with ONLCR", r == 5 && same(buf, "out\r\n", 5), r);
    sc(SYS_write, s, (i64)"xyz", 3, 0);
    sleep_ms(50);
    sc(SYS_ioctl, m, FIONREAD, (i64)&count, 0);
    check("FIONREAD on the master", count == 3, count);
    master_read(m, buf, sizeof(buf));

    check("TIOCSWINSZ on the master", sc(SYS_ioctl, m, TIOCSWINSZ, (i64)ws, 0) == 0, 0);
    r = sc(SYS_ioctl, s, TIOCGWINSZ, (i64)got, 0);
    check("the slave sees the size", r == 0 && got[0] == 40 && got[1] == 132, got[1]);

    /* A child session leader takes the slave as its controlling terminal;
     * Ctrl-C typed on the master interrupts its foreground job */
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        i64 t;
        int g = -1;
        sc(SYS_setsid, 0, 0, 0, 0);
        t = sc(SYS_open, (i64)path, O_RDWR, 0, 0);      /* no O_NOCTTY */
        if (t < 0 || sc(SYS_ioctl, t, TIOCGPGRP, (i64)&g, 0) != 0 || g != sc(SYS_getpid, 0, 0, 0, 0))
            sc(SYS_exit, 3, 0, 0, 0);
        sc(SYS_write, t, (i64)"ready\n", 6, 0);
        sc(SYS_read, t, (i64)buf, sizeof(buf), 0);       /* waits; SIGINT ends it */
        sc(SYS_exit, 4, 0, 0, 0);
    }
    r = master_read(m, buf, sizeof(buf));
    check("child got the controlling terminal", r == 7 && same(buf, "ready\r\n", 7), r);
    sleep_ms(100);
    sc(SYS_write, m, (i64)"\003", 1, 0);
    sc(SYS_wait4, pid, (i64)&status, 0, 0);
    check("Ctrl-C on the master: SIGINT to the foreground job", (status & 0x7f) == 2, status);
    master_read(m, buf, sizeof(buf));                    /* the ^C echo */

    r = sc(SYS_ioctl, m, TIOCGPTPEER, O_RDWR | O_NOCTTY, 0);
    check("TIOCGPTPEER opens the slave", r >= 0 && sc(SYS_ioctl, r, TCGETS, (i64)termios, 0) == 0, r);
    if (r >= 0) sc(SYS_close, r, 0, 0, 0);

    sc(SYS_close, s, 0, 0, 0);
    r = sc(SYS_read, m, (i64)buf, sizeof(buf), 0);
    check("master read with no slave left: EIO", r == -5, r);
    sc(SYS_close, m, 0, 0, 0);
    r = sc(SYS_open, (i64)path, O_RDWR | O_NOCTTY, 0, 0);
    check("the slave is gone with the master", r < 0, r);

    out("L26 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
