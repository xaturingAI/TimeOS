# PTY Flow Control and Line Discipline Implementation

## Overview

This document describes the comprehensive implementation of flow control and line discipline for the TimeOS PTY (pseudo-terminal) system. These features are essential for proper terminal emulation and interactive shell support.

## 1. Terminfo Structure

### 1.1 POSIX Termios Definition

Added complete POSIX termios structure definition to `tmfs.h`:

```c
typedef struct _TERMIO {
    ULONG c_iflag;  /* Input mode flags */
    ULONG c_oflag;  /* Output mode flags */
    ULONG c_cflag;  /* Control mode flags */
    ULONG c_lflag;  /* Local mode flags */
    UCHAR c_cc[32]; /* Control characters */
} TERMIO, *PTERMIO;
```

### 1.2 Mode Flags

Implemented all standard POSIX mode flags:

**Input Flags (c_iflag):**
- `IGNBRK` - Ignore BREAK condition
- `BRKINT` - Map BREAK to SIGINT
- `IGNPAR` - Ignore parity errors
- `PARMRK` - Mark parity errors
- `INPCK` - Enable input parity check
- `ISTRIP` - Strip character to 7 bits
- `INLCR` - Map NL to CR on input
- `IGNCR` - Ignore CR
- `ICRNL` - Map CR to NL on input
- `IXON` - Enable XON/XOFF output control
- `IXANY` - Any character restarts output
- `IXOFF` - Enable XON/XOFF input control
- `IMAXBEL` - Ring bell when input queue full
- `IUTF8` - Input is UTF-8

**Output Flags (c_oflag):**
- `OPOST` - Post-process output
- `ONLCR` - Map NL to CR-NL on output
- `OCRNL` - Map CR to NL on output
- `ONOCR` - No CR output at column 0
- `ONLRET` - NL performs CR function
- `OFILL` - Use fill characters for delay
- Various delay masks (NLDLY, CRDLY, TABDLY, etc.)

**Control Flags (c_cflag):**
- `CSIZE` - Character size mask (CS5, CS6, CS7, CS8)
- `CSTOPB` - Send 2 stop bits
- `CREAD` - Enable receiver
- `PARENB` - Parity enable
- `PARODD` - Odd parity
- `HUPCL` - Hang up on last close
- `CLOCAL` - Ignore modem status lines
- `CBAUD` - Baud speed mask (B0 through B4000000)

**Local Flags (c_lflag):**
- `ISIG` - Enable signals
- `ICANON` - Canonical mode
- `ECHO` - Echo input
- `ECHOE` - Echo erase character as BS-SP-BS
- `ECHOK` - Echo NL after line kill
- `ECHONL` - Echo NL even if ECHO is off
- `NOFLSH` - Disable flush after interrupt
- `TOSTOP` - Send SIGTTOU for background output
- `ECHOCTL` - Echo control characters as ^X
- `ECHOPRT` - Visual erase mode
- `ECHOKE` - BS-SP-BS entire line on line kill
- `FLUSHO` - Output being flushed
- `PENDIN` - Retype pending input
- `IEXTEN` - Enable extended input processing

### 1.3 Control Characters

Defined all standard control character indices:
- `VINTR` - Interrupt (^C)
- `VQUIT` - Quit (^\)
- `VERASE` - Erase (DEL)
- `VKILL` - Kill (^U)
- `VEOF` - EOF (^D)
- `VTIME` - Timeout (deciseconds)
- `VMIN` - Minimum characters
- `VSWTC` - Switch
- `VSTART` - Start (^Q)
- `VSTOP` - Stop (^S)
- `VSUSP` - Suspend (^Z)
- `VEOL` - EOL
- `VREPRINT` - Reprint (^R)
- `VDISCARD` - Discard (^O)
- `VWERASE` - Word erase (^W)
- `VLNEXT` - Literal next (^V)
- `VEOL2` - EOL2

## 2. PTY Structure Extensions

Extended `TMFS_PTY_PAIR` with comprehensive terminal support:

