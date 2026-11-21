/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        base/applications/tmterm/tmterm.c
 * PURPOSE:     tmterm: a console window as the screen and keyboard of a
 *              Linux terminal (terminal front end, bring-up version)
 *
 * Design note: docs/design/tty-bringup.md.
 *
 * tmterm asks the kernel for a terminal (IOCTL_TMFS_TTY_OPEN on the TMFS
 * control device), starts a Linux program on it, and then only carries bytes:
 * keys from the console to the terminal, output from the terminal to the
 * console. Line editing, echo and Ctrl-C are done by the kernel terminal, as
 * on Linux. The console of this system does not interpret escape sequences,
 * so the common ones (cursor movement, erase, colours) are carried out here
 * with console calls.
 *
 * Usage:
 *   tmterm                      your login shell: the shell field of your
 *                               /etc/passwd entry (as on Linux: change it
 *                               there, or with chsh, to use bash, zsh, fish,
 *                               ...); /bin/sh if that file is not executable.
 *                               It starts as a login shell (-l, so
 *                               /etc/profile runs) in the Linux folder that
 *                               matches tmterm's current directory: X:\a\b
 *                               is /mnt/x/a/b (a link to the drive under
 *                               /Devices/Storage). If that folder does not
 *                               exist, in $HOME. cmd.exe started with no
 *                               arguments in a console runs tmterm.
 *   tmterm PROGRAM [ARGS...]    PROGRAM is an NT path to a Linux ELF program
 *   tmterm --script FILE [PROGRAM [ARGS...]]
 *       No console: the lines of FILE are typed into the terminal and what
 *       the terminal prints goes to the debug log, one "TMTERM| " line per
 *       line. In FILE, "^C" style pairs are control characters ("^?" is
 *       DEL, what Backspace sends), "@wait N"
 *       waits N milliseconds, a line ending in "\" is sent without Enter.
 *       Used by tests/linux-abi (no keyboard there).
 * Exit code: that of the Linux program (0-255), or TMTERM_NOT_STARTED (1000)
 * if no terminal or program could be started (cmd.exe then falls back to
 * the classic prompt).
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>
#include <windef.h>
#include <winbase.h>
#include <wincon.h>
#include <winuser.h>
#include <winioctl.h>
#include <reactos/drivers/tmfs_ioctl.h>

/* Above any Linux exit status (0-255) */
#define TMTERM_NOT_STARTED 1000

static HANDLE Device = INVALID_HANDLE_VALUE;
static HANDLE ConsoleIn, ConsoleOut;
static BOOL ScriptMode;
static volatile LONG Finished;

/* Terminal -> debug log (script mode) ****************************************/

static char LogLine[512];
static int LogLength;

static void LogFlush(void)
{
    char Text[560];

    LogLine[LogLength] = 0;
    _snprintf(Text, sizeof(Text), "TMTERM| %s\n", LogLine);
    Text[sizeof(Text) - 1] = 0;
    OutputDebugStringA(Text);
    LogLength = 0;
}

static void LogBytes(const unsigned char *Bytes, DWORD Length)
{
    DWORD i;

    for (i = 0; i < Length; i++)
    {
        unsigned char c = Bytes[i];

        if (c == '\n')
        {
            LogFlush();
        }
        else if (c == '\r')
        {
            /* dropped: lines end in CR LF */
        }
        else
        {
            /* Control characters are shown as \xNN so the log stays one line each */
            if (c < 0x20 || c == 0x7F)
            {
                if (LogLength < (int)sizeof(LogLine) - 5)
                {
                    LogLength += sprintf(LogLine + LogLength, "\\x%02x", c);
                }
            }
            else if (LogLength < (int)sizeof(LogLine) - 1)
            {
                LogLine[LogLength++] = (char)c;
            }
            if (LogLength >= (int)sizeof(LogLine) - 5)
            {
                LogFlush();
            }
        }
    }
}

static BOOL TtyWrite(const unsigned char *Bytes, DWORD Length);

/* Terminal -> console, with a small escape sequence interpreter *************/

static enum { TEXT, ESCAPE, CSI } State = TEXT;
static int Params[8];
static int ParamCount;
static BOOL ParamStarted;
static WORD DefaultAttributes = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
static WORD Attributes;

