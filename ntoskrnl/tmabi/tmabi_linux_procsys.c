/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_procsys.c
 * PURPOSE:         Linux personality: system-wide /proc files and /sys/devices/system/cpu
 * PROGRAMMER:      TimeOS contributors
 *
 *   /proc/meminfo      memory totals (MemTotal, MemFree, commit charge, ...)
 *   /proc/cpuinfo      one block per processor, from CPUID and the KPRCB
 *   /proc/stat         CPU times per processor, interrupts, context switches,
 *                      boot time, tasks created, running tasks
 *   /proc/uptime       seconds since boot and idle seconds (all CPUs)
 *   /proc/loadavg      load averages (0.00: not measured yet), running/total
 *                      threads, last pid
 *   /proc/filesystems  the types mount(2) accepts
 *   /sys/devices/system/cpu/{online,possible,present}, cpu<N>/
 *
 * The first five are regenerated each time they are opened (TMFS open hook,
 * tmabi_linux_proc.c). Formats were written from the proc(5) manual page and
 * from the output of these files on Linux 7.3 (column widths, field order);
 * no Linux source was used (docs/THIRD_PARTY.md). CPU flag names are the
 * names Linux prints for the CPUID bits (Intel SDM, AMD APM); AVX-family
 * flags are left out unless the kernel enabled that register state in XCR0,
 * as Linux does. Values with no source are 0 (documented in LINUX_COMPAT.md).
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_PROCSYS_TAG  'sPmT'

static LONG TmLinuxTasksCreated;
static LONG TmLinuxLastPid;
static BOOLEAN TmLinuxProcSysCreated;

VOID
TmLinuxProcSysNoteTask(
    _In_ ULONG Pid)
{
    InterlockedIncrement(&TmLinuxTasksCreated);
    InterlockedExchange(&TmLinuxLastPid, (LONG)Pid);
}

/* Ticks of KeMaximumIncrement (100 ns units) to USER_HZ (1/100 s) */
static
ULONG64
TmProcSysTicks(
    _In_ ULONG64 Ticks)
{
    return Ticks * KeMaximumIncrement / 100000;
}

/* ---------------------------------------------------------------- meminfo */

static
ULONG
TmProcSysLine(
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size,
    _In_ PCSTR Key,
    _In_ ULONG64 Value,
    _In_ BOOLEAN Kb)
{
    int Length;

    /* The key with its colon padded to 16 columns, the value 8 wide */
    Length = _snprintf(Text, Size, "%-16s%8I64u%s\n", Key, Value, Kb ? " kB" : "");
    return (Length < 0 || (ULONG)Length >= Size) ? 0 : (ULONG)Length;
}

static
ULONG
TmProcSysMeminfo(
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    const ULONG64 PageKb = PAGE_SIZE / 1024;
    ULONG64 Total = (ULONG64)MmNumberOfPhysicalPages * PageKb;
    ULONG64 Free = (ULONG64)MmAvailablePages * PageKb;
    struct { PCSTR Key; ULONG64 Value; BOOLEAN Kb; } Lines[] =
    {
        { "MemTotal:", Total, TRUE },
        { "MemFree:", Free, TRUE },
        { "MemAvailable:", Free, TRUE },
        { "Buffers:", 0, TRUE },
        { "Cached:", 0, TRUE },
        { "SwapCached:", 0, TRUE },
        { "Active:", 0, TRUE },
        { "Inactive:", 0, TRUE },
        { "SwapTotal:", 0, TRUE },
        { "SwapFree:", 0, TRUE },
        { "Dirty:", 0, TRUE },
        { "Writeback:", 0, TRUE },
        { "AnonPages:", 0, TRUE },
        { "Mapped:", 0, TRUE },
        { "Shmem:", 0, TRUE },
        { "Slab:", 0, TRUE },
        { "SReclaimable:", 0, TRUE },
        { "SUnreclaim:", 0, TRUE },
        { "KernelStack:", 0, TRUE },
        { "PageTables:", 0, TRUE },
        { "CommitLimit:", (ULONG64)MmTotalCommitLimit * PageKb, TRUE },
        { "Committed_AS:", (ULONG64)MmTotalCommittedPages * PageKb, TRUE },
        { "VmallocTotal:", 34359738367ULL, TRUE },
        { "VmallocUsed:", 0, TRUE },
        { "VmallocChunk:", 0, TRUE },
        { "HugePages_Total:", 0, FALSE },
        { "HugePages_Free:", 0, FALSE },
        { "HugePages_Rsvd:", 0, FALSE },
        { "HugePages_Surp:", 0, FALSE },
        { "Hugepagesize:", 2048, TRUE },
    };
    ULONG i, Length = 0;

    for (i = 0; i < RTL_NUMBER_OF(Lines); i++)
    {
        Length += TmProcSysLine(Text + Length, Size - Length, Lines[i].Key, Lines[i].Value, Lines[i].Kb);
    }
    return Length;
}