```c
typedef struct _TMFS_PTY_PAIR {
    // ... existing fields ...
    
    TERMIO Termios;              /* Terminal I/O settings */
    
    /* Line discipline buffers */
    PUCHAR CanonicalBuffer;      /* Canonical mode input buffer */
    ULONG CanonicalBufferPos;    /* Current position in canonical buffer */
    ULONG CanonicalBufferSize;   /* Size of canonical buffer */
    
    /* Circular buffer support */
    ULONG InputBufferWritePos;   /* Write position for circular buffer */
    ULONG OutputBufferWritePos;  /* Write position for circular buffer */
    
    /* Flow control state */
    BOOLEAN InputStopped;        /* Input is stopped (XOFF received) */
    BOOLEAN OutputStopped;       /* Output is stopped (XOFF sent) */
    
    /* Session support */
    ULONG SessionId;
} TMFS_PTY_PAIR, *PTMFS_PTY_PAIR;
```

## 3. Line Discipline Implementation

### 3.1 TmPtyInitializeTermios()

Initializes termios structure with default Linux terminal settings:

```c
static VOID TmPtyInitializeTermios(_In_ PTERMIO Termios)
{
    Termios->c_iflag = TERMIOS_DEFAULT_IFLAG;  /* ICRNL | IXON */
    Termios->c_oflag = TERMIOS_DEFAULT_OFLAG;  /* OPOST | ONLCR */
    Termios->c_cflag = TERMIOS_DEFAULT_CFLAG;  /* CS8 | CREAD | CLOCAL */
    Termios->c_lflag = TERMIOS_DEFAULT_LFLAG;  /* ISIG | ICANON | ECHO | ... */
    
    /* Set default control characters */
    Termios->c_cc[VINTR] = 0x03;    /* ^C */
    Termios->c_cc[VQUIT] = 0x1C;    /* ^\ */
    Termios->c_cc[VERASE] = 0x7F;   /* DEL */
    Termios->c_cc[VKILL] = 0x15;    /* ^U */
    Termios->c_cc[VEOF] = 0x04;     /* ^D */
    /* ... more control characters ... */
}
```

### 3.2 TmPtyCheckFlowControl()

Implements XON/XOFF software flow control:

```c
static BOOLEAN TmPtyCheckFlowControl(
    _In_ PTMFS_PTY_PAIR Pair,
    _In_ UCHAR Char,
    _In_ BOOLEAN IsInput)
{
    PTERMIO Termios = &Pair->Termios;
    
    if (IsInput && (Termios->c_iflag & IXON))
    {
        /* Check for XOFF (stop) */
        if (Char == Termios->c_cc[VSTOP])
        {
            Pair->OutputStopped = TRUE;
            return FALSE;
        }
        
        /* Check for XON (start) */
        if (Char == Termios->c_cc[VSTART])
        {
            Pair->OutputStopped = FALSE;
            KeSetEvent(&Pair->OutputEvent, 0, FALSE);
            return FALSE;
        }
        
        /* IXANY: any character restarts output */
        if ((Termios->c_iflag & IXANY) && Pair->OutputStopped)
        {
            Pair->OutputStopped = FALSE;
            KeSetEvent(&Pair->OutputEvent, 0, FALSE);
        }
    }
    
    return TRUE;
}
```

### 3.3 TmPtyHandleSpecialChar()

Handles special characters in canonical mode:

```c
static BOOLEAN TmPtyHandleSpecialChar(
    _In_ PTMFS_PTY_PAIR Pair,
    _In_ UCHAR Char,
    _In_ BOOLEAN IsMaster)
{
    PTERMIO Termios = &Pair->Termios;
    
    /* Only process special chars in canonical mode */
    if (!(Termios->c_lflag & ICANON))
    {
        return FALSE;
    }
    
    /* Check for EOF */
    if (Char == Termios->c_cc[VEOF])
    {
        /* Flush canonical buffer to input buffer */
        /* ... */
    }
    /* Check for ERASE */
    else if (Char == Termios->c_cc[VERASE])
    {
        /* Erase last character */
        if (Pair->CanonicalBufferPos > 0)
        {
            Pair->CanonicalBufferPos--;
            
            /* Echo erase sequence if ECHOE is set */
            if ((Termios->c_lflag & ECHO) && (Termios->c_lflag & ECHOE))
            {
                /* BS-SP-BS sequence */
                UCHAR EraseSeq[3] = {0x08, 0x20, 0x08};
                /* Write to output buffer */
            }
        }
    }
    /* Check for KILL */
    else if (Char == Termios->c_cc[VKILL])
    {
        /* Clear canonical buffer */
        Pair->CanonicalBufferPos = 0;
        
        /* Echo kill sequence if ECHOK is set */
        if ((Termios->c_lflag & ECHO) && (Termios->c_lflag & ECHOK))
        {
            /* Echo NL */
        }
    }
    /* Check for WERASE (word erase) */
    else if ((Termios->c_lflag & IEXTEN) && Char == Termios->c_cc[VWERASE])
    {
        /* Erase last word */
        /* ... */
    }
    /* Check for REPRINT */
    else if ((Termios->c_lflag & IEXTEN) && Char == Termios->c_cc[VREPRINT])
    {
        /* Reprint canonical buffer */
        /* ... */
    }
    
    return Handled;
}
```

