/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l44_prime.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of DRM PRIME on
 *              /dev/dri/card0 (docs/design/linux-drm.md, step 4): a dumb
 *              buffer exported as a dma-buf descriptor and imported back,
 *              the dma-buf descriptor itself (mmap, lseek, poll, the sync
 *              ioctl, flags), errors, and buffer lifetime. KWin and Mesa's
 *              GBM pass buffers this way.
 *
 * Prints "L44 PASS <name>", "L44 FAIL <name> <value>", "L44 INFO ...",
 * then "L44 DONE <failures>". The same binary is the reference on Linux
 * 7.3 with simpledrm (tests/display/run.sh --test l44_prime).
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l44prime.exe l44_prime.c
 * Struct layouts and ioctl numbers come from the UAPI headers drm/drm.h,
 * drm/drm_mode.h and linux/dma-buf.h (included, values only).
 */

#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <linux/dma-buf.h>

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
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

#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_fstat       5
#define SYS_poll        7
#define SYS_lseek       8
#define SYS_mmap        9
#define SYS_munmap      11
#define SYS_ioctl       16
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_fcntl       72
#define SYS_mkdir       83
#define SYS_readlink    89
#define SYS_mount       165
#define SYS_reboot      169
#define SYS_exit_group  231

#define O_RDWR      2
#define O_NONBLOCK  0x800
#define O_CLOEXEC   0x80000
#define PROT_READ   1
#define PROT_RW     3
#define MAP_SHARED  1
#define MAP_PRIVATE 2
#define F_GETFD     1
#define F_GETFL     3
#define SEEK_SET    0
#define SEEK_CUR    1
#define SEEK_END    2
#define POLLIN      1
#define POLLOUT     4
#define EBADF       9
#define ENOENT      2
#define EINVAL      22
#define ENOTTY      25

struct pollfd { int fd; short events; short revents; };