static void ConsoleText(const char *Text, DWORD Length)
{
    DWORD Written;

    if (Length != 0)
    {
        WriteConsoleA(ConsoleOut, Text, Length, &Written, NULL);
    }
}

static void MoveCursor(int Dx, int Dy, BOOL Absolute, int X, int Y)
{
    CONSOLE_SCREEN_BUFFER_INFO Info;
    COORD Pos;

    if (!GetConsoleScreenBufferInfo(ConsoleOut, &Info))
    {
        return;
    }
    if (Absolute)
    {
        Pos.X = (SHORT)(Info.srWindow.Left + X);
        Pos.Y = (SHORT)(Info.srWindow.Top + Y);
    }
    else
    {
        Pos.X = (SHORT)(Info.dwCursorPosition.X + Dx);
        Pos.Y = (SHORT)(Info.dwCursorPosition.Y + Dy);
    }
    if (Pos.X < 0) Pos.X = 0;
    if (Pos.Y < 0) Pos.Y = 0;
    if (Pos.X >= Info.dwSize.X) Pos.X = (SHORT)(Info.dwSize.X - 1);
    if (Pos.Y >= Info.dwSize.Y) Pos.Y = (SHORT)(Info.dwSize.Y - 1);
    SetConsoleCursorPosition(ConsoleOut, Pos);
}

/* Mode 0: cursor to end, 1: start to cursor, 2: everything. Line or screen. */
static void Erase(int Mode, BOOL WholeScreen)
{
    CONSOLE_SCREEN_BUFFER_INFO Info;
    COORD From;
    DWORD Cells, Done;

    if (!GetConsoleScreenBufferInfo(ConsoleOut, &Info))
    {
        return;
    }
    if (WholeScreen)
    {
        SHORT Top = Info.srWindow.Top, Bottom = Info.srWindow.Bottom;
        LONG Cursor = (LONG)(Info.dwCursorPosition.Y - Top) * Info.dwSize.X + Info.dwCursorPosition.X;
        LONG All = (LONG)(Bottom - Top + 1) * Info.dwSize.X;

        From.X = 0;
        From.Y = Top;
        if (Mode == 0)
        {
            From = Info.dwCursorPosition;
            Cells = (DWORD)(All - Cursor);
        }
        else if (Mode == 1)
        {
            Cells = (DWORD)(Cursor + 1);
        }
        else
        {
            Cells = (DWORD)All;
        }
    }
    else
    {
        From.Y = Info.dwCursorPosition.Y;
        From.X = 0;
        if (Mode == 0)
        {
            From.X = Info.dwCursorPosition.X;
            Cells = (DWORD)(Info.dwSize.X - Info.dwCursorPosition.X);
        }
        else if (Mode == 1)
        {
            Cells = (DWORD)(Info.dwCursorPosition.X + 1);
        }
        else
        {
            Cells = (DWORD)Info.dwSize.X;
        }
    }
    FillConsoleOutputCharacterA(ConsoleOut, ' ', Cells, From, &Done);
    FillConsoleOutputAttribute(ConsoleOut, Attributes, Cells, From, &Done);
    if (WholeScreen && Mode == 2)
    {
        MoveCursor(0, 0, TRUE, 0, 0);
    }
}

static void SetColours(void)
{
    /* ANSI colour order is black red green yellow blue magenta cyan white */
    static const WORD Fore[8] = {
        0, FOREGROUND_RED, FOREGROUND_GREEN, FOREGROUND_RED | FOREGROUND_GREEN,
        FOREGROUND_BLUE, FOREGROUND_RED | FOREGROUND_BLUE, FOREGROUND_GREEN | FOREGROUND_BLUE,
        FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE };
    int i;

    if (ParamCount == 0)
    {
        Params[0] = 0;
        ParamCount = 1;
    }
    for (i = 0; i < ParamCount; i++)
    {
        int p = Params[i];

        if (p == 0) Attributes = DefaultAttributes;
        else if (p == 1) Attributes |= FOREGROUND_INTENSITY;
        else if (p == 22) Attributes &= ~FOREGROUND_INTENSITY;
        else if (p >= 30 && p <= 37) Attributes = (WORD)((Attributes & ~7) | Fore[p - 30]);
        else if (p == 39) Attributes = (WORD)((Attributes & ~7) | (DefaultAttributes & 7));
        else if (p >= 40 && p <= 47) Attributes = (WORD)((Attributes & ~0x70) | (Fore[p - 40] << 4));
        else if (p == 49) Attributes = (WORD)((Attributes & ~0x70) | (DefaultAttributes & 0x70));
    }
    SetConsoleTextAttribute(ConsoleOut, Attributes);
}

