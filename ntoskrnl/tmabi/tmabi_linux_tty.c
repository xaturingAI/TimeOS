/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_tty.c
 * PURPOSE:         Linux personality: terminals (bring-up)
 * PROGRAMMER:      TimeOS contributors
 *
 * Design note: docs/design/tty-bringup.md.
 *
 * A terminal here is one kernel object with two sides, like a Linux pty:
 *
 *   - the front end ("master"): a program on the NT side that has the screen
 *     and the keyboard. It opens the TMFS control device and uses the
 *     IOCTL_TMFS_TTY_* requests (ntoskrnl/tmfs/tmfs_device.c), which call
 *     the TmLinuxTtyMaster* functions below;
 *   - the Linux side ("slave"): open files of kind TM_SPECIAL_TTY in Linux
 *     processes. Every Linux process the front end starts gets the terminal
 *     as descriptors 0, 1 and 2 and as its controlling terminal, and leads a
 *     new session.
 *
 * In between sits the line discipline: canonical mode with erase, kill,
 * word erase and end of file; echo; CR/NL translation; signals for the
 * interrupt, quit and suspend characters; raw mode with VMIN and VTIME.
 *
 * Job control: the interrupt, quit and suspend characters signal the
 * foreground process group; a background process that reads gets SIGTTIN,
 * one that changes settings (or writes, with TOSTOP) gets SIGTTOU.
 *
 * The front end can also be a Linux program: opening /dev/ptmx makes a
 * terminal whose master is that open file (TM_SPECIAL_PTMX: TmLinuxPtmx*
 * below), as on Linux, for terminal emulators, tmux, screen, ssh, script,
 * expect. Its /dev/pts/N stays locked until unlockpt (TIOCSPTLCK 0); a
 * master read after the last slave closed gives -EIO.
 *
 * Not here yet: /dev/tty1 to tty9, XON/XOFF, packet mode (TIOCPKT).
 *
 * Values and layouts (struct termios, 36 bytes; struct winsize; the c_*flag
 * bits; c_cc indices; ioctl numbers) are from the Linux UAPI headers
 * asm-generic/termbits.h, termbits-common.h, termios.h and ioctls.h, x86-64.
 * Values only, no code. Logged in docs/THIRD_PARTY.md.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EINTR            4
#define TM_EIO              5
#define TM_ENXIO            6
#define TM_EAGAIN           11
#define TM_ENOMEM           12
#define TM_EFAULT           14
#define TM_EINVAL           22
#define TM_EMFILE           24
#define TM_ENOTTY           25
#define TM_EPERM            1

#define TM_SIGHUP           1
#define TM_SIGINT           2
#define TM_SIGQUIT          3
#define TM_SIGTSTP          20
#define TM_SIGWINCH         28
#define TM_SIGTTIN          21
#define TM_SIGTTOU          22
#define TM_TOSTOP           0x0100

/* c_iflag */
#define TM_ISTRIP           0x0020
#define TM_INLCR            0x0040
#define TM_IGNCR            0x0080
#define TM_ICRNL            0x0100
#define TM_IXON             0x0400
#define TM_IUTF8            0x4000
/* c_oflag */
#define TM_OPOST            0x0001
#define TM_ONLCR            0x0004
#define TM_OCRNL            0x0008
/* c_cflag */
#define TM_B38400           0x000F
#define TM_CS8              0x0030
#define TM_CREAD            0x0080
#define TM_HUPCL            0x0400
/* c_lflag */
#define TM_ISIG             0x0001
#define TM_ICANON           0x0002
#define TM_ECHO             0x0008
#define TM_ECHOE            0x0010
#define TM_ECHOK            0x0020
#define TM_ECHONL           0x0040
#define TM_NOFLSH           0x0080
#define TM_ECHOCTL          0x0200
#define TM_ECHOKE           0x0800
#define TM_IEXTEN           0x8000
/* c_cc */
#define TM_VINTR            0
#define TM_VQUIT            1
#define TM_VERASE           2
#define TM_VKILL            3
#define TM_VEOF             4
#define TM_VTIME            5
#define TM_VMIN             6
#define TM_VSTART           8
#define TM_VSTOP            9
#define TM_VSUSP            10
#define TM_VEOL             11
#define TM_VREPRINT         12
#define TM_VDISCARD         13
#define TM_VWERASE          14
#define TM_VLNEXT           15
#define TM_VEOL2            16
#define TM_NCCS             19

/* ioctl requests */
#define TM_TCGETS           0x5401
#define TM_TCSETS           0x5402
#define TM_TCSETSW          0x5403
#define TM_TCSETSF          0x5404
#define TM_TCSBRK           0x5409
#define TM_TCXONC           0x540A
#define TM_TCFLSH           0x540B
#define TM_TIOCSCTTY        0x540E
#define TM_TIOCGPGRP        0x540F
#define TM_TIOCSPGRP        0x5410
#define TM_TIOCOUTQ         0x5411
#define TM_TIOCGWINSZ       0x5413
#define TM_TIOCSWINSZ       0x5414
#define TM_FIONREAD         0x541B
#define TM_TIOCNOTTY        0x5422
#define TM_TIOCGSID         0x5429
#define TM_TIOCGPTN         0x80045430
#define TM_TIOCSPTLCK       0x40045431
#define TM_TIOCGPTLCK       0x80045439
#define TM_TIOCPKT          0x5420
#define TM_TIOCGPTPEER      0x5441
#define TM_O_NOCTTY         0x100
#define TM_TCGETS2          0x802C542A
#define TM_TCSETS2          0x402C542B
#define TM_TCSETSW2         0x402C542C
#define TM_TCSETSF2         0x402C542D

#define TM_O_NONBLOCK       0x800
#define TM_O_CLOEXEC        0x80000

#define TM_POLLIN           0x0001
#define TM_POLLOUT          0x0004
#define TM_POLLHUP          0x0010

typedef struct _TM_TERMIOS
{
    ULONG c_iflag;
    ULONG c_oflag;
    ULONG c_cflag;
    ULONG c_lflag;
    UCHAR c_line;
    UCHAR c_cc[TM_NCCS];
} TM_TERMIOS;
C_ASSERT(sizeof(TM_TERMIOS) == 36);

#define TM_TTY_TAG          'yTmT'
#define TM_TTY_LINE         1024    /* longest line in canonical mode */
#define TM_TTY_INPUT        4096
#define TM_TTY_OUTPUT       16384
#define TM_TTY_LINES        128     /* complete lines waiting to be read */

typedef struct _TM_TTY
{
    LIST_ENTRY Entry;
    LONG RefCount;
    FAST_MUTEX Lock;
    KEVENT InputReady;      /* the Linux side has something to read */
    KEVENT OutputReady;     /* the front end has something to read */
    KEVENT OutputSpace;     /* the Linux side may write again */

    ULONG Index;            /* N of /dev/pts/N */
    ULONG Vt;
    BOOLEAN Locked;         /* /dev/ptmx: slave opens give -EIO until unlockpt */
    BOOLEAN SlaveOpened;    /* a slave file has existed */
    LONG Slaves;            /* open slave files */
    PTMFS_DENTRY Node;      /* /dev/pts/N; open files on the terminal share its inode */
    HANDLE CreatorPid;      /* NT process whose Linux children get this terminal */
    BOOLEAN MasterOpen;     /* FALSE after the front end went away (hang-up) */

    TM_TERMIOS Termios;
    USHORT Winsize[4];      /* rows, columns, x pixels, y pixels */
    ULONG Session;          /* session this is the controlling terminal of */
    ULONG Foreground;       /* foreground process group */

    /* Canonical mode: the line being typed */
    UCHAR Line[TM_TTY_LINE];
    ULONG LineLength;

    /* Bytes ready for read(). In canonical mode LineSizes says how they
     * split into lines; an entry of 0 is an end of file (VEOF on an empty
     * line). */
    UCHAR Input[TM_TTY_INPUT];
    ULONG InputHead, InputCount;
    USHORT LineSizes[TM_TTY_LINES];
    ULONG LineHead, LineCount;

    /* Bytes on their way to the screen */
    UCHAR Output[TM_TTY_OUTPUT];
    ULONG OutputHead, OutputCount;
} TM_TTY, *PTM_TTY;