/* ---------------------------------------------------------------- cpuinfo */

typedef struct _TM_CPU_FLAG
{
    UCHAR Word;     /* index into the register words below */
    UCHAR Bit;
    PCSTR Name;
} TM_CPU_FLAG;

enum
{
    W1EDX, W1ECX, WX1EDX, WX1ECX, W7EBX, W7ECX, W7EDX, WDEAX, WORDS
};

static const TM_CPU_FLAG TmCpuFlags[] =
{
    { W1EDX, 0, "fpu" }, { W1EDX, 1, "vme" }, { W1EDX, 2, "de" }, { W1EDX, 3, "pse" },
    { W1EDX, 4, "tsc" }, { W1EDX, 5, "msr" }, { W1EDX, 6, "pae" }, { W1EDX, 7, "mce" },
    { W1EDX, 8, "cx8" }, { W1EDX, 9, "apic" }, { W1EDX, 11, "sep" }, { W1EDX, 12, "mtrr" },
    { W1EDX, 13, "pge" }, { W1EDX, 14, "mca" }, { W1EDX, 15, "cmov" }, { W1EDX, 16, "pat" },
    { W1EDX, 17, "pse36" }, { W1EDX, 19, "clflush" }, { W1EDX, 21, "dts" }, { W1EDX, 22, "acpi" },
    { W1EDX, 23, "mmx" }, { W1EDX, 24, "fxsr" }, { W1EDX, 25, "sse" }, { W1EDX, 26, "sse2" },
    { W1EDX, 27, "ss" }, { W1EDX, 28, "ht" }, { W1EDX, 29, "tm" }, { W1EDX, 31, "pbe" },
    { WX1EDX, 11, "syscall" }, { WX1EDX, 20, "nx" }, { WX1EDX, 22, "mmxext" },
    { WX1EDX, 25, "fxsr_opt" }, { WX1EDX, 26, "pdpe1gb" }, { WX1EDX, 27, "rdtscp" },
    { WX1EDX, 29, "lm" },
    { W1ECX, 0, "pni" }, { W1ECX, 1, "pclmulqdq" }, { W1ECX, 2, "dtes64" }, { W1ECX, 3, "monitor" },
    { W1ECX, 4, "ds_cpl" }, { W1ECX, 5, "vmx" }, { W1ECX, 6, "smx" }, { W1ECX, 7, "est" },
    { W1ECX, 8, "tm2" }, { W1ECX, 9, "ssse3" }, { W1ECX, 11, "sdbg" }, { W1ECX, 12, "fma" },
    { W1ECX, 13, "cx16" }, { W1ECX, 14, "xtpr" }, { W1ECX, 15, "pdcm" }, { W1ECX, 17, "pcid" },
    { W1ECX, 18, "dca" }, { W1ECX, 19, "sse4_1" }, { W1ECX, 20, "sse4_2" }, { W1ECX, 21, "x2apic" },
    { W1ECX, 22, "movbe" }, { W1ECX, 23, "popcnt" }, { W1ECX, 24, "tsc_deadline_timer" },
    { W1ECX, 25, "aes" }, { W1ECX, 26, "xsave" }, { W1ECX, 28, "avx" }, { W1ECX, 29, "f16c" },
    { W1ECX, 30, "rdrand" }, { W1ECX, 31, "hypervisor" },
    { WX1ECX, 0, "lahf_lm" }, { WX1ECX, 1, "cmp_legacy" }, { WX1ECX, 2, "svm" },
    { WX1ECX, 3, "extapic" }, { WX1ECX, 4, "cr8_legacy" }, { WX1ECX, 5, "abm" },
    { WX1ECX, 6, "sse4a" }, { WX1ECX, 7, "misalignsse" }, { WX1ECX, 8, "3dnowprefetch" },
    { WX1ECX, 9, "osvw" }, { WX1ECX, 11, "xop" }, { WX1ECX, 16, "fma4" }, { WX1ECX, 21, "tbm" },
    { WX1ECX, 22, "topoext" },
    { W7EBX, 0, "fsgsbase" }, { W7EBX, 3, "bmi1" }, { W7EBX, 5, "avx2" }, { W7EBX, 7, "smep" },
    { W7EBX, 8, "bmi2" }, { W7EBX, 9, "erms" }, { W7EBX, 10, "invpcid" }, { W7EBX, 16, "avx512f" },
    { W7EBX, 17, "avx512dq" }, { W7EBX, 18, "rdseed" }, { W7EBX, 19, "adx" }, { W7EBX, 20, "smap" },
    { W7EBX, 21, "avx512ifma" }, { W7EBX, 23, "clflushopt" }, { W7EBX, 24, "clwb" },
    { W7EBX, 28, "avx512cd" }, { W7EBX, 29, "sha_ni" }, { W7EBX, 30, "avx512bw" },
    { W7EBX, 31, "avx512vl" },
    { WDEAX, 0, "xsaveopt" }, { WDEAX, 1, "xsavec" }, { WDEAX, 2, "xgetbv1" }, { WDEAX, 3, "xsaves" },
    { W7ECX, 1, "avx512vbmi" }, { W7ECX, 2, "umip" }, { W7ECX, 6, "avx512_vbmi2" },
    { W7ECX, 8, "gfni" }, { W7ECX, 9, "vaes" }, { W7ECX, 10, "vpclmulqdq" },
    { W7ECX, 11, "avx512_vnni" }, { W7ECX, 12, "avx512_bitalg" }, { W7ECX, 14, "avx512_vpopcntdq" },
    { W7ECX, 22, "rdpid" },
    { W7EDX, 4, "fsrm" },
};

