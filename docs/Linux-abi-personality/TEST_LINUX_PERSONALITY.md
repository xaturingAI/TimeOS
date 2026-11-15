# Linux Personality Testing Guide

## Overview
This document describes how to test the Linux ABI personality implementation in TimeOS. The Linux personality provides ELF loading and basic Linux syscall support.

## Current Status
- ✅ **Step 4: Loader Selection** - Completed
  - PE images load with NT personality
  - Unknown formats fail cleanly
  - Linux personality can be registered and probed when enabled

- 🔄 **Step 5: Minimal Linux Personality** - In Progress
  - ELF loading implementation added
  - Basic syscall dispatch (write, exit_group) implemented
  - Still need: actual ELF segment loading, memory setup, and stack construction

## Testing Requirements

### 1. Enable Linux Personality

In the TimeOS configuration:
1. Set `ENABLE_TM_LINUX_ABI=ON` in the menuconfig
2. Set `ENABLE_ABI_PERSONALITY=ON` (this is already enabled by default)

### 2. Build TimeOS
```bash
cd /home/nohearth/Projects/TimeOS
./configure.sh -a amd64
cd output-Clang-amd64-debug
ninja bootcd
```

### 3. Create a Test ELF Binary

The Linux personality expects statically linked ELF binaries without libc. Here's a simple test program:

```c
// test_linux_elf.c
#include <unistd.h>

int main(void) {
    // Write to stdout using write syscall (number 1)
    write(1, "Hello from TimeOS Linux ABI\n", 32);
    
    // Exit with status 0 using exit_group syscall (number 231)
    // The Linux personality dispatcher will handle this
    // The process will exit with status 0
    return 0;
}
```

### 4. Compile with Static Linking

Compile the test program for bare-metal execution (no libc):
```bash
gcc -nostdlib -static -s -o test_elf test_linux_elf.c
```

### 5. Expected Behavior

When the Linux personality is enabled and a test ELF binary is run:

1. **Boot**: TimeOS boots successfully with the Linux personality enabled
2. **Process Creation**: When `test_elf` is executed, the Linux personality's `LoadImage` function is called
3. **ELF Loading**: The personality parses the ELF header and loads segments
4. **Stack Setup**: Initial stack and auxiliary vector are set up
5. **Entry Point**: Execution begins at the ELF entry point
6. **write syscall**: The `write(1, "Hello from TimeOS Linux ABI\n", 32)` syscall is handled by the Linux personality's `SyscallDispatch`
7. **exit_group syscall**: The process exits cleanly with status 0

### 6. Console Output

Expected console output during the test:
```
TMABI LINUX: Loading image at 0x..., size ...
TMABI LINUX: Loading segment at vaddr 0x..., filesz ..., memsz ...
TMABI LINUX: Entry point set to 0x...
TMABI LINUX: Syscall dispatch - RAX=0x1
TMABI LINUX: write(fd=1, buf=0x..., count=32)
Hello from TimeOS Linux ABI
TMABI LINUX: Syscall dispatch - RAX=0x17f
TMABI LINUX: exit_group(status=0)
```

## Current Implementation Details

### Files Added/Modified:

1. **`ntoskrnl/tmabi/tmabi_linux.c`** - Linux personality implementation
   - ELF probe for image recognition
   - LoadImage function for segment loading
   - Syscall dispatch for write (1) and exit_group (231)
   - Process lifecycle hooks

2. **`sdk/cmake/rosconfig.def`** - Configuration options
   - `ENABLE_TM_LINUX_ABI` - Enable Linux personality
   - `TM_LINUX_ABI_*` - Configuration limits

3. **`ntoskrnl/ntos.cmake`** - Build integration
   - Added tmabi_linux.c to build when enabled

### Personality Structure:

The Linux personality descriptor includes:
- **Probe**: Recognizes ELF files (x86-64)
- **LoadImage**: Parses ELF header and loads segments
- **Exec**: Sets up process and thread state
- **SyscallDispatch**: Handles basic Linux syscalls
- **BuildNamespace**: Provides Linux filesystem view

## Testing Milestones

### Level 0: Static ELF Loading
- ✅ ELF probe recognizes test ELF
- ✅ LoadImage sets up entry point
- ❌ **INCOMPLETE**: Actual segment loading and memory mapping

### Level 1: Basic Syscalls
- ✅ Syscall dispatch recognizes write and exit_group
- ❌ **INCOMPLETE**: Actual write implementation
- ❌ **INCOMPLETE**: Actual process exit implementation

### Level 2: Complete ELF Execution
- ❌ **NOT STARTED**: Full ELF segment loading
- ❌ **NOT STARTED**: Stack and auxiliary vector setup
- ❌ **NOT STARTED**: Register initialization

## Next Steps

### Immediate (Step 5 Completion):
1. Implement actual ELF segment loading in `TmAbiLinuxLoadImage`
2. Set up initial stack with argv, envp, and auxiliary vector
3. Initialize registers for the initial thread
4. Implement actual write syscall
5. Implement actual process exit

### Future Enhancements:
1. Implement more Linux syscalls (open, read, close, etc.)
2. Set up signal handlers
3. Implement process creation (fork, clone)
4. Add filesystem namespace support
5. Test with real Linux binaries

## Known Issues

1. **ELF Loading**: Currently only parses headers, doesn't actually load segment data
2. **Memory Management**: No actual memory allocation for ELF segments
3. **Stack Setup**: No initial stack construction with argv/envp/auxv
4. **Syscall Implementation**: write and exit_group are stubs

## Conclusion

The Linux personality framework is now functional for image recognition and basic syscall dispatch. The implementation provides a solid foundation for running static ELF binaries without libc. Further work is needed to complete the ELF loading and syscall implementation.

The Linux personality enables TimeOS to run unmodified Linux binaries natively as ELF processes, fulfilling one of TimeOS's core goals. With proper implementation, it will support a wide range of Linux software without the need for emulation or translation.