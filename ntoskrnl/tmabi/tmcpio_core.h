/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmcpio_core.h
 * PURPOSE:         Reader for cpio "newc" archives (the Linux initramfs format),
 *                  with no kernel dependencies (also built by the host test
 *                  tests/host/tmcpio).
 */

#ifndef TMCPIO_CORE_H
#define TMCPIO_CORE_H

typedef __SIZE_TYPE__ TM_CPIO_SZ;

#define TM_CPIO_OK              0
#define TM_CPIO_BAD_MAGIC       1
#define TM_CPIO_TRUNCATED       2
#define TM_CPIO_BAD_NAME        3
#define TM_CPIO_NO_TRAILER      4
#define TM_CPIO_STOPPED         5

typedef struct _TM_CPIO_ENTRY
{
    const char *Name;
    unsigned int NameLength;
    unsigned int Mode;
    unsigned int Nlink;
    unsigned int Mtime;
    const unsigned char *Data;
    TM_CPIO_SZ DataSize;
} TM_CPIO_ENTRY;

typedef int (*TM_CPIO_CALLBACK)(void *Context, const TM_CPIO_ENTRY *Entry);

int TmCpioWalk(const unsigned char *Archive, TM_CPIO_SZ Size, TM_CPIO_CALLBACK Callback, void *Context);

#endif