static
BOOLEAN
TmCpuFlagIsAvx(
    _In_ PCSTR Name,
    _Out_ PBOOLEAN Avx512)
{
    *Avx512 = (strncmp(Name, "avx512", 6) == 0);
    return *Avx512 || strcmp(Name, "avx") == 0 || strcmp(Name, "avx2") == 0 ||
           strcmp(Name, "fma") == 0 || strcmp(Name, "f16c") == 0 || strcmp(Name, "vaes") == 0 ||
           strcmp(Name, "vpclmulqdq") == 0;
}

typedef struct _TM_CPU_INFO
{
    ULONG Words[WORDS];
    ULONG MaxLeaf;
    ULONG Family, Model, Stepping;
    ULONG CacheKb, ClflushSize, PhysicalBits, VirtualBits;
    BOOLEAN AvxState, Avx512State;
    CHAR Vendor[13];
    CHAR ModelName[49];
} TM_CPU_INFO;

static
VOID
TmProcSysReadCpu(
    _Out_ TM_CPU_INFO *Cpu)
{
    int Info[4];
    ULONG MaxExt, i;

    RtlZeroMemory(Cpu, sizeof(*Cpu));
    __cpuid(Info, 0);
    Cpu->MaxLeaf = (ULONG)Info[0];
    RtlCopyMemory(Cpu->Vendor, &Info[1], 4);
    RtlCopyMemory(Cpu->Vendor + 4, &Info[3], 4);
    RtlCopyMemory(Cpu->Vendor + 8, &Info[2], 4);

    __cpuid(Info, 1);
    Cpu->Words[W1EDX] = (ULONG)Info[3];
    Cpu->Words[W1ECX] = (ULONG)Info[2];
    Cpu->Family = ((ULONG)Info[0] >> 8) & 0xF;
    Cpu->Model = ((ULONG)Info[0] >> 4) & 0xF;
    Cpu->Stepping = (ULONG)Info[0] & 0xF;
    if (Cpu->Family == 0xF)
    {
        Cpu->Family += ((ULONG)Info[0] >> 20) & 0xFF;
    }
    if (Cpu->Family >= 6)
    {
        Cpu->Model += (((ULONG)Info[0] >> 16) & 0xF) << 4;
    }
    Cpu->ClflushSize = (((ULONG)Info[1] >> 8) & 0xFF) * 8;

    if (Cpu->MaxLeaf >= 7)
    {
        __cpuidex(Info, 7, 0);
        Cpu->Words[W7EBX] = (ULONG)Info[1];
        Cpu->Words[W7ECX] = (ULONG)Info[2];
        Cpu->Words[W7EDX] = (ULONG)Info[3];
    }
    if (Cpu->MaxLeaf >= 0xD)
    {
        __cpuidex(Info, 0xD, 1);
        Cpu->Words[WDEAX] = (ULONG)Info[0];
    }

    /* AVX needs the OS to save YMM state (XCR0 bits 1 and 2), AVX-512 the
     * opmask and ZMM state as well (bits 5 to 7) */
    if (Cpu->Words[W1ECX] & (1UL << 27))
    {
        ULONG Low, High;

        __asm__ __volatile__("xgetbv" : "=a"(Low), "=d"(High) : "c"(0));
        UNREFERENCED_PARAMETER(High);
        Cpu->AvxState = (Low & 0x6) == 0x6;
        Cpu->Avx512State = Cpu->AvxState && (Low & 0xE0) == 0xE0;
    }

    __cpuid(Info, 0x80000000);
    MaxExt = (ULONG)Info[0];
    if (MaxExt >= 0x80000001)
    {
        __cpuid(Info, 0x80000001);
        Cpu->Words[WX1ECX] = (ULONG)Info[2];
        Cpu->Words[WX1EDX] = (ULONG)Info[3];
    }
    if (MaxExt >= 0x80000004)
    {
        PCHAR Start;

        for (i = 0; i < 3; i++)
        {
            __cpuid(Info, 0x80000002 + i);
            RtlCopyMemory(Cpu->ModelName + i * 16, Info, 16);
        }
        Cpu->ModelName[48] = '\0';
        Start = Cpu->ModelName;
        while (*Start == ' ')
        {
            Start++;
        }
        RtlMoveMemory(Cpu->ModelName, Start, strlen(Start) + 1);
    }
    else
    {
        RtlCopyMemory(Cpu->ModelName, "unknown", 8);
    }
    if (MaxExt >= 0x80000006)
    {
        __cpuid(Info, 0x80000006);
        Cpu->CacheKb = ((ULONG)Info[2] >> 16) & 0xFFFF;     /* L2 size in KB */
    }
    Cpu->PhysicalBits = 36;
    Cpu->VirtualBits = 48;
    if (MaxExt >= 0x80000008)
    {
        __cpuid(Info, 0x80000008);
        Cpu->PhysicalBits = (ULONG)Info[0] & 0xFF;
        Cpu->VirtualBits = ((ULONG)Info[0] >> 8) & 0xFF;
    }
}

