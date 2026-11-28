/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l39_vt.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of virtual consoles
 *              (docs/design/linux-vt.md): /dev/tty0 and /dev/ttyN, the VT_*
 *              and KD* ioctls seatd and compositors use, switching in
 *              VT_PROCESS mode with the release and acquire signals, the
 *              KD_GRAPHICS rule, a dead switching process, permissions,
 *              /sys/class/tty/tty0/active, and Ctrl+Alt+Fn typed through
 *              the QEMU monitor ("L39 SENDKEY", "L39 SENDKEY2").
 *
 * Prints "L39 PASS <name>" or "L39 FAIL <name> <value>", then
 * "L39 DONE <failures>". The same binary is the reference on Linux 7.3:
 * tests/vt/run.sh boots the host kernel in QEMU with this program as /init.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l39vt.exe l39_vt.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
typedef int i32;
typedef unsigned short u16;
typedef unsigned char u8;

static i64 sc6(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e, i64 f)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = e;
    register i64 r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10),
                     "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return ret;
}
#define sc(n, a, b, c, d) sc6(n, a, b, c, d, 0, 0)

/* Linux x86-64 system call numbers (arch/x86/entry/syscalls/syscall_64.tbl) */
#define SYS_read            0
#define SYS_write           1
#define SYS_open            2
#define SYS_close           3
#define SYS_fstat           5
#define SYS_rt_sigprocmask  14
#define SYS_ioctl           16
#define SYS_nanosleep       35
#define SYS_getpid          39
#define SYS_fork            57
#define SYS_exit            60
#define SYS_wait4           61
#define SYS_mkdir           83
#define SYS_readlink        89
#define SYS_setuid          105
#define SYS_setgid          106
#define SYS_setsid          112
#define SYS_setgroups       116
#define SYS_rt_sigtimedwait 128
#define SYS_mount           165
#define SYS_reboot          169
#define SYS_exit_group      231

#define O_RDONLY    0
#define O_RDWR      2
#define O_NOCTTY    0x100
#define EPERM       1
#define ENXIO       6
#define EAGAIN      11
#define EBUSY       16
#define EINVAL      22
#define ENOTTY      25
#define SIGUSR1     10
#define SIGUSR2     12

/* UAPI linux/vt.h, linux/kd.h, asm-generic/ioctls.h (values only) */
#define VT_OPENQRY      0x5600
#define VT_GETMODE      0x5601
#define VT_SETMODE      0x5602
#define VT_GETSTATE     0x5603
#define VT_RELDISP      0x5605
#define VT_ACTIVATE     0x5606
#define VT_WAITACTIVE   0x5607
#define VT_DISALLOCATE  0x5608
#define VT_LOCKSWITCH   0x560B
#define VT_UNLOCKSWITCH 0x560C
#define VT_GETHIFONTMASK 0x560D
#define VT_SETACTIVATE  0x560F
#define VT_AUTO     0
#define VT_PROCESS  1
#define VT_ACKACQ   2
#define KDGKBTYPE   0x4B33
#define KDSETMODE   0x4B3A
#define KDGETMODE   0x4B3B
#define KDGKBMODE   0x4B44
#define KDSKBMODE   0x4B45
#define KD_TEXT     0
#define KD_GRAPHICS 1
#define KD_TEXT0    2
#define K_UNICODE   3
#define K_OFF       4
#define TCGETS      0x5401
#define TIOCGPTN    0x80045430
#define TIOCSPTLCK  0x40045431

