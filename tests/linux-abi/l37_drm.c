/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l37_drm.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of the DRM/KMS
 *              display device (docs/design/linux-drm.md): /dev/dri/card0,
 *              version and capabilities, the mode objects (connector,
 *              encoder, CRTC, planes, properties), dumb buffers with mmap,
 *              framebuffers, set-CRTC, page flips with their event on the
 *              descriptor, dirty rectangles, master rules, errors, and the
 *              /sys/class/drm files. Prints "L37 SCREEN <rrggbb>" while a
 *              buffer of that colour is shown; the harness checks the QEMU
 *              screen then.
 *
 * Prints "L37 PASS <name>", "L37 FAIL <name> <value>", "L37 INFO ...",
 * then "L37 DONE <failures>". The same binary is the reference on Linux
 * 7.3 with simpledrm (tests/display/run.sh boots the host kernel under
 * OVMF with this program as /init).
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l37drm.exe l37_drm.c
 * Struct layouts and ioctl numbers come from the UAPI headers drm/drm.h and
 * drm/drm_mode.h (included, values only).
 */

#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <drm/drm_fourcc.h>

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
#define SYS_mmap        9
#define SYS_munmap      11
#define SYS_ioctl       16
#define SYS_nanosleep   35
#define SYS_getpid      39
#define SYS_mkdir       83
#define SYS_mount       165
#define SYS_reboot      169
#define SYS_exit_group  231

