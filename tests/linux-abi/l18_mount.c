/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l18_mount.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of mount namespaces
 *              (docs/design/linux-fs-breadth.md section 4): bind mounts of
 *              directories and files, MS_REC, tmpfs and proc instances,
 *              propagation flags, MS_MOVE, umount2 (EINVAL, EBUSY,
 *              MNT_DETACH), getcwd and ".." across mounts, unshare(CLONE_NEWNS)
 *              isolation, chroot with escape attempts, pivot_root,
 *              /proc/self/mountinfo inside and outside a chroot.
 *
 * Prints "L18 PASS <name>" or "L18 FAIL <name> <value>", then
 * "L18 DONE <failures>". Everything runs in a child that unshares its mount
 * namespace first, so the system's mounts are never changed.
 * Reference: the same binary on Linux 7.3 as a normal user, run as
 *     unshare -r -m -p -f ./l18mount.exe
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l18mount.exe l18_mount.c
 */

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

/* Linux x86-64 system call numbers (arch/x86/entry/syscalls/syscall_64.tbl) */
#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_stat        4
#define SYS_pipe        22
#define SYS_fork        57
#define SYS_wait4       61
#define SYS_getcwd      79
#define SYS_chdir       80
#define SYS_mkdir       83
#define SYS_rmdir       84
#define SYS_unlink      87
#define SYS_symlink     88
#define SYS_pivot_root  155
#define SYS_chroot      161
#define SYS_mount       165
#define SYS_umount2     166
#define SYS_unshare     272
#define SYS_exit_group  231

#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_TRUNC 01000

#define MS_BIND 0x1000
#define MS_MOVE 0x2000
#define MS_REC 0x4000
#define MS_PRIVATE 0x40000
#define MS_SLAVE 0x80000
#define MNT_DETACH 2
#define CLONE_NEWNS 0x20000

#define ENOENT 2
#define EFAULT 14
#define EBUSY 16
#define ENODEV 19
#define ENOTDIR 20
#define EINVAL 22

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sc(SYS_write, 1, (i64)s, (i64)slen(s), 0); }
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
    out(ok ? "L18 PASS " : "L18 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static int scmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a != *b;
}
static int contains(const char *hay, const char *needle)
{
    u64 n = slen(needle), i, j;
    for (i = 0; hay[i]; i++)
    {
        for (j = 0; j < n && hay[i + j] == needle[j]; j++) {}
        if (j == n) return 1;
    }
    return 0;
}
static void exit_now(int code) { sc(SYS_exit_group, code, 0, 0, 0); }
static int wait_code(i64 pid)
{
    int status = 0;
    if (sc6(SYS_wait4, pid, (i64)&status, 0, 0, 0, 0) < 0) return -1;
    return (status & 0x7f) ? 1000 + (status & 0x7f) : (status >> 8) & 0xff;
}
static i64 put(const char *path, const char *data)
{
    i64 fd = sc(SYS_open, (i64)path, O_WRONLY | O_CREAT | O_TRUNC, 0644, 0);
    if (fd < 0) return fd;
    sc(SYS_write, fd, (i64)data, (i64)slen(data), 0);
    sc(SYS_close, fd, 0, 0, 0);
    return 0;
}
static i64 get(const char *path, char *buf, i64 size)
{
    i64 fd = sc(SYS_open, (i64)path, O_RDONLY, 0, 0), n = 0, r;
    if (fd < 0) return fd;
    while (n < size - 1 && (r = sc(SYS_read, fd, (i64)buf + n, size - 1 - n, 0)) > 0) n += r;
    sc(SYS_close, fd, 0, 0, 0);
    buf[n] = 0;
    return n;
}
static i64 ino(const char *path)
{
    u64 st[18];
    i64 r = sc(SYS_stat, (i64)path, (i64)st, 0, 0);
    return r < 0 ? r : (i64)st[1];
}
static i64 mode(const char *path)
{
    u64 st[18];
    i64 r = sc(SYS_stat, (i64)path, (i64)st, 0, 0);
    return r < 0 ? r : (i64)(u32)st[3];
}
static int cwd_is(const char *want)
{
    char buf[256];
    i64 r = sc(SYS_getcwd, (i64)buf, sizeof(buf), 0, 0);
    return r == (i64)slen(want) + 1 && !scmp(buf, want);
}
static i64 mnt(const char *src, const char *dst, const char *type, u64 flags, const char *data)
{
    return sc6(SYS_mount, (i64)src, (i64)dst, (i64)type, (i64)flags, (i64)data, 0);
}

static char text[16384];

