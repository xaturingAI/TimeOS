/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_internal.h
 * PURPOSE:         Shared declarations for the Linux personality sources
 * PROGRAMMER:      TimeOS contributors
 *
 * Every function that is defined in one tmabi_linux*.c file and called from
 * another is declared here, so the compiler checks both sides against one
 * prototype.
 *
 * Linux ABI constants and layouts below come from the Linux UAPI headers
 * (include/uapi/linux/auxvec.h, arch/x86/include/uapi/asm/auxvec.h,
 * include/uapi/linux/elf.h, include/uapi/linux/filter.h). Values only, no
 * code. Logged in docs/THIRD_PARTY.md.
 *
 * NOTE: this kernel is LLP64. "long" is 32 bits here and 64 bits on Linux
 * x86-64, so Linux structures must use fixed-width types, never "long".
 */

#ifndef _TMABI_LINUX_INTERNAL_H_
#define _TMABI_LINUX_INTERNAL_H_

#include "../tmfs/tmfs.h"

#define AT_NULL             0
#define AT_IGNORE           1
#define AT_EXECFD           2
#define AT_PHDR             3
#define AT_PHENT            4
#define AT_PHNUM            5
#define AT_PAGESZ           6
#define AT_BASE             7
#define AT_FLAGS            8
#define AT_ENTRY            9
#define AT_NOTELF           10
#define AT_UID              11
#define AT_EUID             12
#define AT_GID              13
#define AT_EGID             14
#define AT_PLATFORM         15
#define AT_HWCAP            16
#define AT_CLKTCK           17
#define AT_SECURE           23
#define AT_BASE_PLATFORM    24
#define AT_RANDOM           25
#define AT_HWCAP2           26
#define AT_EXECFN           31
#define AT_SYSINFO_EHDR     33
#define AT_MINSIGSTKSZ      51

typedef struct _TM_LINUX_AUXV_ENTRY
{
    ULONG64 a_type;
    ULONG64 a_val;
} TM_LINUX_AUXV_ENTRY;
C_ASSERT(sizeof(TM_LINUX_AUXV_ENTRY) == 16);

typedef struct _ELF64_PHDR
{
    ULONG p_type;
    ULONG p_flags;
    ULONG64 p_offset;
    ULONG64 p_vaddr;
    ULONG64 p_paddr;
    ULONG64 p_filesz;
    ULONG64 p_memsz;
    ULONG64 p_align;
} ELF64_PHDR, *PELF64_PHDR;
C_ASSERT(sizeof(ELF64_PHDR) == 56);

typedef struct _SOCK_FILTER
{
    USHORT code;
    UCHAR jt;
    UCHAR jf;
    ULONG k;
} SOCK_FILTER, *PSOCK_FILTER;
C_ASSERT(sizeof(SOCK_FILTER) == 8);

typedef struct _SOCK_FPROG
{
    USHORT len;
    PSOCK_FILTER filter;
} SOCK_FPROG, *PSOCK_FPROG;

#define TM_LINUX_SA_NODEFER         0x40000000
#define TM_LINUX_SA_RESETHAND       0x80000000
#define TM_LINUX_SA_RESTORER        0x04000000
#define TM_LINUX_SA_ONSTACK         0x08000000

/* Kernel-internal result (never seen by user mode, as on Linux): make the
 * system call again after the signal, unless a handler without SA_RESTART
 * runs, in which case it fails with -EINTR */
#define TM_ERESTARTSYS              512

/* stack_t flags (asm-generic/signal-defs.h, uapi/linux/signal.h) */
#define TM_SS_ONSTACK               1
#define TM_SS_DISABLE               2
#define TM_SS_AUTODISARM            0x80000000
#define TM_MINSIGSTKSZ              2048

/* Is Sp on the thread's alternate signal stack? (never with SS_AUTODISARM) */
#define TmLinuxOnAltStack(ThreadData, Sp) \
    (!((ThreadData)->AltStackFlags & TM_SS_AUTODISARM) && (ThreadData)->AltStackSize != 0 && \
     (ULONG64)(Sp) > (ThreadData)->AltStackBase && \
     (ULONG64)(Sp) - (ThreadData)->AltStackBase <= (ThreadData)->AltStackSize)
#define TM_LINUX_SA_SIGINFO         0x00000004

#define TM_LINUX_MAX_ARGS           256

/*
 * The x86-64 Linux signal frame, as a handler and libc see it:
 *
 *   frame + 0     return address (the SA_RESTORER trampoline)
 *   frame + 8     struct ucontext (304 bytes):
 *                   uc_flags 8, uc_link 8, uc_stack 24,
 *                   uc_mcontext = struct sigcontext (256 bytes),
 *                   uc_sigmask 8
 *   frame + 312   siginfo_t (128 bytes)
 *   elsewhere     the FPU state (512-byte fxsave layout), 64-byte aligned,
 *                 pointed to by sigcontext.fpstate
 *
 * Layouts from the Linux UAPI headers asm/sigcontext.h (struct sigcontext,
 * struct _fpstate_64), asm-generic/ucontext.h, asm-generic/signal.h
 * (stack_t). Values only; logged in docs/THIRD_PARTY.md. rt_sigreturn finds
 * the ucontext at the stack pointer (the handler's "ret" took the return
 * address off).
 */
#define TM_SIGFRAME_UCONTEXT        8
#define TM_SIGFRAME_SIGINFO         312
#define TM_SIGFRAME_SIZE            440
#define TM_UC_MCONTEXT              40      /* within the ucontext */
#define TM_UC_SIGMASK               296
#define TM_UC_SIZE                  304
#define TM_FPSTATE_SIZE             512
#define TM_FPSTATE_MXCSR            24
#define TM_FPSTATE_XMM              160

/* struct sigcontext, x86-64: offsets of the 64-bit fields in units of 8 bytes */
enum
{
    TM_SC_R8, TM_SC_R9, TM_SC_R10, TM_SC_R11, TM_SC_R12, TM_SC_R13, TM_SC_R14, TM_SC_R15,
    TM_SC_RDI, TM_SC_RSI, TM_SC_RBP, TM_SC_RBX, TM_SC_RDX, TM_SC_RAX, TM_SC_RCX, TM_SC_RSP,
    TM_SC_RIP, TM_SC_EFLAGS, TM_SC_SEGMENTS, TM_SC_ERR, TM_SC_TRAPNO, TM_SC_OLDMASK, TM_SC_CR2,
    TM_SC_FPSTATE, TM_SC_RESERVED1, TM_SC_COUNT = TM_SC_RESERVED1 + 8
};
C_ASSERT(TM_SC_COUNT * 8 == 256);

/* In sigcontext.reserved1[0]: the frame holds every register, so
 * rt_sigreturn may restore all of them. (Linux leaves the field 0.) */
#define TM_SIGFRAME_FULL_MAGIC      0x4C4C55462D4D54ULL     /* "TM-FULL" */

#define TmLinuxTrapFrame(EThread) KeGetTrapFrame(&(EThread)->Tcb)

FORCEINLINE
NTSTATUS
TmLinuxCopyVm(
    _In_ PEPROCESS SourceProcess,
    _In_ PVOID SourceAddress,
    _In_ PEPROCESS TargetProcess,
    _Out_ PVOID TargetAddress,
    _In_ SIZE_T BufferSize,
    _In_ KPROCESSOR_MODE PreviousMode)
{
    SIZE_T Copied;

    return MmCopyVirtualMemory(SourceProcess, SourceAddress,
                               TargetProcess, TargetAddress,
                               BufferSize, PreviousMode, &Copied);
}

NTSTATUS NTAPI TmAbiLinuxLoadImage(_Inout_ PTM_ABI_LOAD_CONTEXT Context);

NTSTATUS NTAPI TmLinuxDeliverSignal(_In_ PEPROCESS Process, _In_ ULONG Signal);
NTSTATUS NTAPI TmLinuxDeliverSignalWithMask(_In_ PEPROCESS Process, _In_ ULONG Signal,
                                            _In_opt_ const ULONG64 *SavedMask);

/* What a CPU exception adds to siginfo and sigcontext */
typedef struct _TM_LINUX_FAULT
{
    LONG Code;          /* si_code */
    ULONG Trapno;       /* sigcontext.trapno: the x86 exception vector */
    ULONG64 Err;        /* sigcontext.err: the x86 error code */
    ULONG64 Address;    /* si_addr */
    ULONG64 Cr2;        /* sigcontext.cr2 */
} TM_LINUX_FAULT, *PTM_LINUX_FAULT;

/*
 * Build a handler frame for Signal. Frame is the trap frame of the user
 * context. ExceptionFrame NULL: Frame is a Linux system call frame (the
 * callee-saved registers are where ke/amd64/trap.S keeps them). Otherwise
 * Frame is an interrupt or exception frame and ExceptionFrame holds the
 * user's callee-saved registers; both are changed to enter the handler.
 */
NTSTATUS
TmLinuxDeliverSignalAt(
    _In_ PEPROCESS Process,
    _In_ ULONG Signal,
    _In_opt_ const ULONG64 *SavedMask,
    _Inout_ PKTRAP_FRAME Frame,
    _Inout_opt_ PKEXCEPTION_FRAME ExceptionFrame,
    _In_opt_ const TM_LINUX_FAULT *Fault,
    _In_opt_ const struct _TM_LINUX_SIGINFO *Sent);

