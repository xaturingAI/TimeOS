# Architecture Notes

Verified by reading the source in this tree. Every claim below names the file
and line it came from. Anything not verified is marked **unverified**.

## 1. System call entry (x86-64)

The chain is: `syscall` instruction -> `KiSystemCallEntry64` (assembly) ->
`KiSystemCallHandler` (C, returns a function pointer) -> the `Nt*` routine ->
`KiSystemServiceExit` -> `sysretq`.

| Step | Location |
|------|----------|
| LSTAR / CSTAR programmed | `ntoskrnl/ke/amd64/kiinit.c:222-223` |
| 64-bit entry stub | `ntoskrnl/ke/amd64/trap.S:1047` (`KiSystemCallEntry64`) |
| 32-bit entry stub | `ntoskrnl/ke/amd64/trap.S:1310` (`KiSystemCallEntry32`) |
| Decode + dispatch | `ntoskrnl/ke/amd64/traphandler.c:205` (`KiSystemCallHandler`) |
| Return to user | `ntoskrnl/ke/amd64/trap.S:1129` (`KiSystemServiceExit`) |

What the stub saves before calling C:

- `RAX` -> `KTRAP_FRAME.Rax` (this is the system call number)
- `RCX` (user return address) -> `KTRAP_FRAME.Rip`
- `RDX`, `R8`, `R9` -> their trap frame slots
- `R10` -> `KTRAP_FRAME.Rcx` (R10 is NT's first argument on x64)
- `R11` (RFLAGS) -> `KTRAP_FRAME.EFlags`
- `RBP`, `RSP`, segment selectors, MXCSR, debug registers

**`RDI` and `RSI` are not saved in the trap frame.** They are Win64
nonvolatile registers, so they survive the call into the C handler, and the
stub relies on that when it calls the `Nt*` routine. This matters for a Linux
personality: Linux passes `arg0` in `RDI` and `arg1` in `RSI`, so a Linux
dispatcher cannot read them from the trap frame as it stands. They must either
be spilled into free trap frame slots by the entry stub, or captured by a small
assembly thunk before the C dispatcher runs.

`KiSystemCallHandler` returns the address of the `Nt*` routine. The stub
reloads `RCX`, `RDX`, `R8`, `R9` from the trap frame and executes `call rax`.
The value left in `RAX` by that call is what `sysretq` hands back to user mode.
`KTRAP_FRAME.Rax` is *not* the return slot on this path.

## 2. Service table selection

`KiSystemCallHandler` reads the service number from `TrapFrame->Rax`, splits it
into a table index (`TABLE_OFFSET_BITS`, `TABLE_NUMBER_BITS`) and a service
index, and selects a `KSERVICE_TABLE_DESCRIPTOR`. On this tree
(`NTDDI_VERSION >= NTDDI_LONGHORN`, amd64) it derives the descriptor from
`KeServiceDescriptorTable` or `KeServiceDescriptorTableShadow`, chosen by
`Thread->GuiThread`. The older `Thread->ServiceTable` path is compiled out.

The descriptor supplies `Limit`, the per-service stack-byte table (`Number[]`)
and the routine pointer table (`Base[]`). Argument count drives a copy loop that
pulls arguments from the user stack into a kernel copy below the trap frame.

## 3. Process creation

`PspCreateProcess` is in `ntoskrnl/ps/process.c:355`. It:

1. `ObCreateObject(..., sizeof(EPROCESS), ...)` and then
   `RtlZeroMemory(Process, sizeof(EPROCESS))` (`ps/process.c:437-456`).
2. Initialises the address space with `MmInitializeProcessAddressSpace`,
   passing the image section when there is one.
3. Maps the system DLL (`PspMapSystemDll`).
4. Allocates the PID in `PspCidTable` and the process handle.

`NtCreateUserProcess` (`ps/process.c:2557`) is the Vista+ combined
process-and-thread creation entry. It opens the image, creates a section with
`MmCreateSection`, calls `PspCreateProcess`, then `PspCreateThread`.

There is no per-process "which ABI am I" state in the base tree. TimeOS adds
`EPROCESS.AbiPersonality` and `EPROCESS.AbiProcessData`, appended at the end of
`EPROCESS` so that no existing offset moves
(`sdk/include/ndk/pstypes.h`).

## 4. Image loading

Image loading is section based and PE specific. The loader reads the image into
a section, `MmGetSectionImageInformation` extracts machine and entry point, and
`MmMapViewOfSection` maps it into the new address space. Relocation and import
processing are done by the user-mode loader (`ntdll`), not the kernel.

There is no ELF path. A personality `LoadImage` hook has to bring its own
mapping logic, and for ELF that means parsing `PT_LOAD` and building an initial
stack with the auxiliary vector.

## 5. Thread context, GS and FS

- Kernel GS base is the PCR (`MSR_GS_BASE`, `ke/amd64/kiinit.c:171`). Entry
  stubs `swapgs` on the way in and out (`trap.S:1056`, `trap.S:1215`).
- `KiSystemCallHandler` uses `__addgsdword` to bump `KPCR.Prcb.KeSystemCalls`.
- The context switch (`ke/amd64/ctxswitch.S`) does not switch an FS base. On
  x64 the TEB is reached through GS. WoW64 uses the FS descriptor, and
  `KiSystemServiceExit` refreshes it with `mov dx, fs; mov fs, dx` after a
  context switch (`trap.S:1198-1200`).
- **There is no per-thread FS base for Linux TLS.** A Linux personality needs
  one: `MSR_FS_BASE` saved and restored per thread, plus `arch_prctl`. This is
  not implemented.

## 6. Object namespace and drive letters

The object manager lives in `ntoskrnl/ob/`. Devices are reachable under
`\Device\...` and exposed to Win32 through `\??\` symbolic links. Drive letters
are Win32-level `\DosDevices\C:` symlinks into the object namespace, not a
kernel concept. A Linux personality can therefore build a completely different
path view without touching the object manager.

## 7. Job objects and silos

Job objects exist (`ntoskrnl/ps/job.c`). `EPROCESS` has a `ServerSilo` field
(`pstypes.h`, `C_ASSERT(FIELD_OFFSET(EPROCESS, ServerSilo) == 0x6B0)` on ARM64).
**Unverified:** whether the silo field is backed by a working implementation in
this tree. This needs a dedicated read of the silo code before any jail design
relies on it.

## 8. Build configuration (TUI)

- Option definitions: `sdk/cmake/rosconfig.def` (kconfig-style text).
- CMake defaults: `sdk/cmake/config.cmake`.
- Front end: `menuconfig.sh` -> `sdk/tools/rosconfig`.
- Selections land in `<output-dir>/.rosconfig/overrides.cmake`, which
  `PreLoad.cmake` includes. Each option becomes a CMake cache variable and can
  be consumed with `if(...)` in `ntos.cmake`.

TimeOS options added so far:

| Option | Default | Effect |
|--------|---------|--------|
| `ENABLE_ABI_PERSONALITY` | on | builds `ntoskrnl/tmabi/` and enables the per-process personality field and syscall hook |

## 9. Naming collision to be aware of

`ntoskrnl/tm/` is the NT **Transaction Manager** (`TmTransactionManagerObjectType`,
`TmpTransactionNamespace`, ...), not TimeOS code. The `Tm` prefix in
`AGENTS.md` therefore collides with existing NT symbols for anything beyond the
specific `TmAbi*` / `TmNs*` / `TmCap*` names it lists. New TimeOS code uses
those longer prefixes and never bare `Tm*`.

## 10. What this means for the personality framework

- The syscall hook belongs in `KiSystemCallHandler`, before service-number
  decoding. It is a single pointer load and compare on the NT path.
- A non-NT personality must return a "do nothing" routine to the assembly stub,
  because the stub always executes `call rax` and takes the return value in
  `RAX`.
- The Linux personality needs `RDI`/`RSI` capture that the NT path does not
  provide (section 1).
- Process personality state is set in `PspCreateProcess` and inherited from the
  parent.
- Image selection by magic bytes can reuse the section the loader already
  created; the first page is enough for probing.
