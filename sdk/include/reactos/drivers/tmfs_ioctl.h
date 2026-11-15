/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        sdk/include/reactos/drivers/tmfs_ioctl.h
 * PURPOSE:     Shared TMFS control-device ABI (kernel and user mode)
 */

#ifndef _TMFS_IOCTL_H_
#define _TMFS_IOCTL_H_

#define TMFS_DEVICE_PATH        L"\\Device\\TmFs"
#define TMFS_DEVICE_SYMLINK     L"\\??\\TmFs"
#define TMFS_DEVICE_USER_PATH   L"\\\\.\\TmFs"

#define TMFS_IOCTL_VERSION      0x0001
#define TMFS_LAYOUT_VERSION     0x0001

#define TMFS_MAX_PATH           512
#define TMFS_MAX_NAME           256
#define TMFS_MAX_CHILDREN       64
#define TMFS_MAX_READ           4096

#define TMFS_ENTRY_DIRECTORY    1
#define TMFS_ENTRY_FILE         2
#define TMFS_ENTRY_DEVICE       3
#define TMFS_ENTRY_SYMLINK      4
#define TMFS_ENTRY_OTHER        5

typedef struct _TMFS_VERSION_INFO {
    ULONG Major;
    ULONG Minor;
    ULONG LayoutVersion;
    ULONG Flags;
} TMFS_VERSION_INFO, *PTMFS_VERSION_INFO;

typedef struct _TMFS_ENTRY_INFO {
    WCHAR Name[TMFS_MAX_NAME];
    ULONG Type;
    ULONG Mode;
    ULONG64 Size;
    ULONG64 InodeNumber;
    ULONG LinkTargetLength;
    ULONG Reserved;
} TMFS_ENTRY_INFO, *PTMFS_ENTRY_INFO;

typedef struct _TMFS_QUERY_CHILDREN {
    WCHAR Path[TMFS_MAX_PATH];
    ULONG StartIndex;
    ULONG MaxEntries;
    ULONG TotalEntries;
    ULONG ReturnedEntries;
    TMFS_ENTRY_INFO Entries[TMFS_MAX_CHILDREN];
} TMFS_QUERY_CHILDREN, *PTMFS_QUERY_CHILDREN;

typedef struct _TMFS_QUERY_ENTRY {
    WCHAR Path[TMFS_MAX_PATH];
    TMFS_ENTRY_INFO Entry;
} TMFS_QUERY_ENTRY, *PTMFS_QUERY_ENTRY;

typedef struct _TMFS_READ_FILE {
    WCHAR Path[TMFS_MAX_PATH];
    ULONG Offset;
    ULONG Length;
    ULONG BytesRead;
    UCHAR Data[TMFS_MAX_READ];
} TMFS_READ_FILE, *PTMFS_READ_FILE;

#define IOCTL_TMFS_QUERY_VERSION \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_TMFS_QUERY_CHILDREN \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_TMFS_QUERY_ENTRY \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_TMFS_READ_FILE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)

/*
 * Terminal front end (needs the Linux personality). A front end is an NT
 * program with a screen and a keyboard. It opens the control device, sends
 * IOCTL_TMFS_TTY_OPEN once on that handle, and from then on:
 *   - every Linux program it starts (CreateProcess on an ELF file) runs on
 *     the terminal: descriptors 0, 1 and 2, controlling terminal, own session;
 *   - IOCTL_TMFS_TTY_WRITE passes typed bytes in (the kernel does line
 *     editing, echo and Ctrl-C);
 *   - IOCTL_TMFS_TTY_READ fetches bytes to show, waiting up to TimeoutMs;
 *   - IOCTL_TMFS_TTY_SET_SIZE reports the window size.
 * Closing the handle hangs the terminal up.
 */
#define TMFS_TTY_MAX_IO         1024

typedef struct _TMFS_TTY_IO {
    ULONG Length;               /* bytes in Data (in for WRITE, out for READ) */
    ULONG TimeoutMs;            /* READ: how long to wait for the first byte */
    UCHAR Data[TMFS_TTY_MAX_IO];
} TMFS_TTY_IO, *PTMFS_TTY_IO;

typedef struct _TMFS_TTY_SIZE {
    USHORT Rows;
    USHORT Columns;
} TMFS_TTY_SIZE, *PTMFS_TTY_SIZE;

#define IOCTL_TMFS_TTY_OPEN \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_TMFS_TTY_WRITE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x811, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_TMFS_TTY_READ \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x812, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_TMFS_TTY_SET_SIZE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x813, METHOD_BUFFERED, FILE_ANY_ACCESS)

#endif
