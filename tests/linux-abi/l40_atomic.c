/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l40_atomic.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of atomic
 *              modesetting on /dev/dri/card0 (docs/design/linux-drm.md
 *              step 3): DRM_CLIENT_CAP_ATOMIC, the atomic properties of the
 *              plane, CRTC and connector, DRM_IOCTL_MODE_ATOMIC commits
 *              (mode set, test only, non-blocking page flip with an event,
 *              disable) and their error rules.
 *
 * Prints "L40 PASS/FAIL/INFO" lines, "L40 SCREEN rrggbb" while a buffer
 * of that colour should be on the screen and "L40 SCREENNOT rrggbb" after,
 * then "L40 DONE <failures>". The same binary is the reference on Linux
 * 7.3 with simpledrm: tests/display/run.sh --test l40_atomic.
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l40atomic.exe l40_atomic.c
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
#define EBUSY       16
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
    out(ok ? "L40 PASS " : "L40 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static void info(const char *what, i64 v) { out("L40 INFO "); out(what); out(" "); out_num(v); out("\n"); }
static void info_s(const char *what, const char *s) { out("L40 INFO "); out(what); out(" "); out(s); out("\n"); }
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
        out("L40 INFO prop "); out(what); out(" "); out(gp.name); out(" flags "); out_hex(gp.flags);
        out(" value "); out_num((i64)vals[i]); out(" values "); out_num(gp.count_values);
        out(" enums "); out_num(gp.count_enum_blobs); out("\n");
    }
}

static u32 find_prop(u32 id, u32 type, const char *name, u64 *value)
{
    u32 ids[40];
    u64 vals[40];
    struct drm_mode_obj_get_properties p;
    u32 i;

    mset(&p, 0, sizeof(p));
    p.obj_id = id; p.obj_type = type;
    p.count_props = 40; p.props_ptr = (u64)ids; p.prop_values_ptr = (u64)vals;
    if (ioc(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &p) != 0) return 0;
    for (i = 0; i < p.count_props && i < 40; i++)
    {
        struct drm_mode_get_property gp;
        u64 n = 0;
        mset(&gp, 0, sizeof(gp));
        gp.prop_id = ids[i];
        ioc(fd, DRM_IOCTL_MODE_GETPROPERTY, &gp);
        while (name[n] && gp.name[n] == name[n]) n++;
        if (name[n] == 0 && gp.name[n] == 0)
        {
            if (value) *value = vals[i];
            return ids[i];
        }
    }
    return 0;
}

struct commit
{
    u32 objs[4], counts[4], props[24];
    u64 values[24];
    u32 nobj, nprop;
};

static void add(struct commit *c, u32 obj, u32 prop, u64 value)
{
    if (c->nobj == 0 || c->objs[c->nobj - 1] != obj)
    {
        c->objs[c->nobj] = obj;
        c->counts[c->nobj] = 0;
        c->nobj++;
    }
    c->counts[c->nobj - 1]++;
    c->props[c->nprop] = prop;
    c->values[c->nprop] = value;
    c->nprop++;
}

static i64 commit(struct commit *c, u32 flags, u64 user_data)
{
    struct drm_mode_atomic a;
    mset(&a, 0, sizeof(a));
    a.flags = flags;
    a.count_objs = c->nobj;
    a.objs_ptr = (u64)c->objs;
    a.count_props_ptr = (u64)c->counts;
    a.props_ptr = (u64)c->props;
    a.prop_values_ptr = (u64)c->values;
    a.user_data = user_data;
    return ioc(fd, DRM_IOCTL_MODE_ATOMIC, &a);
}

static u32 p_fb, p_crtc, p_sx, p_sy, p_sw, p_sh, p_cx, p_cy, p_cw, p_ch, c_active, c_mode, k_crtc;
static u32 width, height;

static void plane_props(struct commit *c, u32 fb, u32 w, u32 h)
{
    add(c, plane_id, p_fb, fb);
    add(c, plane_id, p_crtc, fb ? crtc_id : 0);
    add(c, plane_id, p_sx, 0);
    add(c, plane_id, p_sy, 0);
    add(c, plane_id, p_sw, (u64)w << 16);
    add(c, plane_id, p_sh, (u64)h << 16);
    add(c, plane_id, p_cx, 0);
    add(c, plane_id, p_cy, 0);
    add(c, plane_id, p_cw, w);
    add(c, plane_id, p_ch, h);
}

