# Busybox and Bash Requirements Analysis

**Date:** 2026-10-31
**Status:** Gap analysis completed

## Executive Summary

This document analyzes what's needed to get **static busybox** and **bash** fully working on TimeOS.

## Current Implementation Status

### Implemented Syscalls (79 total)

**File I/O (Basic):**
- ✅ read (0), write (1), close (3)
- ✅ lseek (8)
- ✅ stat (4), fstat (5), lstat (6), fstatat (262)
- ✅ openat (257)
- ✅ access (21)
- ✅ readlink (89)
- ✅ getcwd (79), chdir (80)

**File Operations:**
- ✅ mkdir (83), rmdir (84)
- ✅ link (86), unlink (87)
- ✅ symlink (88)
- ✅ rename (82)
- ✅ truncate (76), ftruncate (77)
- ✅ chmod (90), fchmod (91)
- ✅ chown (92), fchown (93)

**Memory Management:**
- ✅ mmap (9), munmap (11), mprotect (10)
- ✅ brk (12)

**Process Management:**
- ✅ getpid (39), getppid (110), gettid (186)
- ✅ getpgrp (111), setpgid (121)
- ✅ setsid (112), getsid (124)
- ✅ fork (57), vfork (58), clone (56)
- ✅ execve (59)
- ✅ wait4 (61)
- ✅ exit (60), exit_group (231)