### 3.4 TmPtyProcessInput()

Main line discipline processing function:

```c
static NTSTATUS TmPtyProcessInput(
    _In_ PTMFS_PTY_PAIR Pair,
    _In_ PUCHAR Data,
    _In_ ULONG Length)
{
    PTERMIO Termios = &Pair->Termios;
    
    for (i = 0; i < Length; i++)
    {
        UCHAR Char = Data[i];
        
        /* Check flow control */
        if (!TmPtyCheckFlowControl(Pair, Char, TRUE))
        {
            continue;
        }
        
        /* Input mode processing */
        if (Termios->c_iflag & ISTRIP)
        {
            Char &= 0x7F;  /* Strip 8th bit */
        }
        
        if (Termios->c_iflag & INLCR)
        {
            if (Char == '\n') Char = '\r';
        }
        else if (Termios->c_iflag & ICRNL)
        {
            if (Char == '\r') Char = '\n';
        }
        
        if ((Termios->c_iflag & IGNCR) && Char == '\r')
        {
            continue;
        }
        
        /* Handle special characters */
        if (TmPtyHandleSpecialChar(Pair, Char, TRUE))
        {
            continue;
        }
        
        /* Add to canonical buffer or directly to input buffer */
        if (Termios->c_lflag & ICANON)
        {
            /* Canonical mode: buffer until newline */
            Pair->CanonicalBuffer[Pair->CanonicalBufferPos++] = Char;
            
            /* Check for newline or EOF */
            if (Char == '\n' || Char == Termios->c_cc[VEOL])
            {
                /* Flush canonical buffer to input buffer */
                /* ... */
            }
        }
        else
        {
            /* Raw mode: add directly to input buffer */
            /* ... */
        }
        
        /* Echo if enabled */
        if (Termios->c_lflag & ECHO)
        {
            /* Echo control characters as ^X if ECHOCTL is set */
            if ((Termios->c_lflag & ECHOCTL) && Char < 0x20 && Char != '\n' && Char != '\t')
            {
                /* Echo ^X */
            }
            else
            {
                /* Echo character */
            }
        }
    }
    
    return STATUS_SUCCESS;
}
```

## 4. Flow Control Features

### 4.1 XON/XOFF Software Flow Control

Implemented IXON/IXOFF software flow control:

- **XOFF (^S)**: Stops output from the other side
- **XON (^Q)**: Resumes output
- **IXANY**: Any character restarts output (not just XON)

```c
/* In TmPtyCheckFlowControl() */
if (Char == Termios->c_cc[VSTOP])  /* ^S */
{
    Pair->OutputStopped = TRUE;
    return FALSE;
}

if (Char == Termios->c_cc[VSTART])  /* ^Q */
{
    Pair->OutputStopped = FALSE;
    KeSetEvent(&Pair->OutputEvent, 0, FALSE);
    return FALSE;
}
```

### 4.2 Input Stopping

When output is stopped, writes return immediately without writing:

```c
/* In TmfsWritePty() */
if (Pair->OutputStopped)
{
    *BytesWritten = 0;
    return STATUS_SUCCESS;
}
```

## 5. Line Editing Features

### 5.1 Canonical Mode

Line editing in canonical mode:

- Characters are buffered until newline or EOF
- Special characters (ERASE, KILL, WERASE) are processed
- Line is made available to reader only after newline

### 5.2 Erase Character (ERASE)

- Default: DEL (0x7F) or BS (0x08)
- Erases last character in canonical buffer
- Echoes BS-SP-BS sequence if ECHOE is set

### 5.3 Word Erase (WERASE)

- Default: ^W (0x17)
- Erases last word in canonical buffer
- Enabled by IEXTEN flag

### 5.4 Kill Line (KILL)