static FAST_MUTEX TmLinuxTtyListLock;
static LIST_ENTRY TmLinuxTtyList;

VOID
NTAPI
TmLinuxTtyInitialize(VOID)
{
    ExInitializeFastMutex(&TmLinuxTtyListLock);
    InitializeListHead(&TmLinuxTtyList);
}

static
VOID
TmLinuxTtyDereference(
    _In_ PTM_TTY Tty)
{
    if (InterlockedDecrement(&Tty->RefCount) == 0)
    {
        if (Tty->Node != NULL)
        {
            TmfsDereferenceDentry(Tty->Node);
        }
        ExFreePoolWithTag(Tty, TM_TTY_TAG);
    }
}

/* Lock held ******************************************************************/

static
VOID
TmLinuxTtyPutOutput(
    _Inout_ PTM_TTY Tty,
    _In_ UCHAR Char)
{
    /* Echo is dropped when the screen side does not keep up; program output
     * waits instead (TmLinuxTtyWrite) */
    if (Tty->Vt != 0)
    {
#ifdef ENABLE_TM_LINUX_VT
        TmLinuxVtConsoleWrite(Tty->Vt, Char);
#endif
        return;
    }
    if (Tty->OutputCount < TM_TTY_OUTPUT)
    {
        Tty->Output[(Tty->OutputHead + Tty->OutputCount) % TM_TTY_OUTPUT] = Char;
        Tty->OutputCount++;
    }
}

/* One character to the screen, with output processing */
static
VOID
TmLinuxTtyOutputChar(
    _Inout_ PTM_TTY Tty,
    _In_ UCHAR Char)
{
    if (Tty->Termios.c_oflag & TM_OPOST)
    {
        if (Char == '\n' && (Tty->Termios.c_oflag & TM_ONLCR))
        {
            TmLinuxTtyPutOutput(Tty, '\r');
        }
        else if (Char == '\r' && (Tty->Termios.c_oflag & TM_OCRNL))
        {
            Char = '\n';
        }
    }
    TmLinuxTtyPutOutput(Tty, Char);
}

static
BOOLEAN
TmLinuxTtyIsControl(
    _In_ UCHAR Char)
{
    return (Char < 0x20 && Char != '\t' && Char != '\n') || Char == 0x7F;
}

static
VOID
TmLinuxTtyEcho(
    _Inout_ PTM_TTY Tty,
    _In_ UCHAR Char)
{
    if (!(Tty->Termios.c_lflag & TM_ECHO))
    {
        if (Char == '\n' && (Tty->Termios.c_lflag & (TM_ECHONL | TM_ICANON)) ==
                            (TM_ECHONL | TM_ICANON))
        {
            TmLinuxTtyOutputChar(Tty, '\n');
        }
        return;
    }
    if ((Tty->Termios.c_lflag & TM_ECHOCTL) && TmLinuxTtyIsControl(Char))
    {
        TmLinuxTtyOutputChar(Tty, '^');
        TmLinuxTtyOutputChar(Tty, (UCHAR)(Char ^ 0x40));
        return;
    }
    TmLinuxTtyOutputChar(Tty, Char);
}

/* Take the last character off the line being typed and off the screen */
static
VOID
TmLinuxTtyEraseOne(
    _Inout_ PTM_TTY Tty)
{
    UCHAR Char;
    ULONG Cells = 1;

    if (Tty->LineLength == 0)
    {
        return;
    }
    Char = Tty->Line[--Tty->LineLength];

    /* The other bytes of a UTF-8 character go with its first byte */
    if (Tty->Termios.c_iflag & TM_IUTF8)
    {
        while ((Char & 0xC0) == 0x80 && Tty->LineLength != 0)
        {
            Char = Tty->Line[--Tty->LineLength];
        }
    }
    if (!(Tty->Termios.c_lflag & TM_ECHO))
    {
        return;
    }
    if (!(Tty->Termios.c_lflag & TM_ECHOE))
    {
        TmLinuxTtyEcho(Tty, Tty->Termios.c_cc[TM_VERASE]);
        return;
    }
    if (TmLinuxTtyIsControl(Char))
    {
        Cells = (Tty->Termios.c_lflag & TM_ECHOCTL) ? 2 : 0;
    }
    while (Cells-- != 0)
    {
        TmLinuxTtyPutOutput(Tty, '\b');
        TmLinuxTtyPutOutput(Tty, ' ');
        TmLinuxTtyPutOutput(Tty, '\b');
    }
}

/* Move bytes to the read queue. AsLine: they form one canonical line. */
static
VOID
TmLinuxTtyQueueInput(
    _Inout_ PTM_TTY Tty,
    _In_reads_bytes_(Length) const UCHAR *Bytes,
    _In_ ULONG Length,
    _In_ BOOLEAN AsLine)
{
    ULONG i;

    if (Length > TM_TTY_INPUT - Tty->InputCount)
    {
        Length = TM_TTY_INPUT - Tty->InputCount;    /* overflow is dropped, as on Linux */
    }
    if (AsLine)
    {
        if (Tty->LineCount == TM_TTY_LINES)
        {
            return;
        }
        Tty->LineSizes[(Tty->LineHead + Tty->LineCount) % TM_TTY_LINES] = (USHORT)Length;
        Tty->LineCount++;
    }
    for (i = 0; i < Length; i++)
    {
        Tty->Input[(Tty->InputHead + Tty->InputCount) % TM_TTY_INPUT] = Bytes[i];
        Tty->InputCount++;
    }
    KeSetEvent(&Tty->InputReady, IO_NO_INCREMENT, FALSE);
}

static
VOID
TmLinuxTtyFlushInput(
    _Inout_ PTM_TTY Tty)
{
    Tty->LineLength = 0;
    Tty->InputHead = Tty->InputCount = 0;
    Tty->LineHead = Tty->LineCount = 0;
}

/*
 * One character from the keyboard. Returns the signal it stands for (to be
 * sent to the foreground process group once the lock is released), or 0.
 */
static
ULONG
TmLinuxTtyInputChar(
    _Inout_ PTM_TTY Tty,
    _In_ UCHAR Char)
{
    const TM_TERMIOS *t = &Tty->Termios;

    if (t->c_iflag & TM_ISTRIP)
    {
        Char &= 0x7F;
    }
    if (Char == '\r')
    {
        if (t->c_iflag & TM_IGNCR)
        {
            return 0;
        }
        if (t->c_iflag & TM_ICRNL)
        {
            Char = '\n';
        }
    }
    else if (Char == '\n' && (t->c_iflag & TM_INLCR))
    {
        Char = '\r';
    }

    if ((t->c_lflag & TM_ISIG) && Char != 0)
    {
        ULONG Signal = 0;

        if (Char == t->c_cc[TM_VINTR]) Signal = TM_SIGINT;
        else if (Char == t->c_cc[TM_VQUIT]) Signal = TM_SIGQUIT;
        else if (Char == t->c_cc[TM_VSUSP]) Signal = TM_SIGTSTP;
        if (Signal != 0)
        {
            if (!(t->c_lflag & TM_NOFLSH))
            {
                TmLinuxTtyFlushInput(Tty);
            }
            TmLinuxTtyEcho(Tty, Char);
            return Signal;
        }
    }

    if (!(t->c_lflag & TM_ICANON))
    {
        TmLinuxTtyQueueInput(Tty, &Char, 1, FALSE);
        TmLinuxTtyEcho(Tty, Char);
        return 0;
    }

    if (Char != 0 && Char == t->c_cc[TM_VERASE])
    {
        TmLinuxTtyEraseOne(Tty);
    }
    else if (Char != 0 && Char == t->c_cc[TM_VKILL])
    {
        while (Tty->LineLength != 0)
        {
            TmLinuxTtyEraseOne(Tty);
        }
    }
    else if (Char != 0 && (t->c_lflag & TM_IEXTEN) && Char == t->c_cc[TM_VWERASE])
    {
        while (Tty->LineLength != 0 && Tty->Line[Tty->LineLength - 1] == ' ')
        {
            TmLinuxTtyEraseOne(Tty);
        }
        while (Tty->LineLength != 0 && Tty->Line[Tty->LineLength - 1] != ' ')
        {
            TmLinuxTtyEraseOne(Tty);
        }
    }
    else if (Char != 0 && Char == t->c_cc[TM_VEOF])
    {
        /* What was typed so far is delivered without a newline; on an empty
         * line that is a read of 0 bytes, the end of file */
        TmLinuxTtyQueueInput(Tty, Tty->Line, Tty->LineLength, TRUE);
        Tty->LineLength = 0;
    }
    else if (Char == '\n' || (Char != 0 && (Char == t->c_cc[TM_VEOL] || Char == t->c_cc[TM_VEOL2])))
    {
        Tty->Line[Tty->LineLength++] = Char;    /* one byte is always kept free for it */
        TmLinuxTtyEcho(Tty, Char);
        TmLinuxTtyQueueInput(Tty, Tty->Line, Tty->LineLength, TRUE);
        Tty->LineLength = 0;
    }
    else if (Tty->LineLength < TM_TTY_LINE - 1)
    {
        Tty->Line[Tty->LineLength++] = Char;
        TmLinuxTtyEcho(Tty, Char);
    }
    else
    {
        TmLinuxTtyPutOutput(Tty, '\a');     /* line full */
    }
    return 0;
}