/* tmabi_linux_signal.c: signals between processes */
VOID NTAPI TmLinuxSignalInitialize(VOID);
VOID TmLinuxSignalSetProcessData(_Inout_ PEPROCESS Process, _In_opt_ PVOID NewData);
VOID TmLinuxSignalLockProcessData(VOID);
VOID TmLinuxSignalMarkEnded(_In_ PEPROCESS Process, _In_ BOOLEAN Reaped);
HANDLE TmLinuxGetInitProcessId(VOID);
VOID TmLinuxSignalUnlockProcessData(VOID);
LONG_PTR TmLinuxSendSignal(_In_ PEPROCESS Target, _In_ ULONG Signal);
BOOLEAN TmLinuxSignalsBeforeSyscall(_Inout_ PKTRAP_FRAME Frame);
VOID TmLinuxSignalsAfterSyscall(_Inout_ PKTRAP_FRAME Frame, _In_ ULONG Number);
LONG_PTR TmLinuxSysRtSigsuspend(_In_ PVOID UserMask, _In_ SIZE_T MaskSize);
LONG_PTR TmLinuxSysRtSigtimedwait(_In_ PVOID UserSet, _In_opt_ PVOID UserInfo, _In_opt_ PVOID UserTimeout,
                                  _In_ SIZE_T SetSize);
LONG_PTR TmLinuxSysRtSigpending(_In_ PVOID UserSet, _In_ SIZE_T SetSize);
VOID TmLinuxCancelTimerSignal(_In_ PEPROCESS Process, _In_ ULONG ThreadId, _In_ ULONG Signal, _In_ LONG TimerId);
BOOLEAN TmLinuxSignalQueued(_In_ PEPROCESS Process, _In_opt_ PETHREAD Thread, _In_ ULONG Signal);
VOID TmLinuxPosixTimerDelivered(_In_ PTM_LINUX_PROCESS_DATA Data, _Inout_ PTM_LINUX_SIGINFO Info);
LONG_PTR TmLinuxSysRtSigqueueinfo(_In_ LONG Tgid, _In_ LONG Tid, _In_ LONG Signal, _In_ PVOID UserInfo);
NTSTATUS NTAPI TmLinuxStopProcess(_In_ ULONG ProcessId, _In_ ULONG Signal);
NTSTATUS NTAPI TmLinuxContinueProcess(_In_ ULONG ProcessId);
VOID NTAPI TmLinuxExit(_In_ LONG Status);
NTSTATUS NTAPI TmLinuxTcsetpgrp(_In_ PTMFS_FILE TtyFile, _In_ ULONG ProcessGroupId);
NTSTATUS NTAPI TmLinuxTcgetpgrp(_In_ PTMFS_FILE TtyFile, _Out_ PULONG ProcessGroupId);
NTSTATUS NTAPI TmLinuxSetpgid(_In_ LONG Pid, _In_ LONG Pgid);
NTSTATUS NTAPI TmLinuxGetpgid(_In_ LONG Pid, _Out_ PLONG Pgid);
NTSTATUS NTAPI TmLinuxSetsid(VOID);
NTSTATUS NTAPI TmLinuxGetsid(_In_ LONG Pid, _Out_ PLONG Sid);
LONG_PTR TmLinuxSysUnshare(_In_ ULONG Flags);
NTSTATUS NTAPI TmLinuxGetrlimit(_In_ ULONG Resource, _Out_ PVOID Rlimit);
NTSTATUS NTAPI TmLinuxSetrlimit(_In_ ULONG Resource, _In_ PVOID Rlimit);
/* tmabi_linux_seccomp.c */
LONG_PTR TmLinuxSysSeccomp(_In_ ULONG Operation, _In_ ULONG Flags, _In_opt_ PVOID Args);
BOOLEAN TmLinuxSeccompEnter(_In_ PKTRAP_FRAME Frame, _In_ ULONG SyscallNumber, _Out_ PLONG_PTR Result);
VOID TmLinuxSeccompReference(_In_opt_ PVOID Filter);
VOID TmLinuxSeccompRelease(_In_opt_ PVOID Filter);
LONG_PTR TmLinuxPrctlSeccomp(_In_ BOOLEAN Set, _In_ ULONG64 Mode, _In_ ULONG64 Program);

LONG_PTR TmLinuxErrno(_In_ NTSTATUS Status);
NTSTATUS TmLinuxCopyUserPath(_In_ PCSTR UserPath, _Outptr_ PCHAR *KernelPath);
VOID TmLinuxFreeUserPath(_In_ PCHAR KernelPath);
PTMFS_DENTRY TmLinuxCwdOrRoot(_In_ PTMFS_DENTRY Root);
NTSTATUS TmLinuxLookupFromCwd(_In_ PTMFS_DENTRY Root, _In_ PUNICODE_STRING Path,
                              _Out_ PTMFS_DENTRY *Dentry);
NTSTATUS TmLinuxLookupFromCwdNoFollow(_In_ PTMFS_DENTRY Root, _In_ PUNICODE_STRING Path,
                                      _Out_ PTMFS_DENTRY *Dentry);
LONG_PTR TmLinuxSysReadlinkat(_In_ LONG Dfd, _In_ PCSTR UserPath, _Out_ PVOID UserBuffer,
                              _In_ SIZE_T BufferSize);
LONG_PTR TmLinuxSysUtimensat(_In_ LONG Dfd, _In_opt_ PCSTR UserPath, _In_opt_ PVOID UserTimes,
                             _In_ ULONG Flags);
LONG_PTR TmLinuxSysSysinfo(_Out_ PVOID UserInfo);
NTSTATUS TmLinuxLookupAt(_In_ LONG Dfd, _In_ PCSTR Path, _In_ ULONG Flags,
                         _Out_ PTMFS_DENTRY *Dentry);
LONG_PTR TmLinuxSysRead(_In_ LONG Fd, _Out_ PVOID UserBuffer, _In_ SIZE_T Length);
LONG_PTR TmLinuxSysWrite(_In_ LONG Fd, _In_ PVOID UserBuffer, _In_ SIZE_T Length);
LONG_PTR TmLinuxSysReadvWritev(_In_ LONG Fd, _In_ PVOID UserIov, _In_ LONG IovCount,
                               _In_ BOOLEAN IsWrite);
LONG_PTR TmLinuxSysFstat(_In_ LONG Fd, _In_ PVOID UserStat);
LONG_PTR TmLinuxSysFstatat(_In_ LONG Dfd, _In_ PCSTR UserPath, _In_ PVOID UserStat,
                           _In_ ULONG Flags);
LONG_PTR TmLinuxSysLseek(_In_ LONG Fd, _In_ LONG64 Offset, _In_ ULONG Whence);
LONG_PTR TmLinuxSysFaccessat(_In_ LONG Dfd, _In_ PCSTR UserPath, _In_ ULONG Mode,
                             _In_ ULONG Flags);
LONG_PTR TmLinuxSysFcntl(_In_ LONG Fd, _In_ ULONG Cmd, _In_ ULONG64 Arg);
LONG_PTR TmLinuxSysFchdir(_In_ LONG Fd);
LONG_PTR TmLinuxSysPrlimit64(_In_ LONG Pid, _In_ ULONG Resource,
                             _In_opt_ PVOID NewLimit, _In_opt_ PVOID OldLimit);
LONG_PTR TmLinuxSysNanosleep(_In_ PVOID UserReq, _In_opt_ PVOID UserRem);
LONG_PTR TmLinuxSysClockNanosleep(_In_ ULONG ClockId, _In_ ULONG Flags, _In_ PVOID UserReq,
                                  _In_opt_ PVOID UserRem);
LONG_PTR TmLinuxSysPoll(_In_ PVOID UserFds, _In_ ULONG64 Nfds, _In_ LONG64 TimeoutMs);
LONG_PTR TmLinuxSysPpoll(_In_ PVOID UserFds, _In_ ULONG64 Nfds, _In_opt_ PVOID UserTimeout,
                         _In_opt_ PVOID UserSigmask, _In_ SIZE_T SigsetSize);
LONG_PTR TmLinuxSysKill(_In_ LONG Pid, _In_ LONG Signal);

/* Arguments and environment for a new program image, already in kernel
 * memory. Both blocks are NUL-terminated strings one after the other. */
typedef struct _TM_LINUX_EXEC_ARGS
{
    PCHAR ArgBlock;
    ULONG ArgBlockLen;
    ULONG Argc;
    PULONG ArgOffsets;      /* Argc offsets into ArgBlock */
    PCHAR EnvBlock;
    ULONG EnvBlockLen;
} TM_LINUX_EXEC_ARGS;

/* tmabi_linux.c: build the initial stack (argc, argv, envp, auxv) */
NTSTATUS TmLinuxSetupStack(_Inout_ PTM_ABI_EXEC_CONTEXT Context,
                           _In_opt_ const TM_LINUX_EXEC_ARGS *Args);

/* tmabi_linux_exec.c: execve */
LONG_PTR TmLinuxSysExecve(_In_ PKTRAP_FRAME Frame);
LONG_PTR TmLinuxSysExecveat(_In_ PKTRAP_FRAME Frame);

/* tmabi_linux_fork.c: fork, fork-like clone, wait4, exit status tracking */
VOID NTAPI TmLinuxForkInitialize(VOID);
LONG_PTR TmLinuxSysFork(_In_ PKTRAP_FRAME Frame, _In_ ULONG CloneFlags, _In_ ULONG_PTR ChildStack,
                        _In_opt_ PVOID ParentTidPtr, _In_opt_ PVOID ChildTidPtr);
LONG_PTR TmLinuxSysClone(_In_ PKTRAP_FRAME Frame);
LONG_PTR TmLinuxSysWait4(_In_ LONG Pid, _In_opt_ PVOID UserStatus, _In_ ULONG Options,
                         _In_opt_ PVOID UserRusage);
LONG_PTR TmLinuxSysWaitid(_In_ LONG IdType, _In_ LONG Id, _In_opt_ PVOID UserInfo,
                          _In_ ULONG Options, _In_opt_ PVOID UserRusage);
