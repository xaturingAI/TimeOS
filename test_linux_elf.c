#include <stdio.h>

void test_write_exit(void) {
    // Test write syscall (number 1)
    write(1, "Hello from TimeOS Linux ABI\n", 32);
    // Test exit_group syscall (number 231)
    // This will be called by the Linux personality dispatcher
    // The process will exit with status 0
}

// The main function will be called by the Linux personality
// when the process starts via execve
void main(void) {
    test_write_exit();
    // exit_group is called automatically by the personality dispatcher
}