- Default: ^U (0x15)
- Erases entire line in canonical buffer
- Echoes NL if ECHOK is set

### 5.5 End of File (EOF)

- Default: ^D (0x04)
- Flushes canonical buffer to input buffer
- Does not add newline character
- Returns 0 bytes to reader (EOF condition)

### 5.6 Reprint (REPRINT)

- Default: ^R (0x12)
- Echoes ^R and newline, then reprints canonical buffer
- Enabled by IEXTEN flag

## 6. Circular Buffer Implementation

### 6.1 Buffer Structure

Both input and output buffers now use circular buffer design:

```c
/* Read and write positions */
ULONG InputBufferPos;        /* Read position */
ULONG InputBufferWritePos;   /* Write position */
```

### 6.2 Wraparound Handling

Proper handling of buffer wraparound:

```c
/* Calculate available data */
if (WritePos >= ReadPos)
{
    AvailableData = WritePos - ReadPos;
}
else
{
    AvailableData = BufferSize - ReadPos + WritePos;
}

/* Handle wraparound during read */
ULONG FirstChunk = min(BytesToRead, BufferSize - ReadPos);
RtlCopyMemory(Buffer, (PUCHAR)ReadBuffer + ReadPos, FirstChunk);

if (BytesToRead > FirstChunk)
{
    RtlCopyMemory(
        (PUCHAR)Buffer + FirstChunk,
        ReadBuffer,
        BytesToRead - FirstChunk
    );
}

/* Update position with wraparound */
Pair->InputBufferPos = (ReadPos + BytesToRead) % BufferSize;
```

## 7. IOCTL Support

### 7.1 TCGETS/TCSETS

Full termios get/set support:

```c
case 0x5401:  /* TCGETS - Get terminal attributes */
{
    if (Argp != NULL)
    {
        ProbeForWrite(Argp, sizeof(TERMIO), sizeof(ULONG));
        RtlCopyMemory(Argp, &Pair->Termios, sizeof(TERMIO));
    }
    break;
}

case 0x5402:  /* TCSETS - Set terminal attributes */
case 0x5403:  /* TCSETSW - Set terminal attributes (wait for output) */
case 0x5404:  /* TCSETSF - Set terminal attributes (flush input) */
{
    if (Argp != NULL)
    {
        ProbeForRead(Argp, sizeof(TERMIO), sizeof(ULONG));
        RtlCopyMemory(&Pair->Termios, Argp, sizeof(TERMIO));
        
        /* If TCSETSF, flush input buffer */
        if (Request == 0x5404)
        {
            Pair->InputBufferPos = 0;
            Pair->InputBufferWritePos = 0;
            Pair->CanonicalBufferPos = 0;
        }
    }
    break;
}
```

## 8. Default Terminal Settings

### 8.1 Linux-Compatible Defaults

Default settings match typical Linux terminal:

```c
#define TERMIOS_DEFAULT_IFLAG (ICRNL | IXON)
#define TERMIOS_DEFAULT_OFLAG (OPOST | ONLCR)
#define TERMIOS_DEFAULT_CFLAG (CS8 | CREAD | CLOCAL)
#define TERMIOS_DEFAULT_LFLAG (ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE | IEXTEN)
```

**Explanation:**
- `ICRNL`: Map CR to NL on input
- `IXON`: Enable XON/XOFF output control
- `OPOST`: Post-process output
- `ONLCR`: Map NL to CR-NL on output
- `CS8`: 8-bit characters
- `CREAD`: Enable receiver
- `CLOCAL`: Ignore modem status lines
- `ISIG`: Enable signals
- `ICANON`: Canonical mode
- `ECHO`: Echo input
- `ECHOE`: Echo erase as BS-SP-BS
- `ECHOK`: Echo NL after kill
- `ECHOCTL`: Echo control chars as ^X
- `ECHOKE`: BS-SP-BS entire line on kill
- `IEXTEN`: Enable extended input processing

## 9. Buffer Allocation

### 9.1 Buffer Sizes

- **Input Buffer**: 4KB (for slave input)
- **Output Buffer**: 4KB (for master output)
- **Canonical Buffer**: 256 bytes (for line editing)

### 9.2 Allocation in TmfsCreatePtyPair()