static
ULONG
TmProcSysCpuinfo(
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    TM_CPU_INFO Cpu;
    ULONG Processors = (ULONG)KeNumberProcessors;
    ULONG n, i, Length = 0;
    int Written;

    TmProcSysReadCpu(&Cpu);
    for (n = 0; n < Processors; n++)
    {
        PKPRCB Prcb = KiProcessorBlock[n];
        ULONG MHz = (Prcb != NULL && Prcb->MHz != 0) ? Prcb->MHz : KeGetCurrentPrcb()->MHz;

        Written = _snprintf(Text + Length, Size - Length,
                            "processor\t: %lu\n"
                            "vendor_id\t: %s\n"
                            "cpu family\t: %lu\n"
                            "model\t\t: %lu\n"
                            "model name\t: %s\n"
                            "stepping\t: %lu\n"
                            "cpu MHz\t\t: %lu.000\n"
                            "cache size\t: %lu KB\n"
                            "physical id\t: 0\n"
                            "siblings\t: %lu\n"
                            "core id\t\t: %lu\n"
                            "cpu cores\t: %lu\n"
                            "apicid\t\t: %lu\n"
                            "initial apicid\t: %lu\n"
                            "fpu\t\t: yes\n"
                            "fpu_exception\t: yes\n"
                            "cpuid level\t: %lu\n"
                            "wp\t\t: yes\n"
                            "flags\t\t:",
                            n, Cpu.Vendor, Cpu.Family, Cpu.Model, Cpu.ModelName, Cpu.Stepping, MHz,
                            Cpu.CacheKb, Processors, n, Processors, n, n, Cpu.MaxLeaf);
        if (Written < 0 || (ULONG)Written >= Size - Length)
        {
            break;
        }
        Length += (ULONG)Written;
        for (i = 0; i < RTL_NUMBER_OF(TmCpuFlags); i++)
        {
            const TM_CPU_FLAG *Flag = &TmCpuFlags[i];
            BOOLEAN Avx512;

            if (!(Cpu.Words[Flag->Word] & (1UL << Flag->Bit)))
            {
                continue;
            }
            if (TmCpuFlagIsAvx(Flag->Name, &Avx512) && !(Avx512 ? Cpu.Avx512State : Cpu.AvxState))
            {
                continue;
            }
            Written = _snprintf(Text + Length, Size - Length, " %s", Flag->Name);
            if (Written < 0 || (ULONG)Written >= Size - Length)
            {
                return Length;
            }
            Length += (ULONG)Written;
        }
        Written = _snprintf(Text + Length, Size - Length,
                            "\n"
                            "bogomips\t: %lu.00\n"
                            "clflush size\t: %lu\n"
                            "cache_alignment\t: %lu\n"
                            "address sizes\t: %lu bits physical, %lu bits virtual\n"
                            "power management:\n"
                            "\n",
                            MHz * 2, Cpu.ClflushSize, Cpu.ClflushSize, Cpu.PhysicalBits, Cpu.VirtualBits);
        if (Written < 0 || (ULONG)Written >= Size - Length)
        {
            break;
        }
        Length += (ULONG)Written;
    }
    return Length;
}