VOID NTAPI TmLinuxNoteProcessExit(_In_ PEPROCESS Process, _In_ LONG WaitStatus);
VOID NTAPI TmLinuxRecordExit(_In_ PEPROCESS Process, _In_ LONG WaitStatus);
VOID TmLinuxCaptureUserXmm(_In_ PKTRAP_FRAME Frame, _Inout_ PCONTEXT Context);
/* vfork child: let the parent go on (at execve or exit). CopyBack: first
 * give the parent the memory the child changed, as if it had been shared */
VOID TmLinuxVforkRelease(_In_ PEPROCESS Process, _In_ BOOLEAN CopyBack);
LONG_PTR TmLinuxSysRtSigreturn(_Inout_ PKTRAP_FRAME Frame);
PEPROCESS NTAPI TmLinuxNoteJobState(_In_ PEPROCESS Process, _In_ ULONG Signal);
BOOLEAN TmLinuxSignalIgnoredOrBlocked(_In_ ULONG Signal);
BOOLEAN TmLinuxSignalPendingForCurrent(VOID);

/* tmabi_linux_tty.c: terminals */
#define TM_SPECIAL_TTY      5   /* TMFS_FILE.SpecialType, with the kinds in tmabi_linux_event.c */
#define TM_SPECIAL_INOTIFY  6
#define TM_SPECIAL_PTMX     9   /* the master of a /dev/ptmx terminal (tmabi_linux_tty.c) */
#define TM_SPECIAL_PIDFD    10  /* a process file descriptor (tmabi_linux_pidfd.c) */
#define TM_SPECIAL_EVDEV    12  /* an open /dev/input/eventN (tmabi_linux_input.c) */
LONG_PTR TmLinuxEvdevOpen(_In_ ULONG64 Rdev, _In_ ULONG Flags);
VOID TmLinuxEvdevClosed(_In_ PVOID Context);
VOID TmLinuxEvdevName(_In_ PTMFS_FILE File, _Out_writes_(Size) PCHAR Target, _In_ ULONG Size);
ULONG TmLinuxEvdevPoll(_In_ PTMFS_FILE File);
LONG_PTR TmLinuxEvdevRead(_In_ PTMFS_FILE File, _Out_writes_bytes_(Length) PVOID UserBuffer, _In_ SIZE_T Length);
LONG_PTR TmLinuxEvdevWrite(_In_ PTMFS_FILE File, _In_reads_bytes_(Length) PVOID UserBuffer, _In_ SIZE_T Length);
LONG_PTR TmLinuxEvdevIoctl(_In_ PTMFS_FILE File, _In_ ULONG Request, _In_ PVOID Argument);
#define TM_SPECIAL_DRM      13  /* an open /dev/dri/card0 (tmabi_linux_drm.c) */
LONG_PTR TmLinuxDrmOpen(_In_ ULONG Flags);
VOID TmLinuxDrmClosed(_In_ PVOID Context);
VOID TmLinuxDrmName(_In_ PTMFS_FILE File, _Out_writes_(Size) PCHAR Target, _In_ ULONG Size);
ULONG TmLinuxDrmPoll(_In_ PTMFS_FILE File);
LONG_PTR TmLinuxDrmRead(_In_ PTMFS_FILE File, _Out_writes_bytes_(Length) PVOID UserBuffer, _In_ SIZE_T Length);
LONG_PTR TmLinuxDrmIoctl(_In_ PTMFS_FILE File, _In_ ULONG Request, _In_ PVOID Argument);
LONG_PTR TmLinuxDrmMmap(_In_ PTMFS_FILE File, _Inout_ PULONG64 Offset, _In_ SIZE_T Length, _Out_ PVOID *Section);
#define TM_SPECIAL_DMABUF   15
VOID TmLinuxDmaBufClosed(_In_ PVOID Context);
LONG_PTR TmLinuxDmaBufMmap(_In_ PTMFS_FILE File, _In_ ULONG64 Offset, _In_ SIZE_T Length, _Out_ PVOID *Section);
LONG_PTR TmLinuxDmaBufLseek(_In_ PTMFS_FILE File, _In_ LONG64 Offset, _In_ ULONG Whence);
LONG_PTR TmLinuxDmaBufIoctl(_In_ PTMFS_FILE File, _In_ ULONG Request, _In_ PVOID Argument);
LONG_PTR TmLinuxSysPidfdOpen(_In_ LONG Pid, _In_ ULONG Flags);
LONG_PTR TmLinuxSysPidfdSendSignal(_In_ LONG Fd, _In_ LONG Signal, _In_opt_ PVOID UserInfo, _In_ ULONG Flags);
LONG_PTR TmLinuxSysPidfdGetfd(_In_ LONG Pidfd, _In_ LONG TargetFd, _In_ ULONG Flags);
ULONG TmLinuxPidfdPoll(_In_ PTMFS_FILE File);
VOID TmLinuxPidfdClosed(_In_ PVOID Process);
LONG TmLinuxPidfdPid(_In_ LONG Fd);
LONG_PTR TmLinuxPtmxOpen(_In_ ULONG Flags);
VOID TmLinuxPtmxClosed(_In_ PVOID Terminal);
LONG_PTR TmLinuxPtmxRead(_In_ PTMFS_FILE File, _Out_writes_bytes_(Length) PVOID UserBuffer, _In_ SIZE_T Length);
LONG_PTR TmLinuxPtmxWrite(_In_ PTMFS_FILE File, _In_reads_bytes_(Length) PVOID UserBuffer, _In_ SIZE_T Length);
ULONG TmLinuxPtmxPollEvents(_In_ PTMFS_FILE File);
LONG_PTR TmLinuxPtmxIoctl(_In_ PTMFS_FILE File, _In_ ULONG Request, _In_ PVOID Argument);
VOID TmLinuxTtySlaveOpened(_In_ PVOID Terminal);
PVOID TmLinuxTtyConsoleCreate(_In_ ULONG Vt, _In_opt_ PTMFS_DENTRY Node);
LONG_PTR TmLinuxTtyOpenConsole(_In_ PVOID Terminal, _In_ ULONG Flags);
LONG TmLinuxTtyOpenFiles(_In_ PVOID Terminal);
VOID TmLinuxTtyConsoleFlushInput(_In_ PVOID Terminal);
ULONG TmLinuxTtyOfSession(_In_ ULONG Session, _Out_ PLONG Foreground);

/* tmabi_linux_vt.c: virtual consoles /dev/tty0../dev/tty63 */
LONG_PTR TmLinuxVtOpen(_In_ ULONG Minor, _In_ ULONG Flags);
LONG_PTR TmLinuxVtIoctl(_In_ ULONG Vt, _In_ BOOLEAN Perm, _In_ ULONG Request, _In_opt_ PVOID UserArgument);
ULONG TmLinuxVtActive(VOID);
VOID TmLinuxVtHotkey(_In_ ULONG Vt);
BOOLEAN TmLinuxVtHotkeysOn(VOID);
PVOID TmLinuxVtTty(_In_ ULONG Vt);
BOOLEAN TmLinuxVtShowsText(VOID);

NTSTATUS TmLinuxTtyMasterWrite(_In_ PVOID Terminal, _In_reads_bytes_(Length) const UCHAR *Bytes, _In_ ULONG Length);

/* tmabi_linux_vtcon.c: text on consoles 2..63 */
VOID TmLinuxVtConsoleInit(_In_ ULONG Width, _In_ ULONG Height);
VOID TmLinuxVtBootTextBegin(VOID);
VOID TmLinuxVtBootTextEnd(VOID);
BOOLEAN TmLinuxVtBootTextActive(VOID);
VOID TmLinuxVtConsoleCreate(_In_ ULONG Vt);
BOOLEAN TmLinuxVtConsoleExists(_In_ ULONG Vt);
VOID TmLinuxVtConsoleSize(_Out_ PUSHORT Rows, _Out_ PUSHORT Columns);
VOID TmLinuxVtConsoleWrite(_In_ ULONG Vt, _In_ UCHAR Byte);
VOID TmLinuxVtConsoleKey(_In_ USHORT Key, _In_ LONG Value);
BOOLEAN TmLinuxVtConsoleRender(_Inout_ PUCHAR Screen, _In_ ULONG Pitch, _In_ BOOLEAN Bgr, _In_ BOOLEAN Full);

/* tmabi_linux_drm.c: the screen shows a Linux program; the active VT changed */
BOOLEAN TmLinuxDrmShowsLinux(VOID);
VOID TmLinuxDrmVtChanged(VOID);

/* inotify event bits (tmabi_linux_inotify.c) */
#define TM_IN_ACCESS        0x00000001
#define TM_IN_MODIFY        0x00000002
#define TM_IN_ATTRIB        0x00000004
#define TM_IN_CLOSE_WRITE   0x00000008
#define TM_IN_CLOSE_NOWRITE 0x00000010
#define TM_IN_OPEN          0x00000020
#define TM_IN_MOVED_FROM    0x00000040
#define TM_IN_MOVED_TO      0x00000080
#define TM_IN_CREATE        0x00000100
#define TM_IN_DELETE        0x00000200
#define TM_IN_DELETE_SELF   0x00000400
#define TM_IN_MOVE_SELF     0x00000800
#define TM_IN_ISDIR         0x40000000

PTMFS_FILE TmLinuxCreateSpecialFile(_In_ ULONG Type, _In_ PVOID Context, _In_ ULONG Flags,
                                    _In_ TMFS_FILE_TYPE InodeType);