static void setup(void)
{
    sc(SYS_mkdir, (i64)"/tmp/l18", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l18/src", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l18/dst", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l18/m", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l18/t", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l18/p", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l18/root", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l18/root/etc", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l18/root/mnt", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l18/root/proc", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l18/pr", 0755, 0, 0);
    sc(SYS_mkdir, (i64)"/tmp/l18/pr/old", 0755, 0, 0);
    put("/tmp/l18/src/f", "hello");
    put("/tmp/l18/file1", "one");
    put("/tmp/l18/file2", "two");
    put("/tmp/l18/root/etc/x", "inside");
    sc(SYS_unlink, (i64)"/tmp/l18/root/etc/link", 0, 0, 0);
    sc(SYS_symlink, (i64)"/etc/x", (i64)"/tmp/l18/root/etc/link", 0, 0);
}

static void bind_test(void)
{
    char buf[64];
    i64 r;

    r = mnt("/tmp/l18/src", "/tmp/l18/dst", 0, MS_BIND, 0);
    check("bind directory", r == 0 && get("/tmp/l18/dst/f", buf, sizeof(buf)) == 5 && !scmp(buf, "hello"), r);
    put("/tmp/l18/dst/g", "via bind");
    check("write through bind", get("/tmp/l18/src/g", buf, sizeof(buf)) == 8, 0);
    check("bind same inode", ino("/tmp/l18/dst") == ino("/tmp/l18/src"), ino("/tmp/l18/dst"));
    get("/proc/self/mountinfo", text, sizeof(text));
    check("mountinfo lists bind", contains(text, " /tmp/l18/dst "), 0);
    get("/proc/self/mounts", text, sizeof(text));
    check("mounts lists bind", contains(text, " /tmp/l18/dst "), 0);
    sc(SYS_chdir, (i64)"/tmp/l18/dst", 0, 0, 0);
    check("getcwd in bind", cwd_is("/tmp/l18/dst"), 0);
    sc(SYS_chdir, (i64)"..", 0, 0, 0);
    check("dotdot leaves the bind", cwd_is("/tmp/l18"), 0);
    check("path dotdot across bind", ino("/tmp/l18/dst/../file1") == ino("/tmp/l18/file1"), 0);
    sc(SYS_chdir, (i64)"/", 0, 0, 0);

    r = mnt("/tmp/l18/src", "/tmp/l18/dst/sub", 0, MS_BIND, 0);
    check("bind onto missing target", r == -ENOENT, r);
    sc(SYS_mkdir, (i64)"/tmp/l18/src/sub", 0755, 0, 0);
    r = mnt("/tmp/l18/file1", "/tmp/l18/dst/sub", 0, MS_BIND, 0);
    check("bind file onto directory", r == -ENOTDIR, r);
    r = mnt("/tmp/l18/file1", "/tmp/l18/dst/sub", 0, MS_BIND, 0);
    r = mnt("/tmp/l18/src", "/tmp/l18/dst/sub", 0, MS_BIND, 0);
    check("bind inside a bind", r == 0, r);
    r = sc(SYS_umount2, (i64)"/tmp/l18/dst", 0, 0, 0);
    check("umount busy", r == -EBUSY, r);
    r = sc(SYS_umount2, (i64)"/tmp/l18/dst", MNT_DETACH, 0, 0);
    check("umount MNT_DETACH", r == 0 && get("/tmp/l18/dst/f", buf, sizeof(buf)) == -ENOENT, r);
    sc(SYS_rmdir, (i64)"/tmp/l18/src/sub", 0, 0, 0);
    r = sc(SYS_umount2, (i64)"/tmp/l18/dst", 0, 0, 0);
    check("umount not a mount", r == -EINVAL, r);
    r = sc(SYS_umount2, (i64)"/tmp/l18/dst", 0x100, 0, 0);
    check("umount2 bad flags", r == -EINVAL, r);

    r = mnt("/tmp/l18/file1", "/tmp/l18/file2", 0, MS_BIND, 0);
    check("bind file", r == 0 && get("/tmp/l18/file2", buf, sizeof(buf)) == 3 && !scmp(buf, "one"), r);
    r = sc(SYS_umount2, (i64)"/tmp/l18/file2", 0, 0, 0);
    check("umount file bind", r == 0 && get("/tmp/l18/file2", buf, sizeof(buf)) == 3 && !scmp(buf, "two"), r);
    r = mnt("/tmp/l18/src", "/tmp/l18/file2", 0, MS_BIND, 0);
    check("bind directory onto file", r == -ENOTDIR, r);
}

