/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmrandom_core.c
 * PURPOSE:         ChaCha20 (RFC 8439), BLAKE2s (RFC 7693) and a fast-key-erasure
 *                  generator. Written from the RFCs; checked against their
 *                  test vectors and other implementations by tests/host/tmrandom.
 */

#include "tmrandom_core.h"

#define TM_ROTL32(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define TM_ROTR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static TM_U32
TmLoad32(const TM_U8 *p)
{
    return (TM_U32)p[0] | ((TM_U32)p[1] << 8) | ((TM_U32)p[2] << 16) | ((TM_U32)p[3] << 24);
}

static void
TmStore32(TM_U8 *p, TM_U32 v)
{
    p[0] = (TM_U8)v;
    p[1] = (TM_U8)(v >> 8);
    p[2] = (TM_U8)(v >> 16);
    p[3] = (TM_U8)(v >> 24);
}

void
TmWipe(void *Data, TM_SZ Length)
{
    volatile TM_U8 *p = (volatile TM_U8 *)Data;

    while (Length-- != 0)
    {
        *p++ = 0;
    }
}

#define TM_QR(a, b, c, d)                       \
    do {                                        \
        a += b; d ^= a; d = TM_ROTL32(d, 16);   \
        c += d; b ^= c; b = TM_ROTL32(b, 12);   \
        a += b; d ^= a; d = TM_ROTL32(d, 8);    \
        c += d; b ^= c; b = TM_ROTL32(b, 7);    \
    } while (0)

void
TmChaCha20Block(const TM_U8 Key[32], TM_U32 Counter, const TM_U8 Nonce[12], TM_U8 Out[64])
{
    TM_U32 In[16], x[16];
    int i;

    In[0] = 0x61707865;
    In[1] = 0x3320646e;
    In[2] = 0x79622d32;
    In[3] = 0x6b206574;
    for (i = 0; i < 8; i++)
    {
        In[4 + i] = TmLoad32(Key + 4 * i);
    }
    In[12] = Counter;
    In[13] = TmLoad32(Nonce);
    In[14] = TmLoad32(Nonce + 4);
    In[15] = TmLoad32(Nonce + 8);
    for (i = 0; i < 16; i++)
    {
        x[i] = In[i];
    }
    for (i = 0; i < 10; i++)
    {
        TM_QR(x[0], x[4], x[8], x[12]);
        TM_QR(x[1], x[5], x[9], x[13]);
        TM_QR(x[2], x[6], x[10], x[14]);
        TM_QR(x[3], x[7], x[11], x[15]);
        TM_QR(x[0], x[5], x[10], x[15]);
        TM_QR(x[1], x[6], x[11], x[12]);
        TM_QR(x[2], x[7], x[8], x[13]);
        TM_QR(x[3], x[4], x[9], x[14]);
    }
    for (i = 0; i < 16; i++)
    {
        TmStore32(Out + 4 * i, x[i] + In[i]);
    }
    TmWipe(x, sizeof(x));
    TmWipe(In, sizeof(In));
}

void
TmChaCha20Stream(const TM_U8 Key[32], const TM_U8 Nonce[12], TM_U32 Counter, TM_U8 *Out, TM_SZ Length)
{
    TM_U8 Block[64];

    while (Length >= 64)
    {
        TmChaCha20Block(Key, Counter++, Nonce, Out);
        Out += 64;
        Length -= 64;
    }
    if (Length != 0)
    {
        TM_SZ i;

        TmChaCha20Block(Key, Counter, Nonce, Block);
        for (i = 0; i < Length; i++)
        {
            Out[i] = Block[i];
        }
        TmWipe(Block, sizeof(Block));
    }
}

static const TM_U32 TmBlake2sIv[8] =
{
    0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19
};