LONG_PTR TmLinuxInstallSpecialFile(_In_ PTMFS_FILE File, _In_ ULONG Flags);
BOOLEAN TmLinuxEventSleep(VOID);
VOID TmLinuxInotifyInitialize(VOID);
LONG_PTR TmLinuxSysInotifyInit1(_In_ ULONG Flags);
LONG_PTR TmLinuxSysInotifyAddWatch(_In_ LONG Fd, _In_ PCSTR UserPath, _In_ ULONG Mask);
LONG_PTR TmLinuxSysInotifyRmWatch(_In_ LONG Fd, _In_ LONG Wd);
LONG_PTR TmLinuxInotifyRead(_In_ PTMFS_FILE File, _Out_ PVOID UserBuffer, _In_ SIZE_T Length);
ULONG TmLinuxInotifyPoll(_In_ PTMFS_FILE File);
ULONG TmLinuxInotifyQueuedBytes(_In_ PTMFS_FILE File);
VOID TmLinuxInotifyClose(_In_ PVOID Context);
ULONG TmLinuxNotifyCookie(VOID);
VOID TmLinuxNotifyDentry(_In_opt_ PTMFS_DENTRY Dentry, _In_ ULONG Mask);
VOID TmLinuxNotifyInode(_In_opt_ PTMFS_INODE Inode, _In_ ULONG Mask);
VOID TmLinuxNotifyEntry(_In_opt_ PTMFS_DENTRY Parent, _In_ PCSTR Name, _In_ ULONG NameLength, _In_ ULONG Mask,
                        _In_ ULONG Cookie, _In_ BOOLEAN IsDirectory);
VOID NTAPI TmLinuxNotifyClose(_In_ PTMFS_FILE File);
VOID NTAPI TmLinuxTtyInitialize(VOID);
PTMFS_FILE TmLinuxCreateTtyFile(_In_ PVOID Terminal, _In_opt_ PTMFS_INODE NodeInode,
                                _In_ ULONG Flags);
LONG_PTR TmLinuxTtyOpenIndex(_In_ ULONG Index, _In_ ULONG Flags);
VOID TmLinuxTtyName(_In_ PVOID Terminal, _Out_writes_(Size) PCHAR Name, _In_ ULONG Size);
NTSTATUS TmLinuxTtyStandardFds(_In_ PVOID FdTable, _In_ PEPROCESS Process,
                               _Inout_ PTM_LINUX_PROCESS_DATA Data);
LONG_PTR TmLinuxTtyOpenControlling(_In_ ULONG Flags);
VOID TmLinuxTtyFileClosed(_In_ PVOID Terminal);
ULONG TmLinuxTtyPollEvents(_In_ PVOID Terminal);
LONG_PTR TmLinuxTtyRead(_In_ PTMFS_FILE File, _Out_writes_bytes_(Length) PVOID UserBuffer,
                        _In_ SIZE_T Length);
LONG_PTR TmLinuxTtyWrite(_In_ PTMFS_FILE File, _In_reads_bytes_(Length) PVOID UserBuffer,
                         _In_ SIZE_T Length);
LONG_PTR TmLinuxTtyIoctl(_In_ PVOID Terminal, _In_ ULONG Request, _In_opt_ PVOID UserArgument);
VOID TmLinuxSignalGroup(_In_ ULONG Group, _In_ ULONG Signal);
LONG_PTR TmLinuxSysSetpgid(_In_ LONG Pid, _In_ LONG Pgid);

/* tmabi_linux_proc.c: /proc/<pid> */
VOID NTAPI TmLinuxProcInitialize(VOID);
VOID TmLinuxProcSetProcess(_In_ PEPROCESS Process, _In_reads_bytes_opt_(CmdlineLength) PCCH Cmdline,
                           _In_ ULONG CmdlineLength);
VOID TmLinuxProcForkProcess(_In_ PEPROCESS Parent, _In_ PEPROCESS Child);
VOID TmLinuxProcRemoveProcess(_In_ PEPROCESS Process);
VOID TmLinuxProcThread(_In_ PEPROCESS Process, _In_ ULONG Tid, _In_ BOOLEAN Add);

/* System-wide /proc files (tmabi_linux_procsys.c); TMFS_INODE.DevType tags */
#define TM_PROC_FILE_MEMINFO ((TMFS_DEV_TYPE)0x77)
#define TM_PROC_FILE_CPUINFO ((TMFS_DEV_TYPE)0x78)
#define TM_PROC_FILE_SYSSTAT ((TMFS_DEV_TYPE)0x79)
#define TM_PROC_FILE_UPTIME  ((TMFS_DEV_TYPE)0x7A)
#define TM_PROC_FILE_LOADAVG ((TMFS_DEV_TYPE)0x7B)
#define TM_PROC_FILE_HOSTNAME ((TMFS_DEV_TYPE)0x7C)   /* /proc/sys/kernel/hostname */
#define TM_PROC_FILE_DOMAINNAME ((TMFS_DEV_TYPE)0x7D) /* /proc/sys/kernel/domainname */
#define TM_PROC_FILE_UUID ((TMFS_DEV_TYPE)0x7E)       /* /proc/sys/kernel/random/uuid */
#define TM_PROC_FILE_PARTITIONS ((TMFS_DEV_TYPE)0x7F) /* /proc/partitions (tmfs_disk.c) */

/* What uname reports (docs/LINUX_COMPAT.md: the pinned version is not decided yet) */
#define TM_LINUX_UNAME_RELEASE  "6.1.0-timeos"
#define TM_LINUX_UNAME_VERSION  "#1 SMP Thu Jan 1 00:00:00 UTC 2026"
/* Most descriptors a process can have: how far TMFS's table grows
 * (tmfs_fd.c); RLIMIT_NOFILE's hard limit and /proc/sys/fs/nr_open */
#define TM_LINUX_NR_OPEN        TMFS_FD_NR_OPEN
ULONG NTAPI TmLinuxNofileLimit(VOID);
ULONG TmLinuxProcessFdCapacity(_In_ HANDLE ProcessId);

/* tmabi_linux_shm.c: System V shared memory */
VOID NTAPI TmLinuxShmInitialize(VOID);
LONG_PTR TmLinuxSysShmget(_In_ LONG Key, _In_ ULONG64 Size, _In_ ULONG Flags);
LONG_PTR TmLinuxSysShmat(_In_ LONG Id, _In_ ULONG_PTR Address, _In_ ULONG Flags);
LONG_PTR TmLinuxSysShmdt(_In_ ULONG_PTR Address);
LONG_PTR TmLinuxSysShmctl(_In_ LONG Id, _In_ LONG Command, _In_opt_ PVOID UserBuffer);
VOID TmLinuxShmFork(_In_ ULONG ParentPid, _In_ ULONG ChildPid);
VOID TmLinuxShmDetachAll(_In_ ULONG Pid);

/* tmabi_linux_sysvipc.c: System V semaphores and message queues */
VOID NTAPI TmLinuxSysvIpcInitialize(VOID);
LONG_PTR TmLinuxSysSemget(_In_ LONG Key, _In_ LONG Count, _In_ ULONG Flags);
LONG_PTR TmLinuxSysSemtimedop(_In_ LONG Id, _In_ PVOID UserOps, _In_ ULONG Count, _In_opt_ PVOID UserTimeout);
LONG_PTR TmLinuxSysSemctl(_In_ LONG Id, _In_ LONG Num, _In_ LONG Command, _In_ ULONG_PTR Argument);
LONG_PTR TmLinuxSysMsgget(_In_ LONG Key, _In_ ULONG Flags);
LONG_PTR TmLinuxSysMsgsnd(_In_ LONG Id, _In_ PVOID UserMessage, _In_ SIZE_T Size, _In_ ULONG Flags);
LONG_PTR TmLinuxSysMsgrcv(_In_ LONG Id, _In_ PVOID UserMessage, _In_ SIZE_T Size, _In_ LONG64 Type, _In_ ULONG Flags);
LONG_PTR TmLinuxSysMsgctl(_In_ LONG Id, _In_ LONG Command, _In_opt_ PVOID UserBuffer);
VOID TmLinuxSysvIpcExit(_In_ ULONG Pid);

/* tmabi_linux_fs.c: block device ioctls of /dev/sdX (tmfs_disk.c) */
LONG_PTR TmLinuxDiskIoctl(_In_ PTMFS_FILE File, _In_ ULONG Request, _In_ PVOID Argument);

/* tmabi_linux_fork.c: an ended child its parent has not waited for */
BOOLEAN TmLinuxIsZombie(_In_ PEPROCESS Process);

/* tmabi_linux_creds.c: credentials (docs/design/linux-users.md step 1) */
LONG_PTR TmLinuxSysSetIds(_In_ ULONG Number, _In_ ULONG A, _In_ ULONG B, _In_ ULONG C);
LONG_PTR TmLinuxSysGetId(_In_ ULONG Number);
LONG_PTR TmLinuxSysGetresid(_In_ ULONG Number, _Out_ PULONG UserReal, _Out_ PULONG UserEffective,
                            _Out_ PULONG UserSaved);
LONG_PTR TmLinuxSysGetgroups(_In_ LONG Size, _Out_opt_ PULONG UserList);
LONG_PTR TmLinuxSysSetgroups(_In_ LONG Size, _In_opt_ PULONG UserList);
VOID TmLinuxGroupsReference(_In_opt_ PVOID Groups);
VOID TmLinuxGroupsRelease(_In_opt_ PVOID Groups);
BOOLEAN TmLinuxInGroup(_In_ PTM_LINUX_PROCESS_DATA Data, _In_ ULONG Gid);
ULONG TmLinuxCurrentUid(VOID);
LONG_PTR TmLinuxPrctlKeepCaps(_In_ LONG Option, _In_ ULONG64 Value);
VOID TmLinuxCredsExec(_Inout_ PTM_LINUX_PROCESS_DATA New, _Inout_ PTM_LINUX_PROCESS_DATA Old);
ULONG TmLinuxCredsStatus(_In_ PTM_LINUX_PROCESS_DATA Data, _Out_writes_(Size) PCHAR Text, _In_ ULONG Size);