static u32 make_fb(u32 color, u32 w, u32 h)
{
    struct drm_mode_create_dumb cd;
    struct drm_mode_map_dumb md;
    struct drm_mode_fb_cmd2 f;
    u32 *pix;
    u64 i;
    i64 r;

    mset(&cd, 0, sizeof(cd));
    cd.width = w; cd.height = h; cd.bpp = 32;
    r = ioc(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd);
    if (r != 0) { info("create dumb", r); return 0; }
    mset(&md, 0, sizeof(md));
    md.handle = cd.handle;
    ioc(fd, DRM_IOCTL_MODE_MAP_DUMB, &md);
    pix = (u32 *)sc6(SYS_mmap, 0, (i64)cd.size, PROT_RW, MAP_SHARED, fd, (i64)md.offset);
    if ((i64)pix < 0 && (i64)pix > -4096) return 0;
    for (i = 0; i < cd.size / 4; i++) pix[i] = color;
    sc(SYS_munmap, (i64)pix, (i64)cd.size, 0, 0);
    mset(&f, 0, sizeof(f));
    f.width = w; f.height = h; f.pixel_format = DRM_FORMAT_XRGB8888;
    f.handles[0] = cd.handle; f.pitches[0] = cd.pitch;
    r = ioc(fd, DRM_IOCTL_MODE_ADDFB2, &f);
    if (r != 0) { info("addfb2", r); return 0; }
    return f.fb_id;
}

static void setup(void)
{
    struct drm_mode_card_res res;
    u32 crtcs[4], conns[4], encs[4];
    struct drm_mode_get_connector gc;
    struct drm_mode_modeinfo modes[8];
    struct drm_mode_get_plane_res pr;
    u32 planes[8];

    mset(&res, 0, sizeof(res));
    res.count_crtcs = 1; res.count_connectors = 1; res.count_encoders = 1;
    res.crtc_id_ptr = (u64)crtcs; res.connector_id_ptr = (u64)conns; res.encoder_id_ptr = (u64)encs;
    ioc(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);
    crtc_id = crtcs[0]; conn_id = conns[0]; enc_id = encs[0];
    mset(&gc, 0, sizeof(gc));
    gc.connector_id = conn_id; gc.count_modes = 8; gc.modes_ptr = (u64)modes;
    ioc(fd, DRM_IOCTL_MODE_GETCONNECTOR, &gc);
    mode = modes[0];
    width = mode.hdisplay; height = mode.vdisplay;
    {
        struct drm_set_client_cap cc = { DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1 };
        ioc(fd, DRM_IOCTL_SET_CLIENT_CAP, &cc);
    }
    mset(&pr, 0, sizeof(pr));
    pr.count_planes = 8; pr.plane_id_ptr = (u64)planes;
    ioc(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr);
    plane_id = planes[0];
    info("width", width);
    info("height", height);
    info("plane id", plane_id);
}