/* Signals and sessions *******************************************************/

static
VOID
TmLinuxTtySignalForeground(
    _In_ PTM_TTY Tty,
    _In_ ULONG Signal)
{
    ULONG Group;

    ExAcquireFastMutex(&Tty->Lock);
    Group = Tty->Foreground != 0 ? Tty->Foreground : Tty->Session;
    ExReleaseFastMutex(&Tty->Lock);
    if (Group != 0)
    {
        TmLinuxSignalGroup(Group, Signal);
    }
}

static
ULONG
TmLinuxTtyCallerSession(
    _Out_opt_ PULONG Group,
    _Out_opt_ PBOOLEAN Leader)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PTM_LINUX_PROCESS_DATA Data = Process->AbiProcessData;
    ULONG Pid = (ULONG)(ULONG_PTR)Process->UniqueProcessId;

    if (Group != NULL)
    {
        *Group = (Data != NULL && Data->ProcessGroupId != NULL)
                 ? (ULONG)(ULONG_PTR)Data->ProcessGroupId : Pid;
    }
    if (Leader != NULL)
    {
        *Leader = (Data != NULL && Data->IsSessionLeader);
    }
    return (Data != NULL) ? (ULONG)(ULONG_PTR)Data->SessionId : 0;
}

/* Find a terminal. The result is referenced. */
static
PTM_TTY
TmLinuxTtyFind(
    _In_opt_ HANDLE CreatorPid,
    _In_ ULONG Session)
{
    PLIST_ENTRY Entry;
    PTM_TTY Found = NULL;

    ExAcquireFastMutex(&TmLinuxTtyListLock);
    for (Entry = TmLinuxTtyList.Flink; Entry != &TmLinuxTtyList; Entry = Entry->Flink)
    {
        PTM_TTY Tty = CONTAINING_RECORD(Entry, TM_TTY, Entry);

        if ((CreatorPid != NULL && Tty->CreatorPid == CreatorPid && Tty->MasterOpen) ||
            (Session != 0 && Tty->Session == Session))
        {
            InterlockedIncrement(&Tty->RefCount);
            Found = Tty;
            break;
        }
    }
    ExReleaseFastMutex(&TmLinuxTtyListLock);
    return Found;
}

/*
 * Job control: a process of the terminal's session that is not in the
 * foreground process group may not read (SIGTTIN), nor change settings or,
 * with TOSTOP, write (SIGTTOU). Returns 0 if the operation may go ahead,
 * else the error for the caller: TM_ERESTARTSYS after the signal was sent to
 * its group (the call is made again once the process is continued, unless
 * a handler without SA_RESTART runs: TmLinuxSignalsAfterSyscall), -EIO for a
 * read when SIGTTIN is ignored or blocked.
 */
static
LONG_PTR
TmLinuxTtyBackgroundCheck(
    _In_ PTM_TTY Tty,
    _In_ ULONG Signal)
{
    ULONG Group, Session = TmLinuxTtyCallerSession(&Group, NULL);
    BOOLEAN Background;

    ExAcquireFastMutex(&Tty->Lock);
    Background = (Session != 0 && Tty->Session == Session && Tty->Foreground != 0 &&
                  Tty->Foreground != Group);
    ExReleaseFastMutex(&Tty->Lock);
    if (!Background)
    {
        return 0;
    }
    DPRINT1("TMABI LINUX: pid %lu (group %lu) uses the terminal from the background "
            "(foreground %lu): signal %lu\n", (ULONG)(ULONG_PTR)PsGetCurrentProcessId(), Group,
            Tty->Foreground, Signal);
    if (TmLinuxSignalIgnoredOrBlocked(Signal))
    {
        return (Signal == TM_SIGTTIN) ? -TM_EIO : 0;
    }
    TmLinuxSignalGroup(Group, Signal);
    return -TM_ERESTARTSYS;
}

/* The front end **************************************************************/

static
PTM_TTY
TmLinuxTtyAllocate(VOID)
{
    PTM_TTY Tty;
    TM_TERMIOS *t;

    Tty = ExAllocatePoolWithTag(NonPagedPool, sizeof(TM_TTY), TM_TTY_TAG);
    if (Tty == NULL)
    {
        return NULL;
    }
    RtlZeroMemory(Tty, sizeof(TM_TTY));
    Tty->RefCount = 2;
    ExInitializeFastMutex(&Tty->Lock);
    KeInitializeEvent(&Tty->InputReady, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Tty->OutputReady, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Tty->OutputSpace, SynchronizationEvent, FALSE);
    Tty->MasterOpen = TRUE;
    Tty->Winsize[0] = 25;
    Tty->Winsize[1] = 80;

    /* What a Linux terminal starts with ("stty sane") */
    t = &Tty->Termios;
    t->c_iflag = TM_ICRNL | TM_IXON;
    t->c_oflag = TM_OPOST | TM_ONLCR;
    t->c_cflag = TM_B38400 | TM_CS8 | TM_CREAD | TM_HUPCL;
    t->c_lflag = TM_ISIG | TM_ICANON | TM_ECHO | TM_ECHOE | TM_ECHOK | TM_ECHOCTL |
                 TM_ECHOKE | TM_IEXTEN;
    t->c_cc[TM_VINTR] = 0x03;       /* ^C */
    t->c_cc[TM_VQUIT] = 0x1C;       /* ^\ */
    t->c_cc[TM_VERASE] = 0x7F;      /* DEL */
    t->c_cc[TM_VKILL] = 0x15;       /* ^U */
    t->c_cc[TM_VEOF] = 0x04;        /* ^D */
    t->c_cc[TM_VMIN] = 1;
    t->c_cc[TM_VSTART] = 0x11;      /* ^Q */
    t->c_cc[TM_VSTOP] = 0x13;       /* ^S */
    t->c_cc[TM_VSUSP] = 0x1A;       /* ^Z */
    t->c_cc[TM_VREPRINT] = 0x12;    /* ^R */
    t->c_cc[TM_VDISCARD] = 0x0F;    /* ^O */
    t->c_cc[TM_VWERASE] = 0x17;     /* ^W */
    t->c_cc[TM_VLNEXT] = 0x16;      /* ^V */
    return Tty;
}

/*
 * Create a terminal for the calling NT process. Linux processes it starts
 * from now on are attached to it. Returns the terminal with one reference,
 * to be given back with TmLinuxTtyMasterClose.
 */
