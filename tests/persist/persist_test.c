/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/persist/persist_test.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of the persistent
 *              Linux root (docs/design/linux-persistent-root.md). Run once
 *              per boot with the same disk; the phase is read from the disk:
 *                1  writes files of every kind under /var/tmstore-test, edits
 *                   /etc/passwd, sync(); then a file without sync, which the
 *                   5-second writer must save.
 *                2  checks all of that survived, then deletes, overwrites
 *                   (fsync) and renames.
 *                3  checks the changes survived.
 *              tests/persist/run.sh boots three times and reads the output.
 *
 * Prints "PST PHASE n", "PST PASS <name>" or "PST FAIL <name> <value>",
 * then "PST DONE <failures>".
 * Build: gcc -nostdlib -static -fno-pie -no-pie -fno-stack-protector \
 *            -fno-builtin -O2 -o persist.exe persist_test.c
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned char u8;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d)
{
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_stat        4
#define SYS_lstat       6
#define SYS_nanosleep   35
#define SYS_fsync       74
#define SYS_rename      82
#define SYS_mkdir       83
#define SYS_link        86
#define SYS_unlink      87
#define SYS_symlink     88
#define SYS_readlink    89
#define SYS_chmod       90
#define SYS_chown       92
#define SYS_sync        162
#define SYS_exit_group  231
#define SYS_utimensat   280

#define O_RDONLY    0
#define O_WRONLY    1
#define O_CREAT     0100
#define O_TRUNC     01000
#define O_APPEND    02000
#define AT_FDCWD    (-100)

#define DIR         "/var/tmstore-test"
#define BIG1_SIZE   (2621440 + 123)     /* crosses the store's 1 MB copy chunks */
#define BIG2_SIZE   (1572864 + 7)

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }

/* Output is collected per line and written with one write(), so each line
 * reaches the serial log in one piece. */
static char line[512];
static u64 line_len;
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
    out(ok ? "PST PASS " : "PST FAIL ");
    out(name);
    if (!ok) { out(" "); out_num(value); failures++; }
    out("\n");
}

static u8 buf[BIG1_SIZE + 4096];

static u8 pattern(u64 i, int which)
{
    return which == 1 ? (u8)(i * 7 + i / 1000) : (u8)(i * 13 + 5 + i / 777);
}

static i64 write_file(const char *path, const void *data, u64 size, int flags, int do_fsync)
{
    int mode = O_WRONLY | O_CREAT | flags | ((flags & O_APPEND) ? 0 : O_TRUNC);
    i64 fd = sc(SYS_open, (i64)path, mode, 0644, 0), r = 0;
    u64 done = 0;
    if (fd < 0) return fd;
    while (done < size)
    {
        r = sc(SYS_write, fd, (i64)((const u8 *)data + done), (i64)(size - done), 0);
        if (r <= 0) break;
        done += (u64)r;
    }
    if (do_fsync && r >= 0) r = sc(SYS_fsync, fd, 0, 0, 0);
    sc(SYS_close, fd, 0, 0, 0);
    return r < 0 ? r : (i64)done;
}

/* Whole file into buf; length or -errno */
static i64 slurp(const char *path)
{
    i64 fd = sc(SYS_open, (i64)path, O_RDONLY, 0, 0), n, total = 0;
    if (fd < 0) return fd;
    while ((n = sc(SYS_read, fd, (i64)(buf + total), (i64)(sizeof(buf) - 1 - total), 0)) > 0)
        total += n;
    sc(SYS_close, fd, 0, 0, 0);
    buf[total] = 0;
    return n < 0 ? n : total;
}

static int same(const u8 *a, const char *b, u64 n) { u64 i; for (i = 0; i < n; i++) if (a[i] != (u8)b[i]) return 0; return 1; }
static const char *find(const char *s, const char *p)
{
    u64 n = slen(p);
    for (; *s; s++) if (same((const u8 *)s, p, n)) return s;
    return 0;
}

/* stat as an array of u64: [1] ino, [2] nlink, [3] mode | uid << 32, [4] gid, [6] size, [11] mtime */
static i64 st(const char *path, u64 *s, int link)
{
    return sc(link ? SYS_lstat : SYS_stat, (i64)path, (i64)s, 0, 0);
}