/* tmabi_linux_caps.c: the sets [0] effective, [1] permitted, [2] inheritable */
#define TM_LINUX_CAP_SYS_TTY_CONFIG 26
#define TM_LINUX_CAP_LAST 40
#define TM_LINUX_CAP_ALL ((1ULL << (TM_LINUX_CAP_LAST + 1)) - 1)
VOID TmLinuxCapsGet(_In_opt_ PTM_LINUX_PROCESS_DATA Data, _Out_writes_(3) PULONG64 Sets);
VOID TmLinuxCapsPut(_Inout_ PTM_LINUX_PROCESS_DATA Data, _In_reads_(3) const ULONG64 *Sets);
BOOLEAN TmLinuxCapable(_In_ ULONG Capability);

/* tmabi_linux_caps.c */
LONG_PTR TmLinuxSysCapget(_In_ PVOID UserHeader, _In_opt_ PVOID UserData);
LONG_PTR TmLinuxSysCapset(_In_ PVOID UserHeader, _In_ PVOID UserData);
LONG_PTR TmLinuxSysMlock(_In_ ULONG_PTR Address, _In_ SIZE_T Length, _In_ ULONG Flags);
LONG_PTR TmLinuxSysMunlock(_In_ ULONG_PTR Address, _In_ SIZE_T Length);
LONG_PTR TmLinuxSysMlockall(_In_ ULONG Flags);
LONG_PTR TmLinuxSysMunlockall(VOID);
VOID TmLinuxMlockNewMapping(_In_ ULONG_PTR Address, _In_ SIZE_T Length);
LONG_PTR TmLinuxSysMmsg(_In_ LONG Fd, _In_ PVOID UserVector, _In_ ULONG Count, _In_ ULONG Flags,
                        _In_opt_ PVOID UserTimeout, _In_ BOOLEAN Receive);

/* tmabi_linux_klog.c: the kernel log dmesg reads */
VOID NTAPI TmLinuxKlogInitialize(VOID);
VOID TmLinuxKlog(_In_ ULONG Level, _In_z_ _Printf_format_string_ PCSTR Format, ...);
LONG_PTR TmLinuxSysSyslog(_In_ LONG Type, _In_opt_ PVOID UserBuffer, _In_ LONG Length);

/* tmabi_linux_sysctl.c */
VOID NTAPI TmLinuxSysctlInitialize(VOID);
VOID TmLinuxUtsNames(_Out_writes_(65) PCHAR Hostname, _Out_writes_(65) PCHAR Domainname);
LONG_PTR TmLinuxSysSetUtsName(_In_ BOOLEAN Domain, _In_opt_ PCSTR UserName, _In_ LONG Length);
BOOLEAN TmLinuxSysctlRefresh(_In_ PTMFS_DENTRY Dentry);
BOOLEAN TmLinuxKernelFileReadOnly(_In_ PTMFS_DENTRY Dentry);
VOID TmLinuxSysctlAddLocked(_In_ PTMFS_DENTRY ProcDirectory);
VOID TmLinuxProcCreateFile(_In_ PTMFS_DENTRY Directory, _In_ PCSTR Name,
                           _In_reads_bytes_(Length) const VOID *Bytes, _In_ ULONG Length, _In_ TMFS_DEV_TYPE Kind);
VOID TmLinuxProcSysAddLocked(_In_ PTMFS_DENTRY ProcDirectory);
BOOLEAN TmLinuxProcSysRefresh(_In_ PTMFS_DENTRY Dentry);
VOID TmLinuxProcSysNoteTask(_In_ ULONG Pid);

/* tmabi_linux_event.c: epoll, timerfd, signalfd, AF_UNIX sockets, futex, getrandom */
VOID NTAPI TmLinuxEventInitialize(VOID);
ULONG TmLinuxFilePollEvents(_In_ PTMFS_FILE File);
LONG_PTR TmLinuxSpecialRead(_In_ PTMFS_FILE File, _In_ PVOID UserBuffer, _In_ SIZE_T Length);
LONG_PTR TmLinuxSpecialWrite(_In_ PTMFS_FILE File, _In_ PVOID UserBuffer, _In_ SIZE_T Length);
LONG_PTR TmLinuxSysClockGettime(_In_ LONG ClockId, _In_ PVOID UserTimespec);
LONG_PTR TmLinuxSysClockGetres(_In_ LONG ClockId, _In_opt_ PVOID UserTimespec);
LONG_PTR TmLinuxSysGettimeofday(_In_opt_ PVOID UserTimeval, _In_opt_ PVOID UserTimezone);
LONG_PTR TmLinuxSysTime(_In_opt_ PVOID UserTime);
LONG_PTR TmLinuxSysMemfdCreate(_In_ PCSTR UserName, _In_ ULONG Flags);
LONG_PTR TmLinuxSysFlock(_In_ LONG Fd, _In_ ULONG Operation);
LONG_PTR TmLinuxSysMkdirat(_In_ LONG Dfd, _In_ PCSTR UserPath, _In_ ULONG Mode);
LONG_PTR TmLinuxSysUnlinkat(_In_ LONG Dfd, _In_ PCSTR UserPath, _In_ ULONG Flags);
LONG_PTR TmLinuxSysRenameat2(_In_ LONG OldDfd, _In_ PCSTR UserOld, _In_ LONG NewDfd, _In_ PCSTR UserNew, _In_ ULONG Flags);
LONG_PTR TmLinuxSysLinkat(_In_ LONG OldDfd, _In_ PCSTR UserOld, _In_ LONG NewDfd, _In_ PCSTR UserNew,
                          _In_ ULONG Flags);
LONG_PTR TmLinuxOpenTmpfile(_In_ LONG Dfd, _In_ PCSTR UserPath, _In_ ULONG Flags, _In_ ULONG Mode);
LONG_PTR TmLinuxSysSymlinkat(_In_ PCSTR UserTarget, _In_ LONG NewDfd, _In_ PCSTR UserLink);
#define TM_SPECIAL_NTFILE   14  /* an NT file handle as a descriptor (tmabi_linux_pexec.c) */
PTMFS_FILE TmLinuxNtFileCreate(_In_ PVOID FileObject, _In_ ULONG Flags);
VOID TmLinuxNtFileClosed(_In_ PVOID Context);
LONG_PTR TmLinuxNtFileRead(_In_ PTMFS_FILE File, _Out_writes_bytes_(Length) PVOID UserBuffer, _In_ SIZE_T Length);
LONG_PTR TmLinuxNtFileWrite(_In_ PTMFS_FILE File, _In_reads_bytes_(Length) PVOID UserBuffer, _In_ SIZE_T Length);
ULONG TmLinuxNtFilePoll(_In_ PTMFS_FILE File);
NTSTATUS TmLinuxNtFileStandardFds(_In_ PVOID FdTable, _In_reads_(3) PVOID *StdFiles);
LONG_PTR TmLinuxExecPe(_In_ PTMFS_DENTRY Image, _In_ PCHAR ArgBlock, _In_ PULONG ArgOffsets, _In_ ULONG Argc);
NTSTATUS TmLinuxChownInode(_Inout_ PTMFS_INODE Inode, _In_ ULONG Uid, _In_ ULONG Gid);
LONG_PTR TmLinuxSysFchmodat(_In_ LONG Dfd, _In_ PCSTR UserPath, _In_ ULONG Mode, _In_ ULONG Flags);
LONG_PTR TmLinuxSysFchownat(_In_ LONG Dfd, _In_ PCSTR UserPath, _In_ ULONG Uid, _In_ ULONG Gid, _In_ ULONG Flags);
LONG_PTR TmLinuxSysSyncFd(_In_ LONG Fd, _In_ BOOLEAN FileOnly);
LONG_PTR TmLinuxSysMknodat(_In_ LONG Dfd, _In_ PCSTR UserPath, _In_ ULONG Mode, _In_ ULONG Dev);

LONG_PTR
TmLinuxSysSync(VOID);
LONG_PTR TmLinuxSysFadvise(_In_ LONG Fd, _In_ LONG64 Offset, _In_ LONG64 Length, _In_ LONG Advice);
BOOLEAN TmLinuxOpenFdPath(_In_ PCSTR Path, _In_ ULONG Flags, _Out_ PLONG_PTR Result);
BOOLEAN TmLinuxFdOfPath(_In_ PCSTR Path, _Out_ PULONG Fd);
BOOLEAN TmLinuxFdTarget(_In_ ULONG Fd, _Out_writes_(Size) PCHAR Target, _In_ ULONG Size);
BOOLEAN TmLinuxProcessFdTarget(_In_ HANDLE ProcessId, _In_ ULONG Fd, _Out_writes_(Size) PCHAR Target,
                               _In_ ULONG Size);
VOID NTAPI TmLinuxProcRefreshFds(_In_ HANDLE ProcessId);
LONG_PTR TmLinuxSysSetitimer(_In_ LONG Which, _In_opt_ PVOID UserNew, _Out_opt_ PVOID UserOld);
LONG_PTR TmLinuxSysGetitimer(_In_ LONG Which, _Out_ PVOID UserCurrent);
LONG_PTR TmLinuxSysAlarm(_In_ ULONG Seconds);
VOID TmLinuxItimerRelease(_Inout_ PTM_LINUX_PROCESS_DATA Data);
VOID TmLinuxPosixTimersRelease(_Inout_ PTM_LINUX_PROCESS_DATA Data);
LONG_PTR TmLinuxSysTimerCreate(_In_ LONG ClockId, _In_opt_ PVOID UserEvent, _Out_ PLONG UserTimerId);
LONG_PTR TmLinuxSysTimerSettime(_In_ LONG Id, _In_ ULONG Flags, _In_ PVOID UserNew, _Out_opt_ PVOID UserOld);
LONG_PTR TmLinuxSysTimerGettime(_In_ LONG Id, _Out_ PVOID UserCurrent);
LONG_PTR TmLinuxSysTimerGetoverrun(_In_ LONG Id);
LONG_PTR TmLinuxSysTimerDelete(_In_ LONG Id);
LONG_PTR TmLinuxSysCopyFileRange(_In_ LONG FdIn, _Inout_opt_ PLONG64 UserOffIn, _In_ LONG FdOut,
                                 _Inout_opt_ PLONG64 UserOffOut, _In_ SIZE_T Length, _In_ ULONG Flags);