**Signals (Stub implementations):**
- ⚠️ rt_sigaction (13) - STUB (returns success but doesn't actually handle signals)
- ⚠️ rt_sigprocmask (14) - STUB
- ⚠️ rt_sigreturn (15) - STUB
- ✅ kill (62)

**File Descriptors:**
- ✅ dup (32), dup2 (33), dup3 (292)
- ✅ pipe (22), pipe2 (293)
- ✅ fcntl (72), fcntl64 (25)
- ✅ ioctl (16)

**User/Group:**
- ✅ getuid (102), getgid (104)
- ✅ geteuid (107), getegid (108)

**Time:**
- ✅ clock_gettime (228), clock_getres (230)
- ✅ nanosleep (35)

**Directory Operations:**
- ✅ getdents64 (217)

**Misc:**
- ✅ uname (63)
- ✅ statfs (137), fstatfs (138)
- ✅ arch_prctl (158) - TLS support
- ✅ set_tid_address (218)
- ✅ prctl (157)

**Polling (Stub implementations):**
- ⚠️ poll (7), ppoll (270) - STUB
- ⚠️ epoll_create (232), epoll_create1 (291) - STUB

---

## What Static Busybox Needs

Busybox is a collection of ~300 Unix utilities in one binary. For **static busybox** (Phase 2 target), we need:

### Critical Missing Syscalls for Busybox

**1. Signal Handling (CRITICAL)**
- ❌ **rt_sigaction** - Need actual implementation, not just stub
- ❌ **rt_sigprocmask** - Need actual implementation
- ❌ **rt_sigreturn** - Need actual implementation
- ❌ **Signal delivery mechanism** - Need to build signal frames on user stack

**Why critical:** Busybox uses signals extensively for:
- Job control (Ctrl+C, Ctrl+Z)
- Child process termination (SIGCHLD)
- Alarm timers
- Signal-based IPC

**2. File System Operations**
- ⚠️ **open** (2) - We have openat but need open for compatibility
- ❌ **flock** (73) - File locking (used by some applets)
- ❌ **fsync** (74), fdatasync (75) - Data synchronization
- ❌ **sync** (162) - System sync
- ❌ **unlinkat** (263), mkdirat (258), etc. - *at variants
- ❌ **chroot** (161) - Change root directory

**3. Process Operations**
- ❌ **getpgid** (121) - Get process group ID
- ❌ **tcgetpgrp** / **tcsetpgrp** - Terminal process group (via ioctl)
- ❌ **setsid** - ✅ Already implemented
- ❌ **sched_yield** (24) - Yield CPU
- ❌ **getrlimit** (97), setrlimit (160) - Resource limits

**4. Time and Sleep**
- ⚠️ **nanosleep** - ✅ Implemented but may need refinement
- ❌ **gettimeofday** (96) - Fast time query
- ❌ **time** (201) - Get current time
- ❌ **alarm** (37) - Set alarm timer
- ❌ **timer_create/timer_settime** - POSIX timers

**5. Network (for network applets)**
- ❌ **socket** (41) - Create socket
- ❌ **connect** (42) - Connect to socket
- ❌ **bind** (49) - Bind socket
- ❌ **listen** (50), accept (43) - Server operations
- ❌ **sendto/recvfrom** - Socket I/O
- ❌ **select** (23), pselect6 (270) - I/O multiplexing

**6. Terminal I/O**
- ❌ **tcgetattr/tcsetattr** - Terminal attributes (via ioctl)
- ❌ **tcflow/tcflush** - Terminal flow control
- ❌ **ioctl TIOCGWINSZ** - Get window size
- ❌ **PTY support** - /dev/ptmx, /dev/pts/* (CRITICAL for interactive shell)

**7. Memory Management**
- ⚠️ **mmap** - ✅ Implemented but file-backed mappings missing
- ❌ **mremap** (25) - Remap memory
- ❌ **madvise** (28) - Memory advice
- ❌ **mincore** (27) - Check if pages are in memory

**8. User/Group Operations**
- ❌ **setuid** (105), setgid (106) - Set user/group ID
- ❌ **setreuid** (113), setregid (114) - Set real/effective IDs
- ❌ **getgroups** (115), setgroups (116) - Group list
- ❌ **setresuid/setresgid** - Set real/effective/saved IDs

**9. Misc Critical**
- ❌ **sysinfo** (99) - System information
- ❌ **syslog** (103) - Kernel log (dmesg)
- ❌ **pivot_root** (155) - Change root filesystem
- ❌ **umount2** (166) - Unmount filesystem
- ❌ **mount** (165) - Mount filesystem

---

## What Bash Specifically Needs

Bash is more complex than basic busybox applets. It needs:

### Critical for Bash

**1. Job Control (CRITICAL)**
- ❌ **Signal handling** - For Ctrl+C, Ctrl+Z, Ctrl+\\
- ❌ **Terminal process groups** - tcgetpgrp/tcsetpgrp
- ❌ **Wait for foreground/background jobs** - wait4 with proper semantics
- ❌ **SIGCHLD handling** - Know when jobs complete
- ❌ **SIGTSTP/SIGCONT** - Suspend/resume jobs

**2. Process Substitution**
- ❌ **PTY support** - For `<(cmd)` and `>(cmd)`
- ❌ **pipe2** - ✅ Already implemented

**3. Redirection and Pipes**
- ✅ **pipe/pipe2** - Already implemented
- ✅ **dup/dup2/dup3** - Already implemented
- ❌ **Better file descriptor handling** - Need to track fd modes

**4. Command Substitution**
- ❌ **Proper pipe I/O** - Need to read from pipes correctly
- ❌ **wait4** - ✅ Implemented but may need refinement

**5. Here Documents**
- ❌ **Temporary files** - /tmp support
- ❌ **File seeking** - lseek ✅ implemented

**6. Interactive Features**
- ❌ **Terminal I/O** - Line editing, history
- ❌ **Signal handling** - For Ctrl+C during input
- ❌ **Window size changes** - SIGWINCH handling

**7. Built-in Commands**
Bash has many built-ins that need various syscalls:
- `cd` - ✅ chdir implemented
- `pwd` - ✅ getcwd implemented
- `echo` - ✅ write implemented
- `read` - ✅ read implemented
- `kill` - ✅ kill implemented
- `wait` - ✅ wait4 implemented
- `trap` - ❌ Need signal handling
- `ulimit` - ❌ Need getrlimit/setrlimit
- `umask` - ❌ Need umask syscall
- `times` - ❌ Need times syscall

---

## Critical Missing Features

### 1. Signal Handling Infrastructure (CRITICAL)

**Current State:** Signal syscalls are stubs that return success but don't do anything.

**What's Needed:**
```c
// Signal delivery mechanism
- Build signal frame on user stack
- Save current context
- Set up return to signal handler
- Handle rt_sigreturn to restore context

// Signal queue management
- Per-process signal queue
- Per-thread signal queue
- Signal masks (blocked signals)
- Signal handlers table

// Signal actions
- SIG_DFL - Default action
- SIG_IGN - Ignore signal
- Custom handler function
```

**Priority:** CRITICAL - Cannot run interactive shell without this

### 2. PTY Support (CRITICAL for Interactive Shell)

**Current State:** No PTY support. We have /dev/tty but no master/slave pairs.

**What's Needed:**
```c
// /dev/ptmx - PTY master multiplexer
// /dev/pts/N - PTY slave devices

// Implementation:
- PTY master/slave pair creation
- Terminal line discipline
- Echo, canonical mode, etc.
- Window size (winsize) support
- Terminal attributes (termios)
```

**Priority:** CRITICAL - Interactive bash needs a controlling terminal

### 3. Terminal I/O (CRITICAL)

**Current State:** Basic tty support but no terminal attributes.

**What's Needed:**
```c
// ioctl commands:
- TCGETS/TCSETS - Get/set terminal attributes
- TIOCGWINSZ/TIOCSWINSZ - Get/set window size
- TIOCGPGRP/TIOCSPGRP - Get/set process group
- TIOCGPTN - Get PTY number

// termios structure:
- Input flags (IGNBRK, BRKINT, etc.)
- Output flags (OPOST, ONLCR, etc.)
- Control flags (CSIZE, PARENB, etc.)
- Local flags (ECHO, ICANON, ISIG, etc.)
- Special characters (VINTR, VQUIT, VERASE, etc.)
```

**Priority:** CRITICAL - Needed for job control and line editing

### 4. File-backed mmap (HIGH)

**Current State:** Only MAP_ANONYMOUS is implemented.

**What's Needed:**
```c
// File-backed memory mapping
- Map file contents into memory
- Handle shared/private mappings
- Support read/write/exec permissions
- Handle page faults
- Sync changes back to file (for MAP_SHARED)
```

**Priority:** HIGH - glibc and many programs use file-backed mmap

### 5. Resource Limits (MEDIUM)

**What's Needed:**
```c
- getrlimit/setrlimit - CPU time, file size, data size, stack size, etc.
- prctl PR_GET_NO_NEW_PRIVS / PR_SET_NO_NEW_PRIVS
```

**Priority:** MEDIUM - bash uses ulimit, some programs check limits

### 6. Network Sockets (MEDIUM for Phase 2, HIGH for Phase 3+)

**What's Needed:**
```c
- socket(), bind(), listen(), accept(), connect()
- send(), recv(), sendto(), recvfrom()
- select(), poll(), epoll()
- Unix domain sockets
- TCP/UDP over IPv4/IPv6
```

**Priority:** MEDIUM - Not needed for basic busybox, but needed for network applets

---

## Prioritized Implementation Plan

### Phase 2a: Minimal Static Busybox (1-2 weeks)

**Goal:** Run basic busybox applets: `sh`, `ls`, `cat`, `echo`, `cp`, `grep`, `sed`

**Must Have:**
1. ✅ **Signal handling** - At least SIGINT, SIGCHLD, SIGTERM
2. ✅ **File operations** - Most are done, just need open() wrapper
3. ✅ **Basic terminal I/O** - ioctl TCGETS/TCSETS for basic termios

**Estimated Effort:** 1-2 weeks

### Phase 2b: Interactive Shell (2-3 weeks)

**Goal:** Run interactive bash with job control

**Must Have:**
1. ✅ **Complete signal handling** - All signals, signal frames, rt_sigreturn
2. ✅ **PTY support** - /dev/ptmx, /dev/pts/*
3. ✅ **Terminal process groups** - tcgetpgrp/tcsetpgrp
4. ✅ **Job control signals** - SIGTSTP, SIGCONT, SIGTTIN, SIGTTOU

**Estimated Effort:** 2-3 weeks

### Phase 2c: Full Busybox (3-4 weeks)

**Goal:** Run all busybox applets including network tools

**Must Have:**
1. ✅ **Network sockets** - TCP/UDP, Unix domain
2. ✅ **File-backed mmap** - Map files into memory
3. ✅ **Resource limits** - getrlimit/setrlimit
4. ✅ **Advanced terminal I/O** - Line editing, window size

**Estimated Effort:** 3-4 weeks

---

## Specific Syscall Priority List

### CRITICAL (Must have for basic functionality)

1. **Signal handling infrastructure**
   - rt_sigaction (actual implementation)
   - rt_sigprocmask (actual implementation)
   - rt_sigreturn (actual implementation)
   - Signal delivery mechanism

2. **Terminal I/O**
   - ioctl TCGETS/TCSETS
   - ioctl TIOCGWINSZ/TIOCSWINSZ
   - ioctl TIOCGPGRP/TIOCSPGRP

3. **PTY support**
   - /dev/ptmx device
   - /dev/pts/* devices
   - PTY master/slave pair creation

### HIGH (Needed for most programs)

4. **File operations**
   - open (2) - wrapper around openat
   - flock (73)
   - fsync (74), fdatasync (75)

5. **Memory management**
   - File-backed mmap
   - mremap (25)

6. **Process management**
   - getrlimit (97), setrlimit (160)
   - umask (95)

### MEDIUM (Needed for advanced features)

7. **Network**
   - socket (41), bind (49), listen (50), accept (43), connect (42)
   - send/recv family
   - select (23), poll (7)

8. **Time**
   - gettimeofday (96)
   - time (201)

9. **User/Group**
   - setuid (105), setgid (106)
   - getgroups (115), setgroups (116)

### LOW (Nice to have)

10. **Misc**
    - sysinfo (99)
    - syslog (103)
    - mount/umount

---

## Implementation Recommendations

### 1. Start with Signal Handling

**Why:** Every interactive program needs signals. Bash, busybox sh, vim, less - all need SIGINT for Ctrl+C.

**Approach:**
```c
// 1. Add signal mask to process/thread data
typedef struct _TM_LINUX_PROCESS_DATA {
    // ... existing fields ...
    ULONG64 SignalMask;           // Blocked signals
    ULONG64 PendingSignals;       // Pending signals
    PVOID SignalHandlers[64];     // Signal handler addresses
} TM_LINUX_PROCESS_DATA;

// 2. Implement signal delivery
NTSTATUS TmLinuxDeliverSignal(PEPROCESS Process, ULONG Signal);

// 3. Build signal frame on user stack
NTSTATUS TmLinuxBuildSignalFrame(PKTRAP_FRAME Frame, ULONG Signal);

// 4. Implement rt_sigreturn
NTSTATUS TmLinuxSigreturn(PKTRAP_FRAME Frame);
```

### 2. Add Terminal I/O

**Why:** Needed for job control and line editing.

**Approach:**
```c
// Add termios structure to tty device
typedef struct _TM_LINUX_TERMIOS {
    ULONG c_iflag;
    ULONG c_oflag;
    ULONG c_cflag;
    ULONG c_lflag;
    UCHAR c_cc[19];  // Special characters
} TM_LINUX_TERMIOS;

// Implement ioctl handlers
case TCGETS: // Get terminal attributes
case TCSETS: // Set terminal attributes
case TIOCGWINSZ: // Get window size
case TIOCSWINSZ: // Set window size
```

### 3. Implement PTY Support

**Why:** Interactive bash needs a controlling terminal.

**Approach:**
```c
// Create PTY master device
NTSTATUS TmfsCreatePtyMaster(OUT PTMFS_FILE *MasterFile);

// Create PTY slave device
NTSTATUS TmfsCreatePtySlave(IN PTMFS_FILE Master, OUT PTMFS_FILE *SlaveFile);

// Implement /dev/ptmx
// Implement /dev/pts/N

// Add PTY-specific operations
NTSTATUS TmPtyRead(PTMFS_FILE File, PVOID Buffer, ULONG Count, PULONG BytesRead);
NTSTATUS TmPtyWrite(PTMFS_FILE File, PVOID Buffer, ULONG Count, PULONG BytesWritten);
```

### 4. Add File-backed mmap

**Why:** glibc uses file-backed mmap for shared libraries.

**Approach:**
```c
// Extend mmap implementation
if (!(flags & MAP_ANONYMOUS))
{
    // Get file from fd
    PTMFS_FILE File = TmfsGetFileFromFd(fd);
    
    // Create VMA (Virtual Memory Area) for file mapping
    // Set up page fault handler to read from file
    // Handle shared/private mappings
}
```

---

## Testing Plan

### Test 1: Basic Busybox Applets
```bash
# Test basic commands
/bin/busybox ls /
/bin/busybox cat /etc/passwd
/bin/busybox echo "Hello, World!"
/bin/busybox cp /bin/busybox /tmp/busybox_copy
```

**Expected:** All commands complete successfully.

### Test 2: Interactive Shell
```bash
# Start interactive shell
/bin/bash

# Test basic operations
ls
cd /tmp
pwd
echo "test" > test.txt
cat test.txt
```

**Expected:** Shell responds to input, Ctrl+C works, job control works.

### Test 3: Job Control
```bash
# Start background job
sleep 100 &

# Check jobs
jobs

# Suspend foreground job
vim  # Then press Ctrl+Z

# Resume job
fg
```

**Expected:** Job control works, can suspend/resume/background jobs.

### Test 4: Signal Handling
```bash
# Test signal handling
trap 'echo "Caught SIGINT"' INT
kill -INT $$

# Test SIGCHLD
sleep 10 &
wait
```

**Expected:** Signals are delivered correctly.

---

## Conclusion

**Current Status:** We have ~79 syscalls implemented, which covers basic file I/O, memory management, and process management. However, critical features for interactive shells are missing:

1. ❌ **Signal handling** - Currently stubs
2. ❌ **PTY support** - Not implemented
3. ❌ **Terminal I/O** - Missing termios
4. ⚠️ **File-backed mmap** - Only anonymous mappings

**Estimated Time to Busybox:**
- Static busybox (basic applets): 1-2 weeks
- Interactive bash: 2-3 weeks (with signal handling and PTY)
- Full busybox with network: 3-4 weeks

**Next Steps:**
1. Implement signal handling infrastructure (CRITICAL)
2. Add terminal I/O support (CRITICAL)
3. Implement PTY support (CRITICAL)
4. Add file-backed mmap (HIGH)
5. Test with static busybox

**Success Criteria:**
- Static busybox runs basic commands (ls, cat, echo, cp)
- Interactive bash starts and responds to input
- Job control works (Ctrl+C, Ctrl+Z, fg, bg)
- Signal handling works (trap, kill)
