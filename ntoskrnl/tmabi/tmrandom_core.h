/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmrandom_core.h
 * PURPOSE:         ChaCha20 (RFC 8439), BLAKE2s (RFC 7693) and a fast-key-erasure
 *                  generator, with no kernel dependencies (also built by the
 *                  host test tests/host/tmrandom).
 */

#ifndef TMRANDOM_CORE_H
#define TMRANDOM_CORE_H

typedef unsigned char TM_U8;
typedef unsigned int TM_U32;
typedef unsigned long long TM_U64;
typedef __SIZE_TYPE__ TM_SZ;

typedef struct _TM_BLAKE2S
{
    TM_U32 H[8];
    TM_U32 T[2];
    TM_U8 Buffer[64];
    TM_SZ Used;
    TM_SZ OutLength;
} TM_BLAKE2S;

typedef struct _TM_RNG
{
    TM_U8 Key[32];
} TM_RNG;

void TmChaCha20Block(const TM_U8 Key[32], TM_U32 Counter, const TM_U8 Nonce[12], TM_U8 Out[64]);
void TmChaCha20Stream(const TM_U8 Key[32], const TM_U8 Nonce[12], TM_U32 Counter, TM_U8 *Out, TM_SZ Length);

void TmBlake2sInit(TM_BLAKE2S *State, TM_SZ OutLength);
void TmBlake2sUpdate(TM_BLAKE2S *State, const void *Data, TM_SZ Length);
void TmBlake2sFinal(TM_BLAKE2S *State, TM_U8 *Out);

void TmRngMix(TM_RNG *Rng, const void *Seed, TM_SZ Length);
void TmRngGenerate(TM_RNG *Rng, TM_U8 *Out, TM_SZ Length);

void TmWipe(void *Data, TM_SZ Length);

#endif
