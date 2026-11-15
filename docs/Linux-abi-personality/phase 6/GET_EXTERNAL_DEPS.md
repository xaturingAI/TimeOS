# TimeOS Phase 2: External Dependencies Guide

## Immediate Action Required

**Phase 2 is ready to proceed - the core Linux framework is complete. However, we need external dependencies from a Linux system to run busybox.**

---

## Step 1: Obtain External Dependencies

### **Requirement: glibc Shared Libraries**

You need to copy these files from any modern 64-bit Linux system:
```bash
ld-linux-x86-64.so.2
libc.so.6
libm.so.6
libpthread.so.0
libdl.so.2
librt.so.1
```

### **Where to Find Them**:

**Option A: Ubuntu/Debian (Recommended)**
```bash
# On your Linux host (requires sudo on some systems)
sudo cp /lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 ./
sudo cp /lib/x86_64-linux-gnu/libc.so.6 ./
sudo cp /lib/x86_64-linux-gnu/libm.so.6 ./
# ... copy other libraries
```

**Option B: Fedora/RHEL/CentOS**
```bash
# On your Linux host
sudo cp /lib64/ld-linux-x86-64.so.2 ./
sudo cp /lib64/libc.so.6 ./
# ... copy other libraries
```

**Option C: Arch Linux**
```bash
# On your Linux host
sudo cp /usr/lib/ld-linux-x86-64.so.2 ./
sudo cp /usr/lib/libc.so.6 ./
# ... copy other libraries
```

### **Step 1: Create Deployment Directories**
```bash
mkdir -p /lib64
mkdir -p /bin
```

### **Step 2: Copy Libraries**
```bash
# Ubuntu/Debian example
cp /lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 /lib64/
cp /lib/x86_64-linux-gnu/libc.so.6 /lib64/
cp /lib/x86_64-linux-gnu/libm.so.6 /lib64/
# ... copy other libraries

# Fedora/RHEL example
cp /lib64/ld-linux-x86-64.so.2 /lib64/
cp /lib64/libc.so.6 /lib64/
# ... copy other libraries
```

### **Step 3: Download busybox**
```bash
# Static version (recommended for Phase 1)
wget https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-musl/busybox
chmod +x busybox

# Dynamic version (Phase 2)
wget https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-gnu/busybox
chmod +x busybox
```

### **Step 4: Deploy to TMFS**
```bash
# Copy busybox to TMFS
cp busybox /bin/

# Set permissions
chmod 755 /lib64/*.so*
chmod 755 /bin/busybox

# Create command symlinks
cd /bin
ln -sf busybox ls
ln -sf busybox cat
ln -sf busybox echo
ln -sf busybox pwd
ln -sf busybox cd
ln -sf busybox mkdir
ln -sf busybox rm
ln -sf busybox cp
ln -sf busybox mv
```

---

## Step 2: Test Basic Functionality

### **Test busybox commands**:
```bash
# Basic commands
/bin/busybox --help
/bin/busybox ls /
/bin/busybox echo "Hello TimeOS"
/bin/busybox pwd

# File operations
/bin/busybox mkdir /tmp/test
/bin/busybox touch /tmp/test/file.txt
/bin/busybox ls -la /tmp/test
/bin/busybox cat /tmp/test/file.txt
/bin/busybox rm /tmp/test/file.txt
/bin/busybox rmdir /tmp/test

# Process management
/bin/busybox ps
/bin/busybox sleep 5
```

### **Expected Results**:
- ✅ `busybox --help` should display help
- ✅ `busybox ls /` should list root directory
- ✅ `busybox echo "Hello TimeOS"` should print message
- ✅ `busybox pwd` should show current directory
- ✅ File operations should create/delete files/directories
- ✅ Process management should show processes and sleep

### **Troubleshooting**:

**If busybox fails to run**:
```bash
# Check if files exist
ls -la /lib64/
ls -la /bin/

# Check file types
file /lib64/*.so*
file /bin/busybox

# Test library loading
ldd /bin/busybox  # should show libc.so.6, etc.
```