static void fs_test(void)
{
    char buf[64];
    i64 r;

    r = mnt("tmpfs", "/tmp/l18/t", "tmpfs", 0, "mode=700");
    check("tmpfs mount", r == 0 && mode("/tmp/l18/t") == 040700, mode("/tmp/l18/t"));
    put("/tmp/l18/t/new", "x");
    check("tmpfs is empty and writable", get("/tmp/l18/t/new", buf, sizeof(buf)) == 1 &&
          get("/tmp/l18/t/../src/f", buf, sizeof(buf)) == 5, 0);
    get("/proc/self/mountinfo", text, sizeof(text));
    check("mountinfo tmpfs type", contains(text, " /tmp/l18/t ") && contains(text, "- tmpfs tmpfs "), 0);
    r = sc(SYS_umount2, (i64)"/tmp/l18/t", 0, 0, 0);
    check("tmpfs gone after umount", r == 0 && get("/tmp/l18/t/new", buf, sizeof(buf)) == -ENOENT, r);
    r = mnt("tmpfs", "/tmp/l18/t", "tmpfs", 0, "bogus=1");
    check("tmpfs bad option", r == -EINVAL, r);
    r = mnt("none", "/tmp/l18/t", "nosuchfs", 0, 0);
    check("unknown filesystem type", r == -ENODEV, r);
    r = mnt("none", 0, "tmpfs", 0, 0);
    check("mount NULL target", r == -EFAULT, r);
    r = mnt("tmpfs", "/tmp/l18/missing", "tmpfs", 0, 0);
    check("mount missing target", r == -ENOENT, r);

    r = mnt("proc", "/tmp/l18/p", "proc", 0, 0);
    check("proc mount", r == 0 && get("/tmp/l18/p/self/status", text, sizeof(text)) > 0 &&
          contains(text, "Name:"), r);
    sc(SYS_umount2, (i64)"/tmp/l18/p", 0, 0, 0);

    r = mnt("none", "/", 0, MS_REC | MS_PRIVATE, 0);
    check("MS_PRIVATE|MS_REC on /", r == 0, r);
    r = mnt("none", "/tmp/l18/src", 0, MS_PRIVATE, 0);
    check("propagation on a non-mount", r == -EINVAL, r);
    r = mnt("none", "/", 0, MS_PRIVATE | MS_SLAVE, 0);
    check("two propagation flags", r == -EINVAL, r);

    mnt("/tmp/l18/src", "/tmp/l18/dst", 0, MS_BIND, 0);
    r = mnt("/tmp/l18/dst", "/tmp/l18/m", 0, MS_MOVE, 0);
    check("MS_MOVE", r == 0 && get("/tmp/l18/m/f", buf, sizeof(buf)) == 5 &&
          get("/tmp/l18/dst/f", buf, sizeof(buf)) == -ENOENT, r);
    sc(SYS_umount2, (i64)"/tmp/l18/m", 0, 0, 0);
}

static void namespace_test(void)
{
    char buf[64], c = 0;
    int p1[2], p2[2];
    i64 pid, r;

    mnt("/tmp/l18/src", "/tmp/l18/m", 0, MS_BIND, 0);
    sc(SYS_pipe, (i64)p1, 0, 0, 0);
    sc(SYS_pipe, (i64)p2, 0, 0, 0);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        int bad = 0;
        if (sc(SYS_unshare, CLONE_NEWNS, 0, 0, 0) != 0) bad |= 1;
        if (get("/tmp/l18/m/f", buf, sizeof(buf)) != 5) bad |= 2;
        if (mnt("/tmp/l18/src", "/tmp/l18/dst", 0, MS_BIND, 0) != 0) bad |= 4;
        if (sc(SYS_umount2, (i64)"/tmp/l18/m", 0, 0, 0) != 0) bad |= 8;
        sc(SYS_write, p1[1], (i64)"x", 1, 0);
        sc(SYS_read, p2[0], (i64)&c, 1, 0);
        exit_now(bad);
    }
    sc(SYS_read, p1[0], (i64)&c, 1, 0);
    check("child namespace mount not seen", get("/tmp/l18/dst/f", buf, sizeof(buf)) == -ENOENT, 0);
    check("child namespace umount not seen", get("/tmp/l18/m/f", buf, sizeof(buf)) == 5, 0);
    sc(SYS_write, p2[1], (i64)"x", 1, 0);
    r = wait_code(pid);
    check("unshare(CLONE_NEWNS) child", r == 0, r);
    sc(SYS_umount2, (i64)"/tmp/l18/m", 0, 0, 0);
}