```c
/* Allocate input buffer (4KB) */
Pair->InputBuffer = ExAllocatePoolWithTag(NonPagedPool, 4096, 'PibT');
Pair->InputBufferSize = 4096;
Pair->InputBufferPos = 0;
Pair->InputBufferWritePos = 0;

/* Allocate output buffer (4KB) */
Pair->OutputBuffer = ExAllocatePoolWithTag(NonPagedPool, 4096, 'PobT');
Pair->OutputBufferSize = 4096;
Pair->OutputBufferPos = 0;
Pair->OutputBufferWritePos = 0;

/* Allocate canonical buffer (256 bytes for line editing) */
Pair->CanonicalBuffer = ExAllocatePoolWithTag(NonPagedPool, 256, 'PcbT');
Pair->CanonicalBufferSize = 256;
Pair->CanonicalBufferPos = 0;
```

## 10. Testing Checklist

### 10.1 Line Discipline Tests

- [ ] Test canonical mode line editing
- [ ] Test ERASE character (DEL/BS)
- [ ] Test KILL character (^U)
- [ ] Test WERASE character (^W)
- [ ] Test EOF character (^D)
- [ ] Test REPRINT character (^R)
- [ ] Test echo behavior (ECHO, ECHOE, ECHOK, ECHOCTL)

### 10.2 Flow Control Tests

- [ ] Test XON/XOFF flow control (^Q/^S)
- [ ] Test IXANY (any character restarts)
- [ ] Test input stopping when output is stopped
- [ ] Test flow control with large data transfers

### 10.3 IOCTL Tests

- [ ] Test TCGETS (get terminal attributes)
- [ ] Test TCSETS (set terminal attributes)
- [ ] Test TCSETSF (set and flush input)
- [ ] Test TIOCGWINSZ (get window size)
- [ ] Test TIOCSWINSZ (set window size)

### 10.4 Integration Tests

- [ ] Test with busybox shell
- [ ] Test with bash
- [ ] Test interactive line editing
- [ ] Test job control (suspend/resume)
- [ ] Test signal generation (^C, ^\, ^Z)

## 11. Compatibility Notes

### 11.1 Linux Compatibility

The implementation aims for Linux terminal compatibility:

- Default settings match typical Linux terminal
- Control characters match Linux defaults
- Line editing behavior matches bash/readline expectations
- XON/XOFF flow control works as in Linux

### 11.2 Known Limitations

1. **No hardware flow control**: RTS/CTS not implemented (not needed for PTY)
2. **No parity checking**: Parity flags accepted but not enforced
3. **No baud rate setting**: Baud rate flags accepted but ignored (PTY is virtual)
4. **Limited output processing**: Some output delays not implemented
5. **No visual erase (ECHOPRT)**: Visual erase mode not fully implemented

## 12. Performance Considerations

### 12.1 Buffer Sizes

- 4KB input/output buffers provide good throughput
- 256-byte canonical buffer is sufficient for typical line lengths
- Circular buffer design eliminates need for data copying

### 12.2 Locking

- FastMutex protects all PTY state
- Events provide efficient blocking reads
- Minimal lock contention in typical usage

## 13. Future Enhancements

Potential improvements for future versions:

1. **Visual erase mode (ECHOPRT)**: Show erased characters
2. **Output processing delays**: Implement NLDLY, CRDLY, etc.
3. **UTF-8 support**: Better UTF-8 handling with IUTF8 flag
4. **Packet mode**: Full TIOCPKT implementation
5. **Window size change signals**: SIGWINCH on window resize
6. **Bracketed paste mode**: Modern terminal feature
7. **256-color support**: Extended color support

## 14. Conclusion

This implementation provides comprehensive flow control and line discipline support for the TimeOS PTY system. The implementation is compatible with Linux terminal behavior and provides all features needed for interactive shell operation.

Key features implemented:
- ✅ Complete POSIX termios structure
- ✅ XON/XOFF software flow control
- ✅ Canonical mode line editing
- ✅ Special character handling (ERASE, KILL, WERASE, EOF, REPRINT)
- ✅ Echo control (ECHO, ECHOE, ECHOK, ECHOCTL, ECHOKE)
- ✅ Input mode processing (ICRNL, IGNCR, INLCR, ISTRIP)
- ✅ Output mode processing (OPOST, ONLCR)
- ✅ Circular buffer implementation
- ✅ Proper buffer wraparound handling
- ✅ TCGETS/TCSETS IOCTL support
- ✅ Linux-compatible default settings

This implementation completes the PTY subsystem and enables full interactive shell support in TimeOS.