LONG_PTR TmLinuxSysXattr(_In_ ULONG Number, _In_opt_ PCSTR UserPath, _In_ LONG Fd, _In_opt_ PCSTR UserName,
                         _In_opt_ PVOID UserValue, _In_ SIZE_T Size, _In_ ULONG Flags);
LONG_PTR TmLinuxSysTee(_In_ LONG FdIn, _In_ LONG FdOut, _In_ SIZE_T Length, _In_ ULONG Flags);
LONG_PTR TmLinuxSysVmsplice(_In_ LONG Fd, _In_ PVOID UserIov, _In_ ULONG64 IovCount, _In_ ULONG Flags);
LONG_PTR TmLinuxSysSplice(_In_ LONG FdIn, _Inout_opt_ PLONG64 UserOffIn, _In_ LONG FdOut,
                          _Inout_opt_ PLONG64 UserOffOut, _In_ SIZE_T Length, _In_ ULONG Flags);
LONG_PTR TmLinuxSysStatfs(_In_ PCSTR UserPath, _Out_ PVOID UserStatfs);
LONG_PTR TmLinuxSysFstatfs(_In_ LONG Fd, _Out_ PVOID UserStatfs);
LONG_PTR TmLinuxSysFcntlLock(_In_ PTMFS_FILE File, _In_ ULONG Cmd, _In_ PVOID UserFlock);
LONG_PTR TmLinuxSysFtruncate(_In_ LONG Fd, _In_ LONG64 Length);
LONG_PTR TmLinuxSysTruncate(_In_ PCSTR UserPath, _In_ LONG64 Length);
LONG_PTR TmLinuxMemfdAddSeals(_In_ PTMFS_INODE Inode, _In_ ULONG Seals);
NTSTATUS TmLinuxMapVdso(_In_ HANDLE ProcessHandle, _In_ PEPROCESS Process, _Out_ PVOID *Base, _Out_ PSIZE_T Size);
LONG_PTR TmLinuxSysTimerfdCreate(_In_ LONG ClockId, _In_ ULONG Flags);
LONG_PTR TmLinuxSysTimerfdSettime(_In_ LONG Fd, _In_ ULONG Flags, _In_ PVOID UserNew,
                                  _In_opt_ PVOID UserOld);
LONG_PTR TmLinuxSysTimerfdGettime(_In_ LONG Fd, _In_ PVOID UserCurrent);
LONG_PTR TmLinuxSysSignalfd4(_In_ LONG Fd, _In_ PVOID UserMask, _In_ SIZE_T MaskSize,
                             _In_ ULONG Flags);
LONG_PTR TmLinuxSysSocket(_In_ LONG Family, _In_ ULONG Type, _In_ LONG Protocol);
LONG_PTR TmLinuxSysBind(_In_ LONG Fd, _In_ PVOID UserAddress, _In_ ULONG AddressLength);
LONG_PTR TmLinuxSysListen(_In_ LONG Fd, _In_ LONG Backlog);
LONG_PTR TmLinuxSysConnect(_In_ LONG Fd, _In_ PVOID UserAddress, _In_ ULONG AddressLength);
LONG_PTR TmLinuxSysAccept4(_In_ LONG Fd, _In_opt_ PVOID UserAddress,
                           _In_opt_ PVOID UserAddressLength, _In_ ULONG Flags);

/* tmabi_linux_misc.c */
typedef struct _TM_LINUX_USAGE
{
    ULONG64 UserTime;
    ULONG64 SystemTime;
    ULONG64 MaxRssKb;
    ULONG64 MinorFaults;
} TM_LINUX_USAGE, *PTM_LINUX_USAGE;
#define TM_SPECIAL_EVENTFD  7
VOID TmLinuxProcessUsage(_In_ PEPROCESS Process, _Out_ PTM_LINUX_USAGE Usage);
VOID TmLinuxFillRusage(_In_ PTM_LINUX_USAGE Usage, _Out_writes_(18) PLONG64 Rusage);
LONG_PTR TmLinuxSysGetrusage(_In_ LONG Who, _Out_ PVOID UserUsage);
LONG_PTR TmLinuxSysTimes(_Out_opt_ PVOID UserTimes);
LONG_PTR TmLinuxSysCloseRange(_In_ ULONG First, _In_ ULONG Last, _In_ ULONG Flags);
LONG_PTR TmLinuxSysPreadvPwritev(_In_ LONG Fd, _In_ PVOID UserIov, _In_ LONG IovCount, _In_ LONG64 Offset,
                                 _In_ ULONG Flags, _In_ BOOLEAN Write, _In_ BOOLEAN Version2);
LONG_PTR TmLinuxSysFallocate(_In_ LONG Fd, _In_ ULONG Mode, _In_ LONG64 Offset, _In_ LONG64 Length);
LONG_PTR TmLinuxSysUtimes(_In_ LONG Dfd, _In_ PCSTR UserPath, _In_opt_ PVOID UserTimes, _In_ BOOLEAN Utimbuf);
LONG_PTR TmLinuxUtimensatTimes(_In_ LONG Dfd, _In_opt_ PCSTR UserPath, _In_reads_opt_(4) const LONG64 *KernelTimes,
                               _In_ ULONG Flags);
LONG_PTR TmLinuxSysPause(VOID);
LONG_PTR TmLinuxSysPersonality(_In_ ULONG Persona);
LONG_PTR TmLinuxSysPriority(_In_ LONG Which, _In_ LONG Who, _In_ LONG Nice, _In_ BOOLEAN Set);
LONG_PTR TmLinuxSysSched(_In_ ULONG Number, _In_ LONG Pid, _In_ LONG Policy, _In_opt_ PVOID UserArgument);
LONG_PTR TmLinuxSysSelect(_In_ LONG Nfds, _Inout_opt_ PVOID UserRead, _Inout_opt_ PVOID UserWrite,
                          _Inout_opt_ PVOID UserExcept, _Inout_opt_ PVOID UserTimeout, _In_ BOOLEAN Pselect,
                          _In_opt_ PVOID UserSigmaskArg);
LONG_PTR TmLinuxSetTemporaryMask(_In_ PVOID UserMask, _In_ SIZE_T MaskSize);
LONG_PTR TmLinuxSysEventfd2(_In_ ULONG InitialValue, _In_ ULONG Flags);

/* tmabi_linux_mount.c */
VOID TmLinuxMountInitialize(VOID);
VOID TmLinuxMountFork(_Inout_ PTM_LINUX_PROCESS_DATA ChildData);
VOID TmLinuxMountRelease(_Inout_ PTM_LINUX_PROCESS_DATA Data);
BOOLEAN TmLinuxViewPath(_In_ struct _TMFS_DENTRY *Dentry, _Out_writes_(Size) PCHAR Path, _In_ ULONG Size);
ULONG TmLinuxFormatMounts(_In_ PEPROCESS Process, _In_ BOOLEAN Mountinfo, _Out_writes_(Size) PCHAR Text,
                          _In_ ULONG Size);
LONG_PTR TmLinuxUnshareMountNamespace(VOID);
LONG_PTR TmLinuxSysMount(_In_opt_ PCSTR UserSource, _In_ PCSTR UserTarget, _In_opt_ PCSTR UserType,
                         _In_ ULONG Flags, _In_opt_ PCSTR UserData);
LONG_PTR TmLinuxSysUmount2(_In_ PCSTR UserTarget, _In_ ULONG Flags);
LONG_PTR TmLinuxSysChroot(_In_ PCSTR UserPath);
LONG_PTR TmLinuxSysGetcwd(_Out_ PVOID UserBuffer, _In_ SIZE_T Size);
LONG_PTR TmLinuxSysChdir(_In_ PCSTR UserPath);
VOID TmLinuxCwdContext(_Out_ PTMFS_MOUNT_CONTEXT Context);
VOID TmLinuxClearCwdContext(VOID);
NTSTATUS TmLinuxLookupAtEx(_In_ LONG Dfd, _In_ PCSTR Path, _In_ ULONG Flags, _Out_ PTMFS_DENTRY *Dentry,
                           _Out_opt_ PTMFS_MOUNT_CONTEXT Context);
LONG_PTR TmLinuxSysPivotRoot(_In_ PCSTR UserNewRoot, _In_ PCSTR UserPutOld);

/* tmabi_linux_inet.c: AF_INET/AF_INET6 through AFD */
#define TM_SPECIAL_INET     8
typedef struct _TM_INET_SOCKET *PTM_INET_SOCKET;
LONG_PTR TmLinuxInetSocket(_In_ LONG Family, _In_ ULONG Type, _In_ LONG Protocol);
PTM_INET_SOCKET TmLinuxInetFromFd(_In_ LONG Fd, _Out_opt_ PTMFS_FILE *OutFile);
VOID TmLinuxInetFileClosed(_In_ PVOID Context);
LONG_PTR TmLinuxInetBind(_In_ PTM_INET_SOCKET Socket, _In_ PVOID UserAddress, _In_ ULONG Length);
LONG_PTR TmLinuxInetConnect(_In_ PTMFS_FILE File, _In_ PTM_INET_SOCKET Socket, _In_ PVOID UserAddress,
                            _In_ ULONG Length);
LONG_PTR TmLinuxInetListen(_In_ PTM_INET_SOCKET Socket, _In_ LONG Backlog);
LONG_PTR TmLinuxInetAccept(_In_ PTMFS_FILE File, _In_ PTM_INET_SOCKET Socket, _In_opt_ PVOID UserAddress,
                           _In_opt_ PVOID UserLength, _In_ ULONG Flags);
