/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l36_evdev.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of evdev input
 *              devices (docs/design/linux-evdev.md): finds the keyboard and
 *              the relative pointer among /dev/input/event*, checks the
 *              EVIOC* ioctls, read/write/poll rules, grab, revoke, clock
 *              ids, injected events, queue overflow (SYN_DROPPED), fstat
 *              and the /sys/class/input files; then prints "L36 SENDKEY"
 *              and "L36 SENDMOUSE" and checks the key press and mouse
 *              movement the harness sends through the QEMU monitor.
 *
 * Prints "L36 PASS <name>" or "L36 FAIL <name> <value>", then
 * "L36 DONE <failures>". The same binary is the reference on Linux 7.3:
 * tests/input/run.sh boots the host kernel in QEMU with this program as
 * /init (it mounts /dev, /sys, /proc and loads psmouse.ko when it is pid 1)
 * and the same QEMU devices (PS/2 keyboard and mouse, vmport off).
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l36evdev.exe l36_evdev.c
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
#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_fstat       5
#define SYS_poll        7
#define SYS_ioctl       16
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_mkdir       83
#define SYS_readlink    89
#define SYS_mount       165
#define SYS_reboot      169
#define SYS_exit_group  231
#define SYS_finit_module 313

#define O_RDONLY    0
#define O_RDWR      2
#define O_NONBLOCK  0x800
#define EAGAIN      11
#define EBUSY       16
#define ENODEV      19
#define EINVAL      22
#define ENOSYS      38
#define POLLIN      0x1
#define POLLERR     0x8
#define POLLHUP     0x10

/* UAPI linux/input.h and linux/input-event-codes.h (values only) */
#define IOC(dir, nr, size) (((u64)(dir) << 30) | ((u64)(size) << 16) | ((u64)'E' << 8) | (nr))
#define EVIOCGVERSION   IOC(2, 0x01, 4)
#define EVIOCGID        IOC(2, 0x02, 8)
#define EVIOCGREP       IOC(2, 0x03, 8)
#define EVIOCGNAME(l)   IOC(2, 0x06, l)
#define EVIOCGPROP(l)   IOC(2, 0x09, l)
#define EVIOCGKEY(l)    IOC(2, 0x18, l)
#define EVIOCGLED(l)    IOC(2, 0x19, l)
#define EVIOCGBIT(e, l) IOC(2, 0x20 + (e), l)
#define EVIOCGABS(a)    IOC(2, 0x40 + (a), 24)
#define EVIOCGRAB       IOC(1, 0x90, 4)
#define EVIOCREVOKE     IOC(1, 0x91, 4)
#define EVIOCSCLOCKID   IOC(1, 0xa0, 4)
#define EV_SYN 0
#define EV_KEY 1
#define EV_REL 2
#define EV_ABS 3
#define EV_MSC 4
#define EV_LED 0x11
#define EV_REP 0x14
#define EV_FF  0x15
#define SYN_REPORT 0
#define SYN_DROPPED 3
#define KEY_ESC 1
#define KEY_A 30
#define BTN_LEFT 0x110
#define REL_X 0
#define REL_Y 1
#define ABS_X 0
#define MSC_SCAN 4

struct input_event { i64 sec; i64 usec; u16 type; u16 code; i32 value; };
struct pollfd { int fd; short events; short revents; };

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
    out(ok ? "L36 PASS " : "L36 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static int mcmp(const void *a, const void *b, u64 n)
{
    const u8 *x = a, *y = b;
    for (; n; n--, x++, y++) if (*x != *y) return 1;
    return 0;
}
static void mset(void *p, int v, u64 n) { u8 *d = p; while (n--) *d++ = (u8)v; }
static void nap(i64 ms) { i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 }; sc(SYS_nanosleep, (i64)ts, 0, 0, 0); }
static int test_bit(const u64 *b, int n) { return (b[n / 64] >> (n % 64)) & 1; }
static void scopy(char *d, const char *s) { while ((*d++ = *s++)); }
static void scat(char *d, const char *s) { scopy(d + slen(d), s); }
static void sdec(char *d, u64 v) { char t[24]; int i = 23; t[i] = 0; do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v); scat(d, t + i); }