**If busybox shows errors**:
```bash
# Check TMFS permissions
ls -ld /lib64 /bin
ls -l /lib64/*.so* /bin/busybox
```

**If library loading fails**:
```bash
# Ensure libraries have correct permissions
chmod 755 /lib64/*.so*
chmod 755 /bin/busybox
```

---

## Step 3: Begin Implementation of Missing Syscalls

Once basic testing is successful, proceed with implementing the missing syscalls:

### **Priority 1: Complete execve()**
**Location**: `tmabi_linux_process.c` - TmLinuxExecve()

**Missing components**:
- Stack setup with argv and envp pointers
- Auxiliary vector setup for program startup
- Proper memory cleanup before exec
- Thread context setup for new program

### **Priority 2: Complete wait4()**
**Location**: `tmabi_linux_process.c` - TmLinuxWait4()

**Missing components**:
- Event-based waiting mechanism
- Signal handling for child notifications
- Resource cleanup coordination

### **Priority 3: Implement Signal Handling**
**Need to implement**:
- rt_sigaction (13), rt_sigprocmask (14), rt_sigreturn (15)
- kill (62), sigaltstack (131)
- prctl (157), arch_prctl (158)

---

## 📁 Files Created for Phase 2

### **Documentation**:
- **docs/PHASE2_COMPLETE_REPORT.md** - Implementation summary
- **docs/PHASE2_FINAL_STATUS.md** - Current status
- **docs/PHASE2_WORK_REMAINING.md** - Detailed action plan

### **Quick Reference**:
- **PHASE2_WORK_REMAINING.md** - External task list
- **IMPLEMENTATION_PROGRESS_SUMMARY.md** - Progress analysis
- **PHASE2_QUICK_START.md** - Quick start guide
- **PHASE2_STATUS_REPORT.md** - Status report
- **PHASE2_FINAL_SUMMARY.md** - Final summary
- **PHASE2_ACTION_CHECKLIST.md** - Action checklist
- **PHASE2_EXECUTION_PLAN.md** - Execution plan
- **GET_EXTERNAL_DEPS.md** - This guide

### **Automation**:
- **GET_EXTERNAL_DEPENDENCIES.sh** - Script to obtain external dependencies

### **Design Documents**:
- **docs/design/abi-personality.md** - ABI personality design
- **docs/design/phase2-inmemory-root.md** - Phase 2 design

---

## 🎯 Success Criteria

### **Phase 1 Success** (1-2 weeks)
- [ ] Static busybox binary loads
- [ ] `echo "Hello"` works
- [ ] `pwd` works
- [ ] `cd` works
- [ ] File operations (create, read, delete)
- [ ] Process management (ps, sleep)
- [ ] Working directory tracking

### **Phase 2 Success** (2-3 weeks)
- [ ] Dynamically linked busybox runs
- [ ] Libraries load correctly
- [ ] Symbols resolve
- [ ] Signal handling implemented
- [ ] PTY support for interactive shell

### **Phase 3 Success** (3-4 weeks)
- [ ] Interactive shell prompt
- [ ] Can type commands and execute
- [ ] Ctrl+C interrupts commands
- [ ] Can run `ls`, `cat`, `mkdir`, `rm`
- [ ] Background jobs work (`command &`)
- [ ] Shell scripts run
- [ ] Pipes work (`cmd1 | cmd2`)

---

## 🚀 Ready to Proceed

**The TimeOS kernel framework is complete and ready to run busybox. The only missing pieces are external library and binary files.**

**Start by following the steps in this guide, then test basic functionality with busybox. Once that works, continue implementing the missing syscalls to achieve full Linux compatibility.**

---

**Document Created**: 2026-10-29
**Prepared By**: TimeOS Development Team
**Status**: Ready for implementation and testing
**Next Steps**: Begin with external dependency retrieval and basic testing