struct vt_mode { char mode; char waitv; short relsig; short acqsig; short frsig; };
struct vt_stat { u16 v_active; u16 v_signal; u16 v_state; };
struct vt_setactivate { u32 console; struct vt_mode mode; };
struct kstat { u64 dev, ino, nlink; u32 mode, uid, gid, pad; u64 rdev; i64 size, blksize, blocks; u64 t[6]; i64 unused[3]; };
struct ts { i64 sec; i64 nsec; };

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static char line[512];
static u64 line_used;
static void out(const char *s)
{
    for (; *s; s++)
    {
        if (line_used < sizeof(line)) line[line_used++] = *s;
        if (*s == '\n')
        {
            sc(SYS_write, 1, (i64)line, (i64)line_used, 0);
            line_used = 0;
        }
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
    out(ok ? "L39 PASS " : "L39 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static int streq(const char *a, const char *b, u64 n)
{
    u64 i;
    for (i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}
static void msleep(i64 ms)
{
    struct ts t = { ms / 1000, (ms % 1000) * 1000000 };
    sc(SYS_nanosleep, (i64)&t, 0, 0, 0);
}
static i64 io(int fd, u64 req, i64 arg) { return sc(SYS_ioctl, fd, (i64)req, arg, 0); }
static int active(int fd)
{
    struct vt_stat st = { 0, 0, 0 };
    if (io(fd, VT_GETSTATE, (i64)&st) != 0) return -1;
    return st.v_active;
}
static int wait_active(int fd, int vt, int ms)
{
    int waited;
    for (waited = 0; waited < ms; waited += 50)
    {
        if (active(fd) == vt) return vt;
        msleep(50);
    }
    return active(fd);
}
static i64 set_mode(int fd, int mode, int rel, int acq, int fr)
{
    struct vt_mode m;
    m.mode = (char)mode; m.waitv = 0; m.relsig = (short)rel; m.acqsig = (short)acq; m.frsig = (short)fr;
    return io(fd, VT_SETMODE, (i64)&m);
}
static i64 wait_signal(int sig, int ms)
{
    u64 set = 1UL << (sig - 1);
    struct ts t = { ms / 1000, (ms % 1000) * 1000000 };
    return sc(SYS_rt_sigtimedwait, (i64)&set, 0, (i64)&t, 8);
}
static int read_file(const char *path, char *buf, int size)
{
    int fd = (int)sc(SYS_open, (i64)path, O_RDONLY, 0, 0);
    i64 n;
    if (fd < 0) return fd;
    n = sc(SYS_read, fd, (i64)buf, size - 1, 0);
    sc(SYS_close, fd, 0, 0, 0);
    if (n < 0) return (int)n;
    buf[n] = 0;
    return (int)n;
}
static i64 field(const char *text, int index)
{
    /* /proc/self/stat: the field after "(comm)" counts as 3 */
    const char *p = text;
    int f = 3;
    i64 v = 0;
    int neg = 0;
    while (*p && *p != ')') p++;
    if (*p) p += 2;
    while (*p && f < index) { if (*p == ' ') f++; p++; }
    if (*p == '-') { neg = 1; p++; }
    while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
    return neg ? -v : v;
}

static void permission_child(int t2)
{
    struct vt_stat st;
    struct vt_mode m;
    int mode = -1;

    sc(SYS_setgroups, 0, 0, 0, 0);
    sc(SYS_setgid, 65534, 0, 0, 0);
    sc(SYS_setuid, 65534, 0, 0, 0);
    check("user-getstate", io(t2, VT_GETSTATE, (i64)&st) == 0, -1);
    check("user-kdgetmode", io(t2, KDGETMODE, (i64)&mode) == 0 && mode == KD_TEXT, mode);
    check("user-getmode", io(t2, VT_GETMODE, (i64)&m) == 0, -1);
    check("user-activate-eperm", io(t2, VT_ACTIVATE, 3) == -EPERM, io(t2, VT_ACTIVATE, 3));
    check("user-waitactive-eperm", io(t2, VT_WAITACTIVE, 2) == -EPERM, io(t2, VT_WAITACTIVE, 2));
    check("user-setmode-eperm", set_mode(t2, VT_PROCESS, SIGUSR1, SIGUSR2, 0) == -EPERM, set_mode(t2, VT_PROCESS, SIGUSR1, SIGUSR2, 0));
    check("user-reldisp-eperm", io(t2, VT_RELDISP, 1) == -EPERM, io(t2, VT_RELDISP, 1));
    check("user-kdsetmode-eperm", io(t2, KDSETMODE, KD_GRAPHICS) == -EPERM, io(t2, KDSETMODE, KD_GRAPHICS));
    check("user-kdskbmode-eperm", io(t2, KDSKBMODE, K_OFF) == -EPERM, io(t2, KDSKBMODE, K_OFF));
    sc(SYS_exit, failures, 0, 0, 0);
}

static void ctty_child(void)
{
    char buf[512];
    int fd, ok;

    sc(SYS_setsid, 0, 0, 0, 0);
    fd = (int)sc(SYS_open, (i64)"/dev/tty4", O_RDWR, 0, 0);
    ok = read_file("/proc/self/stat", buf, sizeof(buf)) > 0;
    check("ctty-tty-nr", ok && field(buf, 7) == (4 << 8 | 4), ok ? field(buf, 7) : -1);
    fd = (int)sc(SYS_open, (i64)"/dev/tty", O_RDWR, 0, 0);
    check("ctty-dev-tty-opens", fd >= 0, fd);
    sc(SYS_exit, failures, 0, 0, 0);
}

__attribute__((used)) void start_c(void)
{
    int t0, t2, t3, value, status, ptm, pts, n;
    i64 r, pid;
    struct vt_stat st;
    struct vt_mode m;
    struct kstat ks;
    struct vt_setactivate sa;
    u32 termios[9];
    char buf[64], path[32];
    u64 set;

    if (sc(SYS_getpid, 0, 0, 0, 0) == 1)
    {
        sc(SYS_mkdir, (i64)"/dev", 0755, 0, 0);
        sc(SYS_mkdir, (i64)"/sys", 0755, 0, 0);
        sc(SYS_mkdir, (i64)"/proc", 0755, 0, 0);
        sc6(SYS_mount, (i64)"devtmpfs", (i64)"/dev", (i64)"devtmpfs", 0, 0, 0);
        sc6(SYS_mount, (i64)"sysfs", (i64)"/sys", (i64)"sysfs", 0, 0, 0);
        sc6(SYS_mount, (i64)"proc", (i64)"/proc", (i64)"proc", 0, 0, 0);
        sc(SYS_mkdir, (i64)"/dev/pts", 0755, 0, 0);
        sc6(SYS_mount, (i64)"devpts", (i64)"/dev/pts", (i64)"devpts", 0, 0, 0);
    }
    out("L39 BEGIN\n");

    t0 = (int)sc(SYS_open, (i64)"/dev/tty0", O_RDWR | O_NOCTTY, 0, 0);
    check("open-tty0", t0 >= 0, t0);
    st.v_active = st.v_signal = st.v_state = 0x7777;
    r = io(t0, VT_GETSTATE, (i64)&st);
    check("getstate", r == 0, r);
    check("getstate-active-1", st.v_active == 1, st.v_active);
    check("getstate-state-tty1", st.v_state == 3, st.v_state);
    check("getstate-signal-untouched", st.v_signal == 0x7777, st.v_signal);
    value = -1;
    check("kdgetmode-text", io(t0, KDGETMODE, (i64)&value) == 0 && value == KD_TEXT, value);
    value = -1;
    check("kdgkbmode-unicode", io(t0, KDGKBMODE, (i64)&value) == 0 && value == K_UNICODE, value);
    buf[0] = 0;
    check("kdgkbtype-101", io(t0, KDGKBTYPE, (i64)buf) == 0 && buf[0] == 2, buf[0]);

    t2 = (int)sc(SYS_open, (i64)"/dev/tty2", O_RDWR | O_NOCTTY, 0, 0);
    t3 = (int)sc(SYS_open, (i64)"/dev/tty3", O_RDWR | O_NOCTTY, 0, 0);
    check("open-tty2-tty3", t2 >= 0 && t3 >= 0, t2 < 0 ? t2 : t3);
    io(t0, VT_GETSTATE, (i64)&st);
    check("getstate-state-open", st.v_state == 15, st.v_state);
    value = -1;
    check("openqry-4", io(t0, VT_OPENQRY, (i64)&value) == 0 && value == 4, value);
    r = sc(SYS_fstat, t2, (i64)&ks, 0, 0);
    check("fstat-rdev-4-2", r == 0 && ks.rdev == 0x402 && (ks.mode & 0170000) == 0020000, (i64)ks.rdev);
    _Static_assert(sizeof(struct kstat) == 144, "stat size");
    path[0] = 0;
    {
        const char *p = "/proc/self/fd/";
        int i = 0;
        while (p[i]) { path[i] = p[i]; i++; }
        path[i++] = (char)('0' + t2 / 10);
        path[i++] = (char)('0' + t2 % 10);
        path[i] = 0;
        if (t2 < 10) { path[i - 2] = (char)('0' + t2); path[i - 1] = 0; }
    }
    n = (int)sc(SYS_readlink, (i64)path, (i64)buf, sizeof(buf), 0);
    check("fd-link-dev-tty2", n == 9 && streq(buf, "/dev/tty2", 9), n);
    r = io(t2, TCGETS, (i64)termios);
    check("tcgets-iflag", r == 0 && termios[0] == 0x4500, termios[0]);
    check("tcgets-oflag", termios[1] == 0x5, termios[1]);
    check("tcgets-cflag", termios[2] == 0x4bf, termios[2]);
    check("tcgets-lflag", termios[3] == 0x8a3b, termios[3]);
    n = read_file("/sys/class/tty/tty0/active", buf, sizeof(buf));
    check("sys-active-tty1", n == 5 && streq(buf, "tty1\n", 5), n);
    n = read_file("/sys/class/tty/tty2/dev", buf, sizeof(buf));
    check("sys-tty2-dev", n == 4 && streq(buf, "4:2\n", 4), n);

    m.mode = 9; m.waitv = 9; m.relsig = 9; m.acqsig = 9; m.frsig = 9;
    r = io(t2, VT_GETMODE, (i64)&m);
    check("getmode-auto", r == 0 && m.mode == 0 && m.waitv == 0 && m.relsig == 0 && m.acqsig == 0 && m.frsig == 0, m.mode);
    check("setmode-bad-einval", set_mode(t2, 5, 0, 0, 0) == -EINVAL, set_mode(t2, 5, 0, 0, 0));
    io(t2, VT_GETMODE, (i64)&m);
    check("setmode-bad-unchanged", m.mode == VT_AUTO, m.mode);
    check("setmode-any-signal", set_mode(t2, VT_PROCESS, 200, SIGUSR2, 0) == 0, -1);
    io(t2, VT_GETMODE, (i64)&m);
    check("setmode-any-signal-kept", m.mode == VT_PROCESS && m.relsig == 200, m.relsig);
    set_mode(t2, VT_AUTO, 0, 0, 0);
    check("activate-0-enxio", io(t0, VT_ACTIVATE, 0) == -ENXIO, io(t0, VT_ACTIVATE, 0));
    check("activate-64-enxio", io(t0, VT_ACTIVATE, 64) == -ENXIO, io(t0, VT_ACTIVATE, 64));
    check("waitactive-0-enxio", io(t0, VT_WAITACTIVE, 0) == -ENXIO, io(t0, VT_WAITACTIVE, 0));
    check("waitactive-now", io(t0, VT_WAITACTIVE, 1) == 0, io(t0, VT_WAITACTIVE, 1));
    check("reldisp-auto-einval", io(t2, VT_RELDISP, 1) == -EINVAL, io(t2, VT_RELDISP, 1));
    check("kdsetmode-bad-einval", io(t2, KDSETMODE, 7) == -EINVAL, io(t2, KDSETMODE, 7));
    check("kdskbmode-bad-einval", io(t2, KDSKBMODE, 9) == -EINVAL, io(t2, KDSKBMODE, 9));
    value = 0x1234;
    check("gethifontmask", io(t2, VT_GETHIFONTMASK, (i64)&value) == 0 && (value & 0xffff) == 0, value);

    ptm = (int)sc(SYS_open, (i64)"/dev/ptmx", O_RDWR | O_NOCTTY, 0, 0);
    value = 0;
    io(ptm, TIOCSPTLCK, (i64)&value);
    io(ptm, TIOCGPTN, (i64)&value);
    {
        char p[16];
        const char *base = "/dev/pts/";
        int i;
        for (i = 0; base[i]; i++) p[i] = base[i];
        p[i++] = (char)('0' + value);
        p[i] = 0;
        pts = (int)sc(SYS_open, (i64)p, O_RDWR | O_NOCTTY, 0, 0);
    }
    check("pty-getstate-enotty", io(pts, VT_GETSTATE, (i64)&st) == -ENOTTY, io(pts, VT_GETSTATE, (i64)&st));
    check("pty-kdgetmode-enotty", io(pts, KDGETMODE, (i64)&value) == -ENOTTY, io(pts, KDGETMODE, (i64)&value));
    sc(SYS_close, pts, 0, 0, 0);
    sc(SYS_close, ptm, 0, 0, 0);

    /* switching */
    check("activate-2", io(t0, VT_ACTIVATE, 2) == 0, -1);
    check("waitactive-2", io(t0, VT_WAITACTIVE, 2) == 0, -1);
    check("active-2", active(t0) == 2, active(t0));
    n = read_file("/sys/class/tty/tty0/active", buf, sizeof(buf));
    check("sys-active-tty2", n == 5 && streq(buf, "tty2\n", 5), n);

    set = (1UL << (SIGUSR1 - 1)) | (1UL << (SIGUSR2 - 1));
    sc(SYS_rt_sigprocmask, 0, (i64)&set, 0, 8);
    check("setmode-process", set_mode(t2, VT_PROCESS, SIGUSR1, SIGUSR2, 5) == 0, -1);
    io(t2, VT_GETMODE, (i64)&m);
    check("getmode-process", m.mode == 1 && m.relsig == SIGUSR1 && m.acqsig == SIGUSR2 && m.frsig == 0, m.frsig);
    check("process-activate-3", io(t0, VT_ACTIVATE, 3) == 0, -1);
    r = wait_signal(SIGUSR1, 2000);
    check("process-release-signal", r == SIGUSR1, r);
    msleep(200);
    check("process-still-2", active(t0) == 2, active(t0));
    check("process-refuse", io(t2, VT_RELDISP, 0) == 0, -1);
    msleep(200);
    check("process-refused-2", active(t0) == 2, active(t0));
    check("process-refused-reldisp-einval", io(t2, VT_RELDISP, 1) == -EINVAL, io(t2, VT_RELDISP, 1));
    io(t0, VT_ACTIVATE, 3);
    r = wait_signal(SIGUSR1, 2000);
    check("process-release-signal-2", r == SIGUSR1, r);
    check("process-release", io(t2, VT_RELDISP, 1) == 0, -1);
    check("process-now-3", io(t0, VT_WAITACTIVE, 3) == 0 && active(t0) == 3, active(t0));
    check("process-back-2", io(t0, VT_ACTIVATE, 2) == 0 && wait_active(t0, 2, 2000) == 2, active(t0));
    r = wait_signal(SIGUSR2, 2000);
    check("process-acquire-signal", r == SIGUSR2, r);
    check("process-ackacq", io(t2, VT_RELDISP, VT_ACKACQ) == 0, io(t2, VT_RELDISP, VT_ACKACQ));
    check("process-reldisp-5-einval", io(t2, VT_RELDISP, 5) == -EINVAL, io(t2, VT_RELDISP, 5));
    check("process-to-auto", set_mode(t2, VT_AUTO, 0, 0, 0) == 0, -1);

    /* a VT in KD_GRAPHICS with VT_AUTO switching is not switched away from */
    check("kd-graphics", io(t2, KDSETMODE, KD_GRAPHICS) == 0, -1);
    value = -1;
    check("kd-graphics-get", io(t2, KDGETMODE, (i64)&value) == 0 && value == KD_GRAPHICS, value);
    check("graphics-activate-3", io(t0, VT_ACTIVATE, 3) == 0, -1);
    msleep(300);
    check("graphics-stays-2", active(t0) == 2, active(t0));
    check("kd-text0", io(t2, KDSETMODE, KD_TEXT0) == 0, -1);
    value = -1;
    check("kd-text0-is-text", io(t2, KDGETMODE, (i64)&value) == 0 && value == KD_TEXT, value);
    check("text-activate-3", io(t0, VT_ACTIVATE, 3) == 0 && wait_active(t0, 3, 2000) == 3, active(t0));

    /* the switching process is gone: the VT is reset and the switch goes on */
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        set_mode(t3, VT_PROCESS, SIGUSR1, SIGUSR2, 0);
        io(t3, KDSKBMODE, K_OFF);
        io(t3, KDSETMODE, KD_GRAPHICS);
        sc(SYS_exit, 0, 0, 0, 0);
    }
    sc(SYS_wait4, pid, (i64)&status, 0, 0);
    io(t3, VT_GETMODE, (i64)&m);
    check("dead-mode-set", m.mode == VT_PROCESS, m.mode);
    check("dead-activate-2", io(t0, VT_ACTIVATE, 2) == 0 && wait_active(t0, 2, 2000) == 2, active(t0));
    io(t3, VT_GETMODE, (i64)&m);
    check("dead-reset-auto", m.mode == VT_AUTO && m.relsig == 0, m.mode);
    value = -1;
    check("dead-reset-text", io(t3, KDGETMODE, (i64)&value) == 0 && value == KD_TEXT, value);
    value = -1;
    check("dead-reset-kbmode", io(t3, KDGKBMODE, (i64)&value) == 0 && value == K_UNICODE, value);

    /* VT_SETACTIVATE: mode and switch in one call */
    sa.console = 3;
    sa.mode.mode = VT_AUTO; sa.mode.waitv = 0; sa.mode.relsig = 0; sa.mode.acqsig = 0; sa.mode.frsig = 0;
    check("setactivate-3", io(t0, VT_SETACTIVATE, (i64)&sa) == 0 && wait_active(t0, 3, 2000) == 3, active(t0));
    sa.console = 0;
    check("setactivate-0-enxio", io(t0, VT_SETACTIVATE, (i64)&sa) == -ENXIO, io(t0, VT_SETACTIVATE, (i64)&sa));
    io(t0, VT_ACTIVATE, 2);
    wait_active(t0, 2, 2000);

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        failures = 0;
        permission_child(t2);
    }
    sc(SYS_wait4, pid, (i64)&status, 0, 0);
    check("user-child", (status & 0x7f) == 0 && ((status >> 8) & 0xff) == 0, status);
    failures += (status >> 8) & 0xff;

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        failures = 0;
        ctty_child();
    }
    sc(SYS_wait4, pid, (i64)&status, 0, 0);
    check("ctty-child", (status & 0x7f) == 0 && ((status >> 8) & 0xff) == 0, status);

    /* VT_LOCKSWITCH: no switching until unlocked */
    check("lockswitch", io(t0, VT_LOCKSWITCH, 0) == 0, io(t0, VT_LOCKSWITCH, 0));
    r = io(t0, VT_ACTIVATE, 3);
    msleep(300);
    check("locked-stays-2", active(t0) == 2, r);
    check("unlockswitch", io(t0, VT_UNLOCKSWITCH, 0) == 0, -1);

    check("disallocate-64-enxio", io(t0, VT_DISALLOCATE, 64) == -ENXIO, io(t0, VT_DISALLOCATE, 64));
    check("disallocate-busy", io(t0, VT_DISALLOCATE, 2) == -EBUSY, io(t0, VT_DISALLOCATE, 2));
    msleep(300);
    r = io(t0, VT_DISALLOCATE, 4);
    check("disallocate-closed", r == 0, r);
    check("disallocate-never-allocated", io(t0, VT_DISALLOCATE, 5) == -EBUSY, io(t0, VT_DISALLOCATE, 5));

    /* Ctrl+Alt+Fn from the keyboard */
    io(t0, VT_ACTIVATE, 1);
    check("hotkey-start-1", wait_active(t0, 1, 2000) == 1, active(t0));
    out("L39 SENDKEY ctrl-alt-f2\n");
    check("hotkey-to-2", wait_active(t0, 2, 15000) == 2, active(t0));
    check("hotkey-kbd-off", io(t2, KDSKBMODE, K_OFF) == 0, -1);
    out("L39 SENDKEY2 ctrl-alt-f3\n");
    msleep(3000);
    check("hotkey-off-stays-2", active(t0) == 2, active(t0));
    io(t2, KDSKBMODE, K_UNICODE);
    io(t0, VT_ACTIVATE, 1);
    check("back-to-1", wait_active(t0, 1, 2000) == 1, active(t0));

    out("L39 DONE ");
    out_num(failures);
    out("\n");
    if (sc(SYS_getpid, 0, 0, 0, 0) == 1)
    {
        sc(SYS_reboot, 0xfee1dead, 672274793, 0x4321fedc, 0);
    }
    sc(SYS_exit_group, failures != 0, 0, 0, 0);
}

__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xor %ebp, %ebp\n"
        "    and $-16, %rsp\n"
        "    call start_c\n"
        "    hlt\n");
