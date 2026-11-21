/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_registry.c
 * PURPOSE:         ABI personality registry and per-process personality state
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#define NDEBUG
#include <debug.h>

#define TMP_PROBE_SIZE 0x1000

#ifdef ENABLE_TM_LINUX_ABI
PTM_ABI_PERSONALITY
NTAPI
TmAbiLinuxPersonality(VOID);

VOID
NTAPI
TmLinuxEventInitialize(VOID);

VOID
NTAPI
TmLinuxForkInitialize(VOID);

VOID
NTAPI
TmLinuxSignalInitialize(VOID);
VOID
NTAPI
TmLinuxConsoleInitialize(VOID);
VOID
NTAPI
TmLinuxSysctlInitialize(VOID);
VOID
NTAPI
TmLinuxKlogInitialize(VOID);
VOID
NTAPI
TmLinuxShmInitialize(VOID);
VOID
NTAPI
TmLinuxSysvIpcInitialize(VOID);
VOID
TmLinuxNetlinkInitialize(VOID);

VOID
NTAPI
TmLinuxProcInitialize(VOID);

VOID
NTAPI
TmLinuxTtyInitialize(VOID);

VOID
TmLinuxFutexInitialize(VOID);
#endif

static PTM_ABI_PERSONALITY TmpPersonalities[TM_ABI_MAX_PERSONALITIES];
static volatile LONG TmpPersonalityCount;
static PTM_ABI_PERSONALITY TmpDefaultPersonality;
static KSPIN_LOCK TmpRegistryLock;

static
ULONG
TmpGetPersonalityCount(VOID)
{
    return (ULONG)InterlockedCompareExchange(&TmpPersonalityCount, 0, 0);
}