/* ------------------------------------------------- stat, uptime, loadavg */

typedef struct _TM_CPU_TIMES
{
    ULONG64 User, System, Idle, Irq, SoftIrq;
} TM_CPU_TIMES;

/* Clock ticks of one processor, split as Linux reports them. NT charges
 * idle, DPC and interrupt ticks to KernelTime as well; they are taken out. */
static
VOID
TmProcSysCpuTimes(
    _In_ PKPRCB Prcb,
    _Out_ TM_CPU_TIMES *Times)
{
    ULONG64 Kernel = Prcb->KernelTime;
    ULONG64 Idle = (Prcb->IdleThread != NULL) ? Prcb->IdleThread->KernelTime : 0;
    ULONG64 Other = Idle + Prcb->DpcTime + Prcb->InterruptTime;

    Times->User = Prcb->UserTime;
    Times->Idle = Idle;
    Times->Irq = Prcb->InterruptTime;
    Times->SoftIrq = Prcb->DpcTime;
    Times->System = (Kernel > Other) ? Kernel - Other : 0;
}

/* Threads on a processor now (not counting idle threads); at least 1, the
 * reader. Threads that are ready but waiting for a processor are not
 * counted yet. */
static
ULONG
TmProcSysRunning(VOID)
{
    ULONG n, Running = 0;

    for (n = 0; n < (ULONG)KeNumberProcessors; n++)
    {
        PKPRCB Prcb = KiProcessorBlock[n];

        if (Prcb != NULL && Prcb->CurrentThread != Prcb->IdleThread)
        {
            Running++;
        }
    }
    return max(Running, 1);
}

