/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/include/internal/tmabi.h
 * PURPOSE:         ABI personality framework (descriptor, registry, hooks)
 * PROGRAMMER:      TimeOS contributors
 */

#ifndef _TMABI_H_
#define _TMABI_H_

#define TM_ABI_FRAMEWORK_VERSION    1

#define TM_ABI_ID_NT                1
#define TM_ABI_ID_LINUX             2

#define TM_ABI_FLAG_NONE            0x00000000
#define TM_ABI_FLAG_NO_WIN32        0x00000001
#define TM_ABI_FLAG_LINUX_LAYOUT    0x00000002

#define TM_ABI_MAX_PERSONALITIES    8

struct _TM_ABI_NAMESPACE_VIEW;
typedef struct _TM_ABI_NAMESPACE_VIEW TM_ABI_NAMESPACE_VIEW;
typedef TM_ABI_NAMESPACE_VIEW *PTM_ABI_NAMESPACE_VIEW;

typedef struct _TM_ABI_LOAD_CONTEXT
{
    PEPROCESS Process;
    HANDLE FileHandle;
    PVOID ImageBase;
    SIZE_T ImageSize;
    PVOID EntryPoint;
    PVOID StdFiles[3];
} TM_ABI_LOAD_CONTEXT, *PTM_ABI_LOAD_CONTEXT;

typedef struct _TM_ABI_EXEC_CONTEXT
{
    PEPROCESS Process;
    PUNICODE_STRING ImagePath;
    PCUNICODE_STRING CommandLine;
} TM_ABI_EXEC_CONTEXT, *PTM_ABI_EXEC_CONTEXT;

typedef struct _TM_ABI_CREATE_CONTEXT
{
    HANDLE SectionHandle;
    BOOLEAN IsImage;
} TM_ABI_CREATE_CONTEXT, *PTM_ABI_CREATE_CONTEXT;

typedef struct _TM_ABI_PERSONALITY
{
    ULONG Version;
    ULONG Id;
    PCSTR Name;

    BOOLEAN
    (NTAPI *Probe)(
        _In_reads_bytes_(Length) const UCHAR *Header,
        _In_ SIZE_T Length);

    NTSTATUS
    (NTAPI *LoadImage)(
        _Inout_ PTM_ABI_LOAD_CONTEXT Context);

    NTSTATUS
    (NTAPI *Exec)(
        _Inout_ PTM_ABI_EXEC_CONTEXT Context);

    NTSTATUS
    (NTAPI *ProcessCreate)(
        _Inout_ PEPROCESS Process,
        _In_ PTM_ABI_CREATE_CONTEXT Context);

    VOID
    (NTAPI *ProcessDestroy)(
        _Inout_ PEPROCESS Process);

    VOID
    (NTAPI *SyscallDispatch)(
        _Inout_ PKTRAP_FRAME Frame);

    NTSTATUS
    (NTAPI *BuildNamespace)(
        _Inout_ PEPROCESS Process,
        _Outptr_ PTM_ABI_NAMESPACE_VIEW *View);

    ULONG Flags;

    /* Optional: a thread of a process of this personality is ending (in
     * that thread, at PASSIVE_LEVEL, before the process may end) */
    VOID
    (NTAPI *ThreadExit)(
        _Inout_ PETHREAD Thread);
} TM_ABI_PERSONALITY, *PTM_ABI_PERSONALITY;

NTSTATUS
NTAPI
TmAbiRegisterPersonality(
    _In_ PTM_ABI_PERSONALITY Personality);

PTM_ABI_PERSONALITY
NTAPI
TmAbiLookupPersonalityById(
    _In_ ULONG Id);

PTM_ABI_PERSONALITY
NTAPI
TmAbiLookupPersonalityByName(
    _In_ PCSTR Name);

PTM_ABI_PERSONALITY
NTAPI
TmAbiProbeImage(
    _In_reads_bytes_(Length) const UCHAR *Header,
    _In_ SIZE_T Length);

NTSTATUS
NTAPI
TmAbiSelectPersonalityForImage(
    _In_ PCUNICODE_STRING ImagePath,
    _Outptr_result_maybenull_ PTM_ABI_PERSONALITY *Personality);

PTM_ABI_PERSONALITY
NTAPI
TmAbiGetDefaultPersonality(VOID);