NTSTATUS
TmLinuxTtyMasterCreate(
    _Outptr_ PVOID *Terminal)
{
    PTM_TTY Tty;

    Tty = TmLinuxTtyAllocate();
    if (Tty == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Tty->CreatorPid = PsGetCurrentProcessId();

    /* /dev/pts/N: the lowest number no terminal has, as Linux's devpts
     * gives (numbers are used again once a terminal is gone). In the list
     * from here on, so the number stays taken. */
    ExAcquireFastMutex(&TmLinuxTtyListLock);
    for (Tty->Index = 0; ; Tty->Index++)
    {
        PLIST_ENTRY Entry;
        BOOLEAN Taken = FALSE;

        for (Entry = TmLinuxTtyList.Flink; Entry != &TmLinuxTtyList; Entry = Entry->Flink)
        {
            if (CONTAINING_RECORD(Entry, TM_TTY, Entry)->Index == Tty->Index)
            {
                Taken = TRUE;
                break;
            }
        }
        if (!Taken)
        {
            break;
        }
    }
    InsertTailList(&TmLinuxTtyList, &Tty->Entry);
    ExReleaseFastMutex(&TmLinuxTtyListLock);

    /* so ttyname() can name the terminal and stat() it */
    {
        PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
        PTMFS_DENTRY PtsDir;
        PTMFS_INODE Inode;
        CHAR Name[12];

        if (Superblock != NULL && Superblock->Root != NULL &&
            NT_SUCCESS(TmfsLookupPathAnsi(Superblock->Root, "/dev/pts", 0, &PtsDir)))
        {
            _snprintf(Name, sizeof(Name), "%lu", Tty->Index);
            Name[sizeof(Name) - 1] = '\0';
            Inode = TmfsCreateInode(Superblock, TMFS_FILE_CHARDEV, 0620);
            if (Inode != NULL)
            {
                Inode->DevType = TMFS_DEV_PTS;
                Tty->Node = TmfsCreateDentry(Name, (ULONG)strlen(Name), Inode, PtsDir);
                TmfsDereferenceInode(Inode);    /* the dentry holds it now */
                if (Tty->Node != NULL && !NT_SUCCESS(TmfsAddDentry(PtsDir, Tty->Node)))
                {
                    TmfsDereferenceDentry(Tty->Node);
                    Tty->Node = NULL;
                }
            }
            TmfsDereferenceDentry(PtsDir);
        }
        if (Tty->Node == NULL)
        {
            DPRINT1("TMABI LINUX: no /dev/pts node for terminal %lu\n", Tty->Index);
        }
    }

    *Terminal = Tty;
    return STATUS_SUCCESS;
}

/* The front end is gone: hang up. Linux processes keep their descriptors;
 * reads give end of file and writes fail from now on. */
VOID
TmLinuxTtyMasterClose(
    _In_ PVOID Terminal)
{
    PTM_TTY Tty = Terminal;
    ULONG Session;

    ExAcquireFastMutex(&TmLinuxTtyListLock);
    RemoveEntryList(&Tty->Entry);
    ExReleaseFastMutex(&TmLinuxTtyListLock);

    ExAcquireFastMutex(&Tty->Lock);
    Tty->MasterOpen = FALSE;
    Session = Tty->Session;
    Tty->Session = 0;
    ExReleaseFastMutex(&Tty->Lock);

    KeSetEvent(&Tty->InputReady, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&Tty->OutputSpace, IO_NO_INCREMENT, FALSE);

    /* /dev/pts/N goes away with the front end (open files keep the inode) */
    if (Tty->Node != NULL && Tty->Node->Parent != NULL)
    {
        TmfsUnlinkFile(Tty->Node->Parent, Tty->Node);
    }

    if (Session != 0)
    {
        TmLinuxSignalGroup(Session, TM_SIGHUP);
        if (Tty->Foreground != 0 && Tty->Foreground != Session)
        {
            TmLinuxSignalGroup(Tty->Foreground, TM_SIGHUP);
        }
    }

    TmLinuxTtyDereference(Tty);     /* the list's */
    TmLinuxTtyDereference(Tty);     /* the front end's */
}

/* Keys typed on the front end */
NTSTATUS
TmLinuxTtyMasterWrite(
    _In_ PVOID Terminal,
    _In_reads_bytes_(Length) const UCHAR *Bytes,
    _In_ ULONG Length)
{
    PTM_TTY Tty = Terminal;
    ULONG i;

    for (i = 0; i < Length; i++)
    {
        ULONG Signal;

        ExAcquireFastMutex(&Tty->Lock);
        Signal = TmLinuxTtyInputChar(Tty, Bytes[i]);
        if (Tty->OutputCount != 0)
        {
            KeSetEvent(&Tty->OutputReady, IO_NO_INCREMENT, FALSE);
        }
        ExReleaseFastMutex(&Tty->Lock);
        if (Signal != 0)
        {
            TmLinuxTtySignalForeground(Tty, Signal);
        }
    }
    return STATUS_SUCCESS;
}

/* What is to be shown on the front end. Waits up to TimeoutMs for the first
 * byte; *Done == 0 then means "nothing yet". */
NTSTATUS
TmLinuxTtyMasterRead(
    _In_ PVOID Terminal,
    _Out_writes_bytes_(Length) PUCHAR Buffer,
    _In_ ULONG Length,
    _In_ ULONG TimeoutMs,
    _Out_ PULONG Done)
{
    PTM_TTY Tty = Terminal;
    LARGE_INTEGER Timeout;
    ULONG Count = 0;
    BOOLEAN Waited = FALSE;

    *Done = 0;
    for (;;)
    {
        ExAcquireFastMutex(&Tty->Lock);
        while (Count < Length && Tty->OutputCount != 0)
        {
            Buffer[Count++] = Tty->Output[Tty->OutputHead];
            Tty->OutputHead = (Tty->OutputHead + 1) % TM_TTY_OUTPUT;
            Tty->OutputCount--;
        }
        ExReleaseFastMutex(&Tty->Lock);

        if (Count != 0)
        {
            KeSetEvent(&Tty->OutputSpace, IO_NO_INCREMENT, FALSE);
            break;
        }
        if (Waited || TimeoutMs == 0)
        {
            break;
        }
        Timeout.QuadPart = -(LONG64)TimeoutMs * 10000;
        if (KeWaitForSingleObject(&Tty->OutputReady, UserRequest, UserMode, TRUE, &Timeout) !=
            STATUS_SUCCESS)
        {
            Waited = TRUE;      /* timeout or alert: one last look, then return */
        }
    }
    *Done = Count;
    return STATUS_SUCCESS;
}

NTSTATUS
TmLinuxTtyMasterSetSize(
    _In_ PVOID Terminal,
    _In_ USHORT Rows,
    _In_ USHORT Columns)
{
    PTM_TTY Tty = Terminal;
    BOOLEAN Changed;

    ExAcquireFastMutex(&Tty->Lock);
    Changed = (Tty->Winsize[0] != Rows || Tty->Winsize[1] != Columns);
    Tty->Winsize[0] = Rows;
    Tty->Winsize[1] = Columns;
    ExReleaseFastMutex(&Tty->Lock);
    if (Changed)
    {
        TmLinuxTtySignalForeground(Tty, TM_SIGWINCH);
    }
    return STATUS_SUCCESS;
}

/* The Linux side *************************************************************/

/*
 * Standard descriptors for a Linux process started from the NT side. If the
 * starting NT process is a terminal front end, the new process gets the
 * terminal as 0, 1 and 2, leads a new session and process group, and the
 * terminal becomes its controlling terminal. STATUS_NOT_FOUND otherwise (the
 * caller then uses the console).
 */
NTSTATUS
TmLinuxTtyStandardFds(
    _In_ PVOID FdTable,
    _In_ PEPROCESS Process,
    _Inout_ PTM_LINUX_PROCESS_DATA Data)
{
    PTM_TTY Tty = TmLinuxTtyFind(PsGetCurrentProcessId(), 0);
    ULONG Pid = (ULONG)(ULONG_PTR)Process->UniqueProcessId;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Fd;

    if (Tty == NULL)
    {
        return STATUS_NOT_FOUND;
    }
    for (Fd = 0; Fd < 3; Fd++)
    {
        PTMFS_FILE File;

        InterlockedIncrement(&Tty->RefCount);
        File = TmLinuxCreateTtyFile(Tty, Tty->Node != NULL ? Tty->Node->Inode : NULL, 0);
        if (File == NULL)
        {
            TmLinuxTtyDereference(Tty);
            Status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        Status = TmfsFdTableInstall(FdTable, File, Fd);
        if (!NT_SUCCESS(Status))
        {
            TmfsCloseFile(File);
            break;
        }
    }
    if (NT_SUCCESS(Status))
    {
        Data->SessionId = (PVOID)(ULONG_PTR)Pid;
        Data->ProcessGroupId = (PVOID)(ULONG_PTR)Pid;
        Data->IsSessionLeader = TRUE;

        ExAcquireFastMutex(&Tty->Lock);
        Tty->Session = Pid;
        Tty->Foreground = Pid;
        ExReleaseFastMutex(&Tty->Lock);
    }
    TmLinuxTtyDereference(Tty);
    return Status;
}

/* open("/dev/tty"): the caller's controlling terminal. -ENXIO if it has none
 * (the caller then opens the console node as before). */
LONG_PTR
TmLinuxTtyOpenControlling(
    _In_ ULONG Flags)
{
    ULONG Session = TmLinuxTtyCallerSession(NULL, NULL);
    PTM_TTY Tty = (Session != 0) ? TmLinuxTtyFind(NULL, Session) : NULL;
    PTMFS_FILE File;
    ULONG Fd;

    if (Tty == NULL)
    {
        return -TM_ENXIO;
    }
    File = TmLinuxCreateTtyFile(Tty, Tty->Node != NULL ? Tty->Node->Inode : NULL, Flags);
    if (File == NULL)
    {
        TmLinuxTtyDereference(Tty);
        return -TM_ENOMEM;
    }
    if (!NT_SUCCESS(TmfsAllocateFd(File, Flags & TM_O_CLOEXEC, &Fd)))
    {
        TmfsCloseFile(File);
        return -TM_EMFILE;
    }
    return (LONG_PTR)Fd;
}

/*
 * Open the slave side of a referenced terminal (the reference goes to the
 * new file). A session leader with no controlling terminal that opens a
 * terminal nobody controls, without O_NOCTTY, gets it as its controlling
 * terminal, as on Linux (terminal emulators and sshd rely on this).
 */
static
LONG_PTR
TmLinuxTtyOpenSlave(
    _In_ PTM_TTY Tty,
    _In_ ULONG Flags)
{
    PTMFS_FILE File;
    ULONG Fd, Group;
    BOOLEAN Leader;
    ULONG Session = TmLinuxTtyCallerSession(&Group, &Leader);

    if (Tty->Locked)
    {
        TmLinuxTtyDereference(Tty);
        return -TM_EIO;
    }
    File = TmLinuxCreateTtyFile(Tty, Tty->Node != NULL ? Tty->Node->Inode : NULL, Flags);
    if (File == NULL)
    {
        TmLinuxTtyDereference(Tty);
        return -TM_ENOMEM;
    }
    if (!NT_SUCCESS(TmfsAllocateFd(File, Flags & TM_O_CLOEXEC, &Fd)))
    {
        TmfsCloseFile(File);
        return -TM_EMFILE;
    }
    if (!(Flags & TM_O_NOCTTY) && Leader && Session != 0)
    {
        PTM_TTY Current = TmLinuxTtyFind(NULL, Session);

        if (Current != NULL)
        {
            TmLinuxTtyDereference(Current);     /* already has one */
        }
        else
        {
            ExAcquireFastMutex(&Tty->Lock);
            if (Tty->Session == 0 && Tty->MasterOpen)
            {
                Tty->Session = Session;
                Tty->Foreground = Group;
            }
            ExReleaseFastMutex(&Tty->Lock);
        }
    }
    return (LONG_PTR)Fd;
}

/* open("/dev/pts/N") */
LONG_PTR
TmLinuxTtyOpenIndex(
    _In_ ULONG Index,
    _In_ ULONG Flags)
{
    PLIST_ENTRY Entry;
    PTM_TTY Tty = NULL;

    ExAcquireFastMutex(&TmLinuxTtyListLock);
    for (Entry = TmLinuxTtyList.Flink; Entry != &TmLinuxTtyList; Entry = Entry->Flink)
    {
        PTM_TTY Candidate = CONTAINING_RECORD(Entry, TM_TTY, Entry);

        if (Candidate->Index == Index && Candidate->MasterOpen)
        {
            InterlockedIncrement(&Candidate->RefCount);
            Tty = Candidate;
            break;
        }
    }
    ExReleaseFastMutex(&TmLinuxTtyListLock);
    if (Tty == NULL)
    {
        return -TM_ENXIO;
    }
    return TmLinuxTtyOpenSlave(Tty, Flags);
}

/* The path of a terminal, for /proc/<pid>/fd/N */
VOID
TmLinuxTtyName(
    _In_ PVOID Terminal,
    _Out_writes_(Size) PCHAR Name,
    _In_ ULONG Size)
{
    if (((PTM_TTY)Terminal)->Vt != 0)
    {
        _snprintf(Name, Size, "/dev/tty%lu", ((PTM_TTY)Terminal)->Vt);
        Name[Size - 1] = '\0';
        return;
    }
    _snprintf(Name, Size, "/dev/pts/%lu", ((PTM_TTY)Terminal)->Index);
    Name[Size - 1] = '\0';
}

/* A slave file was made (TmLinuxCreateTtyFile) */
VOID
TmLinuxTtySlaveOpened(
    _In_ PVOID Terminal)
{
    PTM_TTY Tty = Terminal;

    InterlockedIncrement(&Tty->Slaves);
    Tty->SlaveOpened = TRUE;
}

/* Last close of an open file on the terminal */
VOID
TmLinuxTtyFileClosed(
    _In_ PVOID Terminal)
{
    PTM_TTY Tty = Terminal;

    if (InterlockedDecrement(&Tty->Slaves) == 0)
    {
        /* A /dev/ptmx master reading now gets -EIO */
        KeSetEvent(&Tty->OutputReady, IO_NO_INCREMENT, FALSE);
    }
    TmLinuxTtyDereference(Tty);
}

ULONG
TmLinuxTtyPollEvents(
    _In_ PVOID Terminal)
{
    PTM_TTY Tty = Terminal;
    ULONG Events = 0;

    ExAcquireFastMutex(&Tty->Lock);
    if (!Tty->MasterOpen)
    {
        Events |= TM_POLLHUP | TM_POLLIN;
    }
    if ((Tty->Termios.c_lflag & TM_ICANON) ? (Tty->LineCount != 0) : (Tty->InputCount != 0))
    {
        Events |= TM_POLLIN;
    }
    if (Tty->OutputCount < TM_TTY_OUTPUT - 256)
    {
        Events |= TM_POLLOUT;
    }
    ExReleaseFastMutex(&Tty->Lock);
    return Events;
}

/* Take up to Length bytes off the read queue. Lock held. */
static
ULONG
TmLinuxTtyTakeInput(
    _Inout_ PTM_TTY Tty,
    _Out_writes_bytes_(Length) PUCHAR Buffer,
    _In_ ULONG Length)
{
    ULONG Count = 0;

    while (Count < Length && Tty->InputCount != 0)
    {
        Buffer[Count++] = Tty->Input[Tty->InputHead];
        Tty->InputHead = (Tty->InputHead + 1) % TM_TTY_INPUT;
        Tty->InputCount--;
    }
    return Count;
}

LONG_PTR
TmLinuxTtyRead(
    _In_ PTMFS_FILE File,
    _Out_writes_bytes_(Length) PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTM_TTY Tty = File->SpecialContext;
    UCHAR Chunk[256];
    ULONG Count = 0;
    ULONG WaitedMs = 0;
    BOOLEAN Have = FALSE;

    LONG_PTR Check;

    if (Length == 0)
    {
        return 0;
    }
    if (Length > sizeof(Chunk))
    {
        Length = sizeof(Chunk);     /* a short read is allowed on a terminal */
    }
    Check = TmLinuxTtyBackgroundCheck(Tty, TM_SIGTTIN);
    if (Check != 0)
    {
        return Check;
    }

    for (;;)
    {
        LARGE_INTEGER Timeout;
        ULONG TimeLimitMs = 0;
        BOOLEAN ReturnEmpty = FALSE;
        NTSTATUS Status;

        ExAcquireFastMutex(&Tty->Lock);
        if (Tty->Termios.c_lflag & TM_ICANON)
        {
            if (Tty->LineCount != 0)
            {
                USHORT *Size = &Tty->LineSizes[Tty->LineHead];
                ULONG Take = (*Size < Length) ? *Size : (ULONG)Length;

                Count = TmLinuxTtyTakeInput(Tty, Chunk, Take);
                *Size = (USHORT)(*Size - Count);
                if (*Size == 0)
                {
                    Tty->LineHead = (Tty->LineHead + 1) % TM_TTY_LINES;
                    Tty->LineCount--;
                }
                Have = TRUE;    /* also for an end of file: Count == 0 */
            }
        }
        else
        {
            if (Tty->InputCount != 0)
            {
                Count = TmLinuxTtyTakeInput(Tty, Chunk, (ULONG)Length);
                Have = TRUE;
            }
            else if (Tty->Termios.c_cc[TM_VMIN] == 0)
            {
                /* VMIN 0: do not wait, or wait VTIME tenths of a second */
                TimeLimitMs = Tty->Termios.c_cc[TM_VTIME] * 100;
                ReturnEmpty = (WaitedMs >= TimeLimitMs);
            }
        }
        if (!Have && !Tty->MasterOpen)
        {
            ReturnEmpty = TRUE;     /* hung up: end of file */
        }
        ExReleaseFastMutex(&Tty->Lock);

        if (Have)
        {
            break;
        }
        if (ReturnEmpty)
        {
            return 0;
        }
        if (File->Flags & TM_O_NONBLOCK)
        {
            return -TM_EAGAIN;
        }
        Timeout.QuadPart = -1000000LL;      /* 100 ms, then look again */
        Status = KeWaitForSingleObject(&Tty->InputReady, UserRequest, UserMode, TRUE, &Timeout);
        if (Status == STATUS_ALERTED || Status == STATUS_USER_APC)
        {
            return -TM_EINTR;
        }
        if (Status == STATUS_TIMEOUT)
        {
            WaitedMs += 100;
        }
    }

    /* More lines or bytes may be waiting for the next reader */
    KeSetEvent(&Tty->InputReady, IO_NO_INCREMENT, FALSE);

    __try
    {
        ProbeForWrite(UserBuffer, Count, 1);
        RtlCopyMemory(UserBuffer, Chunk, Count);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -TM_EFAULT;
    }
    return (LONG_PTR)Count;
}

LONG_PTR
TmLinuxTtyWrite(
    _In_ PTMFS_FILE File,
    _In_reads_bytes_(Length) PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTM_TTY Tty = File->SpecialContext;
    UCHAR Chunk[256];
    SIZE_T Done = 0;

    if (Tty->Termios.c_lflag & TM_TOSTOP)
    {
        LONG_PTR Check = TmLinuxTtyBackgroundCheck(Tty, TM_SIGTTOU);

        if (Check != 0)
        {
            return Check;
        }
    }

    while (Done < Length)
    {
        ULONG Size = (Length - Done < sizeof(Chunk)) ? (ULONG)(Length - Done) : sizeof(Chunk);
        ULONG i = 0;

        __try
        {
            ProbeForRead((PUCHAR)UserBuffer + Done, Size, 1);
            RtlCopyMemory(Chunk, (PUCHAR)UserBuffer + Done, Size);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return Done != 0 ? (LONG_PTR)Done : -TM_EFAULT;
        }

        while (i < Size)
        {
            LARGE_INTEGER Timeout;
            NTSTATUS Status;
            BOOLEAN HungUp;

            ExAcquireFastMutex(&Tty->Lock);
            HungUp = !Tty->MasterOpen;
            /* 2 free bytes: a newline may become CR LF */
            while (!HungUp && i < Size && Tty->OutputCount + 2 <= TM_TTY_OUTPUT)
            {
                TmLinuxTtyOutputChar(Tty, Chunk[i++]);
            }
            if (Tty->OutputCount != 0)
            {
                KeSetEvent(&Tty->OutputReady, IO_NO_INCREMENT, FALSE);
            }
            ExReleaseFastMutex(&Tty->Lock);

            if (HungUp)
            {
                return (Done + i != 0) ? (LONG_PTR)(Done + i) : -TM_EIO;
            }
            if (i == Size)
            {
                break;
            }
            if (File->Flags & TM_O_NONBLOCK)
            {
                return (Done + i != 0) ? (LONG_PTR)(Done + i) : -TM_EAGAIN;
            }
            Timeout.QuadPart = -1000000LL;  /* 100 ms */
            Status = KeWaitForSingleObject(&Tty->OutputSpace, UserRequest, UserMode, TRUE,
                                           &Timeout);
            if (Status == STATUS_ALERTED || Status == STATUS_USER_APC)
            {
                return (Done + i != 0) ? (LONG_PTR)(Done + i) : -TM_EINTR;
            }
        }
        Done += Size;
    }
    return (LONG_PTR)Done;
}

static
VOID
TmLinuxTtySetTermios(
    _Inout_ PTM_TTY Tty,
    _In_ const TM_TERMIOS *New,
    _In_ BOOLEAN FlushInput)
{
    BOOLEAN WasCanonical = (Tty->Termios.c_lflag & TM_ICANON) != 0;
    BOOLEAN IsCanonical = (New->c_lflag & TM_ICANON) != 0;

    if (FlushInput)
    {
        TmLinuxTtyFlushInput(Tty);
    }
    Tty->Termios = *New;

    if (WasCanonical && !IsCanonical)
    {
        /* Raw mode sees bytes: what was typed on the unfinished line too */
        Tty->LineHead = Tty->LineCount = 0;
        TmLinuxTtyQueueInput(Tty, Tty->Line, Tty->LineLength, FALSE);
        Tty->LineLength = 0;
        if (Tty->InputCount != 0)
        {
            KeSetEvent(&Tty->InputReady, IO_NO_INCREMENT, FALSE);
        }
    }
    else if (!WasCanonical && IsCanonical && Tty->InputCount != 0)
    {
        /* Bytes typed while the program read raw keys: complete lines become
         * lines again, a last piece without a newline becomes the line being
         * edited (it is not readable until Enter, as on Linux) */
        ULONG i, Start = 0, Count = Tty->InputCount;

        Tty->LineHead = 0;
        Tty->LineCount = 0;
        for (i = 0; i < Count; i++)
        {
            UCHAR Char = Tty->Input[(Tty->InputHead + i) % TM_TTY_INPUT];

            if ((Char == '\n' || (Char != 0 && Char == New->c_cc[TM_VEOL])) &&
                Tty->LineCount < TM_TTY_LINES)
            {
                Tty->LineSizes[Tty->LineCount++] = (USHORT)(i + 1 - Start);
                Start = i + 1;
            }
        }
        Tty->LineLength = 0;
        for (i = Start; i < Count && Tty->LineLength < TM_TTY_LINE - 1; i++)
        {
            Tty->Line[Tty->LineLength++] = Tty->Input[(Tty->InputHead + i) % TM_TTY_INPUT];
        }
        Tty->InputCount = Start;
    }
}

LONG_PTR
TmLinuxTtyIoctl(
    _In_ PVOID Terminal,
    _In_ ULONG Request,
    _In_opt_ PVOID UserArgument)
{
    PTM_TTY Tty = Terminal;
    ULONG Session, Group;
    BOOLEAN Leader;
    LONG_PTR Result = 0;
    union
    {
        struct { TM_TERMIOS Termios; ULONG InputSpeed, OutputSpeed; } t2;
        USHORT Winsize[4];
        LONG Value;
    } u;
    ULONG InSize = 0, OutSize = 0;

    C_ASSERT(sizeof(u.t2) == 44);
    RtlZeroMemory(&u, sizeof(u));

#ifdef ENABLE_TM_LINUX_VT
    if (Tty->Vt != 0 && ((Request & 0xff00) == 0x4B00 || (Request & 0xff00) == 0x5600))
    {
        BOOLEAN Perm;

        Session = TmLinuxTtyCallerSession(NULL, NULL);
        ExAcquireFastMutex(&Tty->Lock);
        Perm = (Session != 0 && Tty->Session == Session);
        ExReleaseFastMutex(&Tty->Lock);
        if (!Perm)
        {
            Perm = TmLinuxCapable(TM_LINUX_CAP_SYS_TTY_CONFIG);
        }
        return TmLinuxVtIoctl(Tty->Vt, Perm, Request, UserArgument);
    }
#endif

    switch (Request)
    {
        case TM_TCSETS: case TM_TCSETSW: case TM_TCSETSF:       InSize = 36; break;
        case TM_TCSETS2: case TM_TCSETSW2: case TM_TCSETSF2:    InSize = 44; break;
        case TM_TIOCSWINSZ:                                     InSize = 8; break;
        case TM_TIOCSPGRP:                                      InSize = 4; break;
        default: break;
    }
    if (InSize != 0)
    {
        __try
        {
            ProbeForRead(UserArgument, InSize, 1);
            RtlCopyMemory(&u, UserArgument, InSize);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -TM_EFAULT;
        }
    }

    /* Changing the terminal from the background */
    switch (Request)
    {
        case TM_TCSETS: case TM_TCSETSW: case TM_TCSETSF:
        case TM_TCSETS2: case TM_TCSETSW2: case TM_TCSETSF2:
        case TM_TIOCSPGRP: case TM_TCFLSH:
            Result = TmLinuxTtyBackgroundCheck(Tty, TM_SIGTTOU);
            if (Result != 0)
            {
                return Result;
            }
            break;
        default:
            break;
    }

    Session = TmLinuxTtyCallerSession(&Group, &Leader);

    ExAcquireFastMutex(&Tty->Lock);
    switch (Request)
    {
        case TM_TCGETS:
            u.t2.Termios = Tty->Termios;
            OutSize = 36;
            break;
        case TM_TCGETS2:
            u.t2.Termios = Tty->Termios;
            u.t2.InputSpeed = u.t2.OutputSpeed = 38400;
            OutSize = 44;
            break;
        case TM_TCSETS: case TM_TCSETSW: case TM_TCSETS2: case TM_TCSETSW2:
            TmLinuxTtySetTermios(Tty, &u.t2.Termios, FALSE);
            break;
        case TM_TCSETSF: case TM_TCSETSF2:
            TmLinuxTtySetTermios(Tty, &u.t2.Termios, TRUE);
            break;
        case TM_TIOCGWINSZ:
            RtlCopyMemory(u.Winsize, Tty->Winsize, 8);
            OutSize = 8;
            break;
        case TM_TIOCSWINSZ:
            RtlCopyMemory(Tty->Winsize, u.Winsize, 8);
            break;
        case TM_TIOCGPGRP:
            u.Value = (LONG)(Tty->Foreground != 0 ? Tty->Foreground : Tty->Session);
            OutSize = 4;
            break;
        case TM_TIOCSPGRP:
            if (u.Value <= 0)
            {
                Result = -TM_EINVAL;
            }
            else if (Tty->Session == 0 || Tty->Session != Session)
            {
                Result = -TM_ENOTTY;    /* not the caller's controlling terminal */
            }
            else
            {
                Tty->Foreground = (ULONG)u.Value;
            }
            break;
        case TM_TIOCGSID:
            if (Tty->Session == 0)
            {
                Result = -TM_ENOTTY;
            }
            u.Value = (LONG)Tty->Session;
            OutSize = 4;
            break;
        case TM_TIOCSCTTY:
            if (Tty->Session == Session && Session != 0)
            {
                break;      /* already ours */
            }
            if (!Leader || Tty->Session != 0)
            {
                Result = -TM_EPERM;
                break;
            }
            Tty->Session = Session;
            Tty->Foreground = Group;
            break;
        case TM_TIOCNOTTY:
            if (Tty->Session != 0 && Tty->Session == Session && Leader)
            {
                Tty->Session = 0;
                Tty->Foreground = 0;
            }
            break;
        case TM_FIONREAD:
            u.Value = (Tty->Termios.c_lflag & TM_ICANON)
                      ? (Tty->LineCount != 0 ? (LONG)Tty->LineSizes[Tty->LineHead] : 0)
                      : (LONG)Tty->InputCount;
            OutSize = 4;
            break;
        case TM_TIOCOUTQ:
            u.Value = (LONG)Tty->OutputCount;
            OutSize = 4;
            break;
        case TM_TCFLSH:
        {
            ULONG_PTR Which = (ULONG_PTR)UserArgument;   /* TCIFLUSH 0, TCOFLUSH 1, TCIOFLUSH 2 */

            if (Which > 2)
            {
                Result = -TM_EINVAL;
                break;
            }
            if (Which != 1)
            {
                TmLinuxTtyFlushInput(Tty);
            }
            if (Which != 0)
            {
                Tty->OutputHead = Tty->OutputCount = 0;
            }
            break;
        }
        case TM_TCSBRK:
        case TM_TCXONC:
            break;      /* nothing to drain or to pause */
        default:
            Result = -TM_ENOTTY;
            break;
    }
    ExReleaseFastMutex(&Tty->Lock);

    if (Result == -TM_ENOTTY && Request != TM_TIOCSPGRP && Request != TM_TIOCGSID)
    {
        DPRINT1("TMABI LINUX: tty ioctl 0x%lx not supported: -ENOTTY\n", Request);
    }
    if (Request == TM_TIOCSWINSZ && Result == 0)
    {
        TmLinuxTtySignalForeground(Tty, TM_SIGWINCH);
    }
    if (Result == 0 && OutSize != 0)
    {
        __try
        {
            ProbeForWrite(UserArgument, OutSize, 1);
            RtlCopyMemory(UserArgument, &u, OutSize);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -TM_EFAULT;
        }
    }
    return Result;
}

/* /dev/ptmx: a terminal whose master is a Linux program ***********************/

/* open("/dev/ptmx") (posix_openpt) */
LONG_PTR
TmLinuxPtmxOpen(
    _In_ ULONG Flags)
{
    PVOID Terminal;
    PTM_TTY Tty;
    PTMFS_FILE File;
    ULONG Fd;

    if (!NT_SUCCESS(TmLinuxTtyMasterCreate(&Terminal)))
    {
        return -TM_ENOMEM;
    }
    Tty = Terminal;
    /* No NT front end: Linux processes started from the NT side never get it */
    Tty->CreatorPid = (HANDLE)(LONG_PTR)-1;
    Tty->Locked = TRUE;
    File = TmLinuxCreateSpecialFile(TM_SPECIAL_PTMX, Tty, Flags, TMFS_FILE_CHARDEV);
    if (File == NULL)
    {
        TmLinuxTtyMasterClose(Tty);
        return -TM_ENOMEM;
    }
    /* fstat: character device 5:2, as /dev/ptmx */
    File->Inode->DevType = TMFS_DEV_PTMX;
    File->Inode->Rdev = 0x502;
    File->Inode->Mode = 0666;
    if (!NT_SUCCESS(TmfsAllocateFd(File, Flags & TM_O_CLOEXEC, &Fd)))
    {
        TmfsCloseFile(File);
        return -TM_EMFILE;
    }
    return (LONG_PTR)Fd;
}

/* Last close of the master: hang up (TmLinuxTtyMasterClose) */
VOID
TmLinuxPtmxClosed(
    _In_ PVOID Terminal)
{
    TmLinuxTtyMasterClose(Terminal);
}

/* read() on the master: what the slave side wrote, after output processing */
LONG_PTR
TmLinuxPtmxRead(
    _In_ PTMFS_FILE File,
    _Out_writes_bytes_(Length) PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTM_TTY Tty = File->SpecialContext;
    UCHAR Buffer[1024];
    ULONG Done = 0;

    if (Length == 0)
    {
        return 0;
    }
    for (;;)
    {
        TmLinuxTtyMasterRead(Tty, Buffer, (ULONG)min(Length, sizeof(Buffer)),
                             (File->Flags & TM_O_NONBLOCK) ? 0 : 100, &Done);
        if (Done != 0)
        {
            break;
        }
        /* Nothing to read and no slave left: -EIO, as on Linux */
        if (Tty->SlaveOpened && Tty->Slaves == 0)
        {
            return -TM_EIO;
        }
        if (File->Flags & TM_O_NONBLOCK)
        {
            return -TM_EAGAIN;
        }
        if (TmLinuxSignalPendingForCurrent())
        {
            return -TM_ERESTARTSYS;
        }
    }
    return TmLinuxCopyToUser(UserBuffer, Buffer, Done, 1) == 0 ? (LONG_PTR)Done : -TM_EFAULT;
}

/* write() on the master: keys for the slave side, through the line discipline */
LONG_PTR
TmLinuxPtmxWrite(
    _In_ PTMFS_FILE File,
    _In_reads_bytes_(Length) PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    UCHAR Buffer[1024];
    SIZE_T Done = 0;

    while (Done < Length)
    {
        ULONG Part = (ULONG)min(Length - Done, sizeof(Buffer));

        if (TmLinuxCopyFromUser(Buffer, (PUCHAR)UserBuffer + Done, Part, 1) != 0)
        {
            return (Done != 0) ? (LONG_PTR)Done : -TM_EFAULT;
        }
        TmLinuxTtyMasterWrite(File->SpecialContext, Buffer, Part);
        Done += Part;
    }
    return (LONG_PTR)Done;
}

ULONG
TmLinuxPtmxPollEvents(
    _In_ PTMFS_FILE File)
{
    PTM_TTY Tty = File->SpecialContext;
    ULONG Events = TM_POLLOUT;

    ExAcquireFastMutex(&Tty->Lock);
    if (Tty->OutputCount != 0)
    {
        Events |= TM_POLLIN;
    }
    ExReleaseFastMutex(&Tty->Lock);
    if (Tty->SlaveOpened && Tty->Slaves == 0)
    {
        Events |= TM_POLLHUP;
    }
    return Events;
}

LONG_PTR
TmLinuxPtmxIoctl(
    _In_ PTMFS_FILE File,
    _In_ ULONG Request,
    _In_ PVOID Argument)
{
    PTM_TTY Tty = File->SpecialContext;
    LONG Value;
    USHORT Size[4];
    TM_TERMIOS Termios;
    BOOLEAN Changed;

    switch (Request)
    {
        case TM_TIOCGPTN:
            Value = (LONG)Tty->Index;
            return TmLinuxCopyToUser(Argument, &Value, sizeof(Value), 1);
        case TM_TIOCSPTLCK:
            if (TmLinuxCopyFromUser(&Value, Argument, sizeof(Value), 1) != 0)
            {
                return -TM_EFAULT;
            }
            Tty->Locked = (Value != 0);
            return 0;
        case TM_TIOCGPTLCK:
            Value = Tty->Locked ? 1 : 0;
            return TmLinuxCopyToUser(Argument, &Value, sizeof(Value), 1);
        case TM_TIOCGPTPEER:
            /* The slave, opened through the master (no path lookup) */
            InterlockedIncrement(&Tty->RefCount);
            return TmLinuxTtyOpenSlave(Tty, (ULONG)(ULONG_PTR)Argument);
        case TM_TIOCGWINSZ:
            ExAcquireFastMutex(&Tty->Lock);
            RtlCopyMemory(Size, Tty->Winsize, sizeof(Size));
            ExReleaseFastMutex(&Tty->Lock);
            return TmLinuxCopyToUser(Argument, Size, sizeof(Size), 1);
        case TM_TIOCSWINSZ:
            if (TmLinuxCopyFromUser(Size, Argument, sizeof(Size), 1) != 0)
            {
                return -TM_EFAULT;
            }
            ExAcquireFastMutex(&Tty->Lock);
            Changed = (RtlCompareMemory(Tty->Winsize, Size, sizeof(Size)) != sizeof(Size));
            RtlCopyMemory(Tty->Winsize, Size, sizeof(Size));
            ExReleaseFastMutex(&Tty->Lock);
            if (Changed)
            {
                TmLinuxTtySignalForeground(Tty, TM_SIGWINCH);
            }
            return 0;
        case TM_FIONREAD:
            ExAcquireFastMutex(&Tty->Lock);
            Value = (LONG)Tty->OutputCount;
            ExReleaseFastMutex(&Tty->Lock);
            return TmLinuxCopyToUser(Argument, &Value, sizeof(Value), 1);
        case TM_TCGETS:
            ExAcquireFastMutex(&Tty->Lock);
            Termios = Tty->Termios;
            ExReleaseFastMutex(&Tty->Lock);
            return TmLinuxCopyToUser(Argument, &Termios, sizeof(Termios), 1);
        case TM_TCSETS:
        case TM_TCSETSW:
        case TM_TCSETSF:
            /* The pair shares one set of settings here (Linux keeps a
             * separate, mostly unused, set for the master) */
            if (TmLinuxCopyFromUser(&Termios, Argument, sizeof(Termios), 1) != 0)
            {
                return -TM_EFAULT;
            }
            ExAcquireFastMutex(&Tty->Lock);
            Tty->Termios = Termios;
            ExReleaseFastMutex(&Tty->Lock);
            return 0;
        case TM_TIOCPKT:
            /* Packet mode is not implemented; turning it off is fine */
            if (TmLinuxCopyFromUser(&Value, Argument, sizeof(Value), 1) != 0)
            {
                return -TM_EFAULT;
            }
            return (Value == 0) ? 0 : -TM_EINVAL;
        default:
            return -TM_ENOTTY;
    }
}

PVOID
TmLinuxTtyConsoleCreate(
    _In_ ULONG Vt,
    _In_opt_ PTMFS_DENTRY Node)
{
    PTM_TTY Tty = TmLinuxTtyAllocate();

    if (Tty == NULL)
    {
        return NULL;
    }
    Tty->Vt = Vt;
    Tty->Index = 0x80000000 | Vt;
#ifdef ENABLE_TM_LINUX_VT
    TmLinuxVtConsoleSize(&Tty->Winsize[0], &Tty->Winsize[1]);
#endif
    Tty->Termios.c_iflag |= TM_IUTF8;
    if (Node != NULL)
    {
        TmfsReferenceDentry(Node);
        Tty->Node = Node;
    }
    ExAcquireFastMutex(&TmLinuxTtyListLock);
    InsertTailList(&TmLinuxTtyList, &Tty->Entry);
    ExReleaseFastMutex(&TmLinuxTtyListLock);
    return Tty;
}

LONG_PTR
TmLinuxTtyOpenConsole(
    _In_ PVOID Terminal,
    _In_ ULONG Flags)
{
    PTM_TTY Tty = Terminal;

    InterlockedIncrement(&Tty->RefCount);
    return TmLinuxTtyOpenSlave(Tty, Flags);
}

LONG
TmLinuxTtyOpenFiles(
    _In_ PVOID Terminal)
{
    return ((PTM_TTY)Terminal)->Slaves;
}

VOID
TmLinuxTtyConsoleFlushInput(
    _In_ PVOID Terminal)
{
    PTM_TTY Tty = Terminal;

    ExAcquireFastMutex(&Tty->Lock);
    TmLinuxTtyFlushInput(Tty);
    ExReleaseFastMutex(&Tty->Lock);
}

ULONG
TmLinuxTtyOfSession(
    _In_ ULONG Session,
    _Out_ PLONG Foreground)
{
    PTM_TTY Tty = (Session != 0) ? TmLinuxTtyFind(NULL, Session) : NULL;
    ULONG Device;

    *Foreground = -1;
    if (Tty == NULL)
    {
        return 0;
    }
    ExAcquireFastMutex(&Tty->Lock);
    if (Tty->Vt != 0)
    {
        Device = (4 << 8) | Tty->Vt;
    }
    else
    {
        Device = (Tty->Index % 256) | ((136 + Tty->Index / 256) << 8);
    }
    if (Tty->Foreground != 0)
    {
        *Foreground = (LONG)Tty->Foreground;
    }
    ExReleaseFastMutex(&Tty->Lock);
    TmLinuxTtyDereference(Tty);
    return Device;
}