static void atomic(void)
{
    struct drm_set_client_cap cc;
    struct drm_mode_create_blob blob;
    struct drm_mode_crtc cr;
    struct commit c;
    u32 fb1, fb2, fb_small, mode_blob;
    u64 v;
    i64 r;
    u8 ev[64];

    mset(&c, 0, sizeof(c));
    r = commit(&c, 0, 0);
    check("ATOMIC before client cap EINVAL", r == -EINVAL, r);
    print_props("plane-legacy", plane_id, DRM_MODE_OBJECT_PLANE);

    cc.capability = DRM_CLIENT_CAP_ATOMIC; cc.value = 3;
    r = ioc(fd, DRM_IOCTL_SET_CLIENT_CAP, &cc);
    check("client cap atomic 3 EINVAL", r == -EINVAL, r);
    cc.value = 1;
    r = ioc(fd, DRM_IOCTL_SET_CLIENT_CAP, &cc);
    check("client cap atomic", r == 0, r);
    print_props("plane", plane_id, DRM_MODE_OBJECT_PLANE);
    print_props("crtc", crtc_id, DRM_MODE_OBJECT_CRTC);
    print_props("connector", conn_id, DRM_MODE_OBJECT_CONNECTOR);

    p_fb = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "FB_ID", 0);
    p_crtc = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_ID", 0);
    p_sx = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_X", 0);
    p_sy = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_Y", 0);
    p_sw = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_W", 0);
    p_sh = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_H", 0);
    p_cx = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_X", 0);
    p_cy = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_Y", 0);
    p_cw = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_W", 0);
    p_ch = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_H", 0);
    c_active = find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "ACTIVE", &v);
    check("crtc ACTIVE 0 at start", c_active != 0 && v == 0, v);
    c_mode = find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "MODE_ID", &v);
    check("crtc MODE_ID 0 at start", c_mode != 0 && v == 0, v);
    k_crtc = find_prop(conn_id, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", &v);
    check("connector CRTC_ID 0 at start", k_crtc != 0 && v == 0, v);
    check("plane props found", p_fb && p_crtc && p_sx && p_sy && p_sw && p_sh && p_cx && p_cy && p_cw && p_ch, 0);

    fb1 = make_fb(0x00ff8000, width, height);
    fb2 = make_fb(0x000080ff, width, height);
    fb_small = make_fb(0x0000ff00, 64, 64);
    check("framebuffers", fb1 && fb2, 0);
    check("64x64 framebuffer refused", fb_small == 0, fb_small);
    mset(&blob, 0, sizeof(blob));
    blob.data = (u64)&mode; blob.length = sizeof(mode);
    r = ioc(fd, DRM_IOCTL_MODE_CREATEPROPBLOB, &blob);
    check("mode blob", r == 0 && blob.blob_id != 0, r);
    mode_blob = blob.blob_id;

    /* errors */
    mset(&c, 0, sizeof(c));
    add(&c, crtc_id, c_active, 1);
    add(&c, crtc_id, c_mode, mode_blob);
    r = commit(&c, 0, 0);
    check("modeset without ALLOW_MODESET EINVAL", r == -EINVAL, r);
    r = commit(&c, 0x8000, 0);
    check("unknown flag EINVAL", r == -EINVAL, r);
    r = commit(&c, DRM_MODE_PAGE_FLIP_ASYNC | DRM_MODE_ATOMIC_ALLOW_MODESET, 0);
    check("async flag with modeset EINVAL", r == -EINVAL, r);
    mset(&c, 0, sizeof(c));
    add(&c, 999, c_active, 1);
    r = commit(&c, DRM_MODE_ATOMIC_ALLOW_MODESET, 0);
    check("unknown object ENOENT", r == -ENOENT, r);
    mset(&c, 0, sizeof(c));
    add(&c, crtc_id, p_fb, fb1);
    r = commit(&c, DRM_MODE_ATOMIC_ALLOW_MODESET, 0);
    check("property of another object ENOENT", r == -ENOENT, r);
    mset(&c, 0, sizeof(c));
    add(&c, crtc_id, c_mode, 12345);
    r = commit(&c, DRM_MODE_ATOMIC_ALLOW_MODESET, 0);
    check("MODE_ID unknown blob EINVAL", r == -EINVAL, r);
    mset(&c, 0, sizeof(c));
    add(&c, plane_id, p_fb, 9999);
    r = commit(&c, DRM_MODE_ATOMIC_ALLOW_MODESET, 0);
    check("FB_ID unknown EINVAL", r == -EINVAL, r);
    mset(&c, 0, sizeof(c));
    add(&c, plane_id, p_fb, fb1);
    r = commit(&c, DRM_MODE_PAGE_FLIP_EVENT, 0);
    check("flip event with crtc off EINVAL", r == -EINVAL, r);
    mset(&c, 0, sizeof(c));
    add(&c, conn_id, k_crtc, crtc_id);
    add(&c, crtc_id, c_active, 1);
    add(&c, crtc_id, c_mode, mode_blob);
    plane_props(&c, fb1, 64, 64);
    r = commit(&c, DRM_MODE_ATOMIC_ALLOW_MODESET | DRM_MODE_ATOMIC_TEST_ONLY, 0);
    check("plane smaller than mode EINVAL", r == -EINVAL, r);
    mset(&c, 0, sizeof(c));
    add(&c, conn_id, k_crtc, crtc_id);
    add(&c, crtc_id, c_active, 1);
    add(&c, crtc_id, c_mode, mode_blob);
    plane_props(&c, fb1, width, height);
    r = commit(&c, DRM_MODE_ATOMIC_ALLOW_MODESET | DRM_MODE_ATOMIC_TEST_ONLY, 0);
    check("full modeset test only", r == 0, r);
    find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "ACTIVE", &v);
    check("test only changes nothing", v == 0, v);
    {
        struct drm_mode_atomic a;
        mset(&a, 0, sizeof(a));
        a.flags = DRM_MODE_ATOMIC_ALLOW_MODESET; a.count_objs = 1; a.objs_ptr = 8;
        a.count_props_ptr = (u64)c.counts; a.props_ptr = (u64)c.props; a.prop_values_ptr = (u64)c.values;
        r = ioc(fd, DRM_IOCTL_MODE_ATOMIC, &a);
        check("bad objs pointer EFAULT", r == -EFAULT, r);
    }

    {
        int other = (int)sc(SYS_open, (i64)"/dev/dri/card0", O_RDWR | O_NONBLOCK, 0, 0);
        int keep = fd;
        struct drm_set_client_cap ac = { DRM_CLIENT_CAP_ATOMIC, 1 };
        ioc(other, DRM_IOCTL_SET_CLIENT_CAP, &ac);
        fd = other;
        r = commit(&c, DRM_MODE_ATOMIC_ALLOW_MODESET | DRM_MODE_ATOMIC_TEST_ONLY, 0);
        fd = keep;
        sc(SYS_close, other, 0, 0, 0);
        check("not master EACCES", r == -EACCES, r);
    }

    /* mode set */
    r = commit(&c, DRM_MODE_ATOMIC_ALLOW_MODESET, 0);
    check("atomic mode set", r == 0, r);
    mset(&cr, 0, sizeof(cr));
    cr.crtc_id = crtc_id;
    ioc(fd, DRM_IOCTL_MODE_GETCRTC, &cr);
    check("GETCRTC after atomic", cr.fb_id == fb1 && cr.mode_valid == 1, cr.fb_id);
    find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "ACTIVE", &v);
    check("ACTIVE now 1", v == 1, v);
    find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "MODE_ID", &v);
    check("MODE_ID now a blob", v != 0, v);
    find_prop(conn_id, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", &v);
    check("connector CRTC_ID now crtc", v == crtc_id, v);
    find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "FB_ID", &v);
    check("plane FB_ID now fb1", v == fb1, v);
    out("L40 SCREEN ff8000\n");
    nap(3000);

    /* page flip */
    mset(&c, 0, sizeof(c));
    add(&c, plane_id, p_fb, fb2);
    r = commit(&c, DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT, 0x1234);
    check("atomic flip nonblock event", r == 0, r);
    r = commit(&c, DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT, 0x5678);
    check("second flip at once EBUSY", r == -EBUSY, r);
    nap(200);
    r = poll1(fd, 1000);
    check("flip event readable", r == POLLIN, r);
    mset(ev, 0, sizeof(ev));
    r = sc(SYS_read, fd, (i64)ev, sizeof(ev), 0);
    check("flip event", r >= 32 && ((struct drm_event *)ev)->type == DRM_EVENT_FLIP_COMPLETE &&
          ((struct drm_event_vblank *)ev)->user_data == 0x1234, r);
    check("flip event crtc", r >= 32 && ((struct drm_event_vblank *)ev)->crtc_id == crtc_id, ((struct drm_event_vblank *)ev)->crtc_id);
    while (sc(SYS_read, fd, (i64)ev, sizeof(ev), 0) > 0);
    find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "FB_ID", &v);
    check("plane FB_ID now fb2", v == fb2, v);
    out("L40 SCREEN 0080ff\n");
    nap(3000);

    mset(&c, 0, sizeof(c));
    add(&c, plane_id, p_fb, fb1);
    r = commit(&c, 0, 0);
    check("blocking flip", r == 0, r);
    r = poll1(fd, 300);
    check("blocking flip no event", r == 0, r);
    mset(&c, 0, sizeof(c));
    add(&c, crtc_id, c_active, 0);
    r = commit(&c, 0, 0);
    check("ACTIVE 0 without ALLOW_MODESET EINVAL", r == -EINVAL, r);
    mset(&c, 0, sizeof(c));
    add(&c, plane_id, p_fb, 0);
    add(&c, plane_id, p_crtc, 0);
    r = commit(&c, 0, 0);
    check("plane off with crtc on EINVAL", r == -EINVAL, r);

    /* disable */
    mset(&c, 0, sizeof(c));
    add(&c, conn_id, k_crtc, 0);
    add(&c, crtc_id, c_active, 0);
    add(&c, crtc_id, c_mode, 0);
    add(&c, plane_id, p_fb, 0);
    add(&c, plane_id, p_crtc, 0);
    r = commit(&c, DRM_MODE_ATOMIC_ALLOW_MODESET, 0);
    check("atomic disable", r == 0, r);
    mset(&cr, 0, sizeof(cr));
    cr.crtc_id = crtc_id;
    ioc(fd, DRM_IOCTL_MODE_GETCRTC, &cr);
    check("GETCRTC after disable", cr.fb_id == 0 && cr.mode_valid == 0, cr.fb_id);
    nap(500);
    out("L40 SCREENNOT 0080ff\n");
    nap(3000);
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
        setup();
        atomic();
        sc(SYS_close, fd, 0, 0, 0);
    }
    out("L40 DONE ");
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