LONG_PTR TmLinuxInetGetName(_In_ PTM_INET_SOCKET Socket, _In_ PVOID UserAddress, _In_ PVOID UserLength,
                            _In_ BOOLEAN Peer);
LONG_PTR TmLinuxInetSendTo(_In_ PTMFS_FILE File, _In_ PTM_INET_SOCKET Socket, _In_ PVOID UserBuffer,
                           _In_ SIZE_T Length, _In_ ULONG Flags, _In_opt_ PVOID UserAddress,
                           _In_ ULONG AddressLength);
LONG_PTR TmLinuxInetRecvFrom(_In_ PTMFS_FILE File, _In_ PTM_INET_SOCKET Socket, _Out_ PVOID UserBuffer,
                             _In_ SIZE_T Length, _In_ ULONG Flags, _Out_opt_ PVOID UserAddress,
                             _Inout_opt_ PVOID UserAddressLength, _Out_opt_ PULONG MsgFlags);
LONG_PTR TmLinuxInetReadWrite(_In_ PTMFS_FILE File, _In_ PVOID UserBuffer, _In_ SIZE_T Length,
                              _In_ BOOLEAN IsWrite);
LONG_PTR TmLinuxInetReadvWritev(_In_ PTMFS_FILE File, _In_ PVOID UserIov, _In_ ULONG Count, _In_ BOOLEAN IsWrite);
LONG_PTR TmLinuxInetSendmsg(_In_ PTMFS_FILE File, _In_ PTM_INET_SOCKET Socket, _In_ PVOID UserMsg, _In_ ULONG Flags);
LONG_PTR TmLinuxInetRecvmsg(_In_ PTMFS_FILE File, _In_ PTM_INET_SOCKET Socket, _Inout_ PVOID UserMsg,
                            _In_ ULONG Flags);
LONG_PTR TmLinuxInetShutdown(_In_ PTM_INET_SOCKET Socket, _In_ LONG How);
ULONG TmLinuxInetPollEvents(_In_ PTMFS_FILE File);
LONG_PTR TmLinuxInetIoctl(_In_ PTMFS_FILE File, _In_ ULONG Request, _In_ PVOID UserArgument);
LONG_PTR TmLinuxInetGetsockopt(_In_ PTM_INET_SOCKET Socket, _In_ LONG Level, _In_ LONG Option,
                               _Out_ PVOID UserValue, _Inout_ PLONG UserLength);
LONG_PTR TmLinuxInetSetsockopt(_In_ PTM_INET_SOCKET Socket, _In_ LONG Level, _In_ LONG Option,
                               _In_opt_ PVOID UserValue, _In_ LONG Length);
VOID TmLinuxInetRefreshEtc(_In_ PTMFS_DENTRY Dentry);
VOID NTAPI TmLinuxInetSeedEtc(VOID);

/* tmabi_linux_netlink.c: AF_NETLINK sockets and /sys device events
 * (docs/design/linux-netlink.md) */
#define TM_SPECIAL_NETLINK  11
typedef struct _TM_NL_SOCKET *PTM_NL_SOCKET;
VOID TmLinuxNetlinkInitialize(VOID);
LONG_PTR TmLinuxNetlinkSocket(_In_ ULONG Type, _In_ LONG Protocol);
PTM_NL_SOCKET TmLinuxNetlinkFromFd(_In_ LONG Fd, _Out_opt_ PTMFS_FILE *OutFile);
VOID TmLinuxNetlinkFileClosed(_In_ PVOID Context);
LONG_PTR TmLinuxNetlinkBind(_In_ PTM_NL_SOCKET Socket, _In_ PVOID UserAddress, _In_ ULONG Length);
LONG_PTR TmLinuxNetlinkConnect(_In_ PTM_NL_SOCKET Socket, _In_ PVOID UserAddress, _In_ ULONG Length);
LONG_PTR TmLinuxNetlinkGetName(_In_ PTM_NL_SOCKET Socket, _In_ PVOID UserAddress, _In_ PVOID UserLength,
                               _In_ BOOLEAN Peer);
LONG_PTR TmLinuxNetlinkSendTo(_In_ PTMFS_FILE File, _In_ PTM_NL_SOCKET Socket, _In_ PVOID UserBuffer,
                              _In_ SIZE_T Length, _In_ ULONG Flags, _In_opt_ PVOID UserAddress,
                              _In_ ULONG AddressLength);
LONG_PTR TmLinuxNetlinkRecvFrom(_In_ PTMFS_FILE File, _In_ PTM_NL_SOCKET Socket, _Out_ PVOID UserBuffer,
                                _In_ SIZE_T Length, _In_ ULONG Flags, _In_opt_ PVOID UserAddress,
                                _In_opt_ PVOID UserAddressLength);
LONG_PTR TmLinuxNetlinkSendmsg(_In_ PTMFS_FILE File, _In_ PTM_NL_SOCKET Socket, _In_ PVOID UserMsg, _In_ ULONG Flags);
LONG_PTR TmLinuxNetlinkRecvmsg(_In_ PTMFS_FILE File, _In_ PTM_NL_SOCKET Socket, _Inout_ PVOID UserMsg,
                               _In_ ULONG Flags);
LONG_PTR TmLinuxNetlinkReadWrite(_In_ PTMFS_FILE File, _In_ PVOID UserBuffer, _In_ SIZE_T Length,
                                 _In_ BOOLEAN IsWrite);
LONG_PTR TmLinuxNetlinkReadvWritev(_In_ PTMFS_FILE File, _In_reads_(Count) ULONG64 (*Iov)[2], _In_ ULONG Count,
                                   _In_ BOOLEAN IsWrite);
ULONG TmLinuxNetlinkPollEvents(_In_ PTMFS_FILE File);
LONG_PTR TmLinuxNetlinkIoctl(_In_ PTMFS_FILE File, _In_ ULONG Request, _In_ PVOID UserArgument);
LONG_PTR TmLinuxNetlinkGetsockopt(_In_ PTM_NL_SOCKET Socket, _In_ LONG Level, _In_ LONG Option,
                                  _Out_ PVOID UserValue, _Inout_ PVOID UserLength);
LONG_PTR TmLinuxNetlinkSetsockopt(_In_ PTM_NL_SOCKET Socket, _In_ LONG Level, _In_ LONG Option,
                                  _In_opt_ PVOID UserValue, _In_ ULONG Length);
NTSTATUS NTAPI TmLinuxUeventWrite(_In_ PTMFS_FILE File, _In_reads_bytes_(Length) PVOID Buffer, _In_ ULONG Length,
                                  _Out_ PULONG Written);
BOOLEAN TmLinuxUeventRefresh(_In_ PTMFS_DENTRY Dentry);

/* tmabi_linux_socket.c: AF_UNIX sockets */
#define TM_SPECIAL_UNIX     4
VOID TmLinuxSocketInitialize(VOID);
VOID TmLinuxUnixFileClosed(_In_ PVOID Context);
ULONG TmLinuxUnixPollEvents(_In_ PTMFS_FILE File);
LONG_PTR TmLinuxUnixIoctl(_In_ PTMFS_FILE File, _In_ ULONG Request, _In_ PVOID UserArgument);
LONG_PTR TmLinuxUnixReadWrite(_In_ PTMFS_FILE File, _In_ PVOID UserBuffer, _In_ SIZE_T Length,
                              _In_ BOOLEAN IsWrite);
LONG_PTR TmLinuxUnixReadvWritev(_In_ PTMFS_FILE File, _In_reads_(Count) ULONG64 (*Iov)[2], _In_ ULONG Count,
                                _In_ BOOLEAN IsWrite);
LONG_PTR TmLinuxSysSocketpair(_In_ LONG Family, _In_ ULONG Type, _In_ LONG Protocol, _Out_ PLONG UserFds);
LONG_PTR TmLinuxSysGetsockname(_In_ LONG Fd, _In_ PVOID UserAddress, _In_ PVOID UserAddressLength,
                               _In_ BOOLEAN Peer);
LONG_PTR TmLinuxSysShutdown(_In_ LONG Fd, _In_ LONG How);
LONG_PTR TmLinuxSysSendto(_In_ LONG Fd, _In_ PVOID UserBuffer, _In_ SIZE_T Length, _In_ ULONG Flags,
                          _In_opt_ PVOID UserAddress, _In_ LONG AddressLength);
LONG_PTR TmLinuxSysRecvfrom(_In_ LONG Fd, _Out_ PVOID UserBuffer, _In_ SIZE_T Length, _In_ ULONG Flags,
                            _Out_opt_ PVOID UserAddress, _Inout_opt_ PLONG UserAddressLength);
LONG_PTR TmLinuxSysSendmsg(_In_ LONG Fd, _In_ PVOID UserMsg, _In_ ULONG Flags);
LONG_PTR TmLinuxSysRecvmsg(_In_ LONG Fd, _Inout_ PVOID UserMsg, _In_ ULONG Flags);
LONG_PTR TmLinuxSysGetsockopt(_In_ LONG Fd, _In_ LONG Level, _In_ LONG Option, _Out_ PVOID UserValue,
                              _Inout_ PLONG UserLength);
LONG_PTR TmLinuxSysSetsockopt(_In_ LONG Fd, _In_ LONG Level, _In_ LONG Option, _In_opt_ PVOID UserValue,
                              _In_ LONG Length);
LONG_PTR TmLinuxSysEpollCreate1(_In_ ULONG Flags);
LONG_PTR TmLinuxSysEpollCtl(_In_ LONG EpollFd, _In_ LONG Operation, _In_ LONG Fd,
                            _In_opt_ PVOID UserEvent);
