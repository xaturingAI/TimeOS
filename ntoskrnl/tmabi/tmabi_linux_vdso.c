/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_vdso.c
 * PURPOSE:         Linux vDSO: builds linux-vdso.so.1 once and maps it into each
 *                  new Linux program. Design: docs/design/linux-vdso.md.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#include "tmvdso_core.h"
#include "tmvdso_code.h"
#define NDEBUG
#include <debug.h>

__asm__(".section .rdata,\"dr\"\n" TM_VDSO_ASM ".text\n");
extern const UCHAR TmVdsoCode[];
extern const ULONG TmVdsoTable[];

static UCHAR TmVdsoImage[PAGE_SIZE];
static SIZE_T TmVdsoImageSize;
static LONG TmVdsoState;

static
ULONG_PTR
NTAPI
TmVdsoSetTscAux(
    _In_ ULONG_PTR Argument)
{
    UNREFERENCED_PARAMETER(Argument);
    __writemsr(0xC0000103, KeGetCurrentProcessorNumber());
    return 0;
}

static
ULONG
TmVdsoPickGetcpu(VOID)
{
    int Info[4];
    BOOLEAN Rdtscp, Rdpid;

    __cpuid(Info, 0x80000000);
    Rdtscp = FALSE;
    if ((ULONG)Info[0] >= 0x80000001)
    {
        __cpuid(Info, 0x80000001);
        Rdtscp = (Info[3] & (1 << 27)) != 0;
    }
    __cpuid(Info, 0);
    Rdpid = FALSE;
    if (Info[0] >= 7)
    {
        __cpuidex(Info, 7, 0);
        Rdpid = (Info[2] & (1 << 22)) != 0;
    }
    if (!Rdtscp && !Rdpid)
    {
        return TM_VDSO_GETCPU_SYSCALL;
    }
    KeIpiGenericCall(TmVdsoSetTscAux, 0);
    return Rdpid ? TM_VDSO_GETCPU_RDPID : TM_VDSO_GETCPU_RDTSCP;
}

static
SIZE_T
TmVdsoGetImage(VOID)
{
    TM_VDSO_SYMBOL Symbols[2 * TM_VDSO_FUNCTIONS];
    ULONG Count;

    if (TmVdsoState == 2)
    {
        return TmVdsoImageSize;
    }
    if (InterlockedCompareExchange(&TmVdsoState, 1, 0) != 0)
    {
        while (TmVdsoState == 1)
        {
            YieldProcessor();
        }
        return (TmVdsoState == 2) ? TmVdsoImageSize : 0;
    }

    Count = TmVdsoMakeSymbols((const unsigned int *)TmVdsoTable, TmVdsoPickGetcpu(), Symbols);
    C_ASSERT(TM_VDSO_IMAGE_MAX <= sizeof(TmVdsoImage));
    TmVdsoImageSize = TmVdsoBuild(TmVdsoImage, TM_VDSO_IMAGE_MAX, TmVdsoCode, TmVdsoTable[TM_VDSO_END],
                                  Symbols, Count, (6 << 16) | (1 << 8));
    if (TmVdsoImageSize == 0)
    {
        DPRINT1("TMABI LINUX: cannot build the vDSO image; programs start without one\n");
    }
    InterlockedExchange(&TmVdsoState, (TmVdsoImageSize != 0) ? 2 : 3);
    return TmVdsoImageSize;
}

NTSTATUS
TmLinuxMapVdso(
    _In_ HANDLE ProcessHandle,
    _In_ PEPROCESS Process,
    _Out_ PVOID *Base,
    _Out_ PSIZE_T Size)
{
    PVOID Address = NULL, ProtectBase;
    SIZE_T RegionSize = PAGE_SIZE, ProtectSize;
    ULONG OldProtect;
    NTSTATUS Status;

    *Base = NULL;
    *Size = 0;
    if (TmVdsoGetImage() == 0)
    {
        return STATUS_NOT_SUPPORTED;
    }
    Status = ZwAllocateVirtualMemory(ProcessHandle, &Address, 0, &RegionSize,
                                     MEM_RESERVE | MEM_COMMIT | MEM_TOP_DOWN, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    Status = TmLinuxCopyVm(PsGetCurrentProcess(), TmVdsoImage, Process, Address, PAGE_SIZE, KernelMode);
    if (NT_SUCCESS(Status))
    {
        ProtectBase = Address;
        ProtectSize = PAGE_SIZE;
        Status = ZwProtectVirtualMemory(ProcessHandle, &ProtectBase, &ProtectSize, PAGE_EXECUTE_READ, &OldProtect);
    }
    if (!NT_SUCCESS(Status))
    {
        RegionSize = 0;
        ZwFreeVirtualMemory(ProcessHandle, &Address, &RegionSize, MEM_RELEASE);
        return Status;
    }
    *Base = Address;
    *Size = PAGE_SIZE;
    return STATUS_SUCCESS;
}