static
ULONG
TmProcSysThreads(VOID)
{
    PEPROCESS Process;
    ULONG Threads = 0;

    for (Process = PsGetNextProcess(NULL); Process != NULL; Process = PsGetNextProcess(Process))
    {
        Threads += Process->ActiveThreads;
    }
    return Threads;
}

static
ULONG
TmProcSysStat(
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    TM_CPU_TIMES Times, Sum;
    ULONG64 Interrupts = 0, Switches = 0, BootSeconds;
    LARGE_INTEGER Now;
    ULONG n, Length = 0;
    int Written;

    RtlZeroMemory(&Sum, sizeof(Sum));
    for (n = 0; n < (ULONG)KeNumberProcessors; n++)
    {
        PKPRCB Prcb = KiProcessorBlock[n];

        if (Prcb == NULL)
        {
            continue;
        }
        TmProcSysCpuTimes(Prcb, &Times);
        Sum.User += Times.User;
        Sum.System += Times.System;
        Sum.Idle += Times.Idle;
        Sum.Irq += Times.Irq;
        Sum.SoftIrq += Times.SoftIrq;
        Interrupts += Prcb->InterruptCount;
        Switches += Prcb->KeContextSwitches;
    }

    /* user nice system idle iowait irq softirq steal guest guest_nice */
    Written = _snprintf(Text, Size, "cpu  %I64u 0 %I64u %I64u 0 %I64u %I64u 0 0 0\n",
                        TmProcSysTicks(Sum.User), TmProcSysTicks(Sum.System), TmProcSysTicks(Sum.Idle),
                        TmProcSysTicks(Sum.Irq), TmProcSysTicks(Sum.SoftIrq));
    if (Written < 0 || (ULONG)Written >= Size)
    {
        return 0;
    }
    Length = (ULONG)Written;
    for (n = 0; n < (ULONG)KeNumberProcessors; n++)
    {
        PKPRCB Prcb = KiProcessorBlock[n];

        if (Prcb == NULL)
        {
            continue;
        }
        TmProcSysCpuTimes(Prcb, &Times);
        Written = _snprintf(Text + Length, Size - Length, "cpu%lu %I64u 0 %I64u %I64u 0 %I64u %I64u 0 0 0\n",
                            n, TmProcSysTicks(Times.User), TmProcSysTicks(Times.System),
                            TmProcSysTicks(Times.Idle), TmProcSysTicks(Times.Irq),
                            TmProcSysTicks(Times.SoftIrq));
        if (Written < 0 || (ULONG)Written >= Size - Length)
        {
            return Length;
        }
        Length += (ULONG)Written;
    }

    /* Boot time in seconds since 1970 (system time counts 100 ns from 1601) */
    KeQuerySystemTime(&Now);
    BootSeconds = ((ULONG64)Now.QuadPart - KeQueryInterruptTime()) / 10000000ULL;
    BootSeconds = (BootSeconds > 11644473600ULL) ? BootSeconds - 11644473600ULL : 0;

    Written = _snprintf(Text + Length, Size - Length,
                        "intr %I64u\n"
                        "ctxt %I64u\n"
                        "btime %I64u\n"
                        "processes %lu\n"
                        "procs_running %lu\n"
                        "procs_blocked 0\n"
                        "softirq 0 0 0 0 0 0 0 0 0 0 0\n",
                        Interrupts, Switches, BootSeconds, (ULONG)TmLinuxTasksCreated, TmProcSysRunning());
    if (Written > 0 && (ULONG)Written < Size - Length)
    {
        Length += (ULONG)Written;
    }
    return Length;
}

static
ULONG
TmProcSysUptime(
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    ULONG64 Up = KeQueryInterruptTime() / 100000ULL;  /* 1/100 s */
    ULONG64 Idle = 0;
    ULONG n;
    int Written;

    for (n = 0; n < (ULONG)KeNumberProcessors; n++)
    {
        PKPRCB Prcb = KiProcessorBlock[n];

        if (Prcb != NULL && Prcb->IdleThread != NULL)
        {
            Idle += TmProcSysTicks(Prcb->IdleThread->KernelTime);
        }
    }
    Written = _snprintf(Text, Size, "%I64u.%02I64u %I64u.%02I64u\n", Up / 100, Up % 100, Idle / 100, Idle % 100);
    return (Written < 0 || (ULONG)Written >= Size) ? 0 : (ULONG)Written;
}