static int pattern_ok(i64 size, int which)
{
    i64 i;
    for (i = 0; i < size; i++) if (buf[i] != pattern((u64)i, which)) return 0;
    return 1;
}

static const char passwd_line[] = "tmstore:x:4321:4321:persist test:/home/tmstore:/bin/sh\n";

static void phase1(void)
{
    u64 i, s[18];
    i64 times[4];
    i64 r;

    out("PST PHASE 1\n");
    check("mkdir", sc(SYS_mkdir, (i64)DIR, 0755, 0, 0) == 0, 0);
    sc(SYS_mkdir, (i64)DIR "/a", 0755, 0, 0);
    sc(SYS_mkdir, (i64)DIR "/a/b", 0750, 0, 0);
    check("mkdir deep", sc(SYS_mkdir, (i64)DIR "/a/b/c", 0700, 0, 0) == 0, 0);
    for (i = 0; i < BIG1_SIZE; i++) buf[i] = pattern(i, 1);
    r = write_file(DIR "/big", buf, BIG1_SIZE, 0, 0);
    check("write big", r == BIG1_SIZE, r);
    check("write small", write_file(DIR "/a/b/c/small", "small-content\n", 14, 0, 0) == 14, 0);
    check("write doomed", write_file(DIR "/doomed", "delete-me\n", 10, 0, 0) == 10, 0);
    check("write empty", write_file(DIR "/empty", "", 0, 0, 0) == 0, 0);
    check("symlink", sc(SYS_symlink, (i64)"a/b/c/small", (i64)DIR "/link", 0, 0) == 0, 0);
    check("hard link", sc(SYS_link, (i64)DIR "/a/b/c/small", (i64)DIR "/hard", 0, 0) == 0, 0);
    check("chmod", sc(SYS_chmod, (i64)DIR "/a/b/c/small", 0640, 0, 0) == 0, 0);
    r = sc(SYS_chown, (i64)DIR "/a/b/c/small", 1234, 5678, 0);
    check("chown", r == 0, r);
    times[0] = 999999999; times[1] = 0; times[2] = 1000000000; times[3] = 0;
    r = sc(SYS_utimensat, AT_FDCWD, (i64)DIR "/big", (i64)times, 0);
    check("utimensat", r == 0, r);
    check("tmp file", write_file("/tmp/tmstore-volatile", "x", 1, 0, 0) == 1, 0);
    r = write_file("/etc/passwd", passwd_line, sizeof(passwd_line) - 1, O_APPEND, 0);
    check("append to passwd", r == (i64)sizeof(passwd_line) - 1, r);
    check("phase file", write_file(DIR "/phase", "1", 1, 0, 0) == 1, 0);
    check("big stat before sync", st(DIR "/big", s, 0) == 0 && s[11] == 1000000000, (i64)s[11]);
    r = sc(SYS_sync, 0, 0, 0, 0);
    check("sync", r == 0, r);
    /* Not synced: the 5-second writer saves it */
    check("write late", write_file(DIR "/late", "late\n", 5, 0, 0) == 5, 0);
    {
        i64 ts[2] = { 12, 0 };
        sc(SYS_nanosleep, (i64)ts, 0, 0, 0);
    }
}