#define O_RDONLY    0
#define O_RDWR      2
#define O_NONBLOCK  0x800
#define PROT_RW     3
#define MAP_SHARED  1
#define ENOENT      2
#define EAGAIN      11
#define EACCES      13
#define EFAULT      14
#define EINVAL      22
#define ENOSPC      28
#define EOPNOTSUPP  95
#define POLLIN      1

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
static void out_hex(u64 v)
{
    static const char hex[] = "0123456789abcdef";
    char buf[20];
    int i = 19;
    buf[i] = 0;
    do { buf[--i] = hex[v & 15]; v >>= 4; } while (v);
    out(buf + i);
}
static int failures;
static void check(const char *name, int ok, i64 value)
{
    out(ok ? "L37 PASS " : "L37 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static void info(const char *what, i64 v) { out("L37 INFO "); out(what); out(" "); out_num(v); out("\n"); }
static void info_s(const char *what, const char *s) { out("L37 INFO "); out(what); out(" "); out(s); out("\n"); }
static void mset(void *p, int v, u64 n) { u8 *d = p; while (n--) *d++ = (u8)v; }
static int mcmp(const void *a, const void *b, u64 n)
{
    const u8 *x = a, *y = b;
    for (; n; n--, x++, y++) if (*x != *y) return 1;
    return 0;
}
static void nap(i64 ms) { i64 ts[2] = { ms / 1000, (ms % 1000) * 1000000 }; sc(SYS_nanosleep, (i64)ts, 0, 0, 0); }
static i64 ioc(int fd, u64 req, void *arg) { return sc(SYS_ioctl, fd, (i64)req, (i64)arg, 0); }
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
static int poll1(int fd, int ms)
{
    struct pollfd p = { fd, POLLIN, 0 };
    i64 r = sc(SYS_poll, (i64)&p, 1, ms, 0);
    return r > 0 ? p.revents : (int)r;
}

static int fd;
static u32 crtc_id, conn_id, enc_id, plane_id;
static struct drm_mode_modeinfo mode;

static u64 get_cap(u64 cap, i64 *r)
{
    struct drm_get_cap c = { cap, 0 };
    *r = ioc(fd, DRM_IOCTL_GET_CAP, &c);
    return c.value;
}

static void print_props(const char *what, u32 id, u32 type)
{
    u32 ids[32];
    u64 vals[32];
    struct drm_mode_obj_get_properties p;
    u32 i;
    i64 r;

    mset(&p, 0, sizeof(p));
    p.obj_id = id;
    p.obj_type = type;
    r = ioc(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &p);
    if (r != 0 || p.count_props > 32) { info(what, r); return; }
    p.props_ptr = (u64)ids;
    p.prop_values_ptr = (u64)vals;
    ioc(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &p);
    for (i = 0; i < p.count_props; i++)
    {
        struct drm_mode_get_property gp;
        mset(&gp, 0, sizeof(gp));
        gp.prop_id = ids[i];
        ioc(fd, DRM_IOCTL_MODE_GETPROPERTY, &gp);
        out("L37 INFO prop "); out(what); out(" "); out(gp.name); out(" flags "); out_hex(gp.flags);
        out(" value "); out_num((i64)vals[i]); out(" values "); out_num(gp.count_values);
        out(" enums "); out_num(gp.count_enum_blobs); out("\n");
    }
}

static void basics(void)
{
    struct drm_version v;
    char name[64], date[64], desc[128];
    i64 r;
    u64 c;

    mset(&v, 0, sizeof(v));
    r = ioc(fd, DRM_IOCTL_VERSION, &v);
    check("VERSION lengths", r == 0 && v.name_len > 0, r);
    v.name = name; v.name_len = sizeof(name) - 1;
    v.date = date; v.date_len = sizeof(date) - 1;
    v.desc = desc; v.desc_len = sizeof(desc) - 1;
    mset(name, 0, sizeof(name)); mset(date, 0, sizeof(date)); mset(desc, 0, sizeof(desc));
    r = ioc(fd, DRM_IOCTL_VERSION, &v);
    check("VERSION", r == 0, r);
    info_s("driver", name);
    info_s("date", date);
    info_s("desc", desc);
    info("version", v.version_major * 10000 + v.version_minor * 100 + v.version_patchlevel);

    for (c = 1; c <= 0x15; c++)
    {
        u64 value = get_cap(c, &r);
        out("L37 INFO cap "); out_hex(c); out(" r "); out_num(r); out(" value "); out_num((i64)value); out("\n");
    }
    check("GET_CAP DUMB_BUFFER", get_cap(DRM_CAP_DUMB_BUFFER, &r) == 1 && r == 0, r);
    get_cap(0x1000, &r);
    check("GET_CAP unknown EINVAL", r == -EINVAL, r);
    {
        struct drm_set_client_cap cc = { DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1 };
        r = ioc(fd, DRM_IOCTL_SET_CLIENT_CAP, &cc);
        check("SET_CLIENT_CAP universal planes", r == 0, r);
        cc.capability = DRM_CLIENT_CAP_UNIVERSAL_PLANES; cc.value = 2;
        r = ioc(fd, DRM_IOCTL_SET_CLIENT_CAP, &cc);
        check("SET_CLIENT_CAP value 2 EINVAL", r == -EINVAL, r);
        cc.capability = 0x1000; cc.value = 1;
        r = ioc(fd, DRM_IOCTL_SET_CLIENT_CAP, &cc);
        check("SET_CLIENT_CAP unknown EINVAL", r == -EINVAL, r);
        cc.capability = DRM_CLIENT_CAP_ATOMIC; cc.value = 1;
        r = ioc(fd, DRM_IOCTL_SET_CLIENT_CAP, &cc);
        info("client cap atomic", r);
    }
}

static void objects(void)
{
    struct drm_mode_card_res res;
    u32 crtcs[4], conns[4], encs[4], fbs[4];
    struct drm_mode_get_connector gc;
    struct drm_mode_modeinfo modes[8];
    u32 cencs[4], cprops[32];
    u64 cvals[32];
    struct drm_mode_get_encoder ge;
    struct drm_mode_crtc cr;
    struct drm_mode_get_plane_res pr;
    u32 planes[8];
    i64 r;
    u32 i;

    mset(&res, 0, sizeof(res));
    r = ioc(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);
    check("GETRESOURCES counts", r == 0 && res.count_crtcs >= 1 && res.count_connectors >= 1 && res.count_encoders >= 1, r);
    info("count_fbs", res.count_fbs);
    info("count_crtcs", res.count_crtcs);
    info("count_connectors", res.count_connectors);
    info("count_encoders", res.count_encoders);
    info("min_width", res.min_width);
    info("max_width", res.max_width);
    info("min_height", res.min_height);
    info("max_height", res.max_height);
    res.crtc_id_ptr = (u64)crtcs; res.connector_id_ptr = (u64)conns;
    res.encoder_id_ptr = (u64)encs; res.fb_id_ptr = (u64)fbs;
    if (res.count_fbs > 4) res.count_fbs = 4;
    r = ioc(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);
    check("GETRESOURCES ids", r == 0, r);
    crtc_id = crtcs[0]; conn_id = conns[0]; enc_id = encs[0];
    info("crtc id", crtc_id); info("connector id", conn_id); info("encoder id", enc_id);
    res.count_crtcs = 1; res.crtc_id_ptr = 8;
    r = ioc(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);
    check("GETRESOURCES bad pointer EFAULT", r == -EFAULT, r);

    mset(&gc, 0, sizeof(gc));
    gc.connector_id = conn_id;
    r = ioc(fd, DRM_IOCTL_MODE_GETCONNECTOR, &gc);
    check("GETCONNECTOR", r == 0 && gc.connection == 1 && gc.count_modes >= 1, r);
    info("connector type", gc.connector_type);
    info("connector type id", gc.connector_type_id);
    info("connector modes", gc.count_modes);
    info("connector props", gc.count_props);
    info("connector encoders", gc.count_encoders);
    info("connector encoder_id", gc.encoder_id);
    info("connector mm_width", gc.mm_width);
    info("connector subpixel", gc.subpixel);
    if (gc.count_modes > 8) gc.count_modes = 8;
    if (gc.count_props > 32) gc.count_props = 32;
    gc.modes_ptr = (u64)modes; gc.encoders_ptr = (u64)cencs;
    gc.props_ptr = (u64)cprops; gc.prop_values_ptr = (u64)cvals;
    r = ioc(fd, DRM_IOCTL_MODE_GETCONNECTOR, &gc);
    check("GETCONNECTOR arrays", r == 0 && cencs[0] == enc_id, r);
    mode = modes[0];
    info("mode hdisplay", mode.hdisplay); info("mode vdisplay", mode.vdisplay);
    info("mode clock", mode.clock); info("mode vrefresh", mode.vrefresh);
    info("mode htotal", mode.htotal); info("mode vtotal", mode.vtotal);
    info("mode hsync_start", mode.hsync_start); info("mode hsync_end", mode.hsync_end);
    info("mode vsync_start", mode.vsync_start); info("mode vsync_end", mode.vsync_end);
    info("mode type", mode.type); info("mode flags", mode.flags);
    info_s("mode name", mode.name);
    gc.connector_id = 999;
    r = ioc(fd, DRM_IOCTL_MODE_GETCONNECTOR, &gc);
    check("GETCONNECTOR bad id ENOENT", r == -ENOENT, r);
    print_props("connector", conn_id, DRM_MODE_OBJECT_CONNECTOR);

    mset(&ge, 0, sizeof(ge));
    ge.encoder_id = enc_id;
    r = ioc(fd, DRM_IOCTL_MODE_GETENCODER, &ge);
    check("GETENCODER", r == 0 && ge.possible_crtcs == 1, r);
    info("encoder type", ge.encoder_type);
    info("encoder crtc", ge.crtc_id);
    info("encoder clones", ge.possible_clones);

    mset(&cr, 0, sizeof(cr));
    cr.crtc_id = crtc_id;
    r = ioc(fd, DRM_IOCTL_MODE_GETCRTC, &cr);
    check("GETCRTC", r == 0, r);
    info("crtc fb", cr.fb_id);
    info("crtc mode_valid", cr.mode_valid);
    info("crtc gamma_size", cr.gamma_size);
    cr.crtc_id = 999;
    r = ioc(fd, DRM_IOCTL_MODE_GETCRTC, &cr);
    check("GETCRTC bad id ENOENT", r == -ENOENT, r);
    print_props("crtc", crtc_id, DRM_MODE_OBJECT_CRTC);

    mset(&pr, 0, sizeof(pr));
    r = ioc(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr);
    check("GETPLANERESOURCES", r == 0 && pr.count_planes >= 1, r);
    info("planes", pr.count_planes);
    if (pr.count_planes > 8) pr.count_planes = 8;
    pr.plane_id_ptr = (u64)planes;
    ioc(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr);
    for (i = 0; i < pr.count_planes; i++)
    {
        struct drm_mode_get_plane gp;
        u32 formats[64];
        u32 k;
        mset(&gp, 0, sizeof(gp));
        gp.plane_id = planes[i];
        ioc(fd, DRM_IOCTL_MODE_GETPLANE, &gp);
        info("plane id", gp.plane_id);
        info("plane possible_crtcs", gp.possible_crtcs);
        info("plane formats", gp.count_format_types);
        if (gp.count_format_types > 64) gp.count_format_types = 64;
        gp.format_type_ptr = (u64)formats;
        r = ioc(fd, DRM_IOCTL_MODE_GETPLANE, &gp);
        for (k = 0; k < gp.count_format_types; k++)
        {
            char f[5] = { (char)formats[k], (char)(formats[k] >> 8), (char)(formats[k] >> 16), (char)(formats[k] >> 24), 0 };
            info_s("plane format", f);
        }
        if (i == 0) plane_id = gp.plane_id;
        print_props("plane", gp.plane_id, DRM_MODE_OBJECT_PLANE);
    }
}

static u32 make_buffer(u32 w, u32 h, u32 color, u32 *handle, u32 *pitch, u64 *size)
{
    struct drm_mode_create_dumb cd;
    struct drm_mode_map_dumb md;
    struct drm_mode_fb_cmd2 f;
    u32 *pixels, y, x;
    i64 r;

    mset(&cd, 0, sizeof(cd));
    cd.width = w; cd.height = h; cd.bpp = 32;
    r = ioc(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd);
    if (r != 0) { info("CREATE_DUMB failed", r); return 0; }
    *handle = cd.handle; *pitch = cd.pitch; *size = cd.size;
    mset(&md, 0, sizeof(md));
    md.handle = cd.handle;
    r = ioc(fd, DRM_IOCTL_MODE_MAP_DUMB, &md);
    if (r != 0) { info("MAP_DUMB failed", r); return 0; }
    pixels = (u32 *)sc6(SYS_mmap, 0, (i64)cd.size, PROT_RW, MAP_SHARED, fd, (i64)md.offset);
    if ((i64)pixels < 0 && (i64)pixels > -4096) { info("mmap failed", (i64)pixels); return 0; }
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            pixels[y * (cd.pitch / 4) + x] = color;
    sc(SYS_munmap, (i64)pixels, (i64)cd.size, 0, 0);
    mset(&f, 0, sizeof(f));
    f.width = w; f.height = h; f.pixel_format = DRM_FORMAT_XRGB8888;
    f.handles[0] = cd.handle; f.pitches[0] = cd.pitch;
    r = ioc(fd, DRM_IOCTL_MODE_ADDFB2, &f);
    if (r != 0) { info("ADDFB2 failed", r); return 0; }
    return f.fb_id;
}

static void buffers(void)
{
    struct drm_mode_create_dumb cd;
    struct drm_mode_map_dumb md;
    struct drm_mode_destroy_dumb dd;
    struct drm_mode_fb_cmd2 f;
    struct drm_mode_crtc cr;
    u32 h1, h2, p1, p2, fb1, fb2;
    u64 s1, s2;
    i64 r;
    int fd2;

    mset(&cd, 0, sizeof(cd));
    cd.width = 64; cd.height = 64; cd.bpp = 0;
    r = ioc(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd);
    check("CREATE_DUMB bpp 0 EINVAL", r == -EINVAL, r);
    cd.bpp = 32; cd.width = 0;
    r = ioc(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd);
    check("CREATE_DUMB width 0 EINVAL", r == -EINVAL, r);
    cd.width = 100; cd.height = 10; cd.bpp = 32; cd.flags = 0;
    r = ioc(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd);
    check("CREATE_DUMB 100x10", r == 0 && cd.handle != 0 && cd.pitch == 400 && cd.size == 4096, r);
    {
        u32 small = cd.handle;
        mset(&f, 0, sizeof(f));
        f.width = 100; f.height = 10; f.pixel_format = DRM_FORMAT_XRGB8888;
        f.handles[0] = small; f.pitches[0] = 400;
        r = ioc(fd, DRM_IOCTL_MODE_ADDFB2, &f);
        check("ADDFB2 smaller than the screen EINVAL", r == -EINVAL, r);
        dd.handle = small;
        ioc(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    }
    mset(&cd, 0, sizeof(cd));
    cd.width = mode.hdisplay; cd.height = mode.vdisplay; cd.bpp = 32;
    r = ioc(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd);
    check("CREATE_DUMB screen size", r == 0 && cd.handle != 0 && cd.pitch == (u32)mode.hdisplay * 4, r);
    md.handle = 777; md.pad = 0; md.offset = 0;
    r = ioc(fd, DRM_IOCTL_MODE_MAP_DUMB, &md);
    check("MAP_DUMB bad handle ENOENT", r == -ENOENT, r);
    md.handle = cd.handle;
    r = ioc(fd, DRM_IOCTL_MODE_MAP_DUMB, &md);
    check("MAP_DUMB", r == 0 && md.offset != 0 && (md.offset & 4095) == 0, r);
    mset(&f, 0, sizeof(f));
    f.width = mode.hdisplay; f.height = mode.vdisplay; f.pixel_format = DRM_FORMAT_XRGB8888;
    f.handles[0] = 777; f.pitches[0] = cd.pitch;
    r = ioc(fd, DRM_IOCTL_MODE_ADDFB2, &f);
    check("ADDFB2 bad handle ENOENT", r == -ENOENT, r);
    f.handles[0] = cd.handle; f.pixel_format = 0x20202020;
    r = ioc(fd, DRM_IOCTL_MODE_ADDFB2, &f);
    check("ADDFB2 bad format EINVAL", r == -EINVAL, r);
    f.pixel_format = DRM_FORMAT_XRGB8888; f.pitches[0] = 4;
    r = ioc(fd, DRM_IOCTL_MODE_ADDFB2, &f);
    check("ADDFB2 small pitch EINVAL", r == -EINVAL, r);
    f.pitches[0] = cd.pitch;
    r = ioc(fd, DRM_IOCTL_MODE_ADDFB2, &f);
    check("ADDFB2", r == 0 && f.fb_id != 0, r);
    {
        u32 id = f.fb_id;
        struct drm_mode_fb_cmd g;
        mset(&g, 0, sizeof(g));
        g.fb_id = id;
        r = ioc(fd, DRM_IOCTL_MODE_GETFB, &g);
        check("GETFB", r == 0 && g.width == mode.hdisplay && g.height == mode.vdisplay && g.pitch == cd.pitch && g.depth == 24 && g.bpp == 32, r);
        r = ioc(fd, DRM_IOCTL_MODE_RMFB, &id);
        check("RMFB", r == 0, r);
        r = ioc(fd, DRM_IOCTL_MODE_RMFB, &id);
        check("RMFB twice ENOENT", r == -ENOENT, r);
    }
    dd.handle = cd.handle;
    r = ioc(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    check("DESTROY_DUMB", r == 0, r);
    r = ioc(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    check("DESTROY_DUMB twice EINVAL", r == -EINVAL, r);

    fb1 = make_buffer(mode.hdisplay, mode.vdisplay, 0x00ff8000, &h1, &p1, &s1);
    fb2 = make_buffer(mode.hdisplay, mode.vdisplay, 0x000080ff, &h2, &p2, &s2);
    check("screen buffers", fb1 != 0 && fb2 != 0, fb1);

    fd2 = (int)sc(SYS_open, (i64)"/dev/dri/card0", O_RDWR, 0, 0);
    mset(&cr, 0, sizeof(cr));
    cr.crtc_id = crtc_id; cr.fb_id = fb1; cr.set_connectors_ptr = (u64)&conn_id; cr.count_connectors = 1;
    cr.mode = mode; cr.mode_valid = 1;
    r = ioc(fd2, DRM_IOCTL_MODE_SETCRTC, &cr);
    check("SETCRTC from second opener EACCES", r == -EACCES || r == -ENOENT, r);
    sc(SYS_close, fd2, 0, 0, 0);

    cr.crtc_id = 999;
    r = ioc(fd, DRM_IOCTL_MODE_SETCRTC, &cr);
    check("SETCRTC bad crtc ENOENT", r == -ENOENT, r);
    cr.crtc_id = crtc_id;
    r = ioc(fd, DRM_IOCTL_MODE_SETCRTC, &cr);
    check("SETCRTC", r == 0, r);
    mset(&cr, 0, sizeof(cr));
    cr.crtc_id = crtc_id;
    ioc(fd, DRM_IOCTL_MODE_GETCRTC, &cr);
    check("GETCRTC after set", cr.fb_id == fb1 && cr.mode_valid == 1 && cr.mode.hdisplay == mode.hdisplay, cr.fb_id);
    nap(300);
    out("L37 SCREEN ff8000\n");
    nap(1500);

    {
        struct drm_mode_crtc_page_flip pf;
        struct drm_event_vblank ev;
        mset(&pf, 0, sizeof(pf));
        pf.crtc_id = crtc_id; pf.fb_id = fb2; pf.flags = DRM_MODE_PAGE_FLIP_EVENT; pf.user_data = 0x1234;
        r = ioc(fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf);
        check("PAGE_FLIP", r == 0, r);
        r = ioc(fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf);
        check("second PAGE_FLIP before the first is done EBUSY", r == -16, r);
        check("flip event readable", poll1(fd, 1000) == POLLIN, 0);
        mset(&ev, 0, sizeof(ev));
        r = sc(SYS_read, fd, (i64)&ev, sizeof(ev), 0);
        check("flip event", r == sizeof(ev) && ev.base.type == DRM_EVENT_FLIP_COMPLETE && ev.base.length == sizeof(ev) &&
              ev.user_data == 0x1234 && ev.crtc_id == crtc_id, r);
        info("flip event sequence", ev.sequence);
        check("flip event time", ev.tv_sec > 0, ev.tv_sec);
        if (poll1(fd, 200) == POLLIN) { sc(SYS_read, fd, (i64)&ev, sizeof(ev), 0); info("second flip event", ev.base.type); }
        nap(300);
        out("L37 SCREEN 0080ff\n");
        nap(1500);
    }
    {
        struct drm_mode_fb_dirty_cmd dc;
        struct drm_clip_rect clip = { 0, 0, 16, 16 };
        mset(&dc, 0, sizeof(dc));
        dc.fb_id = fb2; dc.num_clips = 1; dc.clips_ptr = (u64)&clip;
        r = ioc(fd, DRM_IOCTL_MODE_DIRTYFB, &dc);
        check("DIRTYFB", r == 0, r);
    }
    {
        u32 id = fb2;
        r = ioc(fd, DRM_IOCTL_MODE_RMFB, &id);
        check("RMFB of the shown buffer", r == 0, r);
        mset(&cr, 0, sizeof(cr));
        cr.crtc_id = crtc_id;
        ioc(fd, DRM_IOCTL_MODE_GETCRTC, &cr);
        check("RMFB of the shown buffer turns the CRTC off", cr.fb_id == 0 && cr.mode_valid == 0, cr.fb_id);
        nap(1500);
        out("L37 SCREENNOT 0080ff\n");
        nap(1500);
    }
    {
        struct drm_event_vblank ev;
        r = sc(SYS_read, fd, (i64)&ev, sizeof(ev), 0);
        check("read with no event EAGAIN", r == -EAGAIN, r);
    }
}

static void sysfs(void)
{
    char text[256];
    i64 r = read_file("/sys/class/drm/card0/dev", text, sizeof(text));
    check("sys card0/dev", r > 0 && !mcmp(text, "226:0\n", 7), r);
    r = read_file("/sys/class/drm/card0/uevent", text, sizeof(text));
    out("L37 INFO card0 uevent "); { u64 i; for (i = 0; text[i]; i++) if (text[i] == '\n') text[i] = '|'; } out(text); out("\n");
    {
        u8 st[144];
        r = sc(SYS_fstat, fd, (i64)st, 0, 0);
        check("fstat 226:0 char", r == 0 && ((*(u32 *)(st + 24)) & 0170000) == 0020000 && *(u64 *)(st + 40) == ((226 << 8) | 0), r);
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
    fd = (int)sc(SYS_open, (i64)"/dev/dri/card0", O_RDWR | O_NONBLOCK, 0, 0);
    check("open /dev/dri/card0", fd >= 0, fd);
    if (fd >= 0)
    {
        basics();
        objects();
        sysfs();
        buffers();
        sc(SYS_close, fd, 0, 0, 0);
    }
    out("L37 DONE ");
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