static void ControlSequence(char Final)
{
    int n = (ParamCount >= 1 && Params[0] > 0) ? Params[0] : 1;
    int m = (ParamCount >= 2 && Params[1] > 0) ? Params[1] : 1;
    int Mode = (ParamCount >= 1) ? Params[0] : 0;

    switch (Final)
    {
        case 'A': MoveCursor(0, -n, FALSE, 0, 0); break;
        case 'B': MoveCursor(0, n, FALSE, 0, 0); break;
        case 'C': MoveCursor(n, 0, FALSE, 0, 0); break;
        case 'D': MoveCursor(-n, 0, FALSE, 0, 0); break;
        case 'H':
        case 'f': MoveCursor(0, 0, TRUE, m - 1, n - 1); break;
        case 'G':
        {
            CONSOLE_SCREEN_BUFFER_INFO Info;

            if (GetConsoleScreenBufferInfo(ConsoleOut, &Info))
            {
                MoveCursor(n - 1 - Info.dwCursorPosition.X, 0, FALSE, 0, 0);
            }
            break;
        }
        case 'J': Erase(Mode, TRUE); break;
        case 'K': Erase(Mode, FALSE); break;
        case 'm': SetColours(); break;
        case 'n':
            if (Mode == 6)
            {
                /* Cursor position report, asked for by line editors */
                CONSOLE_SCREEN_BUFFER_INFO Info;
                char Reply[32];

                if (GetConsoleScreenBufferInfo(ConsoleOut, &Info))
                {
                    _snprintf(Reply, sizeof(Reply), "\x1b[%d;%dR",
                              Info.dwCursorPosition.Y - Info.srWindow.Top + 1,
                              Info.dwCursorPosition.X + 1);
                    TtyWrite((const unsigned char *)Reply, (DWORD)strlen(Reply));
                }
            }
            break;
        default: break;     /* not understood: left out */
    }
}

static void ConsoleBytes(const unsigned char *Bytes, DWORD Length)
{
    DWORD i, Start = 0;

    for (i = 0; i < Length; i++)
    {
        unsigned char c = Bytes[i];

        switch (State)
        {
            case TEXT:
                if (c == 0x1B)
                {
                    ConsoleText((const char *)Bytes + Start, i - Start);
                    State = ESCAPE;
                }
                break;

            case ESCAPE:
                if (c == '[')
                {
                    State = CSI;
                    ParamCount = 0;
                    ParamStarted = FALSE;
                    memset(Params, 0, sizeof(Params));
                }
                else
                {
                    State = TEXT;   /* a two-character sequence: left out */
                }
                Start = i + 1;
                break;

            case CSI:
                if (c >= '0' && c <= '9')
                {
                    if (!ParamStarted)
                    {
                        ParamStarted = TRUE;
                        if (ParamCount < 8) ParamCount++;
                    }
                    if (Params[ParamCount - 1] < 10000)
                    {
                        Params[ParamCount - 1] = Params[ParamCount - 1] * 10 + (c - '0');
                    }
                }
                else if (c == ';')
                {
                    if (!ParamStarted && ParamCount < 8) ParamCount++;
                    ParamStarted = FALSE;
                }
                else if (c >= 0x40 && c <= 0x7E)
                {
                    ControlSequence((char)c);
                    State = TEXT;
                }
                /* '?', '>' and other private markers are skipped */
                Start = i + 1;
                break;
        }
    }
    if (State == TEXT)
    {
        ConsoleText((const char *)Bytes + Start, Length - Start);
    }
}

/* Device ***********************************************************************/

/*
 * One call to the terminal device. The handle is opened for overlapped I/O:
 * on a synchronous handle the I/O manager runs one call at a time, so a
 * key press (a write) waited behind the output thread's blocking read and
 * could lose that race many times in a row (seconds of typing lag).
 */