VOID
NTAPI
TmAbiSetProcessPersonality(
    _Inout_ PEPROCESS Process,
    _In_ PTM_ABI_PERSONALITY Personality);

PTM_ABI_PERSONALITY
NTAPI
TmAbiGetProcessPersonality(
    _In_ PEPROCESS Process);

VOID
NTAPI
TmAbiInitializeProcess(
    _Inout_ PEPROCESS Process,
    _In_opt_ PEPROCESS Parent);

/* Called by the process manager when the last thread of a process exits */
VOID
NTAPI
TmAbiProcessExit(
    _Inout_ PEPROCESS Process);

VOID
NTAPI
TmAbiThreadExit(
    _Inout_ PETHREAD Thread);

NTSTATUS
NTAPI
TmAbiInitialize(VOID);

PTM_ABI_PERSONALITY
NTAPI
TmAbiNtPersonality(VOID);

PTM_ABI_PERSONALITY
NTAPI
TmAbiLinuxPersonality(VOID);

ULONG_PTR
NTAPI
TmAbiSyscallReturn(VOID);

#ifdef ENABLE_TM_LINUX_INPUT
VOID TmLinuxInputScan(VOID);
#endif
#ifdef ENABLE_TM_LINUX_DRM
VOID TmLinuxDrmScan(VOID);
#endif
extern BOOLEAN TmInitNoGuiBoot;
#ifdef ENABLE_TM_LINUX_VT
VOID TmLinuxVtScan(VOID);
VOID TmLinuxVtBootTextEnd(VOID);
#endif

#ifdef ENABLE_TM_DINIT
/* tmabi_init.c: seed /etc/dinit.d and start Dinit (docs/design/dinit-init.md) */
VOID
NTAPI
TmInitStartServiceManager(VOID);

/* TM_INIT_MODE=DINIT: wait until Dinit asks for the NT session, or time out */
VOID
NTAPI
TmInitWaitForNtSessionRequest(VOID);

/* The session manager process exists (every init mode) */
VOID
NTAPI
TmInitNtSessionStarted(
    _In_ HANDLE ProcessHandle);

/* /dev/tminit, called by TMFS */
NTSTATUS
NTAPI
TmInitDeviceRead(
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead);

NTSTATUS
NTAPI
TmInitDeviceWrite(
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesWritten);
#endif

#ifdef ENABLE_TM_LINUX_ABI
struct _TMFS_DENTRY;

/*
 * Who sent a pending signal (siginfo_t: si_code, si_pid, si_uid, and for
 * SIGCHLD si_status). Standard signals do not queue: the first sender of a
 * pending signal is kept.
 */
typedef struct _TM_LINUX_SIGINFO {
    LONG Code;
    ULONG Pid;
    ULONG Uid;
    LONG Status;
    ULONG64 Value;
} TM_LINUX_SIGINFO, *PTM_LINUX_SIGINFO;

/*
 * Linux per-process data
 */
