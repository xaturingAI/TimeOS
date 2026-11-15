/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmvdso_code.h
 * PURPOSE:         Machine code of the Linux vDSO functions (GNU assembler, AT&T
 *                  syntax, System V calling convention). Shared by the kernel
 *                  and the host test tests/host/tmvdso. Design:
 *                  docs/design/linux-vdso.md.
 */

#ifndef TMVDSO_CODE_H
#define TMVDSO_CODE_H

#define TM_VDSO_FUNCTIONS       5
#define TM_VDSO_CLOCK_GETTIME   0
#define TM_VDSO_GETTIMEOFDAY    1
#define TM_VDSO_TIME            2
#define TM_VDSO_GETCPU_SYSCALL  3
#define TM_VDSO_CLOCK_GETRES    4
#define TM_VDSO_GETCPU_RDPID    5
#define TM_VDSO_GETCPU_RDTSCP   6
#define TM_VDSO_END             7

#define TM_VDSO_ASM \
    ".p2align 4\n" \
    ".globl TmVdsoCode\n" \
    "TmVdsoCode:\n" \
    "tm_vdso_clock_gettime:\n" \
    "    cmpl $5, %edi\n" \
    "    je 1f\n" \
    "    cmpl $6, %edi\n" \
    "    je 2f\n" \
    "    movl $228, %eax\n" \
    "    syscall\n" \
    "    ret\n" \
    "1:  movl $0x7FFE0014, %ecx\n" \
    "    movabsq $116444736000000000, %r8\n" \
    "    jmp 3f\n" \
    "2:  movl $0x7FFE0008, %ecx\n" \
    "    movq 0x7FFE03B0, %r8\n" \
    "3:  movl 4(%rcx), %edx\n" \
    "    movl (%rcx), %eax\n" \
    "    cmpl 8(%rcx), %edx\n" \
    "    jne 3b\n" \
    "    shlq $32, %rdx\n" \
    "    orq %rdx, %rax\n" \
    "    subq %r8, %rax\n" \
    "    xorl %edx, %edx\n" \
    "    movl $10000000, %ecx\n" \
    "    divq %rcx\n" \
    "    imulq $100, %rdx, %rdx\n" \
    "    movq %rax, (%rsi)\n" \
    "    movq %rdx, 8(%rsi)\n" \
    "    xorl %eax, %eax\n" \
    "    ret\n" \
    ".p2align 4\n" \
    "tm_vdso_gettimeofday:\n" \
    "    movl $96, %eax\n" \
    "    syscall\n" \
    "    ret\n" \
    ".p2align 4\n" \
    "tm_vdso_time:\n" \
    "    movl $0x7FFE0014, %ecx\n" \
    "1:  movl 4(%rcx), %edx\n" \
    "    movl (%rcx), %eax\n" \
    "    cmpl 8(%rcx), %edx\n" \
    "    jne 1b\n" \
    "    shlq $32, %rdx\n" \
    "    orq %rdx, %rax\n" \
    "    movabsq $116444736000000000, %r8\n" \
    "    subq %r8, %rax\n" \
    "    xorl %edx, %edx\n" \
    "    movl $10000000, %ecx\n" \
    "    divq %rcx\n" \
    "    testq %rdi, %rdi\n" \
    "    je 1f\n" \
    "    movq %rax, (%rdi)\n" \
    "1:  ret\n" \
    ".p2align 4\n" \
    "tm_vdso_getcpu:\n" \
    "    movl $309, %eax\n" \
    "    syscall\n" \
    "    ret\n" \
    ".p2align 4\n" \
    "tm_vdso_clock_getres:\n" \
    "    movl $229, %eax\n" \
    "    syscall\n" \
    "    ret\n" \
    ".p2align 4\n" \
    "tm_vdso_getcpu_rdpid:\n" \
    "    rdpid %rax\n" \
    "    jmp 1f\n" \
    "tm_vdso_getcpu_rdtscp:\n" \
    "    rdtscp\n" \
    "    movl %ecx, %eax\n" \
    "1:  andl $0xFFF, %eax\n" \
    "    testq %rdi, %rdi\n" \
    "    je 2f\n" \
    "    movl %eax, (%rdi)\n" \
    "2:  testq %rsi, %rsi\n" \
    "    je 3f\n" \
    "    movl $0, (%rsi)\n" \
    "3:  xorl %eax, %eax\n" \
    "    ret\n" \
    "tm_vdso_end:\n" \
    ".p2align 2\n" \
    ".globl TmVdsoTable\n" \
    "TmVdsoTable:\n" \
    "    .long tm_vdso_clock_gettime - TmVdsoCode\n" \
    "    .long tm_vdso_gettimeofday - TmVdsoCode\n" \
    "    .long tm_vdso_time - TmVdsoCode\n" \
    "    .long tm_vdso_getcpu - TmVdsoCode\n" \
    "    .long tm_vdso_clock_getres - TmVdsoCode\n" \
    "    .long tm_vdso_getcpu_rdpid - TmVdsoCode\n" \
    "    .long tm_vdso_getcpu_rdtscp - TmVdsoCode\n" \
    "    .long tm_vdso_end - TmVdsoCode\n"

#endif