static BOOL DeviceCall(DWORD Code, void *In, DWORD InLength, void *Out, DWORD OutLength, DWORD *Returned)
{
    OVERLAPPED Overlapped;
    BOOL Ok;

    memset(&Overlapped, 0, sizeof(Overlapped));
    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (Overlapped.hEvent == NULL)
    {
        return FALSE;
    }
    Ok = DeviceIoControl(Device, Code, In, InLength, Out, OutLength, Returned, &Overlapped);
    if (!Ok && GetLastError() == ERROR_IO_PENDING)
    {
        Ok = GetOverlappedResult(Device, &Overlapped, Returned, TRUE);
    }
    CloseHandle(Overlapped.hEvent);
    return Ok;
}

static BOOL TtyWrite(const unsigned char *Bytes, DWORD Length)
{
    static TMFS_TTY_IO Io;
    DWORD Returned;

    while (Length != 0)
    {
        DWORD Part = (Length > TMFS_TTY_MAX_IO) ? TMFS_TTY_MAX_IO : Length;

        Io.Length = Part;
        Io.TimeoutMs = 0;
        memcpy(Io.Data, Bytes, Part);
        if (!DeviceCall(IOCTL_TMFS_TTY_WRITE, &Io, sizeof(Io), NULL, 0, &Returned))
        {
            return FALSE;
        }
        Bytes += Part;
        Length -= Part;
    }
    return TRUE;
}

static void ReportSize(void)
{
    CONSOLE_SCREEN_BUFFER_INFO Info;
    TMFS_TTY_SIZE Size;
    DWORD Returned;

    Size.Rows = 25;
    Size.Columns = 80;
    if (!ScriptMode && GetConsoleScreenBufferInfo(ConsoleOut, &Info))
    {
        Size.Rows = (USHORT)(Info.srWindow.Bottom - Info.srWindow.Top + 1);
        Size.Columns = (USHORT)(Info.srWindow.Right - Info.srWindow.Left + 1);
    }
    DeviceCall(IOCTL_TMFS_TTY_SET_SIZE, &Size, sizeof(Size), NULL, 0, &Returned);
}

/* Fetch and show what the terminal printed. Returns the number of bytes. */
static DWORD PumpOutput(DWORD TimeoutMs)
{
    static TMFS_TTY_IO Io;
    DWORD Returned;

    Io.Length = 0;
    Io.TimeoutMs = TimeoutMs;
    if (!DeviceCall(IOCTL_TMFS_TTY_READ, &Io, sizeof(Io), &Io, sizeof(Io), &Returned))
    {
        Sleep(TimeoutMs ? TimeoutMs : 1);
        return 0;
    }
    if (Io.Length != 0)
    {
        if (ScriptMode)
        {
            DWORD i;

            LogBytes(Io.Data, Io.Length);
            /* Answer cursor position queries: column after what is on the line */
            for (i = 0; i + 3 < Io.Length; i++)
            {
                if (memcmp(Io.Data + i, "\x1b[6n", 4) == 0)
                {
                    char Reply[32];

                    _snprintf(Reply, sizeof(Reply), "\x1b[1;%dR", LogLength + 1);
                    TtyWrite((const unsigned char *)Reply, (DWORD)strlen(Reply));
                }
            }
        }
        else
        {
            ConsoleBytes(Io.Data, Io.Length);
        }
    }
    return Io.Length;
}

static DWORD WINAPI OutputThread(LPVOID Unused)
{
    (void)Unused;
    while (!Finished)
    {
        PumpOutput(100);
    }
    return 0;
}

/* Console keyboard -> terminal *************************************************/