static char line[512];
static u64 line_used;
static void out(const char *s)
{
    for (; *s; s++)
    {
        if (line_used < sizeof(line)) line[line_used++] = *s;
        if (*s == '\n') { sc(SYS_write, 1, (i64)line, (i64)line_used, 0); line_used = 0; }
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
    out(ok ? "L44 PASS " : "L44 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static void info(const char *what, i64 v) { out("L44 INFO "); out(what); out(" "); out_num(v); out("\n"); }
static void mset(void *p, int v, u64 n) { u8 *d = p; while (n--) *d++ = (u8)v; }
static void nap(long ms)
{
    struct { long s, ns; } t = { ms / 1000, (ms % 1000) * 1000000 };
    sc(SYS_nanosleep, (i64)&t, 0, 0, 0);
}
static i64 ioc(int fd, unsigned long req, void *arg) { return sc(SYS_ioctl, fd, (i64)req, (i64)arg, 0); }
static i64 map(int fd, u64 len, int prot, int flags, u64 off)
{
    return sc6(SYS_mmap, 0, (i64)len, prot, flags, fd, (i64)off);
}
static u64 ino(int fd)
{
    u64 st[18];
    mset(st, 0, sizeof(st));
    if (sc(SYS_fstat, fd, (i64)st, 0, 0) != 0) return 0;
    return st[1];
}

static int card;

static u32 dumb(u32 w, u32 h, u64 *size)
{
    struct drm_mode_create_dumb c;
    mset(&c, 0, sizeof(c));
    c.width = w;
    c.height = h;
    c.bpp = 32;
    if (ioc(card, DRM_IOCTL_MODE_CREATE_DUMB, &c) != 0) return 0;
    if (size) *size = c.size;
    return c.handle;
}
static i64 to_fd(int dev, u32 handle, u32 flags, int *fd)
{
    struct drm_prime_handle p;
    i64 r;
    mset(&p, 0, sizeof(p));
    p.handle = handle;
    p.flags = flags;
    p.fd = -1;
    r = ioc(dev, DRM_IOCTL_PRIME_HANDLE_TO_FD, &p);
    *fd = p.fd;
    return r;
}
static i64 to_handle(int dev, int fd, u32 *handle)
{
    struct drm_prime_handle p;
    i64 r;
    mset(&p, 0, sizeof(p));
    p.fd = fd;
    r = ioc(dev, DRM_IOCTL_PRIME_FD_TO_HANDLE, &p);
    *handle = p.handle;
    return r;
}
static i64 gem_close(int dev, u32 handle)
{
    struct drm_gem_close c;
    mset(&c, 0, sizeof(c));
    c.handle = handle;
    return ioc(dev, DRM_IOCTL_GEM_CLOSE, &c);
}
static i64 map_dumb(int dev, u32 handle, u64 len)
{
    struct drm_mode_map_dumb m;
    mset(&m, 0, sizeof(m));
    m.handle = handle;
    if (ioc(dev, DRM_IOCTL_MODE_MAP_DUMB, &m) != 0) return -1;
    return map(dev, len, PROT_RW, MAP_SHARED, m.offset);
}
static i64 sync_buf(int fd, u64 flags)
{
    struct dma_buf_sync s;
    s.flags = flags;
    return ioc(fd, DMA_BUF_IOCTL_SYNC, &s);
}

static void prime(void)
{
    struct drm_get_cap cap;
    u64 size = 0, i;
    u32 h, h2, h3, hb;
    int buf, buf2, other;
    i64 r, m, m2;
    volatile u32 *p, *q;
    struct pollfd pf;
    char link[64];
    struct drm_mode_fb_cmd fb;

    mset(&cap, 0, sizeof(cap));
    cap.capability = DRM_CAP_PRIME;
    r = ioc(card, DRM_IOCTL_GET_CAP, &cap);
    check("GET_CAP PRIME import and export", r == 0 && cap.value == (DRM_PRIME_CAP_IMPORT | DRM_PRIME_CAP_EXPORT), (i64)cap.value);

    h = dumb(64, 64, &size);
    check("create dumb", h != 0 && size >= 64 * 64 * 4, (i64)size);
    if (h == 0) return;

    r = to_fd(card, h, DRM_CLOEXEC | DRM_RDWR, &buf);
    check("HANDLE_TO_FD", r == 0 && buf >= 0, r);
    if (r != 0) return;
    check("dma-buf FD_CLOEXEC", sc(SYS_fcntl, buf, F_GETFD, 0, 0) == 1, sc(SYS_fcntl, buf, F_GETFD, 0, 0));
    check("dma-buf O_RDWR", (sc(SYS_fcntl, buf, F_GETFL, 0, 0) & 3) == O_RDWR, sc(SYS_fcntl, buf, F_GETFL, 0, 0));
    r = to_fd(card, h, 0, &buf2);
    check("HANDLE_TO_FD again", r == 0 && buf2 >= 0 && buf2 != buf, r);
    check("dma-buf no FD_CLOEXEC", sc(SYS_fcntl, buf2, F_GETFD, 0, 0) == 0, sc(SYS_fcntl, buf2, F_GETFD, 0, 0));
    check("second export shares the first open file (O_RDWR)", (sc(SYS_fcntl, buf2, F_GETFL, 0, 0) & 3) == O_RDWR, sc(SYS_fcntl, buf2, F_GETFL, 0, 0));
    check("same buffer, same inode", ino(buf) != 0 && ino(buf) == ino(buf2), (i64)ino(buf2));
    r = to_fd(card, 9999, DRM_CLOEXEC, &(int){0});
    check("HANDLE_TO_FD unknown handle ENOENT", r == -ENOENT, r);
    r = to_fd(card, h, 0x1, &(int){0});
    check("HANDLE_TO_FD bad flags EINVAL", r == -EINVAL, r);

    check("lseek END is the size", sc(SYS_lseek, buf, 0, SEEK_END, 0) == (i64)size, sc(SYS_lseek, buf, 0, SEEK_END, 0));
    check("lseek SET 0", sc(SYS_lseek, buf, 0, SEEK_SET, 0) == 0, sc(SYS_lseek, buf, 0, SEEK_SET, 0));
    check("lseek CUR EINVAL", sc(SYS_lseek, buf, 0, SEEK_CUR, 0) == -EINVAL, sc(SYS_lseek, buf, 0, SEEK_CUR, 0));
    check("lseek SET 4096 EINVAL", sc(SYS_lseek, buf, 4096, SEEK_SET, 0) == -EINVAL, sc(SYS_lseek, buf, 4096, SEEK_SET, 0));

    m = map(buf, size, PROT_RW, MAP_SHARED, 0);
    check("mmap dma-buf", m > 0 || m < -4096, m);
    m2 = map_dumb(card, h, size);
    check("mmap dumb", m2 > 0 || m2 < -4096, m2);
    if ((m > 0 || m < -4096) && (m2 > 0 || m2 < -4096))
    {
        p = (volatile u32 *)m;
        q = (volatile u32 *)m2;
        for (i = 0; i < 64 * 64; i++) p[i] = 0x00102030u + (u32)i;
        check("dumb mapping sees dma-buf writes", q[0] == 0x00102030u && q[4095] == 0x00102030u + 4095, q[4095]);
        q[7] = 0xabcdef;
        check("dma-buf mapping sees dumb writes", p[7] == 0xabcdef, p[7]);
        sc(SYS_munmap, m2, (i64)size, 0, 0);
    }
    r = map(buf, size + 4096, PROT_RW, MAP_SHARED, 0);
    check("mmap past the end EINVAL", r == -EINVAL, r);
    r = map(buf, 4096, PROT_RW, MAP_SHARED, size);
    check("mmap offset at the end EINVAL", r == -EINVAL, r);
    r = map(buf, 4096, PROT_READ, MAP_PRIVATE, 0);
    check("mmap private EINVAL", r == -EINVAL, r);
    if (r > 0 || r < -4096) sc(SYS_munmap, r, 4096, 0, 0);
    r = map(buf2, 4096, PROT_RW, MAP_SHARED, 0);
    check("mmap rw of the shared file", r > 0 || r < -4096, r);
    if (r > 0 || r < -4096) sc(SYS_munmap, r, 4096, 0, 0);

    check("SYNC start rw", sync_buf(buf, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW) == 0, sync_buf(buf, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW));
    check("SYNC end rw", sync_buf(buf, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW) == 0, sync_buf(buf, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW));
    check("SYNC start read", sync_buf(buf, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ) == 0, sync_buf(buf, DMA_BUF_SYNC_READ));
    check("SYNC no direction EINVAL", sync_buf(buf, DMA_BUF_SYNC_START) == -EINVAL, sync_buf(buf, DMA_BUF_SYNC_START));
    check("SYNC unknown flag EINVAL", sync_buf(buf, DMA_BUF_SYNC_RW | 8) == -EINVAL, sync_buf(buf, DMA_BUF_SYNC_RW | 8));
    check("unknown ioctl ENOTTY", ioc(buf, 0x6280, 0) == -ENOTTY, ioc(buf, 0x6280, 0));
    r = sc(SYS_read, buf, (i64)link, 8, 0);
    check("read EINVAL", r == -EINVAL, r);

    pf.fd = buf;
    pf.events = POLLIN | POLLOUT;
    pf.revents = 0;
    r = sc(SYS_poll, (i64)&pf, 1, 0, 0);
    check("poll readable and writable", r == 1 && pf.revents == (POLLIN | POLLOUT), pf.revents);

    mset(link, 0, sizeof(link));
    {
        char path[32] = "/proc/self/fd/";
        int n = 14, v = buf, d = 1;
        while (v / d >= 10) d *= 10;
        for (; d; d /= 10) path[n++] = (char)('0' + (v / d) % 10);
        path[n] = 0;
        r = sc(SYS_readlink, (i64)path, (i64)link, sizeof(link) - 1, 0);
    }
    check("readlink /proc/self/fd is /dmabuf:", r == 8 && link[0] == '/' && link[1] == 'd' && link[7] == ':', r);

    r = to_handle(card, buf, &h2);
    check("FD_TO_HANDLE same device gives the same handle", r == 0 && h2 == h, (i64)h2);
    r = to_handle(card, card, &h3);
    check("FD_TO_HANDLE of a non-dma-buf EINVAL", r == -EINVAL, r);
    r = to_handle(card, 999, &h3);
    check("FD_TO_HANDLE bad fd EBADF", r == -EBADF, r);

    mset(&fb, 0, sizeof(fb));
    fb.width = 64;
    fb.height = 64;
    fb.pitch = 256;
    fb.bpp = 32;
    fb.depth = 24;
    fb.handle = h2;
    check("ADDFB smaller than the mode EINVAL", ioc(card, DRM_IOCTL_MODE_ADDFB, &fb) == -EINVAL, 0);
    if (fb.fb_id) ioc(card, DRM_IOCTL_MODE_RMFB, &fb.fb_id);

    other = (int)sc(SYS_open, (i64)"/dev/dri/card0", O_RDWR | O_CLOEXEC, 0, 0);
    check("open second card file", other >= 0, other);
    if (other >= 0)
    {
        r = to_handle(other, buf, &h3);
        check("FD_TO_HANDLE in another file", r == 0 && h3 != 0, r);
        r = to_handle(other, buf2, &hb);
        check("second dma-buf of the buffer gives the same handle", r == 0 && hb == h3, (i64)hb);
        m2 = map_dumb(other, h3, size);
        check("imported handle maps", m2 > 0 || m2 < -4096, m2);
        if (m2 > 0 || m2 < -4096)
        {
            check("imported mapping sees the data", ((volatile u32 *)m2)[7] == 0xabcdef, ((volatile u32 *)m2)[7]);
            sc(SYS_munmap, m2, (i64)size, 0, 0);
        }
        check("GEM_CLOSE imported", gem_close(other, h3) == 0, 0);
        sc(SYS_close, other, 0, 0, 0);
    }

    check("GEM_CLOSE original", gem_close(card, h) == 0, 0);
    check("handle gone", gem_close(card, h) == -EINVAL, gem_close(card, h));
    if (m > 0 || m < -4096)
    {
        check("dma-buf mapping survives the handle", ((volatile u32 *)m)[7] == 0xabcdef, ((volatile u32 *)m)[7]);
    }
    r = to_handle(card, buf, &h2);
    check("FD_TO_HANDLE after GEM_CLOSE gives a handle", r == 0 && h2 != 0, r);
    m2 = map_dumb(card, h2, size);
    check("re-imported handle maps", m2 > 0 || m2 < -4096, m2);
    if (m2 > 0 || m2 < -4096)
    {
        check("re-imported mapping sees the data", ((volatile u32 *)m2)[100] == 0x00102030u + 100, ((volatile u32 *)m2)[100]);
        sc(SYS_munmap, m2, (i64)size, 0, 0);
    }
    gem_close(card, h2);
    sc(SYS_close, buf2, 0, 0, 0);
    sc(SYS_close, buf, 0, 0, 0);
    if (m > 0 || m < -4096)
    {
        check("mapping survives closing the dma-buf", ((volatile u32 *)m)[100] == 0x00102030u + 100, ((volatile u32 *)m)[100]);
        sc(SYS_munmap, m, (i64)size, 0, 0);
    }
}

static void as_init(void)
{
    sc(SYS_mkdir, (i64)"/dev", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/sys", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/proc", 0755, 0, 0);
    sc6(SYS_mount, (i64)"devtmpfs", (i64)"/dev", (i64)"devtmpfs", 0, 0, 0);
    sc6(SYS_mount, (i64)"sysfs", (i64)"/sys", (i64)"sysfs", 0, 0, 0);
    sc6(SYS_mount, (i64)"proc", (i64)"/proc", (i64)"proc", 0, 0, 0);
    nap(1000);
}

static int main_c(void)
{
    int init = sc(SYS_getpid, 0, 0, 0, 0) == 1;

    if (init) as_init();
    card = (int)sc(SYS_open, (i64)"/dev/dri/card0", O_RDWR | O_NONBLOCK, 0, 0);
    check("open /dev/dri/card0", card >= 0, card);
    if (card >= 0)
    {
        prime();
        sc(SYS_close, card, 0, 0, 0);
    }
    out("L44 DONE ");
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