typedef struct _TM_LINUX_PROCESS_DATA {
    PVOID StackBase;
    SIZE_T StackSize;
    PVOID StackTop;
    PVOID ImageBase;
    SIZE_T ImageSize;
    PVOID EntryPoint;          /* Original program entry point */
    PVOID PhdrAddr;
    ULONG PhdrNum;
    PVOID ProgramBreak;
    struct _TMFS_DENTRY *CurrentWorkingDirectory;
    PVOID ChildProcesses;
    PVOID InterpreterBase;     /* Base address of dynamic linker (ld-linux) */
    PVOID InterpreterEntry;    /* Entry point of dynamic linker */
    BOOLEAN NeedsInterpreter;  /* TRUE if binary requires dynamic linker */
    PVOID InterpreterLow;
    SIZE_T InterpreterSize;
    CHAR InterpreterPath[80];
    PVOID VdsoBase;
    SIZE_T VdsoSize;
    PVOID RealTimer;
    PVOID VirtTimer;
    PVOID ProfTimer;
    PVOID PosixTimers;
    LONG ExitWaitStatus;
    LONG ExitRecorded;
    CHAR Comm[16];
    BOOLEAN ChildSubreaper;
    BOOLEAN NoNewPrivs;
    BOOLEAN NotDumpable;
    LONG ParentDeathSignal;
    ULONG64 TimerSlack;
    ULONG64 MmArgStart;
    ULONG64 MmArgEnd;
    ULONG64 MmEnvStart;
    ULONG64 MmEnvEnd;
    LONG MembarrierRegistrations;
    PVOID FsBase;              /* FS register base address for TLS (arch_prctl) */
    PVOID EnvVars;             /* Environment variables block (NULL-separated strings) */
    SIZE_T EnvVarsSize;        /* Size of environment variables block */
    PVOID ParentProcessId;     /* Parent process ID for getppid() */
    PVOID ProcessGroupId;      /* Process group ID */
    PVOID SessionId;           /* Session ID */
    BOOLEAN IsSessionLeader;   /* TRUE if this process is a session leader */

    /* Signal handling. The mask is per thread (TM_LINUX_THREAD_DATA). */
    ULONG64 PendingSignals;    /* Pending signals directed at the process */
    TM_LINUX_SIGINFO PendingInfo[65];
    PVOID SignalHandlers[65];
    ULONG64 SignalFlags[65];
    PVOID SignalRestorers[65];
    ULONG64 SignalActMasks[65];
    PVOID SignalAltStack;      /* Alternate signal stack */
    SIZE_T SignalAltStackSize; /* Size of alternate signal stack */

    /* Namespace support */
    BOOLEAN HasNewMountNamespace;    /* CLONE_NEWNS - Mount namespace */
    BOOLEAN HasNewUTSNamespace;      /* CLONE_NEWUTS - UTS namespace */
    BOOLEAN HasNewIPCNamespace;      /* CLONE_NEWIPC - IPC namespace */
    BOOLEAN HasNewUserNamespace;     /* CLONE_NEWUSER - User namespace */
    BOOLEAN HasNewPIDNamespace;      /* CLONE_NEWPID - PID namespace */
    BOOLEAN HasNewNetworkNamespace;  /* CLONE_NEWNET - Network namespace */

    /* Namespace structures */
    PVOID MountNamespace;      /* Mount namespace structure */
    PVOID UtsNamespace;        /* UTS namespace structure */
    PVOID IpcNamespace;        /* IPC namespace structure */
    PVOID UserNamespace;       /* User namespace structure */
    PVOID PidNamespace;        /* PID namespace structure */
    PVOID NetworkNamespace;    /* Network namespace structure */
    PVOID RootDirectory;
    PVOID CwdMountPoint;
    PVOID CwdMountRoot;

    /* Resource management */
    PVOID Cgroup;              /* Control group for resource limits */
    ULONG64 MemoryLimit;       /* Memory limit in bytes */
    ULONG64 CpuLimit;          /* CPU time limit */
    ULONG64 IoLimit;           /* I/O bandwidth limit */
    ULONG64 ProcessLimit;      /* Maximum number of processes */

    /* Seccomp (Secure Computing) */
    ULONG SeccompMode;         /* 0=disabled, 1=strict, 2=filter */
    PVOID SeccompFilter;       /* newest filter of the chain (tmabi_linux_seccomp.c), referenced */

    PVOID FdTable;

    ULONG Umask;               /* file mode creation mask */
    /* Resource limits set by setrlimit/prlimit64 [resource][0 soft, 1 hard];
     * bit n of RlimitSet: resource n was set (otherwise the default) */
#define TM_LINUX_RLIMIT_COUNT 16
    ULONG64 Rlimit[TM_LINUX_RLIMIT_COUNT][2];
    ULONG RlimitSet;
    /* Capabilities (tmabi_linux_caps.c): effective, permitted, inheritable;
     * CapsSet FALSE: all (root). Recomputed at execve (TmLinuxCredsExec). */
    ULONG64 Caps[3];
    BOOLEAN CapsSet;
    BOOLEAN MlockFuture;    /* mlockall(MCL_FUTURE): lock new mappings */
    LONG Nice;
    ULONG Personality;
    /* Credentials (tmabi_linux_creds.c): [0] real, [1] effective,
     * [2] saved, [3] filesystem; supplementary groups (TM_LINUX_GROUPS,
     * sorted, referenced, shared by fork); PR_SET_KEEPCAPS */
    ULONG Uid[4];
    ULONG Gid[4];
    PVOID Groups;
    BOOLEAN KeepCaps;
    ULONG64 ChildUserTime;
    ULONG64 ChildSystemTime;
    ULONG64 ChildMaxRssKb;
    ULONG64 ChildMinorFaults;
    BOOLEAN JobStopped;        /* stopped by SIGSTOP, SIGTSTP, SIGTTIN or SIGTTOU */
    BOOLEAN Exiting;           /* ended: a zombie until reaped (signals do nothing) */
    BOOLEAN Reaped;            /* collected by wait: kill() gives -ESRCH */

    /* Path the program was started from, for /proc/self/exe */
    CHAR ExePath[256];

    /* The table of Linux memory mappings (tmabi_linux_mmap.c), made on the
     * first mmap; NULL until then */
    PVOID Mm;

    /* vfork child: the parent waits until this process execs or exits
     * (tmabi_linux_fork.c, TM_LINUX_VFORK); NULL otherwise */
    PVOID Vfork;
} TM_LINUX_PROCESS_DATA, *PTM_LINUX_PROCESS_DATA;