static void SendKey(const KEY_EVENT_RECORD *Key)
{
    unsigned char Bytes[8];
    DWORD Length = 0;
    WCHAR c = Key->uChar.UnicodeChar;
    const char *Sequence = NULL;

    switch (Key->wVirtualKeyCode)
    {
        case VK_UP:     Sequence = "\x1b[A"; break;
        case VK_DOWN:   Sequence = "\x1b[B"; break;
        case VK_RIGHT:  Sequence = "\x1b[C"; break;
        case VK_LEFT:   Sequence = "\x1b[D"; break;
        case VK_HOME:   Sequence = "\x1b[H"; break;
        case VK_END:    Sequence = "\x1b[F"; break;
        case VK_INSERT: Sequence = "\x1b[2~"; break;
        case VK_DELETE: Sequence = "\x1b[3~"; break;
        case VK_PRIOR:  Sequence = "\x1b[5~"; break;
        case VK_NEXT:   Sequence = "\x1b[6~"; break;
        case VK_BACK:   Sequence = "\x7f"; break;   /* the terminal's erase character */
        default: break;
    }
    if (Sequence != NULL)
    {
        TtyWrite((const unsigned char *)Sequence, (DWORD)strlen(Sequence));
        return;
    }
    if (c == 0)
    {
        return;     /* shift, control and the like on their own */
    }
    /* UTF-8 (characters outside the basic plane arrive as two events and
     * are not combined here) */
    if (c < 0x80)
    {
        Bytes[Length++] = (unsigned char)c;
    }
    else if (c < 0x800)
    {
        Bytes[Length++] = (unsigned char)(0xC0 | (c >> 6));
        Bytes[Length++] = (unsigned char)(0x80 | (c & 0x3F));
    }
    else
    {
        Bytes[Length++] = (unsigned char)(0xE0 | (c >> 12));
        Bytes[Length++] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
        Bytes[Length++] = (unsigned char)(0x80 | (c & 0x3F));
    }
    TtyWrite(Bytes, Length);
}

static DWORD WINAPI InputThread(LPVOID Unused)
{
    INPUT_RECORD Records[16];
    DWORD Count, i;
    WORD Repeat;

    (void)Unused;
    while (!Finished)
    {
        if (WaitForSingleObject(ConsoleIn, 100) != WAIT_OBJECT_0)
        {
            continue;
        }
        if (!ReadConsoleInputW(ConsoleIn, Records, 16, &Count))
        {
            break;
        }
        for (i = 0; i < Count; i++)
        {
            if (Records[i].EventType == KEY_EVENT && Records[i].Event.KeyEvent.bKeyDown)
            {
                for (Repeat = 0; Repeat < Records[i].Event.KeyEvent.wRepeatCount; Repeat++)
                {
                    SendKey(&Records[i].Event.KeyEvent);
                }
            }
            else if (Records[i].EventType == WINDOW_BUFFER_SIZE_EVENT)
            {
                ReportSize();
            }
        }
    }
    return 0;
}

/* Script mode: a file instead of a keyboard ***********************************/

static void RunScript(const WCHAR *Path, HANDLE Process)
{
    FILE *File = _wfopen(Path, L"rb");
    char Line[512];

    if (File == NULL)
    {
        OutputDebugStringA("TMTERM: cannot open the script file\n");
        return;
    }
    /* Let the program print its first prompt */
    while (PumpOutput(500) != 0) { }

    while (fgets(Line, sizeof(Line), File) != NULL)
    {
        unsigned char Out[512];
        size_t Length = strlen(Line), i;
        DWORD OutLength = 0;
        BOOL Enter = TRUE;

        while (Length != 0 && (Line[Length - 1] == '\n' || Line[Length - 1] == '\r'))
        {
            Line[--Length] = 0;
        }
        if (strncmp(Line, "@wait ", 6) == 0)
        {
            DWORD End = GetTickCount() + (DWORD)atoi(Line + 6);

            while ((LONG)(End - GetTickCount()) > 0)
            {
                PumpOutput(50);
            }
            continue;
        }
        if (Length != 0 && Line[Length - 1] == '\\')
        {
            Line[--Length] = 0;
            Enter = FALSE;
        }
        for (i = 0; i < Length; i++)
        {
            if (Line[i] == '^' && Line[i + 1] == '?')
            {
                Out[OutLength++] = 0x7F;    /* Backspace sends DEL */
                i++;
            }
            else if (Line[i] == '^' && Line[i + 1] >= '@' && Line[i + 1] <= '_')
            {
                Out[OutLength++] = (unsigned char)(Line[++i] - '@');
            }
            else
            {
                Out[OutLength++] = (unsigned char)Line[i];
            }
        }
        if (Enter)
        {
            Out[OutLength++] = '\r';    /* what the Enter key sends */
        }
        TtyWrite(Out, OutLength);
        /* Show what this line caused before typing the next one */
        while (PumpOutput(300) != 0) { }
        if (WaitForSingleObject(Process, 0) == WAIT_OBJECT_0)
        {
            break;
        }
    }
    fclose(File);
}

