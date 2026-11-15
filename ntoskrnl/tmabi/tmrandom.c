/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmrandom.c
 * PURPOSE:         Kernel random generator: getrandom, /dev/urandom, /dev/random,
 *                  AT_RANDOM. Design: docs/design/tm-random.md.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmrandom_core.h"
#define NDEBUG
#include <debug.h>

#define TM_RANDOM_RESEED_INTERVAL   (300ULL * 10000000ULL)
#define TM_RANDOM_BOOT_SAMPLES      4096
#define TM_RANDOM_RESEED_SAMPLES    512

static KSPIN_LOCK TmRandomLock;
static LONG TmRandomLockReady;
static BOOLEAN TmRandomSeeded;
static ULONG64 TmRandomLastSeed;
static TM_RNG TmRandomState;
static volatile UCHAR TmRandomScratch[4096];

static
BOOLEAN
TmRandomHardware(
    _In_ BOOLEAN Seed,
    _Out_ PULONG64 Value)
{
    static LONG HaveRdrand = -1, HaveRdseed = -1;
    ULONG Try;

    if (HaveRdrand < 0)
    {
        int Info[4];

        __cpuid(Info, 1);
        HaveRdrand = (Info[2] & (1 << 30)) ? 1 : 0;
        __cpuidex(Info, 7, 0);
        HaveRdseed = (Info[1] & (1 << 18)) ? 1 : 0;
    }
    if ((Seed ? HaveRdseed : HaveRdrand) != 1)
    {
        return FALSE;
    }
    for (Try = 0; Try < 32; Try++)
    {
        unsigned char Ok;
        ULONG64 Result;

        if (Seed)
        {
            __asm__ __volatile__("rdseed %0; setc %1" : "=r"(Result), "=qm"(Ok) : : "cc");
        }
        else
        {
            __asm__ __volatile__("rdrand %0; setc %1" : "=r"(Result), "=qm"(Ok) : : "cc");
        }
        if (Ok)
        {
            *Value = Result;
            return TRUE;
        }
        YieldProcessor();
    }
    return FALSE;
}

static
VOID
TmRandomCollect(
    _Inout_ TM_BLAKE2S *Pool,
    _In_ ULONG Samples)
{
    LARGE_INTEGER Time, Counter, Frequency;
    ULONG64 Value, Previous, Now;
    ULONG i, Index, j;

    for (i = 0; i < 16; i++)
    {
        if (TmRandomHardware(TRUE, &Value))
        {
            TmBlake2sUpdate(Pool, &Value, sizeof(Value));
        }
        if (TmRandomHardware(FALSE, &Value))
        {
            TmBlake2sUpdate(Pool, &Value, sizeof(Value));
        }
    }
    KeQuerySystemTime(&Time);
    TmBlake2sUpdate(Pool, &Time, sizeof(Time));
    Value = KeQueryInterruptTime();
    TmBlake2sUpdate(Pool, &Value, sizeof(Value));
    Counter = KeQueryPerformanceCounter(&Frequency);
    TmBlake2sUpdate(Pool, &Counter, sizeof(Counter));
    Value = (ULONG64)(ULONG_PTR)&Value ^ ((ULONG64)KeGetCurrentProcessorNumber() << 48);
    TmBlake2sUpdate(Pool, &Value, sizeof(Value));

    Previous = __rdtsc();
    for (i = 0; i < Samples; i++)
    {
        Index = (ULONG)(Previous ^ (i * 2654435761U)) & (sizeof(TmRandomScratch) - 1);
        for (j = 0; j <= (ULONG)(Previous & 15); j++)
        {
            TmRandomScratch[(Index + j * 64) & (sizeof(TmRandomScratch) - 1)] ^= (UCHAR)(Previous >> j);
        }
        Now = __rdtsc();
        Value = Now - Previous;
        TmBlake2sUpdate(Pool, &Value, sizeof(Value));
        Previous = Now;
    }
}

static
VOID
TmRandomSeedLocked(
    _In_ ULONG Samples)
{
    TM_BLAKE2S Pool;
    UCHAR Seed[32];

    TmBlake2sInit(&Pool, 32);
    TmRandomCollect(&Pool, Samples);
    TmBlake2sFinal(&Pool, Seed);
    TmRngMix(&TmRandomState, Seed, sizeof(Seed));
    TmWipe(Seed, sizeof(Seed));
    TmRandomLastSeed = KeQueryInterruptTime();
    TmRandomSeeded = TRUE;
}

static
VOID
TmRandomAcquire(
    _Out_ PKIRQL OldIrql)
{
    if (TmRandomLockReady != 2)
    {
        if (InterlockedCompareExchange(&TmRandomLockReady, 1, 0) == 0)
        {
            KeInitializeSpinLock(&TmRandomLock);
            InterlockedExchange(&TmRandomLockReady, 2);
        }
        while (TmRandomLockReady != 2)
        {
            YieldProcessor();
        }
    }
    KeAcquireSpinLock(&TmRandomLock, OldIrql);
    if (!TmRandomSeeded)
    {
        TmRandomSeedLocked(TM_RANDOM_BOOT_SAMPLES);
    }
    else if (KeQueryInterruptTime() - TmRandomLastSeed > TM_RANDOM_RESEED_INTERVAL)
    {
        TmRandomSeedLocked(TM_RANDOM_RESEED_SAMPLES);
    }
}

VOID
NTAPI
TmRandomBytes(
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ SIZE_T Length)
{
    static const UCHAR Nonce[12] = { 0 };
    UCHAR CallKey[32];
    KIRQL OldIrql;

    TmRandomAcquire(&OldIrql);
    TmRngGenerate(&TmRandomState, CallKey, sizeof(CallKey));
    KeReleaseSpinLock(&TmRandomLock, OldIrql);
    TmChaCha20Stream(CallKey, Nonce, 0, (PUCHAR)Buffer, Length);
    TmWipe(CallKey, sizeof(CallKey));
}

VOID
NTAPI
TmRandomAddData(
    _In_reads_bytes_(Length) const VOID *Data,
    _In_ SIZE_T Length)
{
    TM_BLAKE2S Pool;
    UCHAR Digest[32];
    KIRQL OldIrql;

    TmBlake2sInit(&Pool, 32);
    TmBlake2sUpdate(&Pool, Data, Length);
    TmBlake2sFinal(&Pool, Digest);
    TmRandomAcquire(&OldIrql);
    TmRngMix(&TmRandomState, Digest, sizeof(Digest));
    KeReleaseSpinLock(&TmRandomLock, OldIrql);
    TmWipe(Digest, sizeof(Digest));
}