static i64 ioc(int fd, u64 req, void *arg) { return sc(SYS_ioctl, fd, (i64)req, (i64)arg, 0); }
static i64 ioc_val(int fd, u64 req, i64 val) { return sc(SYS_ioctl, fd, (i64)req, val, 0); }
static int open_event(int n, int flags)
{
    char path[32];
    scopy(path, "/dev/input/event");
    sdec(path, (u64)n);
    return (int)sc(SYS_open, (i64)path, flags, 0, 0);
}
static i64 read_file(const char *path, char *buf, u64 size)
{
    int fd = (int)sc(SYS_open, (i64)path, O_RDONLY, 0, 0);
    i64 r;
    if (fd < 0) return fd;
    r = sc(SYS_read, fd, (i64)buf, (i64)size - 1, 0);
    sc(SYS_close, fd, 0, 0, 0);
    buf[r > 0 ? r : 0] = 0;
    return r;
}
static i64 put_event(int fd, u16 type, u16 code, i32 value)
{
    struct input_event e;
    mset(&e, 0, sizeof(e));
    e.type = type; e.code = code; e.value = value;
    return sc(SYS_write, fd, (i64)&e, sizeof(e), 0);
}
static int poll1(int fd, int ms)
{
    struct pollfd p = { fd, POLLIN, 0 };
    i64 r = sc(SYS_poll, (i64)&p, 1, ms, 0);
    return r > 0 ? p.revents : (int)r;
}
static int drain(int fd)
{
    struct input_event e[32];
    int n = 0;
    i64 r;
    while ((r = sc(SYS_read, fd, (i64)e, sizeof(e), 0)) > 0) n += (int)(r / sizeof(e[0]));
    return n;
}
/* Linux's capabilities text: hex words, most significant first, no zero padding */
static void bitmap_text(char *d, const u64 *b, int words)
{
    static const char hex[] = "0123456789abcdef";
    int i = words - 1;
    d[0] = 0;
    while (i > 0 && b[i] == 0) i--;
    for (; i >= 0; i--)
    {
        char t[20];
        int k = 19;
        u64 v = b[i];
        t[k] = 0;
        do { t[--k] = hex[v & 15]; v >>= 4; } while (v);
        scat(d, t + k);
        if (i > 0) scat(d, " ");
    }
    scat(d, "\n");
}

static int keyboard = -1, pointer = -1;

