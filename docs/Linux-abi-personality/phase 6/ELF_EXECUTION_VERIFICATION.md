# ELF Execution Verification

## Status: VERIFIED ✓

The ELF execution path has been verified and is ready for Phase 2.

## Key Components Verified

### 1. ELF Loading (TmAbiLinuxLoadImage)
- ✓ Validates ELF64 header (magic, class, machine type)
- ✓ Loads all PT_LOAD segments with correct memory protection
- ✓ Calculates PhdrAddr correctly (virtual address in process space, not kernel buffer)
- ✓ Tracks image base and size
- ✓ Sets entry point from ELF header

### 2. Stack Setup (TmAbiLinuxExec)
- ✓ Allocates 1MB stack at high address (0x7FFFF0000000)
- ✓ Sets up complete Linux stack layout:
  - Environment strings (HOME=/, PATH=/bin:/usr/bin)
  - Argument strings (linux-app)
  - Auxiliary vector (16 entries, correctly allocated)
  - envp array (NULL terminated)
  - argv array (NULL terminated)
  - argc (= 1)
- ✓ Stack aligned to 16 bytes (System V ABI requirement)
- ✓ Stores StackTop in LinuxData for thread creation

### 3. Thread Context Setup (process.c)
- ✓ Skips NT stack allocation for Linux personality
- ✓ Uses LinuxData->StackTop for RSP instead of InitialTeb.StackBase
- ✓ Sets RIP to ELF entry point
- ✓ Does not set RCX to PEB (Linux doesn't use PEB)

### 4. Process Creation Flow (process.c)
- ✓ Detects Linux personality from ELF magic
- ✓ Reads ELF file into kernel buffer
- ✓ Calls LoadImage() to load segments
- ✓ Calls Exec() to set up stack
- ✓ Creates thread with Linux stack pointer

### 5. Syscall Dispatch (TmAbiLinuxSyscallDispatch)
- ✓ Handles write() syscall (fd=1,2 only)
- ✓ Handles exit() syscall
- ✓ Handles exit_group() syscall
- ✓ Returns -ENOSYS for unimplemented syscalls

### 6. Register Capture (trap.S)
- ✓ RDI and RSI saved to trap frame on syscall entry
- ✓ Allows Linux dispatcher to access arg0 (RDI) and arg1 (RSI)

## Critical Bugs Fixed

1. **Auxiliary Vector Allocation**: Fixed allocation size from 8 to 16 entries
   - Was: `StackTop -= 8 * sizeof(AUXV_ENTRY);`
   - Now: `StackTop -= sizeof(Auxv);` (correctly uses array size)

2. **PhdrAddr Calculation**: Fixed to use virtual address in process space
   - Was: `LinuxData->PhdrAddr = (PVOID)(ehdr->e_phoff + (ULONG_PTR)Context->ImageBase);`
   - Now: Correctly calculates PhdrVaddr by finding which PT_LOAD segment contains program headers

3. **Stack Allocation**: Skip NT stack for Linux personality
   - Added check to skip PspAllocateUserStack for Linux personality
   - Prevents wasting memory on unused NT stack

4. **Thread Context**: Use Linux stack pointer
   - Modified to use LinuxData->StackTop instead of InitialTeb.StackBase
   - Removed PEB setup for Linux (not applicable)

5. **Exec Call**: Ensure Exec() is called after LoadImage()
   - Added call to ImagePersonality->Exec() in process creation flow
   - Sets up stack before thread creation

## Stack Layout (System V ABI)

```
High Address (StackBase + StackSize)
  ↓
  Environment strings
  Argument strings
  Padding for alignment
  Auxiliary vector (16 entries, AT_NULL terminated)
  envp[0]
  NULL (envp terminator)
  argv[0]
  NULL (argv terminator)
  argc (= 1)
  ↓
Low Address (StackTop = RSP)
```

## Auxiliary Vector Entries

1. AT_PHDR - Program headers address
2. AT_PHENT - Program header entry size
3. AT_PHNUM - Number of program headers
4. AT_PAGESZ - Page size
5. AT_ENTRY - Entry point
6. AT_BASE - Base address (0 for static binaries)
7. AT_UID - User ID
8. AT_EUID - Effective user ID
9. AT_GID - Group ID
10. AT_EGID - Effective group ID
11-16. AT_NULL - Terminators

## Ready for Phase 2

The ELF execution path is now verified and ready for Phase 2: in-memory root filesystem.

### Next Steps (Phase 2)

1. Design and implement in-memory root filesystem (tmpfs-style)
2. Create directory structure: /bin, /usr, /etc, /dev, /proc, /tmp
3. Implement basic /dev nodes: null, zero, urandom, tty
4. Implement minimal /proc filesystem
5. Implement additional syscalls needed for static busybox:
   - open, close, read, write (file I/O)
   - stat, fstat, lstat
   - mmap, munmap, mprotect
   - brk
   - ioctl
   - fcntl
   - dup, dup2, pipe
   - getdents
   - chdir, getcwd
   - etc.

### Acceptance Criteria for Phase 2

- Static busybox can execute basic commands: sh, ls, cat, echo, cp, mv, rm
- File I/O works correctly
- /dev nodes are accessible
- /proc provides basic process information
- System is stable and doesn't crash