static
ULONG
TmProcSysLoadavg(
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    int Written = _snprintf(Text, Size, "0.00 0.00 0.00 %lu/%lu %lu\n",
                            TmProcSysRunning(), TmProcSysThreads(), (ULONG)TmLinuxLastPid);

    return (Written < 0 || (ULONG)Written >= Size) ? 0 : (ULONG)Written;
}

/* ---------------------------------------------------------------- files */

static
ULONG
TmProcSysCapacity(
    _In_ TMFS_DEV_TYPE Kind)
{
    ULONG Processors = (ULONG)KeNumberProcessors;

    switch ((ULONG)Kind)
    {
        case TM_PROC_FILE_CPUINFO: return 1024 + 2048 * Processors;
        case TM_PROC_FILE_SYSSTAT: return 1024 + 160 * Processors;
        default:                   return 4096;
    }
}

static
ULONG
TmProcSysFormat(
    _In_ TMFS_DEV_TYPE Kind,
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    switch ((ULONG)Kind)
    {
        case TM_PROC_FILE_MEMINFO: return TmProcSysMeminfo(Text, Size);
        case TM_PROC_FILE_CPUINFO: return TmProcSysCpuinfo(Text, Size);
        case TM_PROC_FILE_SYSSTAT: return TmProcSysStat(Text, Size);
        case TM_PROC_FILE_UPTIME:  return TmProcSysUptime(Text, Size);
        case TM_PROC_FILE_LOADAVG: return TmProcSysLoadavg(Text, Size);
        default:                   return 0;
    }
}

BOOLEAN
TmLinuxProcSysRefresh(
    _In_ PTMFS_DENTRY Dentry)
{
    PTMFS_INODE Inode = Dentry->Inode;
    PCHAR Text;
    ULONG Size, Length;

    if (Inode == NULL || Inode->DevType < TM_PROC_FILE_MEMINFO || Inode->DevType > TM_PROC_FILE_LOADAVG)
    {
        return FALSE;
    }
    if (Inode->Data == NULL || Inode->DataCapacity == 0)
    {
        return TRUE;
    }
    Size = (ULONG)min((SIZE_T)TmProcSysCapacity(Inode->DevType), Inode->DataCapacity);
    Text = ExAllocatePoolWithTag(PagedPool, Size, TM_PROCSYS_TAG);
    if (Text == NULL)
    {
        return TRUE;
    }
    Length = TmProcSysFormat(Inode->DevType, Text, Size);
    ExAcquireFastMutex(&Inode->Lock);
    RtlCopyMemory(Inode->Data, Text, Length);
    Inode->Size = Length;
    Inode->DataSize = Length;
    ExReleaseFastMutex(&Inode->Lock);
    ExFreePoolWithTag(Text, TM_PROCSYS_TAG);
    return TRUE;
}

static
VOID
TmProcSysAddGenerated(
    _In_ PTMFS_DENTRY ProcDirectory,
    _In_ PCSTR Name,
    _In_ TMFS_DEV_TYPE Kind)
{
    ULONG Capacity = TmProcSysCapacity(Kind);
    PCHAR Zero = ExAllocatePoolWithTag(PagedPool, Capacity, TM_PROCSYS_TAG);
    PTMFS_DENTRY Dentry;

    if (Zero == NULL)
    {
        return;
    }
    /* Sized for the largest text; the real content is written right after */
    RtlZeroMemory(Zero, Capacity);
    TmLinuxProcCreateFile(ProcDirectory, Name, Zero, Capacity, Kind);
    ExFreePoolWithTag(Zero, TM_PROCSYS_TAG);
    Dentry = TmfsLookupDentry(ProcDirectory, (PCHAR)Name, (ULONG)strlen(Name));
    if (Dentry != NULL)
    {
        TmLinuxProcSysRefresh(Dentry);
        TmfsDereferenceDentry(Dentry);
    }
}