/*
 * Linux per-thread data (ETHREAD.AbiThreadData), docs/design/linux-threads.md.
 * Created for the first thread of a process when it first enters the
 * personality, for clone threads before they start; freed by the
 * personality's ThreadExit hook. Other threads read it only while holding
 * the signal lock (tmabi_linux_signal.c), which the hook also takes.
 */
typedef struct _TM_LINUX_THREAD_DATA {
    ULONG Tid;                 /* Linux thread id: the process id for the first thread */
    CHAR Comm[16];
    BOOLEAN ClearSighandOnFork;
    PVOID ClearChildTid;       /* set_tid_address / CLONE_CHILD_CLEARTID */
    ULONG64 SignalMask;        /* blocked signals */
    ULONG64 PendingSignals;    /* signals directed at this thread (tgkill) */
    TM_LINUX_SIGINFO PendingInfo[65];

    /* rt_sigsuspend: the mask to go back to once a handler has run */
    ULONG64 SuspendMask;
    BOOLEAN SuspendMaskSaved;

    /* sigaltstack: base and size (0: none), SS_AUTODISARM */
    ULONG64 AltStackBase;
    ULONG64 AltStackSize;
    ULONG AltStackFlags;

    /* set_robust_list: head of the robust futex list, walked at thread end */
    PVOID RobustList;

    /* rt_sigreturn: xmm6-xmm15 (160 bytes), then mxcsr, for the system call
     * return path (ke/amd64/trap.S, LinuxSystemServiceReturn). Must stay in
     * non-paged memory: it is read with interrupts off. */
    ULONG64 SigreturnState[22];

    PVOID RseqArea;
    ULONG RseqLength;
    ULONG RseqSignature;
    volatile LONG RseqPending;
    volatile LONG RseqKickQueued;
} TM_LINUX_THREAD_DATA, *PTM_LINUX_THREAD_DATA;

/* tmabi_linux_signal.c: the Linux init process (Dinit), skipped by kill(-1) */
VOID
TmLinuxSetInitProcessId(
    _In_ HANDLE ProcessId);

VOID
NTAPI
TmLinuxHandleUserException(
    _In_ PEXCEPTION_RECORD ExceptionRecord,
    _Inout_ PKEXCEPTION_FRAME ExceptionFrame,
    _Inout_ PKTRAP_FRAME TrapFrame);

/* ke/apc.c, on the way back to user mode of a Linux process whose thread was
 * asked to look (KeTmRequestUserReturn): deliver pending signals */
VOID
TmLinuxReturnToUser(
    _Inout_ PKEXCEPTION_FRAME ExceptionFrame,
    _Inout_ PKTRAP_FRAME TrapFrame);

/* ke/apc.c: make the current thread pass through KiDeliverApc (and so
 * TmLinuxReturnToUser) before it next runs user code */
VOID
NTAPI
KeTmRequestUserReturn(VOID);
#endif

VOID NTAPI TmLinuxRseqNotePreempt(_In_ PKTHREAD Thread);

VOID NTAPI TmRandomBytes(_Out_writes_bytes_(Length) PVOID Buffer, _In_ SIZE_T Length);
VOID NTAPI TmRandomAddData(_In_reads_bytes_(Length) const VOID *Data, _In_ SIZE_T Length);

#endif