NTSTATUS
NTAPI
TmAbiRegisterPersonality(
    _In_ PTM_ABI_PERSONALITY Personality)
{
    KIRQL OldIrql;
    ULONG Count, i;

    if (Personality == NULL) return STATUS_INVALID_PARAMETER;
    if (Personality->Version != TM_ABI_FRAMEWORK_VERSION)
    {
        DPRINT1("TMABI: '%s' framework version %lu != %lu\n",
                Personality->Name ? Personality->Name : "?",
                Personality->Version,
                TM_ABI_FRAMEWORK_VERSION);
        return STATUS_REVISION_MISMATCH;
    }
    if (Personality->Id == 0) return STATUS_INVALID_PARAMETER;

    KeAcquireSpinLock(&TmpRegistryLock, &OldIrql);

    Count = TmpGetPersonalityCount();
    for (i = 0; i < Count; i++)
    {
        if (TmpPersonalities[i] == Personality ||
            TmpPersonalities[i]->Id == Personality->Id)
        {
            KeReleaseSpinLock(&TmpRegistryLock, OldIrql);
            DPRINT1("TMABI: id %lu already registered\n", Personality->Id);
            return STATUS_OBJECT_NAME_COLLISION;
        }
    }

    if (Count >= TM_ABI_MAX_PERSONALITIES)
    {
        KeReleaseSpinLock(&TmpRegistryLock, OldIrql);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    TmpPersonalities[Count] = Personality;
    KeMemoryBarrier();
    InterlockedExchange(&TmpPersonalityCount, (LONG)(Count + 1));

    KeReleaseSpinLock(&TmpRegistryLock, OldIrql);

    DPRINT1("TMABI: registered '%s' (id %lu)\n",
            Personality->Name ? Personality->Name : "?",
            Personality->Id);
    return STATUS_SUCCESS;
}

PTM_ABI_PERSONALITY
NTAPI
TmAbiLookupPersonalityById(
    _In_ ULONG Id)
{
    ULONG Count = TmpGetPersonalityCount();
    ULONG i;

    for (i = 0; i < Count; i++)
    {
        if (TmpPersonalities[i]->Id == Id) return TmpPersonalities[i];
    }
    return NULL;
}

PTM_ABI_PERSONALITY
NTAPI
TmAbiLookupPersonalityByName(
    _In_ PCSTR Name)
{
    ULONG Count = TmpGetPersonalityCount();
    ULONG i;

    if (Name == NULL) return NULL;

    for (i = 0; i < Count; i++)
    {
        PTM_ABI_PERSONALITY Personality = TmpPersonalities[i];

        if (Personality->Name != NULL && strcmp(Personality->Name, Name) == 0)
        {
            return Personality;
        }
    }
    return NULL;
}

PTM_ABI_PERSONALITY
NTAPI
TmAbiProbeImage(
    _In_reads_bytes_(Length) const UCHAR *Header,
    _In_ SIZE_T Length)
{
    ULONG Count = TmpGetPersonalityCount();
    ULONG i;

    if (Header == NULL || Length == 0) return NULL;

    for (i = 0; i < Count; i++)
    {
        PTM_ABI_PERSONALITY Personality = TmpPersonalities[i];

        if (Personality->Probe != NULL && Personality->Probe(Header, Length))
        {
            return Personality;
        }
    }
    return NULL;
}

PTM_ABI_PERSONALITY
NTAPI
TmAbiGetDefaultPersonality(VOID)
{
    return TmpDefaultPersonality;
}

NTSTATUS
NTAPI
TmAbiSelectPersonalityForImage(
    _In_ PCUNICODE_STRING ImagePath,
    _Out_ PTM_ABI_PERSONALITY *Personality)
{
    HANDLE FileHandle;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    LARGE_INTEGER Offset;
    PVOID Buffer;
    PTM_ABI_PERSONALITY Match;
    NTSTATUS Status;

    *Personality = NULL;

    if (ImagePath == NULL || ImagePath->Buffer == NULL || ImagePath->Length == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }

    InitializeObjectAttributes(&ObjectAttributes,
                               (PUNICODE_STRING)ImagePath,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL,
                               NULL);

    Status = ZwOpenFile(&FileHandle,
                        FILE_READ_DATA | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        FILE_SHARE_READ | FILE_SHARE_DELETE,
                        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status)) return Status;

    Buffer = ExAllocatePoolWithTag(PagedPool, TMP_PROBE_SIZE, 'bAmT');
    if (Buffer == NULL)
    {
        ZwClose(FileHandle);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Offset.QuadPart = 0;
    Status = ZwReadFile(FileHandle,
                        NULL,
                        NULL,
                        NULL,
                        &IoStatusBlock,
                        Buffer,
                        TMP_PROBE_SIZE,
                        &Offset,
                        NULL);
    if (Status == STATUS_END_OF_FILE)
    {
        IoStatusBlock.Information = 0;
        Status = STATUS_SUCCESS;
    }

    if (NT_SUCCESS(Status))
    {
        Match = TmAbiProbeImage(Buffer, (SIZE_T)IoStatusBlock.Information);
        *Personality = Match;
        Status = (Match != NULL) ? STATUS_SUCCESS : STATUS_INVALID_IMAGE_FORMAT;
    }

    ExFreePoolWithTag(Buffer, 'bAmT');
    ZwClose(FileHandle);
    return Status;
}

VOID
NTAPI
TmAbiSetProcessPersonality(
    _Inout_ PEPROCESS Process,
    _In_ PTM_ABI_PERSONALITY Personality)
{
    ASSERT(Process != NULL);
    ASSERT(Personality != NULL);
    Process->AbiPersonality = Personality;
}

PTM_ABI_PERSONALITY
NTAPI
TmAbiGetProcessPersonality(
    _In_ PEPROCESS Process)
{
    if (Process == NULL) return NULL;
    return Process->AbiPersonality;
}

VOID
NTAPI
TmAbiInitializeProcess(
    _Inout_ PEPROCESS Process,
    _In_opt_ PEPROCESS Parent)
{
    PTM_ABI_PERSONALITY Personality = NULL;

    if (Parent != NULL) Personality = Parent->AbiPersonality;
    if (Personality == NULL) Personality = TmAbiGetDefaultPersonality();

    Process->AbiPersonality = Personality;
    Process->AbiProcessData = NULL;
}

VOID
NTAPI
TmAbiProcessExit(
    _Inout_ PEPROCESS Process)
{
    PTM_ABI_PERSONALITY Personality = Process->AbiPersonality;

    if (Personality != NULL && Personality->ProcessDestroy != NULL)
    {
        Personality->ProcessDestroy(Process);
    }
}

VOID
NTAPI
TmAbiThreadExit(
    _Inout_ PETHREAD Thread)
{
    PTM_ABI_PERSONALITY Personality = PsGetThreadProcess(Thread)->AbiPersonality;

    if (Personality != NULL && Personality->ThreadExit != NULL)
    {
        Personality->ThreadExit(Thread);
    }
}

#if DBG
CODE_SEG("INIT")
static
VOID
TmpSelfTest(VOID)
{
    UCHAR Header[0x80];
    PTM_ABI_PERSONALITY Personality;

    RtlZeroMemory(Header, sizeof(Header));
    Header[0] = 'M';
    Header[1] = 'Z';
    *(PULONG UNALIGNED)(Header + 0x3C) = 0x40;
    Header[0x40] = 'P';
    Header[0x41] = 'E';

    if (TmAbiProbeImage(Header, sizeof(Header)) != TmpDefaultPersonality)
    {
        DPRINT1("TMABI: selftest failed (PE not recognized)\n");
        return;
    }

    RtlZeroMemory(Header, sizeof(Header));
    Header[0] = 0x7F;
    Header[1] = 'E';
    Header[2] = 'L';
    Header[3] = 'F';
    Header[4] = 2;
    Header[5] = 1;
    Header[6] = 1;
    *(PUSHORT UNALIGNED)(Header + 16) = 2;
    *(PUSHORT UNALIGNED)(Header + 18) = 62;
    *(PULONG UNALIGNED)(Header + 20) = 1;
    *(PULONG64 UNALIGNED)(Header + 32) = 64;
    *(PUSHORT UNALIGNED)(Header + 54) = 56;
    *(PUSHORT UNALIGNED)(Header + 56) = 1;

    Personality = TmAbiProbeImage(Header, sizeof(Header));
#ifdef ENABLE_TM_LINUX_ABI
    if (Personality != TmAbiLinuxPersonality())
    {
        DPRINT1("TMABI: selftest failed (ELF not recognized)\n");
        return;
    }
#else
    if (Personality != NULL)
    {
        DPRINT1("TMABI: selftest failed (ELF claimed by NT)\n");
        return;
    }
#endif

    RtlZeroMemory(Header, sizeof(Header));
    if (TmAbiProbeImage(Header, sizeof(Header)) != NULL)
    {
        DPRINT1("TMABI: selftest failed (garbage recognized)\n");
        return;
    }

    if (TmAbiLookupPersonalityByName("nt") != TmpDefaultPersonality)
    {
        DPRINT1("TMABI: selftest failed (lookup by name)\n");
        return;
    }

    DPRINT1("TMABI: selftest passed\n");
}
#endif

CODE_SEG("INIT")
NTSTATUS
NTAPI
TmAbiInitialize(VOID)
{
    PTM_ABI_PERSONALITY Personality;
    NTSTATUS Status;

    KeInitializeSpinLock(&TmpRegistryLock);
    TmpPersonalities[0] = NULL;
    TmpPersonalityCount = 0;
    TmpDefaultPersonality = NULL;

    Personality = TmAbiNtPersonality();
    if (Personality == NULL) return STATUS_NOT_IMPLEMENTED;

    Status = TmAbiRegisterPersonality(Personality);
    if (!NT_SUCCESS(Status)) return Status;
    TmpDefaultPersonality = Personality;

#ifdef ENABLE_TM_LINUX_ABI
    TmLinuxEventInitialize();
    TmLinuxForkInitialize();
    TmLinuxSignalInitialize();
    TmLinuxFutexInitialize();
    TmLinuxProcInitialize();
    TmLinuxTtyInitialize();
    TmLinuxConsoleInitialize();
    TmLinuxSysctlInitialize();
    TmLinuxKlogInitialize();
    TmLinuxShmInitialize();
    TmLinuxSysvIpcInitialize();
    TmLinuxNetlinkInitialize();
    Personality = TmAbiLinuxPersonality();
    if (Personality != NULL)
    {
        Status = TmAbiRegisterPersonality(Personality);
        if (!NT_SUCCESS(Status)) return Status;
    }
#endif

#ifdef DBG
    TmpSelfTest();
#endif

    return STATUS_SUCCESS;
}

ULONG_PTR
NTAPI
TmAbiSyscallReturn(VOID)
{
    PKTRAP_FRAME Frame = KeGetCurrentThread()->TrapFrame;

    return Frame->Rax;
}
