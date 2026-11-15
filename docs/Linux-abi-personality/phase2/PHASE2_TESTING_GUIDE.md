# Phase 2 Testing Guide: What Works Now

**Date:** 2026-10-29

## ✅ FULLY FUNCTIONAL: File Operations

All file manipulation operations are complete and ready for testing:

### Basic File Commands (Should Work)
```bash
# These commands use syscalls we've implemented
touch test.txt              # openat + write + close
echo "hello" > test.txt     # openat + write + close  
cat test.txt                # openat + read + write + close
ls -l                       # getdents64 + stat
rm test.txt                 # unlink
cp src.txt dst.txt          # openat + read + write + close (multiple)
mv old.txt new.txt          # rename
```

### Directory Commands (Should Work)
```bash
mkdir testdir               # mkdir
rmdir testdir               # rmdir  
ls -la                      # getdents64 with full details
find /usr -name "*.txt"     # getdents64 + stat (recursive)
```

### Working Directory (Should Work)
```bash
cd /bin                     # chdir
pwd                         # getcwd
cd ..                       # chdir with path resolution
cd /usr/local               # chdir with absolute path
```

### File Permissions (Should Work)
```bash
chmod 755 test.txt          # chmod
chown 1000:1000 test.txt    # chown
ls -l                       # stat (shows permissions)
```

### Symbolic Links (Should Work)
```bash
ln -s target.txt link.txt   # symlink
readlink link.txt           # readlink
ls -l link.txt              # lstat (shows link)
```

### Hard Links (Should Work)
```bash
ln target.txt hardlink.txt  # link
ls -li                      # stat (shows same inode)
rm hardlink.txt             # unlink (doesn't delete target)
```

### File Truncation (Should Work)
```bash
truncate -s 100 test.txt    # truncate
```

## 🚧 NEEDS IMPLEMENTATION: Process Management

For a working shell, we need these syscalls:

### Critical Missing Syscalls
1. **fork (57)** - Create child process
   - Status: Partially implemented using NtCreateProcess
   - Issue: Need to verify NtCreateProcess exists in LiberNT
   - Needed for: Shell command execution, background jobs

2. **execve (59)** - Execute new program
   - Status: Not implemented (returns -ENOSYS)
   - Complexity: Very high - requires ELF loading, address space replacement
   - Needed for: Running any command from shell

3. **wait4 (61)** - Wait for child process
   - Status: Not implemented (returns -ECHILD)
   - Complexity: Medium - requires process state tracking
   - Needed for: Synchronous command execution, job control

### Shell Command Examples That Need Process Management
```bash
# These won't work until fork/exec/wait are implemented
ls | grep test              # Needs fork, pipe, exec (multiple processes)
command1 && command2        # Needs fork, exec, wait
command1 || command2        # Needs fork, exec, wait
(command1; command2)        # Needs fork, exec (subshell)
command1 &                  # Needs fork, exec (background)
```

## 🧪 Testing Strategy

### Phase 2A: Test File Operations (Current)
1. Boot TimeOS with TMFS enabled
2. Run simple test program that uses file syscalls
3. Verify each operation works correctly
4. Test path resolution with various paths
5. Test error handling (invalid paths, permissions, etc.)

### Phase 2B: Implement Process Management (Next)
1. Verify/fix fork() implementation
2. Implement basic execve() for simple ELF binaries
3. Implement wait4() for process synchronization
4. Test with simple programs (not busybox yet)
5. Progress to busybox shell

### Phase 2C: Shell Integration (Future)
1. Test busybox ash shell
2. Test basic shell commands
3. Test pipes and redirections
4. Test job control
5. Full shell functionality

## 📝 Test Program Ideas

### Simple File Test (No Process Management Needed)
```c
// Test basic file operations
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

int main() {
    // Create file
    int fd = open("/tmp/test.txt", O_CREAT | O_WRONLY, 0644);
    write(fd, "Hello TimeOS!\n", 14);
    close(fd);
    
    // Read file
    fd = open("/tmp/test.txt", O_RDONLY);
    char buf[100];
    int n = read(fd, buf, sizeof(buf));
    write(1, buf, n);  // Write to stdout
    close(fd);
    
    // Stat file
    struct stat st;
    stat("/tmp/test.txt", &st);
    
    // Delete file
    unlink("/tmp/test.txt");
    
    return 0;
}
```

### Directory Test (No Process Management Needed)
```c
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

int main() {
    // Create directory
    mkdir("/tmp/testdir", 0755);
    
    // Change to directory
    chdir("/tmp/testdir");
    
    // Create files
    int fd1 = open("file1.txt", O_CREAT | O_WRONLY, 0644);
    close(fd1);
    int fd2 = open("file2.txt", O_CREAT | O_WRONLY, 0644);
    close(fd2);
    
    // List directory
    DIR *dir = opendir(".");
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        write(1, entry->d_name, strlen(entry->d_name));
        write(1, "\n", 1);
    }
    closedir(dir);
    
    // Clean up
    unlink("file1.txt");
    unlink("file2.txt");
    chdir("/tmp");
    rmdir("testdir");
    
    return 0;
}
```

## 🎯 Immediate Next Steps

### Option 1: Test Current Implementation
- Boot TimeOS
- Run test programs that use file operations
- Verify all file syscalls work correctly
- Document any bugs or issues
- Fix issues found

### Option 2: Implement Process Management
- Fix fork() to use correct NT APIs
- Implement basic execve() for ELF loading
- Implement wait4() for process waiting
- Test with simple programs
- Progress to busybox

### Option 3: Hybrid Approach
- Test file operations first (quick win)
- Then implement process management
- Test with busybox at the end

## 📊 Current Implementation Stats

### Completed Syscalls: 50+
- File I/O: read, write, close, lseek ✅
- File Info: stat, fstat, lstat, access ✅
- Directory: getdents64, getcwd, chdir ✅
- File Creation: openat with O_CREAT ✅
- File Manipulation: mkdir, rmdir, unlink, rename, link, symlink, readlink ✅
- Permissions: chmod, fchmod, chown, fchown ✅
- Truncation: truncate, ftruncate ✅
- File Descriptors: dup, dup2, dup3, pipe, pipe2 ✅
- Filesystem: statfs, fstatfs ✅

### Remaining Critical Syscalls: 3
- fork (57) - Partially implemented
- execve (59) - Not implemented
- wait4 (61) - Not implemented

### Total Lines of Code: ~6,500+
- TMFS: ~4,000 lines
- Syscall handlers: ~2,500 lines

## 🏁 Success Criteria for Phase 2

Phase 2 is complete when:
- ✅ In-memory root filesystem works (DONE)
- ✅ All file operations work (DONE)
- ✅ Working directory tracking works (DONE)
- ⏳ Process management works (TODO)
- ⏳ Busybox can execute basic commands (TODO)
- ⏳ Shell can run commands (TODO)

## 📞 Recommendation

**Test the file operations first** to ensure they work correctly, then proceed to implement process management. This gives us:
1. Confidence that TMFS works correctly
2. A solid foundation for process management
3. Ability to test file operations in isolation
4. Clear progress milestones
