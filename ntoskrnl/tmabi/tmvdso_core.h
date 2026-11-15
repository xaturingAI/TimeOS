/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmvdso_core.h
 * PURPOSE:         Builds the Linux vDSO ELF image, with no kernel dependencies
 *                  (also built by the host test tests/host/tmvdso).
 *                  Design: docs/design/linux-vdso.md.
 */

#ifndef TMVDSO_CORE_H
#define TMVDSO_CORE_H

typedef __SIZE_TYPE__ TM_VDSO_SZ;

typedef struct _TM_VDSO_SYMBOL
{
    const char *Name;
    unsigned int Offset;
    unsigned int Size;
    unsigned char Weak;
} TM_VDSO_SYMBOL;

#define TM_VDSO_IMAGE_MAX 4096

TM_VDSO_SZ TmVdsoBuild(unsigned char *Out, TM_VDSO_SZ OutSize,
                       const unsigned char *Code, TM_VDSO_SZ CodeSize,
                       const TM_VDSO_SYMBOL *Symbols, unsigned int Count,
                       unsigned int LinuxVersion);

unsigned int TmVdsoElfHash(const char *Name);

unsigned int TmVdsoMakeSymbols(const unsigned int *Table, unsigned int GetcpuIndex,
                               TM_VDSO_SYMBOL Out[10]);

#endif