static void find_devices(void)
{
    int n;
    for (n = 0; n < 32; n++)
    {
        u64 ev = 0, keys[12], rel = 0;
        int fd = open_event(n, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        mset(keys, 0, sizeof(keys));
        ioc(fd, EVIOCGBIT(0, 8), &ev);
        ioc(fd, EVIOCGBIT(EV_KEY, 96), keys);
        ioc(fd, EVIOCGBIT(EV_REL, 8), &rel);
        if (keyboard < 0 && test_bit(keys, KEY_A) && test_bit(keys, KEY_ESC)) keyboard = n;
        if (pointer < 0 && (ev & (1 << EV_REL)) && (rel & 3) == 3 && test_bit(keys, BTN_LEFT)) pointer = n;
        sc(SYS_close, fd, 0, 0, 0);
    }
}

static void ioctl_test(void)
{
    int fd = open_event(keyboard, O_RDONLY | O_NONBLOCK), mfd = open_event(pointer, O_RDONLY | O_NONBLOCK);
    char name[256], small[8];
    u64 bits[16];
    u16 id[4];
    int v = 0, rep[2];
    i64 r;
    u8 absinfo[24];

    r = ioc(fd, EVIOCGVERSION, &v);
    check("EVIOCGVERSION", r == 0 && v == 0x010001, v);
    r = ioc(fd, EVIOCGID, id);
    check("EVIOCGID", r == 0, r);
    r = ioc(fd, EVIOCGNAME(256), name);
    check("EVIOCGNAME length", r == (i64)slen(name) + 1 && r > 1, r);
    r = ioc(fd, EVIOCGNAME(4), small);
    check("EVIOCGNAME short buffer", r == 4, r);
    r = ioc(fd, EVIOCGBIT(0, 8), bits);
    check("EVIOCGBIT(0) keyboard", r == 8 && (bits[0] & 0x120013) == 0x120013, (i64)bits[0]);
    r = ioc(fd, EVIOCGBIT(EV_KEY, 200), bits);
    check("EVIOCGBIT(EV_KEY) length 96", r == 96, r);
    r = ioc(fd, EVIOCGBIT(EV_KEY, 5), bits);
    check("EVIOCGBIT(EV_KEY) short", r == 5, r);
    r = ioc(fd, EVIOCGBIT(EV_REP, 8), bits);
    check("EVIOCGBIT(EV_REP) EINVAL", r == -EINVAL, r);
    r = ioc(fd, EVIOCGBIT(EV_FF, 64), bits);
    check("EVIOCGBIT(EV_FF) 16", r == 16, r);
    mset(bits, 0xff, sizeof(bits));
    r = ioc(fd, EVIOCGKEY(96), bits);
    check("EVIOCGKEY none down", r == 96 && bits[0] == 0 && bits[1] == 0, (i64)bits[0]);
    r = ioc(fd, EVIOCGLED(64), bits);
    check("EVIOCGLED 8", r == 8, r);
    r = ioc(fd, EVIOCGPROP(64), bits);
    check("EVIOCGPROP 8", r == 8, r);
    r = ioc(fd, EVIOCGREP, rep);
    check("EVIOCGREP keyboard", r == 0 && rep[0] > 0 && rep[1] > 0, r);
    r = ioc(mfd, EVIOCGREP, rep);
    check("EVIOCGREP mouse ENOSYS", r == -ENOSYS, r);
    r = ioc(mfd, EVIOCGABS(ABS_X), absinfo);
    check("EVIOCGABS relative EINVAL", r == -EINVAL, r);
    r = ioc(fd, IOC(2, 0x7f, 4), &v);
    check("unknown ioctl EINVAL", r == -EINVAL, r);
    r = ioc_val(fd, EVIOCSCLOCKID, 0);
    check("EVIOCSCLOCKID bad pointer", r == -14, r);
    v = 5;
    r = ioc(fd, EVIOCSCLOCKID, &v);
    check("EVIOCSCLOCKID 5 EINVAL", r == -EINVAL, r);
    v = 1;
    r = ioc(fd, EVIOCSCLOCKID, &v);
    check("EVIOCSCLOCKID monotonic", r == 0, r);

    {
        struct input_event e;
        r = sc(SYS_read, fd, (i64)&e, sizeof(e), 0);
        check("read empty EAGAIN", r == -EAGAIN, r);
        r = sc(SYS_read, fd, (i64)&e, 10, 0);
        check("read short buffer EINVAL", r == -EINVAL, r);
        check("poll empty", poll1(fd, 0) == 0, poll1(fd, 0));
    }
    {
        u8 st[144];
        r = sc(SYS_fstat, fd, (i64)st, 0, 0);
        u32 mode = *(u32 *)(st + 24);
        u64 rdev = *(u64 *)(st + 40);
        check("fstat character device", r == 0 && (mode & 0170000) == 0020000, mode);
        check("fstat rdev 13:64+", ((rdev >> 8) & 0xfff) == 13 && (rdev & 0xff) == (u64)(64 + keyboard), (i64)rdev);
    }
    sc(SYS_close, fd, 0, 0, 0);
    sc(SYS_close, mfd, 0, 0, 0);
}

static void grab_test(void)
{
    int a = open_event(keyboard, O_RDWR | O_NONBLOCK), b = open_event(keyboard, O_RDWR | O_NONBLOCK);
    struct input_event e[8];
    i64 r;

    r = ioc_val(a, EVIOCGRAB, 1);
    check("grab", r == 0, r);
    r = ioc_val(b, EVIOCGRAB, 1);
    check("second grab EBUSY", r == -EBUSY, r);
    r = ioc_val(b, EVIOCGRAB, 0);
    check("ungrab by other EINVAL", r == -EINVAL, r);
    r = ioc_val(a, EVIOCGRAB, 1);
    check("grab twice EBUSY", r == -EBUSY, r);
    put_event(b, EV_KEY, KEY_A, 1);
    put_event(b, EV_SYN, SYN_REPORT, 0);
    r = sc(SYS_read, b, (i64)e, sizeof(e), 0);
    check("grab hides events from others", r == -EAGAIN, r);
    r = sc(SYS_read, a, (i64)e, sizeof(e), 0);
    check("write from any reader reaches the grabber", r == 48 && e[0].type == EV_KEY && e[0].code == KEY_A &&
          e[0].value == 1, r);
    put_event(a, EV_KEY, KEY_A, 0);
    put_event(a, EV_SYN, SYN_REPORT, 0);
    drain(a);
    r = ioc_val(a, EVIOCGRAB, 0);
    check("ungrab", r == 0, r);
    sc(SYS_close, a, 0, 0, 0);
    sc(SYS_close, b, 0, 0, 0);
}

static void inject_test(void)
{
    int a = open_event(keyboard, O_RDWR | O_NONBLOCK), b = open_event(keyboard, O_RDONLY | O_NONBLOCK);
    struct input_event e[80];
    u64 keys[12];
    i64 r;
    int i, total;

    drain(a);
    drain(b);
    r = put_event(a, EV_KEY, KEY_A, 1);
    check("write one event", r == 24, r);
    check("no packet before SYN_REPORT", poll1(b, 0) == 0, poll1(b, 0));
    put_event(a, EV_SYN, SYN_REPORT, 0);
    check("poll readable", poll1(b, 0) == POLLIN, poll1(b, 0));
    r = sc(SYS_read, b, (i64)e, sizeof(e), 0);
    check("other reader gets injected key", r == 48 && e[0].type == EV_KEY && e[0].code == KEY_A && e[0].value == 1 &&
          e[1].type == EV_SYN && e[1].code == SYN_REPORT, r);
    check("event time set", e[0].sec > 0 || e[0].usec > 0, e[0].sec);
    mset(keys, 0, sizeof(keys));
    ioc(b, EVIOCGKEY(96), keys);
    check("EVIOCGKEY shows KEY_A down", test_bit(keys, KEY_A), (i64)keys[0]);
    put_event(a, EV_KEY, KEY_A, 1);
    put_event(a, EV_SYN, SYN_REPORT, 0);
    r = sc(SYS_read, b, (i64)e, sizeof(e), 0);
    check("press while down ignored, lone SYN dropped", r == -EAGAIN, r);
    put_event(a, EV_KEY, KEY_A, 2);
    put_event(a, EV_SYN, SYN_REPORT, 0);
    r = sc(SYS_read, b, (i64)e, sizeof(e), 0);
    check("value 2 passes", r == 48 && e[0].value == 2, r);
    put_event(a, EV_KEY, KEY_A, 0);
    put_event(a, EV_SYN, SYN_REPORT, 0);
    r = sc(SYS_read, b, (i64)e, sizeof(e), 0);
    check("release", r == 48 && e[0].value == 0, r);
    put_event(a, EV_KEY, KEY_A, 0);
    put_event(a, EV_SYN, SYN_REPORT, 0);
    r = sc(SYS_read, b, (i64)e, sizeof(e), 0);
    check("release when up ignored", r == -EAGAIN, r);
    r = put_event(a, EV_ABS, ABS_X, 5);
    check("unsupported type accepted", r == 24, r);
    r = sc(SYS_write, a, (i64)e, 10, 0);
    check("write short EINVAL", r == -EINVAL, r);
    drain(a);
    drain(b);

    for (i = 0; i < 40; i++)
    {
        put_event(a, EV_KEY, KEY_A, 1);
        put_event(a, EV_SYN, SYN_REPORT, 0);
        put_event(a, EV_KEY, KEY_A, 0);
        put_event(a, EV_SYN, SYN_REPORT, 0);
    }
    r = sc(SYS_read, b, (i64)e, sizeof(e), 0);
    total = (int)(r / 24);
    check("overflow starts with SYN_DROPPED", r > 0 && e[0].type == EV_SYN && e[0].code == SYN_DROPPED, e[0].code);
    check("overflow keeps the newest", total > 1 && e[total - 1].type == EV_SYN && e[total - 2].value == 0, total);
    out("L36 INFO overflow events ");
    out_num(total);
    out("\n");
    drain(a);
    {
        int v = 1;
        put_event(a, EV_KEY, KEY_A, 1);
        put_event(a, EV_SYN, SYN_REPORT, 0);
        ioc(b, EVIOCSCLOCKID, &v);
        r = sc(SYS_read, b, (i64)e, sizeof(e), 0);
        check("clock change hides queue", r == -EAGAIN, r);
        put_event(a, EV_KEY, KEY_A, 0);
        put_event(a, EV_SYN, SYN_REPORT, 0);
        r = sc(SYS_read, b, (i64)e, sizeof(e), 0);
        check("clock change leaves SYN_DROPPED", r == 72 && e[0].type == EV_SYN && e[0].code == SYN_DROPPED &&
              e[1].type == EV_KEY && e[1].value == 0, r);
    }
    sc(SYS_close, a, 0, 0, 0);
    sc(SYS_close, b, 0, 0, 0);
}

static void revoke_test(void)
{
    int fd = open_event(keyboard, O_RDONLY | O_NONBLOCK);
    struct input_event e;
    int v = 0;
    i64 r;

    r = ioc_val(fd, EVIOCREVOKE, 1);
    check("revoke nonzero EINVAL", r == -EINVAL, r);
    r = ioc_val(fd, EVIOCREVOKE, 0);
    check("revoke", r == 0, r);
    r = sc(SYS_read, fd, (i64)&e, sizeof(e), 0);
    check("read after revoke ENODEV", r == -ENODEV, r);
    r = ioc(fd, EVIOCGVERSION, &v);
    check("ioctl after revoke ENODEV", r == -ENODEV, r);
    r = poll1(fd, 0);
    check("poll after revoke HUP|ERR", r == (POLLHUP | POLLERR), r);
    sc(SYS_close, fd, 0, 0, 0);
}

static void sysfs_test(void)
{
    char path[96], text[4096], expect[4096], name[256];
    u64 bits[12];
    int fd = open_event(keyboard, O_RDONLY | O_NONBLOCK);
    i64 r;

    scopy(path, "/sys/class/input/event"); sdec(path, (u64)keyboard); scat(path, "/dev");
    read_file(path, text, sizeof(text));
    scopy(expect, "13:"); sdec(expect, 64 + (u64)keyboard); scat(expect, "\n");
    check("sys dev", !mcmp(text, expect, slen(expect) + 1), (i64)slen(text));

    scopy(path, "/sys/class/input/event"); sdec(path, (u64)keyboard); scat(path, "/uevent");
    read_file(path, text, sizeof(text));
    scopy(expect, "DEVNAME=input/event"); sdec(expect, (u64)keyboard);
    {
        u64 i, n = slen(expect), found = 0;
        for (i = 0; text[i]; i++) if (!mcmp(text + i, expect, n)) found = 1;
        check("sys event uevent DEVNAME", (int)found, (i64)slen(text));
    }

    ioc(fd, EVIOCGNAME(256), name);
    scopy(path, "/sys/class/input/event"); sdec(path, (u64)keyboard); scat(path, "/device/name");
    r = read_file(path, text, sizeof(text));
    scopy(expect, name); scat(expect, "\n");
    check("sys device/name", r > 0 && !mcmp(text, expect, slen(expect) + 1), r);

    mset(bits, 0, sizeof(bits));
    ioc(fd, EVIOCGBIT(0, 8), bits);
    bitmap_text(expect, bits, 1);
    scopy(path, "/sys/class/input/event"); sdec(path, (u64)keyboard); scat(path, "/device/capabilities/ev");
    read_file(path, text, sizeof(text));
    check("sys capabilities/ev", !mcmp(text, expect, slen(expect) + 1), (i64)slen(text));

    mset(bits, 0, sizeof(bits));
    ioc(fd, EVIOCGBIT(EV_KEY, 96), bits);
    bitmap_text(expect, bits, 12);
    scopy(path, "/sys/class/input/event"); sdec(path, (u64)keyboard); scat(path, "/device/capabilities/key");
    read_file(path, text, sizeof(text));
    check("sys capabilities/key", !mcmp(text, expect, slen(expect) + 1), (i64)slen(text));

    scopy(path, "/sys/class/input/event"); sdec(path, (u64)keyboard); scat(path, "/subsystem");
    r = sc(SYS_readlink, (i64)path, (i64)text, sizeof(text) - 1, 0);
    text[r > 0 ? r : 0] = 0;
    check("sys subsystem link", r > 11 && !mcmp(text + r - 11, "class/input", 11), r);

    scopy(path, "/sys/class/input/event"); sdec(path, (u64)keyboard); scat(path, "/device/uevent");
    r = read_file(path, text, sizeof(text));
    {
        static const char *keys[] = { "PRODUCT=", "NAME=\"", "PROP=", "EV=", "KEY=", "MSC=", "LED=", "MODALIAS=input:b" };
        u64 i, k, ok = 1;
        for (k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
        {
            u64 n = slen(keys[k]), found = 0;
            for (i = 0; text[i]; i++) if ((i == 0 || text[i - 1] == '\n') && !mcmp(text + i, keys[k], n)) found = 1;
            if (!found) { ok = 0; out("L36 INFO missing "); out(keys[k]); out("\n"); }
        }
        check("sys input uevent keys", (int)ok, r);
    }
    sc(SYS_close, fd, 0, 0, 0);
}

static void live_key_test(void)
{
    int fd = open_event(keyboard, O_RDONLY | O_NONBLOCK);
    struct input_event e[64];
    int pressed = 0, released = 0, scan = 0, syn_after = 0, spins;
    i64 r, sec = 0;

    drain(fd);
    out("L36 SENDKEY\n");
    for (spins = 0; spins < 300 && !released; spins++)
    {
        if (poll1(fd, 100) <= 0) continue;
        while ((r = sc(SYS_read, fd, (i64)e, sizeof(e), 0)) > 0)
        {
            int i, n = (int)(r / 24);
            for (i = 0; i < n; i++)
            {
                if (e[i].type == EV_MSC && e[i].code == MSC_SCAN) scan = 1;
                if (e[i].type == EV_KEY && e[i].code == KEY_A && e[i].value == 1) { pressed = 1; sec = e[i].sec; }
                if (e[i].type == EV_SYN && e[i].code == SYN_REPORT && pressed) syn_after = 1;
                if (e[i].type == EV_KEY && e[i].code == KEY_A && e[i].value == 0 && pressed) released = 1;
            }
        }
    }
    check("live KEY_A press", pressed, pressed);
    check("live KEY_A release", released, released);
    check("live MSC_SCAN", scan, scan);
    check("live SYN_REPORT", syn_after, syn_after);
    check("live realtime stamp", sec > 1700000000, sec);
    sc(SYS_close, fd, 0, 0, 0);
}

static void live_mouse_test(void)
{
    int fd = open_event(pointer, O_RDONLY | O_NONBLOCK);
    struct input_event e[64];
    int x = 0, y = 0, down = 0, up = 0, spins;
    i64 r;

    drain(fd);
    out("L36 SENDMOUSE\n");
    for (spins = 0; spins < 300 && !up; spins++)
    {
        if (poll1(fd, 100) <= 0) continue;
        while ((r = sc(SYS_read, fd, (i64)e, sizeof(e), 0)) > 0)
        {
            int i, n = (int)(r / 24);
            for (i = 0; i < n; i++)
            {
                if (e[i].type == EV_REL && e[i].code == REL_X && e[i].value > 0) x = 1;
                if (e[i].type == EV_REL && e[i].code == REL_Y && e[i].value > 0) y = 1;
                if (e[i].type == EV_KEY && e[i].code == BTN_LEFT && e[i].value == 1) down = 1;
                if (e[i].type == EV_KEY && e[i].code == BTN_LEFT && e[i].value == 0 && down) up = 1;
            }
        }
    }
    check("live REL_X", x, x);
    check("live REL_Y", y, y);
    check("live BTN_LEFT down", down, down);
    check("live BTN_LEFT up", up, up);
    sc(SYS_close, fd, 0, 0, 0);
}

static void as_init(void)
{
    int fd;
    sc(SYS_mkdir, (i64)"/dev", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/sys", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/proc", 0755, 0, 0);
    sc6(SYS_mount, (i64)"devtmpfs", (i64)"/dev", (i64)"devtmpfs", 0, 0, 0);
    sc6(SYS_mount, (i64)"sysfs", (i64)"/sys", (i64)"sysfs", 0, 0, 0);
    sc6(SYS_mount, (i64)"proc", (i64)"/proc", (i64)"proc", 0, 0, 0);
    fd = (int)sc(SYS_open, (i64)"/psmouse.ko", O_RDONLY, 0, 0);
    if (fd >= 0)
    {
        sc(SYS_finit_module, fd, (i64)"", 0, 0);
        sc(SYS_close, fd, 0, 0, 0);
    }
    nap(2000);
}

static int main_c(void)
{
    int init = sc(SYS_getpid, 0, 0, 0, 0) == 1;

    if (init) as_init();
    find_devices();
    check("keyboard found", keyboard >= 0, keyboard);
    check("pointer found", pointer >= 0, pointer);
    if (keyboard >= 0 && pointer >= 0)
    {
        ioctl_test();
        grab_test();
        inject_test();
        revoke_test();
        sysfs_test();
        live_key_test();
        live_mouse_test();
    }
    out("L36 DONE ");
    out_num(failures);
    out("\n");
    if (init)
    {
        nap(500);
        sc(SYS_reboot, 0xfee1dead, 672274793, 0x4321fedc, 0);
    }
    return failures;
}

__attribute__((used)) static void start_c(void) { sc(SYS_exit_group, main_c(), 0, 0, 0); }

__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xor %ebp, %ebp\n"
        "    and $-16, %rsp\n"
        "    call start_c\n"
        "    hlt\n");