static void check_common(void)
{
    u64 s[18], t[18];
    i64 r;

    r = slurp(DIR "/a/b/c/small");
    check("small content", r == 14 && same(buf, "small-content\n", 14), r);
    check("small mode", st(DIR "/a/b/c/small", s, 0) == 0 && ((s[3] & 0xffffffff) == 0100640), (i64)(s[3] & 0xffffffff));
    check("small uid", (s[3] >> 32) == 1234, (i64)(s[3] >> 32));
    check("small gid", (s[4] & 0xffffffff) == 5678, (i64)s[4]);
    /* Written in boot 1, so its mtime lies in the past, after 2020 */
    check("small mtime kept", s[11] > 1577836800 && (i64)s[11] < 4102444800, (i64)s[11]);
    check("dir a/b mode", st(DIR "/a/b", t, 0) == 0 && ((t[3] & 0xffffffff) == 040750), (i64)(t[3] & 0xffffffff));
    check("dir a/b/c mode", st(DIR "/a/b/c", t, 0) == 0 && ((t[3] & 0xffffffff) == 040700), (i64)(t[3] & 0xffffffff));
    r = sc(SYS_readlink, (i64)DIR "/link", (i64)buf, 100, 0);
    check("symlink target", r == 11 && same(buf, "a/b/c/small", 11), r);
    check("symlink is a link", st(DIR "/link", t, 1) == 0 && ((t[3] & 0170000) == 0120000), (i64)t[3]);
    r = slurp(DIR "/link");
    check("read through symlink", r == 14, r);
    check("empty file", st(DIR "/empty", t, 0) == 0 && t[6] == 0 && (t[3] & 0170000) == 0100000, (i64)t[6]);
    check("tmp not kept", st("/tmp/tmstore-volatile", t, 0) == -2, 0);
    r = slurp("/etc/passwd");
    check("passwd edit kept", r > 0 && find((const char *)buf, "tmstore:x:4321:4321:") != 0, r);
    check("passwd root kept", r > 0 && find((const char *)buf, "root:x:0:0:") != 0, r);
    r = slurp(DIR "/late");
    check("late file saved by the writer", r == 5 && same(buf, "late\n", 5), r);
    /* LinuxBase packages come from the store now, not from the boot image */
    check("bash present", st("/bin/bash", t, 0) == 0 || st("/usr/bin/bash", t, 0) == 0, 0);
}

static void phase2(void)
{
    u64 s[18], t[18], i;
    i64 r;

    out("PST PHASE 2\n");
    check_common();
    r = slurp(DIR "/big");
    check("big size", r == BIG1_SIZE, r);
    check("big content", r == BIG1_SIZE && pattern_ok(r, 1), 0);
    check("big mtime", st(DIR "/big", s, 0) == 0 && s[11] == 1000000000, (i64)s[11]);
    r = slurp(DIR "/doomed");
    check("doomed present", r == 10, r);
    check("hard link same inode", st(DIR "/hard", s, 0) == 0 && st(DIR "/a/b/c/small", t, 0) == 0 && s[1] == t[1], (i64)s[1]);
    check("hard link count", s[2] == 2, (i64)s[2]);

    /* Changes for phase 3 */
    check("unlink doomed", sc(SYS_unlink, (i64)DIR "/doomed", 0, 0, 0) == 0, 0);
    for (i = 0; i < BIG2_SIZE; i++) buf[i] = pattern(i, 2);
    r = write_file(DIR "/big", buf, BIG2_SIZE, 0, 1);  /* with fsync: size, or fsync's -errno */
    check("rewrite big with fsync", r == BIG2_SIZE, r);
    check("rename hard", sc(SYS_rename, (i64)DIR "/hard", (i64)DIR "/hard2", 0, 0) == 0, 0);
    r = write_file(DIR "/phase", "2", 1, 0, 1);
    check("phase file 2", r == 1, r);
}

static void phase3(void)
{
    u64 s[18], t[18];
    i64 r;

    out("PST PHASE 3\n");
    check_common();
    check("doomed gone", st(DIR "/doomed", s, 0) == -2, 0);
    r = slurp(DIR "/big");
    check("big new size", r == BIG2_SIZE, r);
    check("big new content", r == BIG2_SIZE && pattern_ok(r, 2), 0);
    check("hard renamed", st(DIR "/hard", s, 0) == -2 && st(DIR "/hard2", s, 0) == 0, 0);
    check("hard2 same inode", st(DIR "/a/b/c/small", t, 0) == 0 && s[1] == t[1] && s[2] == 2, (i64)s[2]);
}

static void main_c(void)
{
    i64 r = slurp(DIR "/phase");

    if (r == -2)
        phase1();
    else if (r == 1 && buf[0] == '1')
        phase2();
    else if (r == 1 && buf[0] == '2')
        phase3();
    else
    {
        out("PST PHASE ?\n");
        check("phase file readable", 0, r);
    }
    out("PST DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