LONG_PTR TmLinuxSysEpollWait(_In_ LONG EpollFd, _In_ PVOID UserEvents, _In_ LONG MaxEvents,
                             _In_ LONG TimeoutMs);
/* nvs/nt/ntsection.c: which shared mapping (section view that is not
 * copy-on-write) an address of Process lies in, as an opaque referenced key
 * and the byte offset in it; STATUS_NOT_MAPPED_VIEW for anything else. The
 * same memory mapped in two processes gives the same key and offset. */
NTSTATUS NTAPI MmTmQueryMappingKey(_In_ PEPROCESS Process, _In_ PVOID Address, _Out_ PVOID *Key,
                                   _Out_ PULONG64 Offset);
VOID NTAPI MmTmReferenceMappingKey(_In_ PVOID Key);
VOID NTAPI MmTmReleaseMappingKey(_In_ PVOID Key);
NTSTATUS NTAPI MmTmUnmapViewToPlaceholder(_In_ PEPROCESS Process, _In_ PVOID BaseAddress);
NTSTATUS NTAPI MmTmExtendSection(_In_ PVOID SectionObject, _In_ ULONG64 NewSize);

/* tmabi_linux_futex.c */
VOID TmLinuxFutexInitialize(VOID);
LONG_PTR TmLinuxSysFutex(_In_ PVOID UserAddress, _In_ ULONG Operation, _In_ ULONG Value,
                         _In_opt_ PVOID UserTimeout, _In_opt_ PVOID UserAddress2,
                         _In_ ULONG Value3);
VOID TmLinuxFutexWake(_In_ PVOID Address, _In_ LONG Count);
ULONG64 TmLinuxUnixTime100ns(VOID);

/* tmabi_linux_thread.c */
PTM_LINUX_THREAD_DATA TmLinuxAllocateThreadData(_In_ ULONG Tid, _In_ ULONG64 SignalMask);
PTM_LINUX_THREAD_DATA TmLinuxCurrentThreadData(VOID);
VOID NTAPI TmLinuxThreadExit(_Inout_ PETHREAD Thread);
PETHREAD TmLinuxLookupThread(_In_ PEPROCESS Process, _In_ ULONG Tid);
BOOLEAN TmLinuxLookupTid(_In_ ULONG Tid, _Out_ PEPROCESS *Process, _Out_ PETHREAD *Thread);
VOID TmLinuxSysExitThread(_In_ LONG Status);
VOID TmLinuxEndOtherThreads(VOID);
LONG_PTR TmLinuxSysClone3(_In_ PKTRAP_FRAME Frame);
LONG_PTR TmLinuxSysSetTidAddress(_In_opt_ PVOID TidPtr);
LONG_PTR TmLinuxSysGettid(VOID);
LONG_PTR TmLinuxSysSetRobustList(_In_opt_ PVOID Head, _In_ SIZE_T Length);
LONG_PTR TmLinuxSysGetRobustList(_In_ LONG Tid, _In_ PVOID UserHead, _In_ PVOID UserLength);
VOID TmLinuxThreadExecReset(VOID);
LONG_PTR TmLinuxSysSigaltstack(_In_ PKTRAP_FRAME Frame, _In_opt_ PVOID UserNew, _In_opt_ PVOID UserOld);
LONG_PTR TmLinuxSysTgkill(_In_ LONG Tgid, _In_ LONG Tid, _In_ LONG Signal);
BOOLEAN TmLinuxTakePendingSignal(_In_ PTM_LINUX_PROCESS_DATA Data,
                                 _In_ PTM_LINUX_THREAD_DATA ThreadData, _In_ ULONG Signal,
                                 _Out_opt_ PTM_LINUX_SIGINFO Info);

/* si_code values (asm-generic/siginfo.h) */
#define TM_SI_USER          0
#define TM_SI_KERNEL        0x80
#define TM_SI_TKILL         (-6)
#define TM_SI_TIMER         (-2)
#define TM_CLD_EXITED       1
#define TM_CLD_KILLED       2
#define TM_CLD_STOPPED      5
#define TM_CLD_CONTINUED    6

/* Send Signal to Target (a thread of it if TargetThread), as Info says who
 * sent it (NULL: the kernel, SI_KERNEL). 0 or a negative errno. */
LONG_PTR TmLinuxSendSignalInfo(_In_ PEPROCESS Target, _In_opt_ PETHREAD TargetThread,
                               _In_ ULONG Signal, _In_opt_ const TM_LINUX_SIGINFO *Info);

/* Signals pending on the current thread only (tgkill) */
FORCEINLINE
ULONG64
TmLinuxThreadPending(VOID)
{
    PTM_LINUX_THREAD_DATA ThreadData = PsGetCurrentThread()->AbiThreadData;

    return (ThreadData != NULL) ? ThreadData->PendingSignals : 0;
}
LONG_PTR TmLinuxSysGetrandom(_In_ PVOID UserBuffer, _In_ SIZE_T Length, _In_ ULONG Flags);
LONG_PTR TmLinuxSysMprotect(_In_ ULONG_PTR Address, _In_ SIZE_T Length, _In_ ULONG Prot);
LONG_PTR TmLinuxSysMunmap(_In_ ULONG_PTR Address, _In_ SIZE_T Length);
LONG_PTR TmLinuxLegacyMprotect(_In_ ULONG_PTR Address, _In_ SIZE_T Length, _In_ ULONG Prot);
LONG_PTR TmLinuxLegacyMunmap(_In_ ULONG_PTR Address, _In_ SIZE_T Length);

/* tmabi_linux_mmap.c: Linux mappings at 4 KB granularity (docs/design/linux-mmap.md) */
struct _TMFS_FILE;
LONG_PTR TmLinuxSysMmap(_In_ ULONG_PTR Address, _In_ SIZE_T Length, _In_ ULONG Prot, _In_ ULONG Flags,
                        _In_ LONG Fd, _In_ ULONG64 Offset);
LONG_PTR TmLinuxSysPread(_In_ LONG Fd, _In_ PVOID UserBuffer, _In_ SIZE_T Length, _In_ LONG64 Offset,
                         _In_ BOOLEAN Write);
NTSTATUS TmLinuxFileReadAt(_In_ struct _TMFS_FILE *File, _In_ ULONG64 Offset,
                           _Out_writes_bytes_(Length) PVOID Buffer, _In_ ULONG Length,
                           _Out_ PULONG BytesRead);
PVOID TmLinuxMmFork(_In_opt_ PVOID ParentTable);
VOID TmLinuxMmRelease(_In_opt_ PVOID Table);
LONG_PTR TmLinuxSysMembarrier(_In_ LONG Command, _In_ ULONG Flags, _In_ LONG CpuId);
LONG_PTR TmLinuxSysSendfile(_In_ LONG OutFd, _In_ LONG InFd, _Inout_opt_ PLONG64 UserOffset, _In_ SIZE_T Count);
LONG_PTR TmLinuxSysStatx(_In_ LONG Dfd, _In_ PCSTR UserPath, _In_ ULONG Flags, _In_ ULONG Mask,
                         _In_ PVOID UserStatx);
LONG_PTR TmLinuxCopyFromUser(_Out_writes_bytes_(Length) PVOID Kernel, _In_ PVOID User, _In_ SIZE_T Length,
                             _In_ ULONG Alignment);
LONG_PTR TmLinuxCopyToUser(_In_ PVOID User, _In_reads_bytes_(Length) PVOID Kernel, _In_ SIZE_T Length,
                           _In_ ULONG Alignment);
LONG_PTR TmLinuxSysGetcpu(_Out_opt_ PULONG UserCpu, _Out_opt_ PULONG UserNode);
LONG_PTR TmLinuxSysSchedAffinity(_In_ LONG Tid, _In_ SIZE_T Length, _Inout_ PVOID UserMask, _In_ BOOLEAN Set);
LONG_PTR TmLinuxSysRseq(_In_ PVOID Area, _In_ ULONG Length, _In_ LONG Flags, _In_ ULONG Signature);
VOID TmLinuxRseqResume(_Inout_ PKTRAP_FRAME Frame);
VOID TmLinuxRseqAfterSyscall(VOID);
VOID TmLinuxRseqKickThread(_In_ PETHREAD Thread);
VOID TmLinuxThreadComm(_In_opt_ PTM_LINUX_THREAD_DATA Thread, _Out_writes_(16) PCHAR Comm);
LONG_PTR TmLinuxSysPrctl(_In_ LONG Option, _In_ ULONG64 Arg2, _In_ ULONG64 Arg3, _In_ ULONG64 Arg4, _In_ ULONG64 Arg5);
LONG_PTR TmLinuxSysMremap(_In_ ULONG_PTR OldAddress, _In_ SIZE_T OldSize, _In_ SIZE_T NewSize, _In_ ULONG Flags,
                          _In_ ULONG_PTR NewAddress);
LONG_PTR TmLinuxSysMadvise(_In_ ULONG_PTR Address, _In_ SIZE_T Length, _In_ ULONG Advice);
LONG_PTR TmLinuxSysMsync(_In_ ULONG_PTR Address, _In_ SIZE_T Length, _In_ ULONG Flags);
LONG_PTR TmLinuxReadImage(_In_ struct _TMFS_DENTRY *Dentry, _Outptr_ PVOID *Image, _Out_ PULONG ImageSize);
VOID TmLinuxFreeImage(_In_ PVOID Image);
LONG_PTR TmLinuxCheckInterpreter(_In_reads_bytes_(Size) PVOID Image, _In_ ULONG Size);
ULONG TmLinuxMmFormatMaps(_In_ PEPROCESS Process, _Out_writes_(Size) PCHAR Text, _In_ ULONG Size);
VOID TmLinuxDentryPathFor(_In_ struct _TMFS_DENTRY *Dentry, _Out_writes_(Size) PCHAR Path, _In_ ULONG Size);

#endif 