/* Main *************************************************************************/

static void Say(const char *Text)
{
    if (ScriptMode)
    {
        OutputDebugStringA(Text);
    }
    else
    {
        fputs(Text, stderr);
    }
}

/*
 * The Linux folder for an NT directory, quoted for sh inside the double
 * quotes of the command line: 'X:\a\b' -> '/mnt/x/a/b'. A single quote in
 * a name becomes '\''. Empty (start in $HOME) for anything else (UNC).
 */
static void LinuxStartDirectory(WCHAR *Out, size_t Size)
{
    WCHAR Nt[MAX_PATH];
    size_t o = 0;
    DWORD n = GetCurrentDirectoryW(MAX_PATH, Nt), i;

    Out[0] = 0;
    if (n < 3 || n >= MAX_PATH || Nt[1] != L':' || Nt[2] != L'\\' ||
        !((Nt[0] >= L'A' && Nt[0] <= L'Z') || (Nt[0] >= L'a' && Nt[0] <= L'z')))
    {
        return;
    }
#define PUT(c) do { if (o + 1 >= Size) { Out[0] = 0; return; } Out[o++] = (c); } while (0)
    PUT(L'\''); PUT(L'/'); PUT(L'm'); PUT(L'n'); PUT(L't'); PUT(L'/');
    PUT((WCHAR)towlower(Nt[0]));
    for (i = 2; i < n; i++)
    {
        WCHAR c = Nt[i];

        if (c == L'\\')
        {
            if (i + 1 < n) PUT(L'/');   /* no trailing slash */
            else if (i == 2) PUT(L'/');
        }
        else if (c == L'\'')
        {
            PUT(L'\''); PUT(L'\\'); PUT(L'\''); PUT(L'\'');
        }
        else
        {
            PUT(c);
        }
    }
    PUT(L'\'');
#undef PUT
    Out[o] = 0;
}