static const TM_U8 TmBlake2sSigma[10][16] =
{
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
    { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
    { 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 },
    { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
    { 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 },
    { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
    { 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 },
    { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
    { 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 },
    { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
};

#define TM_G(a, b, c, d, x, y)                          \
    do {                                                \
        v[a] = v[a] + v[b] + (x); v[d] = TM_ROTR32(v[d] ^ v[a], 16); \
        v[c] = v[c] + v[d];       v[b] = TM_ROTR32(v[b] ^ v[c], 12); \
        v[a] = v[a] + v[b] + (y); v[d] = TM_ROTR32(v[d] ^ v[a], 8);  \
        v[c] = v[c] + v[d];       v[b] = TM_ROTR32(v[b] ^ v[c], 7);  \
    } while (0)

static void
TmBlake2sCompress(TM_BLAKE2S *State, const TM_U8 Block[64], int Last)
{
    TM_U32 m[16], v[16];
    int i, r;

    for (i = 0; i < 16; i++)
    {
        m[i] = TmLoad32(Block + 4 * i);
    }
    for (i = 0; i < 8; i++)
    {
        v[i] = State->H[i];
        v[8 + i] = TmBlake2sIv[i];
    }
    v[12] ^= State->T[0];
    v[13] ^= State->T[1];
    if (Last)
    {
        v[14] = ~v[14];
    }
    for (r = 0; r < 10; r++)
    {
        const TM_U8 *s = TmBlake2sSigma[r];

        TM_G(0, 4, 8, 12, m[s[0]], m[s[1]]);
        TM_G(1, 5, 9, 13, m[s[2]], m[s[3]]);
        TM_G(2, 6, 10, 14, m[s[4]], m[s[5]]);
        TM_G(3, 7, 11, 15, m[s[6]], m[s[7]]);
        TM_G(0, 5, 10, 15, m[s[8]], m[s[9]]);
        TM_G(1, 6, 11, 12, m[s[10]], m[s[11]]);
        TM_G(2, 7, 8, 13, m[s[12]], m[s[13]]);
        TM_G(3, 4, 9, 14, m[s[14]], m[s[15]]);
    }
    for (i = 0; i < 8; i++)
    {
        State->H[i] ^= v[i] ^ v[8 + i];
    }
    TmWipe(m, sizeof(m));
    TmWipe(v, sizeof(v));
}

static void
TmBlake2sCount(TM_BLAKE2S *State, TM_U32 Bytes)
{
    State->T[0] += Bytes;
    if (State->T[0] < Bytes)
    {
        State->T[1]++;
    }
}

void
TmBlake2sInit(TM_BLAKE2S *State, TM_SZ OutLength)
{
    int i;

    if (OutLength == 0 || OutLength > 32)
    {
        OutLength = 32;
    }
    for (i = 0; i < 8; i++)
    {
        State->H[i] = TmBlake2sIv[i];
    }
    State->H[0] ^= 0x01010000 ^ (TM_U32)OutLength;
    State->T[0] = 0;
    State->T[1] = 0;
    State->Used = 0;
    State->OutLength = OutLength;
    TmWipe(State->Buffer, sizeof(State->Buffer));
}

void
TmBlake2sUpdate(TM_BLAKE2S *State, const void *Data, TM_SZ Length)
{
    const TM_U8 *In = (const TM_U8 *)Data;

    while (Length != 0)
    {
        if (State->Used == 64)
        {
            TmBlake2sCount(State, 64);
            TmBlake2sCompress(State, State->Buffer, 0);
            State->Used = 0;
        }
        while (Length != 0 && State->Used < 64)
        {
            State->Buffer[State->Used++] = *In++;
            Length--;
        }
    }
}

void
TmBlake2sFinal(TM_BLAKE2S *State, TM_U8 *Out)
{
    TM_U8 Full[32];
    TM_SZ i;

    TmBlake2sCount(State, (TM_U32)State->Used);
    for (i = State->Used; i < 64; i++)
    {
        State->Buffer[i] = 0;
    }
    TmBlake2sCompress(State, State->Buffer, 1);
    for (i = 0; i < 8; i++)
    {
        TmStore32(Full + 4 * i, State->H[i]);
    }
    for (i = 0; i < State->OutLength; i++)
    {
        Out[i] = Full[i];
    }
    TmWipe(Full, sizeof(Full));
    TmWipe(State, sizeof(*State));
}

void
TmRngMix(TM_RNG *Rng, const void *Seed, TM_SZ Length)
{
    TM_BLAKE2S State;

    TmBlake2sInit(&State, 32);
    TmBlake2sUpdate(&State, Rng->Key, sizeof(Rng->Key));
    TmBlake2sUpdate(&State, Seed, Length);
    TmBlake2sFinal(&State, Rng->Key);
}

void
TmRngGenerate(TM_RNG *Rng, TM_U8 *Out, TM_SZ Length)
{
    static const TM_U8 Nonce[12] = { 0 };
    TM_U8 Block[64];
    TM_U8 NewKey[32];
    TM_U32 Counter = 1;
    TM_SZ i;

    TmChaCha20Block(Rng->Key, 0, Nonce, Block);
    for (i = 0; i < 32; i++)
    {
        NewKey[i] = Block[i];
    }
    for (i = 0; i < 32 && Length != 0; i++, Length--)
    {
        *Out++ = Block[32 + i];
    }
    while (Length != 0)
    {
        TM_SZ Part = (Length < 64) ? Length : 64;

        TmChaCha20Block(Rng->Key, Counter++, Nonce, Block);
        for (i = 0; i < Part; i++)
        {
            Out[i] = Block[i];
        }
        Out += Part;
        Length -= Part;
    }
    for (i = 0; i < 32; i++)
    {
        Rng->Key[i] = NewKey[i];
    }
    TmWipe(Block, sizeof(Block));
    TmWipe(NewKey, sizeof(NewKey));
}
