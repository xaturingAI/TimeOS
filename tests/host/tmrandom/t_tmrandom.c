/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/host/tmrandom/t_tmrandom.c
 * PURPOSE:     Host test of ntoskrnl/tmabi/tmrandom_core.c
 *
 *   t_tmrandom chacha KEYHEX NONCEHEX COUNTER LENGTH   prints the keystream
 *   t_tmrandom blake2s HEXDATA                         prints the digest
 *   t_tmrandom rng                                     checks the generator
 * run.sh compares the first two against OpenSSL and Python's hashlib.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tmrandom_core.h"

static int failures;

static void check(const char *name, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) failures++;
}

static size_t unhex(const char *s, unsigned char *out, size_t max)
{
    size_t n = 0;
    while (s[0] && s[1] && n < max)
    {
        unsigned v;
        sscanf(s, "%2x", &v);
        out[n++] = (unsigned char)v;
        s += 2;
    }
    return n;
}

static void hex(const unsigned char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) printf("%02x", p[i]);
    printf("\n");
}

int main(int argc, char **argv)
{
    if (argc == 6 && strcmp(argv[1], "chacha") == 0)
    {
        unsigned char key[32], nonce[12];
        size_t len = strtoul(argv[5], 0, 10);
        unsigned char *out = calloc(1, len + 1);
        unhex(argv[2], key, 32);
        unhex(argv[3], nonce, 12);
        TmChaCha20Stream(key, nonce, (TM_U32)strtoul(argv[4], 0, 10), out, len);
        hex(out, len);
        free(out);
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "blake2s") == 0)
    {
        static unsigned char data[1 << 16];
        unsigned char digest[32];
        TM_BLAKE2S s;
        size_t n = unhex(argv[2], data, sizeof(data)), i;
        TmBlake2sInit(&s, 32);
        for (i = 0; i < n; i += 7)
            TmBlake2sUpdate(&s, data + i, (n - i < 7) ? n - i : 7);
        TmBlake2sFinal(&s, digest);
        hex(digest, 32);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "rng") == 0)
    {
        static const unsigned char zero_nonce[12];
        TM_RNG a, b;
        unsigned char x[200], y[200], key0[32], block0[64], block1[64], block2[64];
        static unsigned char big[1 << 20];
        unsigned long ones = 0, i;

        memset(&a, 0, sizeof(a));
        TmRngMix(&a, "seed", 4);
        b = a;
        memcpy(key0, a.Key, 32);
        TmRngGenerate(&a, x, 100);
        TmRngGenerate(&b, y, 100);
        check("same seed, same output", memcmp(x, y, 100) == 0);
        check("the key changes after a request", memcmp(key0, a.Key, 32) != 0);
        TmChaCha20Block(key0, 0, zero_nonce, block0);
        TmChaCha20Block(key0, 1, zero_nonce, block1);
        TmChaCha20Block(key0, 2, zero_nonce, block2);
        check("new key is the first half of block 0", memcmp(a.Key, block0, 32) == 0);
        check("output: rest of block 0, then blocks 1, 2", memcmp(x, block0 + 32, 32) == 0 &&
              memcmp(x + 32, block1, 64) == 0 && memcmp(x + 96, block2, 4) == 0);
        TmRngGenerate(&a, y, 100);
        check("two requests differ", memcmp(x, y, 100) != 0);
        TmRngMix(&b, "more", 4);
        TmRngGenerate(&b, y, 100);
        TmRngGenerate(&a, x, 100);
        check("mixing in a seed changes the stream", memcmp(x, y, 100) != 0);
        TmRngGenerate(&a, big, sizeof(big));
        for (i = 0; i < sizeof(big); i++) ones += (unsigned long)__builtin_popcount(big[i]);
        check("bit balance within 0.1 percent over 1 MiB",
              ones > 8UL * sizeof(big) / 2 - 8UL * sizeof(big) / 2000 &&
              ones < 8UL * sizeof(big) / 2 + 8UL * sizeof(big) / 2000);
        memcpy(key0, a.Key, 32);
        TmRngGenerate(&a, x, 0);
        check("length 0 still moves the key", memcmp(key0, a.Key, 32) != 0);
        printf("DONE %d\n", failures);
        return failures;
    }
    fprintf(stderr, "usage: see the file header\n");
    return 2;
}
