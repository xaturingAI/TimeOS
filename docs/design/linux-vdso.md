# Design: the Linux vDSO (`linux-vdso.so.1`)

Status: implemented 2026-11-14 (owner asked for a vDSO after `sendfile`,
`rseq`, `statx`, `mremap` and a real random source).

## What it is for

Linux maps a small shared library, the vDSO, into every process and passes
its address in the auxiliary vector (`AT_SYSINFO_EHDR`, 33). glibc and musl
look up `__vdso_clock_gettime`, `__vdso_gettimeofday`, `__vdso_time`,
`__vdso_getcpu` and `__vdso_clock_getres` (version `LINUX_2.6`) there and
call them instead of entering the kernel. Without one, every `clock_gettime`
is a system call; programs still work. Some programs (Go's runtime among
them) read the vDSO directly and take a slower path without it.

## Where the time comes from

The Linux `clock_gettime` system call in TimeOS already reads two fields of
the NT shared data page (`KUSER_SHARED_DATA`): `SystemTime` for the realtime
clocks and `InterruptTime` for the monotonic and boot-time clocks. NVS maps
that page read-only at `0x7FFE0000` in **every** user process
(`MiProcessCreate`, `ntoskrnl/nvs/proc/process.c`), Linux processes and
forked children included, and `execve` already leaves it in place
(`TmLinuxUnmapUserSpace`). So the vDSO reads the same fields at the same
user address, with the same consistency protocol the kernel uses
(`KeQuerySystemTime`: read `High1Time`, `LowPart`, then compare `High2Time`;
retry on a mismatch). The vDSO and the system call therefore return the
same values; the vDSO adds no new clock and no new kernel state.

Linux uses a separate `[vvar]` data page. TimeOS does not need one yet: the
shared data page plays that role. If a finer clock (time-stamp counter with
a published scale) is added later, it goes into a new read-only page next
to the vDSO, and `/proc/self/maps` shows it as `[vvar]`.

## Functions (updated 2026-11-14)

The system calls now use the kernel's precise clocks (the performance
counter, 100 ns), so the vDSO cannot return the same values from the shared
data page for those clocks: it passes them to the kernel, as Linux's vDSO does
when its clock source cannot be read from user mode.

| Symbol (also the unprefixed weak alias) | Behaviour |
|---|---|
| `__vdso_clock_gettime` | `CLOCK_REALTIME_COARSE`: `SystemTime`. `CLOCK_MONOTONIC_COARSE`: `InterruptTime` minus `InterruptTimeBias` (time spent suspended). Every other clock: the system call (228) |
| `__vdso_gettimeofday` | the system call (96) |
| `__vdso_time` | seconds of `SystemTime` (tick-based, as Linux's `time` is) |
| `__vdso_getcpu` | `RDPID` or `RDTSCP` when the processor has them: the kernel sets `TSC_AUX` to the processor number on every processor when it builds the image, and picks the variant; otherwise the system call (309) |
| `__vdso_clock_getres` | system call (229) |

Next (needs a HAL change, not done): the HAL publishes its TSC frequency;
the shared page already carries, under `TimeUpdateLock`, the per-tick base,
baseline counter, increment and shift (`KiPublishTime`), so the vDSO could then
compute the precise clocks in user mode with the kernel's own formula.

As on Linux, a bad pointer passed to the vDSO faults in user mode
(`SIGSEGV`) instead of returning `-EFAULT`. `__vdso_getrandom` (Linux 6.11)
is not exported: glibc then uses the `getrandom` system call.

## The image

Built once at first use by `ntoskrnl/tmabi/tmvdso_core.c` (no kernel
dependencies, also built by the host test), from machine code in
`ntoskrnl/tmabi/tmvdso_code.h` (assembly text, written for TimeOS, not
taken from Linux). One page: ELF header; `PT_LOAD` (read and execute,
linked at address 0), `PT_DYNAMIC`, `PT_NOTE`; `.hash` (SysV hash),
`.dynsym`, `.dynstr`, `.gnu.version`, `.gnu.version_d` (base `linux-vdso.so.1`
and `LINUX_2.6`), a `Linux` note with the version `uname` reports (6.1.0),
`.dynamic`, `.text`, and section headers so `readelf` and debuggers can read
it. No relocations, no data, no writable memory.

## Mapping

The program loader (`TmAbiLinuxLoadImage`, `tmabi_linux.c`) allocates one
page top-down in the new process, copies the image in, makes it
read-and-execute (W^X holds), records it in `LinuxData->VdsoBase`/`VdsoSize`
(shown as `[vdso]` in `/proc/<pid>/maps`), and adds `AT_SYSINFO_EHDR`. It is
ordinary private memory: `fork` copies it with the rest of the address space,
`execve` frees it with the old image and the new image gets a fresh one. A
failure to map it is not fatal: the program starts without `AT_SYSINFO_EHDR`
and libc uses system calls.

Config option `ENABLE_TM_LINUX_VDSO` (default on) leaves the vDSO out.

## Tests

- Host (`tests/host/tmvdso/run.sh`): the image passes `readelf`; it is
  loaded with the real glibc `dlopen` over a fake shared data page at
  `0x7FFE0000`, and `dlvsym(..., "LINUX_2.6")` finds every function; their
  results are checked against the fake times, including a torn
  `High1Time`/`High2Time` read that must be retried.
- QEMU (`tests/linux-abi/l9_sys.c`): `AT_SYSINFO_EHDR` is present, the
  vDSO's own symbol tables are parsed (as libc does), each function is called
  and compared with the system call, `[vdso]` is in `/proc/self/maps`, and
  the new `gettimeofday` (96) and `time` (201) system calls work. The same
  binary on real Linux is the reference. Every glibc and musl program in the
  suite now goes through the vDSO for the time.

## Limits

- Precise clocks cost a system call (see Functions); `TSC_AUX` is set once,
  when the image is first built, and is not restored after a resume from sleep.
- Placement is top-down, not randomized (strong ASLR is a later, separate
  task for every loader mapping).
- No `.eh_frame`: debuggers cannot unwind through a vDSO frame.
