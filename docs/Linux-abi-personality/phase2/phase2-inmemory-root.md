# Phase 2: In-Memory Root Filesystem Design

## Overview

Phase 2 implements a temporary in-memory root filesystem for Linux personality processes. This provides the basic directory structure and device nodes needed to run static Linux binaries.

## Goals

1. Provide an in-memory tmpfs-style filesystem as the root for Linux processes
2. Create standard directory structure: /bin, /usr, /etc, /dev, /proc, /tmp
3. Implement basic device nodes: null, zero, urandom, tty
4. Implement minimal /proc filesystem
5. Implement syscalls needed for static busybox

## Architecture

### Filesystem Implementation

The in-memory root filesystem will be implemented as a kernel-mode filesystem driver that:
- Stores all data in kernel memory (no disk backing)
- Provides standard POSIX filesystem semantics
- Supports basic file operations: open, read, write, close, stat
- Supports directory operations: opendir, readdir, closedir
- Supports special device files with custom read/write handlers

### Integration with Linux Personality

The filesystem will be integrated through the `BuildNamespace` hook in the Linux personality:
- Called during process creation
- Sets up the root filesystem view for the process
- Mounts the in-memory filesystem as `/`
- Creates device nodes in `/dev`
- Sets up minimal `/proc` filesystem

### Directory Structure

```
/
├── bin/          # Empty initially, will hold busybox
├── dev/          # Device nodes
│   ├── null      # /dev/null - discards all writes
│   ├── zero      # /dev/zero - returns zeros on read
│   ├── urandom   # /dev/urandom - random number generator
│   └── tty       # /dev/tty - terminal device
├── etc/          # Configuration files (empty initially)
├── proc/         # Proc filesystem
│   ├── self      # Symlink to current process
│   └── [pid]/    # Per-process directories
├── tmp/          # Temporary files
└── usr/          # User programs (empty initially)
```

### Device Node Implementation

Each device node will have custom read/write handlers:

- **/dev/null**: Discards all writes, returns EOF on read
- **/dev/zero**: Returns zeros on read, discards writes
- **/dev/urandom**: Returns random bytes on read using kernel RNG
- **/dev/tty**: Simple terminal device (initially echoes input)

### Proc Filesystem

Minimal /proc implementation providing:
- `/proc/self`: Symlink to current process PID directory
- `/proc/[pid]/`: Per-process information
  - `status`: Process status information
  - `cmdline`: Command line arguments
  - `maps`: Memory mappings
  - `stat`: Process statistics

### Syscall Implementation

Additional syscalls needed for static busybox:

**File I/O:**
- `open` / `openat` (2/257)
- `close` (3)
- `read` (0)
- `write` (1) - already implemented
- `stat` / `fstat` / `lstat` (4/5/6)
- `lseek` (8)
- `pread64` / `pwrite64` (17/18)
- `readv` / `writev` (19/20)

**Directory:**
- `getdents64` (217)
- `chdir` (80)
- `getcwd` (79)
- `mkdir` (83)
- `rmdir` (84)
- `unlink` / `unlinkat` (87/263)
- `rename` / `renameat` (82/264)

**File Control:**
- `ioctl` (16)
- `fcntl` (72)
- `dup` / `dup2` / `dup3` (32/33/292)
- `pipe` / `pipe2` (22/293)

**Memory:**
- `mmap` (9)
- `munmap` (11)
- `mprotect` (10)
- `brk` (12)

**Process:**
- `getpid` (39)
- `getppid` (110)
- `getuid` / `geteuid` / `getgid` / `getegid` (102/107/104/108)
- `exit` / `exit_group` (60/231) - already implemented

## Implementation Plan

### Step 1: In-Memory Filesystem Core
1. Create filesystem driver structure
2. Implement inode and dentry management
3. Implement basic file operations
4. Implement directory operations

### Step 2: Device Nodes
1. Implement /dev/null
2. Implement /dev/zero
3. Implement /dev/urandom
4. Implement /dev/tty

### Step 3: Proc Filesystem
1. Implement /proc/self symlink
2. Implement /proc/[pid]/ directories
3. Implement basic proc files (status, cmdline, maps, stat)

### Step 4: Integration with Linux Personality
1. Implement BuildNamespace hook
2. Mount in-memory filesystem as root
3. Create device nodes
4. Set up proc filesystem

### Step 5: Additional Syscalls
1. Implement file I/O syscalls
2. Implement directory syscalls
3. Implement file control syscalls
4. Implement memory syscalls
5. Implement process information syscalls

### Step 6: Testing
1. Test with static hello world binary
2. Test with static busybox
3. Verify all device nodes work correctly
4. Verify proc filesystem works correctly

## Acceptance Criteria

- Static busybox can execute basic commands: sh, ls, cat, echo
- File I/O works correctly
- /dev nodes are accessible and functional
- /proc provides basic process information
- System is stable and doesn't crash

## Future Work (Phase 3+)

- Dynamic linking support
- Full proc filesystem implementation
- Signal handling
- Process creation (fork, clone, execve)
- Memory management (mmap with files, shared memory)
- Networking support
