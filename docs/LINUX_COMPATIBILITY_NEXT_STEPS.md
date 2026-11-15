# Linux Compatibility - Next Steps Roadmap

**Date:** 2026-11-01
**Status:** Phase 2B complete, planning Phase 3 and beyond

## Executive Summary

Phase 2B is now complete with:
- ✅ Signal handling infrastructure (rt_sigaction, rt_sigprocmask, rt_sigreturn)
- ✅ Terminal I/O support (termios, window size, process groups)
- ✅ File operations (open, file-backed mmap)
- ✅ Resource limits (getrlimit/setrlimit)
- ✅ PTY support (/dev/ptmx, /dev/pts/*)
- ✅ Flow control (XON/XOFF) and line discipline
- ✅ Library search paths (RPATH, RUNPATH, ld.so.conf, ld.so.cache)

Now we need to plan the next phases to achieve full Linux compatibility.

---

## Current State Analysis

### What Works (Phase 2B)
1. **Static ELF binaries** - Can load and execute static Linux binaries
2. **Basic syscalls** - ~60 syscalls implemented (file I/O, memory, process management)
3. **Dynamic linking framework** - ELF loader, symbol resolution, relocations
4. **Library search** - Full Linux search order (LD_LIBRARY_PATH, RPATH, RUNPATH, ld.so.cache, ld.so.conf)
5. **Terminal support** - PTY devices, line discipline, flow control
6. **Signal handling** - Basic signal delivery and context restoration

### What's Missing (Phase 3+)
1. **Full glibc support** - Many glibc functions not yet implemented
2. **Network stack** - No socket/networking syscalls
3. **Filesystem completeness** - Missing many file operations
4. **Process management** - Incomplete fork/clone/exec implementation
5. **IPC mechanisms** - No pipes, shared memory, message queues
6. **Security** - No user/group permissions, no capabilities

---

## Phase 3: Core Syscall Completion

### Priority 1: Critical Missing Syscalls

These syscalls are absolutely required for basic Linux programs to work:

#### Process Management
```c
// Fork/Clone - Process creation
- sys_fork (57)          // Create child process
- sys_vfork (58)         // Create child and suspend parent
- sys_clone (56)         // Create thread/process with flags
- sys_wait4 (61)         // Wait for child process
- sys_waitid (247)       // Modern wait interface

// Process control
- sys_execve (59)        // Execute program
- sys_exit (60)          // Exit process
- sys_exit_group (231)   // Exit all threads
- sys_getpid (39)        // Get process ID
- sys_getppid (110)      // Get parent process ID
```

#### File System Operations
```c
// File descriptors
- sys_dup (32)           // Duplicate file descriptor
- sys_dup2 (33)          // Duplicate to specific fd
- sys_dup3 (292)         // Duplicate with flags
- sys_fcntl (72)         // File control
- sys_ioctl (16)         // Device control

// File operations
- sys_read (0)           // Read from file
- sys_write (1)          // Write to file
- sys_pread64 (17)       // Read with offset
- sys_pwrite64 (18)      // Write with offset
- sys_readv (19)         // Read vector
- sys_writev (20)        // Write vector
- sys_lseek (8)          // Seek in file
- sys_ftruncate (77)     // Truncate file
- sys_fsync (74)         // Sync file to disk
- sys_fdatasync (75)     // Sync file data

// File metadata
- sys_stat (4)           // Get file status
- sys_fstat (5)          // Get file status by fd
- sys_lstat (6)          // Get file status (no follow)
- sys_access (21)        // Check file access
- sys_chmod (90)         // Change file mode
- sys_chown (92)         // Change file owner
- sys_utime (132)        // Change file times
- sys_utimes (235)       // Change file times (microsecond)
```

#### Memory Management
```c
- sys_mmap (9)           // Map memory
- sys_mprotect (10)      // Change memory protection
- sys_munmap (11)        // Unmap memory
- sys_brk (12)           // Change program break
- sys_mremap (25)        // Remap memory
- sys_madvise (28)       // Memory advice
- sys_mincore (27)       // Check if pages in memory
```

#### Time
```c
- sys_time (201)         // Get time
- sys_gettimeofday (96)  // Get time of day
- sys_settimeofday (164) // Set time of day
- sys_nanosleep (35)     // High-resolution sleep
- sys_clock_gettime (228)// Get clock time
- sys_clock_settime (227)// Set clock time
```

### Priority 2: High Impact Syscalls

These syscalls are needed for more complex programs:

#### IPC (Inter-Process Communication)
```c
// Pipes
- sys_pipe (22)          // Create pipe
- sys_pipe2 (293)        // Create pipe with flags

// Shared memory
- sys_shmget (29)        // Get shared memory segment
- sys_shmat (30)         // Attach shared memory
- sys_shmdt (31)         // Detach shared memory
- sys_shmctl (32)        // Control shared memory

// Message queues
- sys_msgget (33)        // Get message queue
- sys_msgsnd (34)        // Send message
- sys_msgrcv (35)        // Receive message
- sys_msgctl (36)        // Control message queue

// Semaphores
- sys_semget (37)        // Get semaphore
- sys_semop (38)         // Semaphore operation
- sys_semctl (39)        // Control semaphore
```

#### Signals (Advanced)
```c
- sys_kill (62)          // Send signal
- sys_tgkill (234)       // Send signal to thread
- sys_sigaltstack (131)  // Set alternate signal stack
- sys_rt_sigsuspend (130)// Suspend for signal
- sys_rt_sigtimedwait (128)// Wait for signal with timeout
```

#### User/Group Management
```c
- sys_getuid (102)       // Get user ID
- sys_getgid (104)       // Get group ID
- sys_geteuid (107)      // Get effective user ID
- sys_getegid (108)      // Get effective group ID
- sys_setuid (105)       // Set user ID
- sys_setgid (106)       // Set group ID
- sys_setreuid (113)     // Set real/effective user ID
- sys_setregid (114)     // Set real/effective group ID
- sys_getgroups (115)    // Get group list
- sys_setgroups (116)    // Set group list
```

### Priority 3: Medium Impact Syscalls

#### File System (Advanced)
```c
// Directory operations
- sys_chdir (80)         // Change directory
- sys_fchdir (81)        // Change directory by fd
- sys_getcwd (79)        // Get current directory
- sys_chroot (161)       // Change root directory
- sys_mkdir (83)         // Create directory
- sys_rmdir (84)         // Remove directory

// File operations
- sys_link (86)          // Create hard link
- sys_unlink (87)        // Delete file
- sys_symlink (88)       // Create symbolic link
- sys_readlink (89)      // Read symbolic link
- sys_rename (82)        // Rename file
- sys_truncate (76)      // Truncate file

// Mount operations
- sys_mount (165)        // Mount filesystem
- sys_umount2 (166)      // Unmount filesystem
- sys_pivot_root (155)   // Change root filesystem
```

#### Process Management (Advanced)
```c
- sys_setpgid (109)      // Set process group
- sys_getpgid (121)      // Get process group
- sys_setsid (112)       // Create new session
- sys_getsid (124)       // Get session ID
- sys_getpriority (140)  // Get process priority
- sys_setpriority (141)  // Set process priority
- sys_sched_yield (24)   // Yield CPU
- sys_sched_getaffinity (204)// Get CPU affinity
- sys_sched_setaffinity (203)// Set CPU affinity
```

---

## Phase 4: Network Stack Implementation

### Critical Network Syscalls

#### Socket Operations
```c
- sys_socket (41)        // Create socket
- sys_connect (42)       // Connect to address
- sys_accept (43)        // Accept connection
- sys_bind (49)          // Bind to address
- sys_listen (50)        // Listen for connections
- sys_accept4 (288)      // Accept with flags
- sys_shutdown (48)      // Shutdown socket
```

#### Socket I/O
```c
- sys_send (44)          // Send data
- sys_recv (45)          // Receive data
- sys_sendto (44)        // Send to address
- sys_recvfrom (45)      // Receive from address
- sys_sendmsg (46)       // Send message
- sys_recvmsg (47)       // Receive message
- sys_sendmmsg (307)     // Send multiple messages
- sys_recvmmsg (299)     // Receive multiple messages
```

#### Socket Options
```c
- sys_getsockopt (55)    // Get socket options
- sys_setsockopt (54)    // Set socket options
- sys_getsockname (51)   // Get socket name
- sys_getpeername (52)   // Get peer name
```

#### Socket Multiplexing
```c
- sys_select (23)        // Synchronous I/O multiplexing
- sys_pselect6 (270)     // Synchronous I/O multiplexing with signals
- sys_poll (7)           // Wait for events
- sys_ppoll (271)        // Wait for events with signals
- sys_epoll_create (213) // Create epoll instance
- sys_epoll_create1 (291)// Create epoll instance with flags
- sys_epoll_ctl (214)    // Control epoll instance
- sys_epoll_wait (215)   // Wait for epoll events
- sys_epoll_pwait (281)  // Wait for epoll events with signals
```

### Network Protocol Support

#### IPv4/IPv6
- TCP support
- UDP support
- Raw sockets
- Multicast support

#### Unix Domain Sockets
- SOCK_STREAM (connection-oriented)
- SOCK_DGRAM (datagram)
- SOCK_SEQPACKET (sequenced packets)

---

## Phase 5: Filesystem Completeness

### Missing Filesystem Features

#### Extended Attributes
```c
- sys_setxattr (188)     // Set extended attribute
- sys_getxattr (191)     // Get extended attribute
- sys_listxattr (194)    // List extended attributes
- sys_removexattr (197)  // Remove extended attribute
```

#### File Locking
```c
- sys_flock (73)         // Lock file
- sys_fcntl with F_SETLK // POSIX file locking
- sys_fcntl with F_GETLK // Get file lock
```

#### Advanced File Operations
```c
- sys_fallocate (285)    // Allocate file space
- sys_fiemap (283)       // Map file blocks
- sys_copy_file_range (326)// Copy file range
- sys_sendfile (40)      // Send file over socket
```

#### Inotify (Filesystem Monitoring)
```c
- sys_inotify_init (253) // Initialize inotify
- sys_inotify_add_watch (254)// Add watch
- sys_inotify_rm_watch (255)// Remove watch
```

#### Filesystem Statistics
```c
- sys_statfs (137)       // Get filesystem statistics
- sys_fstatfs (138)      // Get filesystem statistics by fd
- sys_statfs64 (268)     // Get filesystem statistics (64-bit)
- sys_fstatfs64 (269)    // Get filesystem statistics by fd (64-bit)
```

---

## Phase 6: Security and Permissions

### User/Group Management
1. **UID/GID tracking** - Track real/effective/saved IDs
2. **Permission checking** - Implement rwx permission checks
3. **File ownership** - Track uid/gid for files
4. **Process credentials** - Track credentials per process

### Capabilities (Linux Capabilities)
```c
// Linux capabilities (subset)
- CAP_CHOWN            // Change file ownership
- CAP_DAC_OVERRIDE     // Bypass file read/write/execute permissions
- CAP_FOWNER           // Bypass file ownership checks
- CAP_FSETID           // Don't clear set-user-ID/set-group-ID
- CAP_KILL             // Send signals
- CAP_SETGID           // Manipulate process GIDs
- CAP_SETUID           // Manipulate process UIDs
- CAP_NET_BIND_SERVICE // Bind to privileged ports
- CAP_SYS_ADMIN        // System administration
```

### Mandatory Access Control
- SELinux support (optional)
- AppArmor support (optional)
- Simple MAC framework

---

## Phase 7: Advanced Features

### Namespaces (Linux Namespaces)
```c
// Process isolation
- sys_unshare (272)    // Disassociate parts of execution context
- sys_clone with CLONE_NEWNS   // Mount namespace
- sys_clone with CLONE_NEWPID  // PID namespace
- sys_clone with CLONE_NEWNET  // Network namespace
- sys_clone with CLONE_NEWIPC  // IPC namespace
- sys_clone with CLONE_NEWUTS  // UTS namespace
- sys_clone with CLONE_NEWUSER // User namespace
- sys_clone with CLONE_NEWCGROUP // Cgroup namespace
```

### Cgroups (Control Groups)
```c
// Resource management
- sys_mount cgroup     // Mount cgroup filesystem
- cgroup v1 support    // Legacy cgroup interface
- cgroup v2 support    // Modern cgroup interface
```

### Seccomp (Secure Computing)
```c
// System call filtering
- sys_seccomp (317)    // Seccomp operations
- sys_prctl with PR_SET_SECCOMP // Set seccomp mode
```

---

## Phase 8: Compatibility Testing

### Test Suites

#### Basic Tests
1. **Hello World** - Static and dynamic binaries
2. **Shell scripts** - bash, sh
3. **Core utilities** - ls, cat, grep, sed, awk
4. **File operations** - cp, mv, rm, mkdir
5. **Text processing** - sort, uniq, cut, paste

#### Advanced Tests
1. **Build systems** - make, cmake, autotools
2. **Compilers** - gcc, clang (compile simple programs)
3. **Interpreters** - python, perl, ruby
4. **Databases** - sqlite, postgresql client
5. **Web servers** - nginx, apache (basic functionality)

#### Stress Tests
1. **Concurrency** - pthreads, fork bombs
2. **Memory pressure** - Large allocations, fragmentation
3. **I/O pressure** - Concurrent file operations
4. **Network stress** - Multiple connections, high throughput

---

## Implementation Strategy

### Incremental Approach

#### Stage 1: Foundation (Weeks 1-4)
1. Complete Priority 1 syscalls (process management, file operations)
2. Implement basic fork/clone/exec
3. Add pipe support
4. Test with static busybox

#### Stage 2: Core Features (Weeks 5-8)
1. Complete Priority 2 syscalls (IPC, signals, user management)
2. Implement network sockets (TCP/UDP)
3. Add shared memory support
4. Test with dynamic busybox

#### Stage 3: Advanced Features (Weeks 9-12)
1. Complete Priority 3 syscalls (filesystem, process management)
2. Implement Unix domain sockets
3. Add epoll/poll/select
4. Test with bash and core utilities

#### Stage 4: Compatibility (Weeks 13-16)
1. Complete network stack
2. Implement advanced filesystem features
3. Add user/group permissions
4. Test with complex applications

### Testing Methodology

#### Differential Testing
For each syscall:
1. Run on real Linux and capture strace output
2. Run on TimeOS and capture output
3. Compare results (return values, errno, side effects)
4. Fix discrepancies

#### Regression Testing
1. Build test suite of Linux programs
2. Run automated tests after each change
3. Track pass/fail rates
4. Document known issues

#### Performance Testing
1. Benchmark syscall overhead
2. Compare with Linux baseline
3. Identify bottlenecks
4. Optimize hot paths

---

## Success Criteria

### Phase 3 Completion
- [ ] Static busybox runs all applets
- [ ] Dynamic busybox runs (with glibc)
- [ ] bash starts and accepts commands
- [ ] Core utilities work (ls, cat, grep, etc.)
- [ ] File operations work correctly
- [ ] Process creation works (fork, exec)

### Phase 4 Completion
- [ ] Network sockets work (TCP/UDP)
- [ ] Can run simple network clients (wget, curl)
- [ ] Can run simple network servers (netcat)
- [ ] Socket options work correctly

### Phase 5 Completion
- [ ] Extended attributes work
- [ ] File locking works
- [ ] Inotify works
- [ ] All basic file operations work

### Phase 6 Completion
- [ ] User/group permissions enforced
- [ ] Can run setuid programs (safely)
- [ ] Basic capability support

### Phase 7 Completion
- [ ] Basic namespace support
- [ ] Can run containerized workloads
- [ ] Cgroup support for resource limits

---

## Risk Assessment

### High Risk Items

#### 1. Fork/Clone Implementation
- **Risk:** NT kernel doesn't have native fork
- **Mitigation:** Use process cloning with careful state management
- **Fallback:** Implement vfork first, then full fork

#### 2. Signal Handling
- **Risk:** Complex signal delivery and context switching
- **Mitigation:** Start with basic signals, add complexity incrementally
- **Fallback:** Limited signal support initially

#### 3. Network Stack
- **Risk:** Large implementation effort
- **Mitigation:** Use NT network stack as backend
- **Fallback:** Limited network support initially

#### 4. glibc Compatibility
- **Risk:** glibc uses many undocumented features
- **Mitigation:** Test with each glibc version
- **Fallback:** Focus on musl libc initially

### Medium Risk Items

#### 1. Filesystem Semantics
- **Risk:** NTFS/ext4 semantics differ
- **Mitigation:** Abstract filesystem operations
- **Fallback:** In-memory filesystem initially

#### 2. Memory Management
- **Risk:** Different memory models
- **Mitigation:** Map Linux memory model to NT
- **Fallback:** Simplified memory model

#### 3. Process Model
- **Risk:** Different process/thread models
- **Mitigation:** Map Linux process model to NT
- **Fallback:** Simplified process model

### Low Risk Items

#### 1. Basic Syscalls
- **Risk:** Straightforward implementation
- **Mitigation:** Follow Linux man pages
- **Fallback:** N/A

#### 2. File I/O
- **Risk:** Well-defined semantics
- **Mitigation:** Map to NT file operations
- **Fallback:** N/A

---

## Resource Requirements

### Development Effort

#### Phase 3: Core Syscalls
- **Estimated effort:** 4-6 weeks
- **Key skills:** NT kernel internals, Linux syscall semantics
- **Deliverables:** ~40 syscalls implemented

#### Phase 4: Network Stack
- **Estimated effort:** 6-8 weeks
- **Key skills:** Network protocols, socket API
- **Deliverables:** Full socket API

#### Phase 5: Filesystem
- **Estimated effort:** 4-6 weeks
- **Key skills:** Filesystem semantics, NT file operations
- **Deliverables:** Complete file operations

#### Phase 6: Security
- **Estimated effort:** 3-4 weeks
- **Key skills:** Security models, access control
- **Deliverables:** Basic security framework

#### Phase 7: Advanced Features
- **Estimated effort:** 6-8 weeks
- **Key skills:** Namespaces, cgroups, isolation
- **Deliverables:** Container support

### Total Estimated Effort
- **Phase 3-7:** 23-32 weeks (6-8 months)
- **Team size:** 2-3 developers
- **Testing:** Ongoing throughout

---

## Immediate Next Steps

### This Week
1. ✅ Complete RPATH/RUNPATH support
2. ✅ Complete ld.so.conf parsing
3. ✅ Complete ld.so.cache parsing
4. Create test harness for syscall testing

### Next Week
1. Implement sys_fork and sys_clone
2. Implement sys_execve
3. Implement sys_wait4
4. Test with static busybox

### Week 3
1. Implement sys_pipe and sys_pipe2
2. Implement sys_dup and sys_dup2
3. Implement sys_fcntl
4. Test with dynamic busybox

### Week 4
1. Implement network sockets (sys_socket, sys_connect, sys_bind)
2. Implement sys_select and sys_poll
3. Test with simple network programs

---

## Conclusion

The library search path implementation completes Phase 2B and provides a solid foundation for dynamic linking. The next phases focus on completing core syscalls, adding network support, and achieving compatibility with real Linux programs.

**Key Success Factors:**
1. Incremental development with testing at each step
2. Differential testing against real Linux
3. Focus on most-used syscalls first
4. Build test suite early and run continuously

**Estimated Timeline:**
- Phase 3 completion: 4-6 weeks
- Phase 4 completion: 6-8 weeks
- Phase 5 completion: 4-6 weeks
- Basic Linux compatibility: 3-4 months
- Full Linux compatibility: 6-8 months

With focused effort, we can achieve basic Linux compatibility (busybox, bash, core utilities) within 3-4 months, and full compatibility with more complex applications within 6-8 months.
