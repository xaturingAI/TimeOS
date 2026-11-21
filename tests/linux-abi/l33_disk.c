/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l33_disk.c
 * PURPOSE:     Freestanding Linux x86-64 test (no libc) of disk block
 *              devices, run by tests/disks/run.sh on the disk made by
 *              tests/disks/make_disk.py (16 MiB, MBR, sda1 4 MiB at sector
 *              2048, sda2 11 MiB at sector 10240 starting with a marker):
 *              stat (S_IFBLK, st_rdev 8:0 and 8:2), /proc/partitions,
 *              /sys/block/sda/size and sda2/start, BLKGETSIZE64, BLKSSZGET,
 *              HDIO_GETGEO start, reads (MBR signature, the marker at an
 *              unaligned offset, the last bytes after lseek SEEK_END), and
 *              opening for writing refused (read-only devices for now).
 *
 * Expected values come from the Linux documentation (proc(5),
 * devices.txt, sysfs-block) and the disk layout; checking on real Linux
 * needs root (a loop device), which is noted as not yet done.
 * Prints "L33 PASS <name>" or "L33 FAIL <name> <value>", then "L33 DONE <n>".
 */

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;

static i64 sc(i64 n, i64 a, i64 b, i64 c)
{
    i64 ret;
    register i64 r10 __asm__("r10") = 0;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
    return ret;
}

#define SYS_read        0
#define SYS_write       1
#define SYS_open        2
#define SYS_close       3
#define SYS_stat        4
#define SYS_lseek       8
#define SYS_ioctl       16
#define SYS_exit_group  231
#define O_RDONLY        0
#define O_RDWR          2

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
    out(ok ? "L33 PASS " : "L33 FAIL ");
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
static int same(const char *a, const char *b, int n)
{
    int i;
    for (i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}
static i64 read_file(const char *path, char *buf, int size)
{
    i64 fd = sc(SYS_open, (i64)path, O_RDONLY, 0), n, total = 0;
    if (fd < 0) return fd;
    while (total < size - 1 && (n = sc(SYS_read, fd, (i64)buf + total, size - 1 - total)) > 0) total += n;
    buf[total] = 0;
    sc(SYS_close, fd, 0, 0);
    return total;
}

/* struct stat (x86-64): st_mode at 24, st_rdev at 40 */
static u64 st[18];

static void main_c(void)
{
    static char text[4096];
    char buf[64];
    unsigned char geo[16];
    u64 size = 0;
    int sector = 0;
    i64 fd, r;

    r = sc(SYS_stat, (i64)"/dev/sda", (i64)st, 0);
    check("stat /dev/sda", r == 0, r);
    check("a block device", ((u32)st[3] & 0170000) == 0060000, (i64)st[3]);
    check("st_rdev 8:0", st[5] == 0x800, (i64)st[5]);
    r = sc(SYS_stat, (i64)"/dev/sda2", (i64)st, 0);
    check("/dev/sda2 is 8:2", r == 0 && st[5] == 0x802, (i64)st[5]);
    r = sc(SYS_stat, (i64)"/dev/sda3", (i64)st, 0);
    check("no third partition: ENOENT", r == -2, r);

    r = read_file("/proc/partitions", text, sizeof(text));
    check("/proc/partitions header", r > 0 && has(text, "major minor  #blocks  name"), r);
    check("/proc/partitions sda", has(text, "   8        0      16384 sda\n"), 0);
    check("/proc/partitions sda1", has(text, "   8        1       4096 sda1\n"), 0);
    check("/proc/partitions sda2", has(text, "   8        2      11264 sda2\n"), 0);
    if (failures) out(text);

    r = read_file("/sys/block/sda/size", text, sizeof(text));
    check("/sys/block/sda/size", r > 0 && has(text, "32768\n"), r);
    r = read_file("/sys/block/sda/sda2/start", text, sizeof(text));
    check("/sys/block/sda/sda2/start", r > 0 && has(text, "10240\n"), r);
    r = read_file("/sys/dev/block/8:1/partition", text, sizeof(text));
    check("/sys/dev/block/8:1 leads to sda1", r > 0 && has(text, "1\n"), r);

    fd = sc(SYS_open, (i64)"/dev/sda", O_RDONLY, 0);
    check("open /dev/sda", fd >= 0, fd);
    r = sc(SYS_ioctl, fd, 0x80081272, (i64)&size);
    check("BLKGETSIZE64", r == 0 && size == 16777216, (i64)size);
    r = sc(SYS_ioctl, fd, 0x1268, (i64)&sector);
    check("BLKSSZGET", r == 0 && sector == 512, sector);
    r = sc(SYS_lseek, fd, 510, 0);
    r = sc(SYS_read, fd, (i64)buf, 2);
    check("the MBR signature", r == 2 && (unsigned char)buf[0] == 0x55 && (unsigned char)buf[1] == 0xAA, r);
    r = sc(SYS_lseek, fd, 0, 2);
    check("lseek SEEK_END is the size", r == 16777216, r);
    sc(SYS_lseek, fd, -18, 2);
    r = sc(SYS_read, fd, (i64)buf, sizeof(buf));
    check("the last bytes", r == 18 && same(buf, "TIMEOS-DISK-MARKER", 18), r);
    r = sc(SYS_read, fd, (i64)buf, sizeof(buf));
    check("then end of the disk", r == 0, r);
    sc(SYS_close, fd, 0, 0);

    fd = sc(SYS_open, (i64)"/dev/sda2", O_RDONLY, 0);
    check("open /dev/sda2", fd >= 0, fd);
    sc(SYS_lseek, fd, 7, 0);
    r = sc(SYS_read, fd, (i64)buf, 11);
    check("read at an unaligned offset", r == 11 && same(buf, "DISK-MARKER", 11), r);
    r = sc(SYS_ioctl, fd, 0x80081272, (i64)&size);
    check("sda2 size", r == 0 && size == 11534336, (i64)size);
    r = sc(SYS_ioctl, fd, 0x0301, (i64)geo);
    check("HDIO_GETGEO start sector", r == 0 && *(u64 *)(geo + 8) == 10240, (i64)*(u64 *)(geo + 8));
    r = sc(SYS_ioctl, fd, 0x5401, (i64)text);
    check("not a terminal: ENOTTY", r == -25, r);
    sc(SYS_close, fd, 0, 0);

    r = sc(SYS_open, (i64)"/dev/sda1", O_RDWR, 0);
    check("writing refused for now: EACCES", r == -13, r);
    if (r >= 0) sc(SYS_close, r, 0, 0);

    out("L33 DONE ");
    out_num(failures);
    out("\n");
    sc(SYS_exit_group, failures ? 1 : 0, 0, 0);
}

void start_c(void) { main_c(); }
__asm__(".text\n.global _start\n_start:\n xor %rbp, %rbp\n and $-16, %rsp\n call start_c\n hlt\n");