int wmain(int argc, WCHAR **argv)
{
    static WCHAR CommandLine[2048];
    WCHAR DefaultProgram[MAX_PATH];
    static WCHAR StartDirectory[MAX_PATH * 5];
    const WCHAR *ScriptPath = NULL;
    STARTUPINFOW Startup;
    PROCESS_INFORMATION Child;
    HANDLE Threads[2] = { NULL, NULL };
    DWORD OldInMode = 0, Returned, ExitCode = TMTERM_NOT_STARTED;
    CONSOLE_SCREEN_BUFFER_INFO Info;
    char Text[160];
    int First = 1, i;

    if (argc >= 3 && wcscmp(argv[1], L"--script") == 0)
    {
        ScriptMode = TRUE;
        ScriptPath = argv[2];
        First = 3;
    }

    /* The command line of the Linux program */
    if (First < argc)
    {
        for (i = First; i < argc; i++)
        {
            if (wcslen(CommandLine) + wcslen(argv[i]) + 4 >= sizeof(CommandLine) / sizeof(WCHAR))
            {
                Say("tmterm: command line too long\n");
                return TMTERM_NOT_STARTED;
            }
            if (i != First) wcscat(CommandLine, L" ");
            if (wcschr(argv[i], L' ') != NULL)
            {
                wcscat(CommandLine, L"\"");
                wcscat(CommandLine, argv[i]);
                wcscat(CommandLine, L"\"");
            }
            else
            {
                wcscat(CommandLine, argv[i]);
            }
        }
    }
    else
    {
        /* busybox from the image looks up the caller's login shell in
         * /etc/passwd (field 7) and replaces itself with it, as login(1)
         * would; /bin/sh (the busybox-install service puts it in the Linux
         * root) if that shell is missing. No double quotes in the script:
         * it travels inside one quoted argument. */
        if (GetWindowsDirectoryW(DefaultProgram, MAX_PATH - 40) == 0)
        {
            return TMTERM_NOT_STARTED;
        }
        wcscat(DefaultProgram, L"\\TimeOS\\linux\\rootbin\\busybox");
        if (GetFileAttributesW(DefaultProgram) == INVALID_FILE_ATTRIBUTES)
        {
            Say("tmterm: this image has no busybox (built without TM_BUSYBOX_BINARY).\n"
                "Give a Linux program to run: tmterm PROGRAM [ARGS...]\n");
            return TMTERM_NOT_STARTED;
        }
        LinuxStartDirectory(StartDirectory, sizeof(StartDirectory) / sizeof(WCHAR));
        _snwprintf(CommandLine, sizeof(CommandLine) / sizeof(WCHAR) - 1,
                   L"\"%s\" sh -c \"s=$(/bin/busybox awk -F: -v u=$(/bin/busybox id -u) "
                   L"'$3==u{print $7;exit}' /etc/passwd); test -x ${s:-/nonexistent} || s=/bin/sh; "
                   L"cd %s 2>/dev/null || cd ${HOME:-/root}; exec $s -l\"",
                   DefaultProgram, StartDirectory[0] ? StartDirectory : L"''");
    }

    Device = CreateFileW(TMFS_DEVICE_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (Device == INVALID_HANDLE_VALUE ||
        !DeviceCall(IOCTL_TMFS_TTY_OPEN, NULL, 0, NULL, 0, &Returned))
    {
        _snprintf(Text, sizeof(Text), "tmterm: no terminal from the kernel (error %lu). "
                  "Is the Linux personality built in?\n", GetLastError());
        Say(Text);
        return TMTERM_NOT_STARTED;
    }

    if (!ScriptMode)
    {
        ConsoleIn = GetStdHandle(STD_INPUT_HANDLE);
        ConsoleOut = GetStdHandle(STD_OUTPUT_HANDLE);
        GetConsoleMode(ConsoleIn, &OldInMode);
        /* Raw keys: no line editing, echo or Ctrl-C handling by the console;
         * the terminal in the kernel does all of that */
        SetConsoleMode(ConsoleIn, ENABLE_WINDOW_INPUT);
        if (GetConsoleScreenBufferInfo(ConsoleOut, &Info))
        {
            DefaultAttributes = Info.wAttributes;
        }
        Attributes = DefaultAttributes;
        SetConsoleTitleW(L"TimeOS terminal");
    }
    ReportSize();

    memset(&Startup, 0, sizeof(Startup));
    Startup.cb = sizeof(Startup);
    if (!CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &Startup, &Child))
    {
        _snprintf(Text, sizeof(Text), "tmterm: cannot start the program (error %lu)\n", GetLastError());
        Say(Text);
        if (!ScriptMode) SetConsoleMode(ConsoleIn, OldInMode);
        CloseHandle(Device);
        return TMTERM_NOT_STARTED;
    }
    CloseHandle(Child.hThread);

    if (ScriptMode)
    {
        OutputDebugStringA("TMTERM: begin\n");
        RunScript(ScriptPath, Child.hProcess);
        /* The script should end the program ("exit"); give it a moment */
        if (WaitForSingleObject(Child.hProcess, 10000) != WAIT_OBJECT_0)
        {
            OutputDebugStringA("TMTERM: the program is still running after the script; ending it\n");
            TerminateProcess(Child.hProcess, 3);
            WaitForSingleObject(Child.hProcess, 5000);
        }
        while (PumpOutput(200) != 0) { }
        if (LogLength != 0) LogFlush();
    }
    else
    {
        Threads[0] = CreateThread(NULL, 0, OutputThread, NULL, 0, NULL);
        Threads[1] = CreateThread(NULL, 0, InputThread, NULL, 0, NULL);
        WaitForSingleObject(Child.hProcess, INFINITE);
        Sleep(200);     /* the last output */
        InterlockedExchange(&Finished, 1);
        WaitForMultipleObjects(2, Threads, TRUE, 2000);
        while (PumpOutput(0) != 0) { }
        SetConsoleTextAttribute(ConsoleOut, DefaultAttributes);
        SetConsoleMode(ConsoleIn, OldInMode);
    }

    GetExitCodeProcess(Child.hProcess, &ExitCode);
    CloseHandle(Child.hProcess);
    CloseHandle(Device);    /* hangs the terminal up */

    if (ScriptMode)
    {
        _snprintf(Text, sizeof(Text), "TMTERM: end, exit code %lu\n", ExitCode);
        OutputDebugStringA(Text);
    }
    return (int)ExitCode;
}
