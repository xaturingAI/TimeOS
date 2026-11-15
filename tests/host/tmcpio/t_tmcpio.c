/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/host/tmcpio/t_tmcpio.c
 * PURPOSE:     Host test of ntoskrnl/tmabi/tmcpio_core.c
 *
 *   t_tmcpio extract ARCHIVE DIR   recreate the tree (dirs, files, symlinks)
 *   t_tmcpio fuzz ARCHIVE          every truncation and many corruptions:
 *                                  must end with an error code, never crash
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "tmcpio_core.h"

static const char *root;
static int count;

static int extract(void *ctx, const TM_CPIO_ENTRY *e)
{
    char path[8192], name[4096], target[4096];
    (void)ctx;
    memcpy(name, e->Name, e->NameLength);
    name[e->NameLength] = 0;
    snprintf(path, sizeof(path), "%s/%s", root, name);
    count++;
    switch (e->Mode & 0170000)
    {
        case 0040000:
            mkdir(path, 0700);
            chmod(path, e->Mode & 07777);
            break;
        case 0100000:
        {
            FILE *f = fopen(path, "wb");
            if (!f || fwrite(e->Data, 1, e->DataSize, f) != e->DataSize) return 1;
            fclose(f);
            chmod(path, e->Mode & 07777);
            break;
        }
        case 0120000:
            memcpy(target, e->Data, e->DataSize);
            target[e->DataSize] = 0;
            if (symlink(target, path) != 0) return 1;
            break;
        default:
            return 1;
    }
    return 0;
}

static int touch_all(void *ctx, const TM_CPIO_ENTRY *e)
{
    volatile unsigned char sum = 0;
    for (size_t i = 0; i < e->DataSize; i++) sum ^= e->Data[i];
    for (unsigned i = 0; i < e->NameLength; i++) sum ^= (unsigned char)e->Name[i];
    (*(int *)ctx)++;
    return 0;
}

int main(int argc, char **argv)
{
    FILE *f;
    long size;
    unsigned char *a;

    if (argc < 3) return 2;
    f = fopen(argv[2], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    a = malloc(size);
    if (fread(a, 1, size, f) != (size_t)size) return 2;
    fclose(f);

    if (strcmp(argv[1], "extract") == 0)
    {
        root = argv[3];
        int r = TmCpioWalk(a, size, extract, NULL);
        printf("walk %d, %d entries\n", r, count);
        free(a);
        return r == TM_CPIO_OK ? 0 : 1;
    }

    int fails = 0, n = 0;
    long first_ok = -1;
    for (long cut = 0; cut < size; cut++)
    {
        unsigned char *t = malloc(cut ? cut : 1);
        memcpy(t, a, cut);
        int c = 0, r = TmCpioWalk(t, cut, touch_all, &c);
        if (r == TM_CPIO_OK && first_ok < 0) first_ok = cut;
        if (r != TM_CPIO_OK && first_ok >= 0) { printf("FAIL cut %ld refused after %ld accepted\n", cut, first_ok); fails++; }
        free(t);
        n++;
    }
    if (first_ok >= 0)
    {
        const char *tr = "TRAILER!!!";
        long end = -1;
        for (long i = 0; i + 10 <= size; i++) if (memcmp(a + i, tr, 10) == 0) end = i + 11;
        end = (end + 3) & ~3L;
        if (first_ok != end) { printf("FAIL shortest accepted %ld, trailer ends at %ld\n", first_ok, end); fails++; }
        else printf("PASS every cut before the end of the trailer (%ld) is refused\n", end);
    }
    srand(1234);
    for (int k = 0; k < 20000; k++)
    {
        unsigned char *t = malloc(size);
        memcpy(t, a, size);
        int flips = 1 + rand() % 4;
        for (int j = 0; j < flips; j++) t[rand() % size] = (unsigned char)rand();
        int c = 0;
        TmCpioWalk(t, size, touch_all, &c);
        free(t);
        n++;
    }
    printf("fuzz: %d inputs, %d accepted truncations\n", n, fails);
    free(a);
    return fails ? 1 : 0;
}