static void chroot_test(void)
{
    i64 pid, r;

    mnt("/tmp/l18/src", "/tmp/l18/root/mnt", 0, MS_BIND, 0);
    mnt("/proc", "/tmp/l18/root/proc", 0, MS_BIND | MS_REC, 0);
    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        char buf[256];
        int bad = 0;

        sc(SYS_chdir, (i64)"/tmp", 0, 0, 0);
        if (sc(SYS_chroot, (i64)"/tmp/l18/root", 0, 0, 0) != 0) bad |= 1;
        r = sc(SYS_getcwd, (i64)buf, sizeof(buf), 0, 0);
        if (r <= 0 || !contains(buf, "(unreachable)")) bad |= 2;
        sc(SYS_chdir, (i64)"/", 0, 0, 0);
        if (!cwd_is("/")) bad |= 4;
        if (get("/etc/x", buf, sizeof(buf)) != 6) bad |= 8;
        if (get("/../../etc/x", buf, sizeof(buf)) != 6) bad |= 16;
        if (ino("/..") != ino("/")) bad |= 32;
        if (get("/etc/link", buf, sizeof(buf)) != 6) bad |= 64;
        if (get("/mnt/f", buf, sizeof(buf)) != 5) bad |= 128;
        sc(SYS_chdir, (i64)"/mnt", 0, 0, 0);
        if (!cwd_is("/mnt")) bad |= 256;
        sc(SYS_chdir, (i64)"..", 0, 0, 0);
        if (!cwd_is("/")) bad |= 512;
        sc(SYS_chdir, (i64)"..", 0, 0, 0);
        if (!cwd_is("/")) bad |= 1024;
        if (get("/tmp/l18/src/f", buf, sizeof(buf)) != -ENOENT) bad |= 2048;
        if (get("/proc/self/mountinfo", text, sizeof(text)) <= 0 ||
            !contains(text, " /mnt ") || contains(text, " /tmp/l18/root/mnt ")) bad |= 4096;
        if (sc(SYS_chroot, (i64)"/etc/x", 0, 0, 0) != -ENOTDIR) bad |= 8192;
        exit_now(bad > 255 ? 200 + (bad >> 8 & 0x3f) : bad);
    }
    r = wait_code(pid);
    check("chroot (paths, dotdot, symlink, bind, mountinfo)", r == 0, r);
    sc(SYS_umount2, (i64)"/tmp/l18/root/proc", MNT_DETACH, 0, 0);
    sc(SYS_umount2, (i64)"/tmp/l18/root/mnt", 0, 0, 0);
}

static void pivot_test(void)
{
    i64 pid, r;

    pid = sc(SYS_fork, 0, 0, 0, 0);
    if (pid == 0)
    {
        char buf[64];
        int bad = 0;

        if (sc(SYS_unshare, CLONE_NEWNS, 0, 0, 0) != 0) bad |= 1;
        mnt("none", "/", 0, MS_REC | MS_PRIVATE, 0);
        put("/tmp/l18/pr/inpr", "pr");
        if (mnt("/tmp/l18/pr", "/tmp/l18/pr", 0, MS_BIND, 0) != 0) bad |= 2;
        sc(SYS_chdir, (i64)"/tmp/l18/pr", 0, 0, 0);
        r = sc(SYS_pivot_root, (i64)".", (i64)"old", 0, 0);
        if (r != 0) bad |= 4;
        sc(SYS_chdir, (i64)"/", 0, 0, 0);
        if (get("/inpr", buf, sizeof(buf)) != 2) bad |= 8;
        if (get("/old/tmp/l18/src/f", buf, sizeof(buf)) != 5) bad |= 16;
        if (sc(SYS_umount2, (i64)"/old", MNT_DETACH, 0, 0) != 0) bad |= 32;
        if (get("/old/tmp/l18/src/f", buf, sizeof(buf)) != -ENOENT) bad |= 64;
        exit_now(bad);
    }
    r = wait_code(pid);
    check("pivot_root", r == 0, r);
}

static void body(void)
{
    i64 r = sc(SYS_unshare, CLONE_NEWNS, 0, 0, 0);
    check("unshare(CLONE_NEWNS)", r == 0, r);
    if (r != 0) return;
    mnt("none", "/", 0, MS_REC | MS_PRIVATE, 0);
    setup();
    bind_test();
    fs_test();
    namespace_test();
    chroot_test();
    pivot_test();
}

static int main_c(void)
{
    i64 pid = sc(SYS_fork, 0, 0, 0, 0);
    int code;

    if (pid == 0)
    {
        body();
        exit_now(failures);
    }
    code = wait_code(pid);
    out("L18 DONE ");
    out_num(code);
    out("\n");
    return code;
}

__attribute__((used)) static void start_c(void) { sc(SYS_exit_group, main_c(), 0, 0, 0); }

__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xor %ebp, %ebp\n"
        "    and $-16, %rsp\n"
        "    call start_c\n"
        "    hlt\n");
