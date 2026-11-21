/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l34_creds.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of credentials,
 *              run as root: getresuid/getresgid, setuid, setreuid,
 *              setresuid, setfsuid and the gid forms with and without
 *              CAP_SETUID/CAP_SETGID, saved-id rules, supplementary groups
 *              (sorted, EINVAL, EPERM), capability changes on uid changes
 *              (leaving uid 0, PR_SET_KEEPCAPS, back to effective 0,
 *              filesystem uid), and the Uid/Gid/Groups lines of
 *              /proc/self/status.
 *
 * Reference: Linux 7.3 as root of a user namespace with ids 0-65536 mapped:
 *     unshare --map-root-user --map-auto ./l34creds.exe
 * Prints "L34 PASS <name>" or "L34 FAIL <name> <value>", then "L34 DONE <n>".
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;

static i64 sc(i64 n, i64 a, i64 b, i64 c)
{
    i64 ret;
    register i64 r10 __asm__("r10") = 0;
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
#define SYS_fork        57
#define SYS_exit        60
#define SYS_wait4       61
#define SYS_getuid      102
#define SYS_getgid      104
#define SYS_setuid      105
#define SYS_setgid      106
#define SYS_geteuid     107
#define SYS_setreuid    113
#define SYS_getgroups   115
#define SYS_setgroups   116
#define SYS_setresuid   117
#define SYS_getresuid   118
#define SYS_setresgid   119
#define SYS_getresgid   120
#define SYS_setfsuid    122
#define SYS_setfsgid    123
#define SYS_capget      125
#define SYS_capset      126
#define SYS_prctl       157
#define SYS_exit_group  231
#define PR_GET_KEEPCAPS 7
#define PR_SET_KEEPCAPS 8
#define NO_ID           (-1L)

static char line[256];
static unsigned long line_len;
static void out(const char *s)
{
    while (*s)
    {
        if (line_len < sizeof(line) - 1) line[line_len++] = *s;
        if (*s++ == '\n') { sc(SYS_write, 1, (i64)line, (i64)line_len); line_len = 0; }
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
    out(ok ? "L34 PASS " : "L34 FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}
static int has(const char *text, const char *word)
{
    int i, j;
    for (i = 0; text[i]; i++)
    {
        for (j = 0; word[j] && text[i + j] == word[j]; j++) ;
        if (!word[j]) return 1;
    }
    return 0;
}

/* effective in caps[0], permitted in caps[1] */
static void caps(u64 *e, u64 *p)
{
    u32 head[2] = { 0x20080522, 0 }, d[6];
    sc(SYS_capget, (i64)head, (i64)d, 0);
    *e = d[0] | ((u64)d[3] << 32);
    *p = d[1] | ((u64)d[4] << 32);
}
static i64 set_effective(u64 e)
{
    u32 head[2] = { 0x20080522, 0 }, d[6];
    sc(SYS_capget, (i64)head, (i64)d, 0);
    d[0] = (u32)e;
    d[3] = (u32)(e >> 32);
    return sc(SYS_capset, (i64)head, (i64)d, 0);
}
static void resuid(u32 *r) { sc(SYS_getresuid, (i64)&r[0], (i64)&r[1], (i64)&r[2]); }

/* Each scenario runs in a child (ids cannot be undone); its failures are its exit code */
static void scenario(void (*body)(void))
{
    i64 pid = sc(SYS_fork, 0, 0, 0);
    int s = 0;
    if (pid == 0) { body(); sc(SYS_exit, failures, 0, 0); }
    sc(SYS_wait4, pid, (i64)&s, 0);
    failures += ((s & 0x7f) == 0) ? (s >> 8) & 0xff : 100;
}

static void drop_all(void)
{
    u32 r[3];
    u64 e, p;
    static char text[2048];
    i64 fd, n;

    check("setresuid(1000, 1001, 1002)", sc(SYS_setresuid, 1000, 1001, 1002) == 0, 0);
    resuid(r);
    check("getresuid", r[0] == 1000 && r[1] == 1001 && r[2] == 1002, r[0]);
    check("getuid and geteuid", sc(SYS_getuid, 0, 0, 0) == 1000 && sc(SYS_geteuid, 0, 0, 0) == 1001, 0);
    caps(&e, &p);
    check("no uid 0 left: no capabilities", e == 0 && p == 0, (i64)p);
    fd = sc(SYS_open, (i64)"/proc/self/status", 0, 0);
    n = (fd >= 0) ? sc(SYS_read, fd, (i64)text, sizeof(text) - 1) : -1;
    if (n > 0) text[n] = 0; else text[0] = 0;
    sc(SYS_close, fd, 0, 0);
    check("/proc/self/status Uid line", has(text, "Uid:\t1000\t1001\t1002\t1001\n"), n);
    check("/proc/self/status Groups line", has(text, "Groups:\t10 20 30 \n"), n);
    check("setuid(0) without CAP_SETUID: EPERM", sc(SYS_setuid, 0, 0, 0) == -1, 0);
    check("setuid(saved) is allowed", sc(SYS_setuid, 1002, 0, 0) == 0, 0);
    resuid(r);
    check("and changes only the effective uid", r[0] == 1000 && r[1] == 1002 && r[2] == 1002, r[1]);
    check("setreuid(-1, real)", sc(SYS_setreuid, NO_ID, 1000, 0) == 0, 0);
    resuid(r);
    check("the saved uid stays (effective = old real)", r[0] == 1000 && r[1] == 1000 && r[2] == 1002, r[2]);
    check("setresuid to an id not held: EPERM", sc(SYS_setresuid, 5, NO_ID, NO_ID) == -1, 0);
    check("setreuid(saved, -1): EPERM", sc(SYS_setreuid, 1002, NO_ID, 0) == -1, 0);
    check("setgroups without CAP_SETGID: EPERM", sc(SYS_setgroups, 0, 0, 0) == -1, 0);
    check("setfsuid returns the old fsuid", sc(SYS_setfsuid, 1002, 0, 0) == 1000, 0);
    check("setfsuid(-1) reads it", sc(SYS_setfsuid, NO_ID, 0, 0) == 1002, 0);
    check("setfsuid to an id not held: unchanged", sc(SYS_setfsuid, 7, 0, 0) == 1002 &&
          sc(SYS_setfsuid, NO_ID, 0, 0) == 1002, 0);
    check("setreuid(-1, -1)", sc(SYS_setreuid, NO_ID, NO_ID, 0) == 0, 0);
    check("which sets fsuid to euid", sc(SYS_setfsuid, NO_ID, 0, 0) == 1000, 0);
}

static void keep_caps(void)
{
    u64 e, p;
    check("PR_GET_KEEPCAPS 0", sc(SYS_prctl, PR_GET_KEEPCAPS, 0, 0) == 0, 0);
    check("PR_SET_KEEPCAPS 2: EINVAL", sc(SYS_prctl, PR_SET_KEEPCAPS, 2, 0) == -22, 0);
    check("PR_SET_KEEPCAPS 1", sc(SYS_prctl, PR_SET_KEEPCAPS, 1, 0) == 0, 0);
    sc(SYS_setresuid, 1000, 1000, 1000);
    caps(&e, &p);
    check("KEEPCAPS: permitted kept", p != 0 && (p & 0xff) == 0xff, (i64)p);
    check("but effective cleared", e == 0, (i64)e);
    check("setuid(0) without effective caps: EPERM", sc(SYS_setuid, 0, 0, 0) == -1, 0);
    check("capset effective = permitted", set_effective(p) == 0, 0);
    check("then setuid(0) works", sc(SYS_setuid, 0, 0, 0) == 0 && sc(SYS_getuid, 0, 0, 0) == 0, 0);
    caps(&e, &p);
    check("and effective = permitted again", e == p && p != 0, (i64)e);
}

static void effective_only(void)
{
    u32 r[3];
    u64 e, p;
    check("setreuid(-1, 1000) as root", sc(SYS_setreuid, NO_ID, 1000, 0) == 0, 0);
    resuid(r);
    check("saved follows effective (not the old real)", r[0] == 0 && r[1] == 1000 && r[2] == 1000, r[2]);
    caps(&e, &p);
    check("effective uid not 0: effective cleared, permitted kept", e == 0 && p != 0, (i64)e);
    check("back to effective 0 through the real uid", sc(SYS_setreuid, NO_ID, 0, 0) == 0, 0);
    caps(&e, &p);
    check("effective = permitted again", e == p && p != 0, (i64)e);
}

static void fs_uid(void)
{
    u64 e, p;
    check("setfsuid(1000) as root returns 0", sc(SYS_setfsuid, 1000, 0, 0) == 0, 0);
    caps(&e, &p);
    check("fsuid not 0: no CAP_DAC_OVERRIDE, CAP_CHOWN", (e & 3) == 0, (i64)e);
    check("CAP_SETUID still there", (e >> 7) & 1, (i64)e);
    check("setfsuid(0)", sc(SYS_setfsuid, 0, 0, 0) == 1000, 0);
    caps(&e, &p);
    check("file capabilities back", (e & 3) == 3, (i64)e);
}

static void gids(void)
{
    u32 r[3];
    check("setresgid(100, 200, 300)", sc(SYS_setresgid, 100, 200, 300) == 0, 0);
    sc(SYS_getresgid, (i64)&r[0], (i64)&r[1], (i64)&r[2]);
    check("getresgid", r[0] == 100 && r[1] == 200 && r[2] == 300, r[0]);
    check("getgid", sc(SYS_getgid, 0, 0, 0) == 100, 0);
    check("setgid(-1): EINVAL", sc(SYS_setgid, NO_ID, 0, 0) == -22, 0);
    check("setfsgid returns the old fsgid", sc(SYS_setfsgid, 300, 0, 0) == 200, 0);
    check("gid changes keep the capabilities", sc(SYS_setgid, 5, 0, 0) == 0, 0);
    sc(SYS_getresgid, (i64)&r[0], (i64)&r[1], (i64)&r[2]);
    check("setgid with CAP_SETGID sets all three", r[0] == 5 && r[1] == 5 && r[2] == 5, r[1]);
}

static void main_c(void)
{
    u32 r[3] = { 9, 9, 9 }, g[8], set[3] = { 30, 10, 20 };
    i64 n;

    resuid(r);
    check("root: getresuid 0 0 0", r[0] == 0 && r[1] == 0 && r[2] == 0, r[0]);
    check("setgroups(3)", sc(SYS_setgroups, 3, (i64)set, 0) == 0, 0);
    n = sc(SYS_getgroups, 0, 0, 0);
    check("getgroups(0) counts", n == 3, n);
    n = sc(SYS_getgroups, 8, (i64)g, 0);
    check("getgroups gives them sorted", n == 3 && g[0] == 10 && g[1] == 20 && g[2] == 30, g[0]);
    check("getgroups too small: EINVAL", sc(SYS_getgroups, 2, (i64)g, 0) == -22, 0);
    check("setgroups(-1): EINVAL", sc(SYS_setgroups, -1, (i64)g, 0) == -22, 0);
    check("setgroups bad pointer: EFAULT", sc(SYS_setgroups, 2, 16, 0) == -14, 0);
    check("getresuid bad pointer: EFAULT", sc(SYS_getresuid, 16, (i64)&r[1], (i64)&r[2]) == -14, 0);
    check("setuid(-1): EINVAL", sc(SYS_setuid, NO_ID, 0, 0) == -22, 0);
    check("setfsuid(-1) as root gives 0", sc(SYS_setfsuid, NO_ID, 0, 0) == 0, 0);

    scenario(drop_all);
    scenario(keep_caps);
    scenario(effective_only);
    scenario(fs_uid);
    scenario(gids);

    out("L34 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
