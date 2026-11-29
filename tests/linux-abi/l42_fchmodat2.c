/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l42_fchmodat2.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of fchmodat2 (452,
 *              Linux 6.6; musl's fchmodat with AT_SYMLINK_NOFOLLOW calls it
 *              first, apk uses that for setuid files), the /proc/self/fd
 *              chmod musl falls back to, and chown/fchown clearing the
 *              setuid bit of a regular file.
 *              Prints "L42 PASS/FAIL <name>" and "L42 DONE <failures>".
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o l42chmod.exe l42_fchmodat2.c
 */

typedef long i64;
typedef unsigned long u64;
typedef unsigned int u32;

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
#define SYS_write 1
#define SYS_open 2
#define SYS_close 3
#define SYS_stat 4
#define SYS_lstat 6
#define SYS_chmod 90
#define SYS_fchmod 91
#define SYS_chown 92
#define SYS_fchown 93
#define SYS_getuid 102
#define SYS_getgid 104
#define SYS_unlink 87
#define SYS_symlink 88
#define SYS_exit_group 231
#define SYS_fchmodat2 452
#define AT_FDCWD -100
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_EMPTY_PATH 0x1000
#define O_RDWR 2
#define O_CREAT 0100
#define O_PATH 010000000
#define EINVAL 22
#define EOPNOTSUPP 95

struct kstat { u64 dev, ino, nlink; u32 mode, uid, gid, pad; u64 rdev; i64 size, blksize, blocks; u64 t[6]; i64 unused[3]; };

static char line[256];
static u64 used;
static void out(const char *s)
{
    for (; *s; s++)
    {
        if (used < sizeof(line)) line[used++] = *s;
        if (*s == '\n') { sc(SYS_write, 1, (i64)line, (i64)used, 0); used = 0; }
    }
}
static void num(i64 v)
{
    char b[24];
    int i = 23, n = v < 0;
    u64 u = n ? (u64)-v : (u64)v;
    b[i] = 0;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (n) b[--i] = '-';
    out(b + i);
}
static int failures;
static void check(const char *name, int ok, i64 v)
{
    out(ok ? "L42 PASS " : "L42 FAIL ");
    out(name);
    if (!ok) { out(" "); num(v); failures++; }
    out("\n");
}
static i64 mode_of(const char *p)
{
    struct kstat st;
    if (sc(SYS_stat, (i64)p, (i64)&st, 0, 0) != 0) return -1;
    return st.mode & 07777;
}

__attribute__((used)) void start_c(void)
{
    const char *f = "/tmp/l42file", *l = "/tmp/l42link";
    char proc[32] = "/proc/self/fd/";
    i64 r, fd, pfd, uid = sc(SYS_getuid, 0, 0, 0, 0), gid = sc(SYS_getgid, 0, 0, 0, 0);
    int i;

    sc(SYS_unlink, (i64)f, 0, 0, 0);
    sc(SYS_unlink, (i64)l, 0, 0, 0);
    fd = sc(SYS_open, (i64)f, O_RDWR | O_CREAT, 0644, 0);
    check("create", fd >= 0, fd);
    r = sc(SYS_fchmodat2, AT_FDCWD, (i64)f, 04750, AT_SYMLINK_NOFOLLOW);
    check("fchmodat2 nofollow setuid", r == 0 && mode_of(f) == 04750, r == 0 ? mode_of(f) : r);
    r = sc(SYS_fchmodat2, AT_FDCWD, (i64)f, 0644, 0);
    check("fchmodat2 flags 0", r == 0 && mode_of(f) == 0644, r == 0 ? mode_of(f) : r);
    sc(SYS_symlink, (i64)"l42file", (i64)l, 0, 0);
    r = sc(SYS_fchmodat2, AT_FDCWD, (i64)l, 0600, AT_SYMLINK_NOFOLLOW);
    check("fchmodat2 nofollow on symlink EOPNOTSUPP", r == -EOPNOTSUPP, r);
    r = sc(SYS_fchmodat2, AT_FDCWD, (i64)l, 0600, 0);
    check("fchmodat2 through symlink", r == 0 && mode_of(f) == 0600, r == 0 ? mode_of(f) : r);
    r = sc(SYS_fchmodat2, AT_FDCWD, (i64)f, 0600, 0x2);
    check("fchmodat2 bad flag EINVAL", r == -EINVAL, r);
    pfd = sc(SYS_open, (i64)f, O_PATH, 0, 0);
    r = sc(SYS_fchmodat2, pfd, (i64)"", 0640, AT_EMPTY_PATH);
    check("fchmodat2 empty path", r == 0 && mode_of(f) == 0640, r == 0 ? mode_of(f) : r);
    r = sc(SYS_fchmodat2, AT_FDCWD, (i64)"", 0640, 0);
    check("fchmodat2 empty path without flag ENOENT", r == -2, r);
    for (i = 0; proc[i]; i++);
    if (pfd >= 10) proc[i++] = (char)('0' + pfd / 10);
    proc[i++] = (char)('0' + pfd % 10);
    proc[i] = 0;
    r = sc(SYS_chmod, (i64)proc, 04755, 0, 0);
    check("chmod /proc/self/fd/N (musl fallback)", r == 0 && mode_of(f) == 04755, r == 0 ? mode_of(f) : r);
    r = sc(SYS_chown, (i64)f, uid, gid, 0);
    check("chown clears setuid", r == 0 && mode_of(f) == 0755, r == 0 ? mode_of(f) : r);
    sc(SYS_fchmod, fd, 04755, 0, 0);
    r = sc(SYS_fchown, fd, uid, gid, 0);
    check("fchown clears setuid", r == 0 && mode_of(f) == 0755, r == 0 ? mode_of(f) : r);
    sc(SYS_fchmod, fd, 04755, 0, 0);
    r = sc(SYS_fchown, fd, -1, -1, 0);
    check("fchown -1 -1 clears setuid too", r == 0 && mode_of(f) == 0755, r == 0 ? mode_of(f) : r);
    sc(SYS_close, fd, 0, 0, 0);
    sc(SYS_close, pfd, 0, 0, 0);
    sc(SYS_unlink, (i64)l, 0, 0, 0);
    sc(SYS_unlink, (i64)f, 0, 0, 0);
    out("L42 DONE ");
    num(failures);
    out("\n");
    sc(SYS_exit_group, failures != 0, 0, 0, 0);
}

__asm__(".text\n.globl _start\n_start:\n xor %ebp,%ebp\n and $-16,%rsp\n call start_c\n hlt\n");