static
PTMFS_DENTRY
TmProcSysDirectory(
    _In_ PTMFS_DENTRY Parent,
    _In_ PCSTR Name)
{
    PTMFS_DENTRY Dentry = TmfsLookupDentry(Parent, (PCHAR)Name, (ULONG)strlen(Name));

    if (Dentry == NULL && !NT_SUCCESS(TmfsCreateDirectory(Parent, (PCHAR)Name, (ULONG)strlen(Name), 0755, &Dentry)))
    {
        return NULL;
    }
    return Dentry;
}

static
VOID
TmProcSysAddCpuDirectory(VOID)
{
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMFS_DENTRY Sys, Devices = NULL, System = NULL, Cpu = NULL, Child;
    CHAR Text[32], Name[16];
    ULONG n, Length;

    if (Superblock == NULL || Superblock->Root == NULL ||
        (Sys = TmfsLookupDentry(Superblock->Root, "sys", 3)) == NULL)
    {
        return;
    }
    if ((Devices = TmProcSysDirectory(Sys, "devices")) != NULL &&
        (System = TmProcSysDirectory(Devices, "system")) != NULL &&
        (Cpu = TmProcSysDirectory(System, "cpu")) != NULL)
    {
        if (KeNumberProcessors > 1)
        {
            Length = (ULONG)_snprintf(Text, sizeof(Text), "0-%lu\n", (ULONG)KeNumberProcessors - 1);
        }
        else
        {
            Length = (ULONG)_snprintf(Text, sizeof(Text), "0\n");
        }
        TmLinuxProcCreateFile(Cpu, "online", Text, Length, 0);
        TmLinuxProcCreateFile(Cpu, "possible", Text, Length, 0);
        TmLinuxProcCreateFile(Cpu, "present", Text, Length, 0);
        for (n = 0; n < (ULONG)KeNumberProcessors; n++)
        {
            _snprintf(Name, sizeof(Name), "cpu%lu", n);
            Name[sizeof(Name) - 1] = '\0';
            if ((Child = TmProcSysDirectory(Cpu, Name)) != NULL)
            {
                /* cpu0 has no online file on Linux (it cannot go offline) */
                if (n != 0)
                {
                    TmLinuxProcCreateFile(Child, "online", "1\n", 2, 0);
                }
                TmfsDereferenceDentry(Child);
            }
        }
    }
    if (Cpu != NULL) TmfsDereferenceDentry(Cpu);
    if (System != NULL) TmfsDereferenceDentry(System);
    if (Devices != NULL) TmfsDereferenceDentry(Devices);
    TmfsDereferenceDentry(Sys);
}

static const char TmProcSysFilesystems[] =
    "nodev\tsysfs\n"
    "nodev\ttmpfs\n"
    "nodev\tproc\n"
    "nodev\tdevtmpfs\n"
    "nodev\tdevpts\n";

/* Called once, with the /proc lock held, when the first Linux process gets
 * its /proc entry */
VOID
TmLinuxProcSysAddLocked(
    _In_ PTMFS_DENTRY ProcDirectory)
{
    if (TmLinuxProcSysCreated)
    {
        return;
    }
    TmLinuxProcSysCreated = TRUE;
    TmProcSysAddGenerated(ProcDirectory, "meminfo", TM_PROC_FILE_MEMINFO);
    TmProcSysAddGenerated(ProcDirectory, "cpuinfo", TM_PROC_FILE_CPUINFO);
    TmProcSysAddGenerated(ProcDirectory, "stat", TM_PROC_FILE_SYSSTAT);
    TmProcSysAddGenerated(ProcDirectory, "uptime", TM_PROC_FILE_UPTIME);
    TmProcSysAddGenerated(ProcDirectory, "loadavg", TM_PROC_FILE_LOADAVG);
    TmLinuxProcCreateFile(ProcDirectory, "filesystems", TmProcSysFilesystems,
                          sizeof(TmProcSysFilesystems) - 1, 0);
    TmProcSysAddCpuDirectory();
    TmLinuxSysctlAddLocked(ProcDirectory);
}
