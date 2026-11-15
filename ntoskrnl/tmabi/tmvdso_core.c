/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmvdso_core.c
 * PURPOSE:         Builds the Linux vDSO ELF image (linux-vdso.so.1). Written
 *                  from the System V ELF gABI and the LSB symbol versioning
 *                  specification. Checked by tests/host/tmvdso.
 */

#include "tmvdso_core.h"
#include "tmvdso_code.h"

#define TM_VDSO_PHNUM       4
#define TM_VDSO_SHNUM       10
#define TM_VDSO_DYNNUM      10
#define TM_VDSO_TEXT_INDEX  8
#define TM_VDSO_MAX_SYMS    32
#define TM_VDSO_STRTAB_MAX  512

static const char TmVdsoSoname[] = "linux-vdso.so.1";
static const char TmVdsoVersion[] = "LINUX_2.6";
static const char TmVdsoShstrtab[] =
    "\0.hash\0.dynsym\0.dynstr\0.gnu.version\0.gnu.version_d\0.note\0.dynamic\0.text\0.shstrtab";
static const unsigned int TmVdsoShName[TM_VDSO_SHNUM] = { 0, 1, 7, 15, 23, 36, 51, 57, 66, 72 };

typedef struct _TM_VDSO_WRITER
{
    unsigned char *Out;
    TM_VDSO_SZ Size;
    TM_VDSO_SZ Pos;
    int Bad;
} TM_VDSO_WRITER;

static void
TmVdsoPut(TM_VDSO_WRITER *W, TM_VDSO_SZ At, unsigned long long Value, unsigned int Bytes)
{
    unsigned int i;

    if (At > W->Size || Bytes > W->Size - At)
    {
        W->Bad = 1;
        return;
    }
    for (i = 0; i < Bytes; i++)
    {
        W->Out[At + i] = (unsigned char)(Value >> (8 * i));
    }
}

static TM_VDSO_SZ
TmVdsoAlign(TM_VDSO_WRITER *W, TM_VDSO_SZ Alignment)
{
    W->Pos = (W->Pos + Alignment - 1) & ~(Alignment - 1);
    return W->Pos;
}

static void
TmVdsoBytes(TM_VDSO_WRITER *W, const void *Data, TM_VDSO_SZ Length)
{
    TM_VDSO_SZ i;

    if (W->Pos > W->Size || Length > W->Size - W->Pos)
    {
        W->Bad = 1;
        return;
    }
    for (i = 0; i < Length; i++)
    {
        W->Out[W->Pos + i] = ((const unsigned char *)Data)[i];
    }
    W->Pos += Length;
}

static TM_VDSO_SZ
TmVdsoStrlen(const char *s)
{
    TM_VDSO_SZ n = 0;

    while (s[n] != 0)
    {
        n++;
    }
    return n;
}

unsigned int
TmVdsoElfHash(const char *Name)
{
    unsigned int h = 0, g;

    while (*Name != 0)
    {
        h = (h << 4) + (unsigned char)*Name++;
        g = h & 0xf0000000U;
        if (g != 0)
        {
            h ^= g >> 24;
        }
        h &= ~g;
    }
    return h;
}

static void
TmVdsoSection(TM_VDSO_WRITER *W, TM_VDSO_SZ Table, unsigned int Index, unsigned int Type,
              unsigned long long Flags, TM_VDSO_SZ Offset, TM_VDSO_SZ Size, unsigned int Link,
              unsigned int Info, unsigned long long Align, unsigned long long EntSize)
{
    TM_VDSO_SZ At = Table + (TM_VDSO_SZ)Index * 64;

    TmVdsoPut(W, At + 0, TmVdsoShName[Index], 4);
    TmVdsoPut(W, At + 4, Type, 4);
    TmVdsoPut(W, At + 8, Flags, 8);
    TmVdsoPut(W, At + 16, (Flags & 2) ? Offset : 0, 8);
    TmVdsoPut(W, At + 24, Offset, 8);
    TmVdsoPut(W, At + 32, Size, 8);
    TmVdsoPut(W, At + 40, Link, 4);
    TmVdsoPut(W, At + 44, Info, 4);
    TmVdsoPut(W, At + 48, Align, 8);
    TmVdsoPut(W, At + 56, EntSize, 8);
}

static void
TmVdsoProgram(TM_VDSO_WRITER *W, unsigned int Index, unsigned int Type, unsigned int Flags,
              TM_VDSO_SZ Offset, TM_VDSO_SZ Size, unsigned long long Align)
{
    TM_VDSO_SZ At = 64 + (TM_VDSO_SZ)Index * 56;

    TmVdsoPut(W, At + 0, Type, 4);
    TmVdsoPut(W, At + 4, Flags, 4);
    TmVdsoPut(W, At + 8, Offset, 8);
    TmVdsoPut(W, At + 16, Offset, 8);
    TmVdsoPut(W, At + 24, Offset, 8);
    TmVdsoPut(W, At + 32, Size, 8);
    TmVdsoPut(W, At + 40, Size, 8);
    TmVdsoPut(W, At + 48, Align, 8);
}

TM_VDSO_SZ
TmVdsoBuild(unsigned char *Out, TM_VDSO_SZ OutSize,
            const unsigned char *Code, TM_VDSO_SZ CodeSize,
            const TM_VDSO_SYMBOL *Symbols, unsigned int Count,
            unsigned int LinuxVersion)
{
    static const unsigned char Ident[16] = { 0x7f, 'E', 'L', 'F', 2, 1, 1, 0 };
    static const unsigned char NoteName[8] = { 'L', 'i', 'n', 'u', 'x', 0, 0, 0 };
    TM_VDSO_WRITER W;
    char Strtab[TM_VDSO_STRTAB_MAX];
    unsigned int NameOffset[TM_VDSO_MAX_SYMS];
    unsigned int Bucket[TM_VDSO_MAX_SYMS + 1], Chain[TM_VDSO_MAX_SYMS + 1];
    unsigned int StrSize = 1, SonameAt, VersionAt = 0, Nsyms, Nbucket, i;
    TM_VDSO_SZ Hash, Dynsym, Dynstr, Versym, Verdef, Note, Dynamic, Text, Shstrtab, Shdr, Total;

    if (Out == 0 || Code == 0 || Symbols == 0 || Count == 0 || Count >= TM_VDSO_MAX_SYMS)
    {
        return 0;
    }
    for (i = 0; i < OutSize; i++)
    {
        Out[i] = 0;
    }
    W.Out = Out;
    W.Size = OutSize;
    W.Pos = 0;
    W.Bad = 0;

    Strtab[0] = 0;
    SonameAt = StrSize;
    for (i = 0; i <= Count + 1; i++)
    {
        const char *Name = (i == 0) ? TmVdsoSoname : (i == 1) ? TmVdsoVersion : Symbols[i - 2].Name;
        TM_VDSO_SZ Length = TmVdsoStrlen(Name) + 1;

        if (Length > TM_VDSO_STRTAB_MAX - StrSize)
        {
            return 0;
        }
        if (i == 1)
        {
            VersionAt = StrSize;
        }
        else if (i >= 2)
        {
            NameOffset[i - 2] = StrSize;
            if (Symbols[i - 2].Offset > CodeSize || Symbols[i - 2].Size > CodeSize - Symbols[i - 2].Offset)
            {
                return 0;
            }
        }
        while (Length-- != 0)
        {
            Strtab[StrSize++] = *Name++;
        }
    }

    Nsyms = Count + 1;
    Nbucket = Nsyms;
    for (i = 0; i < Nbucket; i++)
    {
        Bucket[i] = 0;
    }
    for (i = 0; i < Nsyms; i++)
    {
        Chain[i] = 0;
    }
    for (i = 1; i < Nsyms; i++)
    {
        unsigned int b = TmVdsoElfHash(Symbols[i - 1].Name) % Nbucket;

        Chain[i] = Bucket[b];
        Bucket[b] = i;
    }

    W.Pos = 64 + TM_VDSO_PHNUM * 56;

    Hash = TmVdsoAlign(&W, 8);
    TmVdsoPut(&W, W.Pos, Nbucket, 4);
    TmVdsoPut(&W, W.Pos + 4, Nsyms, 4);
    W.Pos += 8;
    for (i = 0; i < Nbucket; i++, W.Pos += 4)
    {
        TmVdsoPut(&W, W.Pos, Bucket[i], 4);
    }
    for (i = 0; i < Nsyms; i++, W.Pos += 4)
    {
        TmVdsoPut(&W, W.Pos, Chain[i], 4);
    }

    Dynsym = TmVdsoAlign(&W, 8);
    W.Pos += 24;
    for (i = 0; i < Count; i++, W.Pos += 24)
    {
        TmVdsoPut(&W, W.Pos + 0, NameOffset[i], 4);
        TmVdsoPut(&W, W.Pos + 4, ((Symbols[i].Weak ? 2U : 1U) << 4) | 2U, 1);
        TmVdsoPut(&W, W.Pos + 5, 0, 1);
        TmVdsoPut(&W, W.Pos + 6, TM_VDSO_TEXT_INDEX, 2);
        TmVdsoPut(&W, W.Pos + 16, Symbols[i].Size, 8);
    }

    Dynstr = W.Pos;
    TmVdsoBytes(&W, Strtab, StrSize);

    Versym = TmVdsoAlign(&W, 2);
    TmVdsoPut(&W, W.Pos, 0, 2);
    W.Pos += 2;
    for (i = 0; i < Count; i++, W.Pos += 2)
    {
        TmVdsoPut(&W, W.Pos, 2, 2);
    }

    Verdef = TmVdsoAlign(&W, 8);
    TmVdsoPut(&W, W.Pos + 0, 1, 2);
    TmVdsoPut(&W, W.Pos + 2, 1, 2);
    TmVdsoPut(&W, W.Pos + 4, 1, 2);
    TmVdsoPut(&W, W.Pos + 6, 1, 2);
    TmVdsoPut(&W, W.Pos + 8, TmVdsoElfHash(TmVdsoSoname), 4);
    TmVdsoPut(&W, W.Pos + 12, 20, 4);
    TmVdsoPut(&W, W.Pos + 16, 28, 4);
    TmVdsoPut(&W, W.Pos + 20, SonameAt, 4);
    TmVdsoPut(&W, W.Pos + 24, 0, 4);
    W.Pos += 28;
    TmVdsoPut(&W, W.Pos + 0, 1, 2);
    TmVdsoPut(&W, W.Pos + 2, 0, 2);
    TmVdsoPut(&W, W.Pos + 4, 2, 2);
    TmVdsoPut(&W, W.Pos + 6, 1, 2);
    TmVdsoPut(&W, W.Pos + 8, TmVdsoElfHash(TmVdsoVersion), 4);
    TmVdsoPut(&W, W.Pos + 12, 20, 4);
    TmVdsoPut(&W, W.Pos + 16, 0, 4);
    TmVdsoPut(&W, W.Pos + 20, VersionAt, 4);
    TmVdsoPut(&W, W.Pos + 24, 0, 4);
    W.Pos += 28;

    Note = TmVdsoAlign(&W, 4);
    TmVdsoPut(&W, W.Pos + 0, 6, 4);
    TmVdsoPut(&W, W.Pos + 4, 4, 4);
    TmVdsoPut(&W, W.Pos + 8, 0, 4);
    W.Pos += 12;
    TmVdsoBytes(&W, NoteName, sizeof(NoteName));
    TmVdsoPut(&W, W.Pos, LinuxVersion, 4);
    W.Pos += 4;

    Dynamic = TmVdsoAlign(&W, 8);
    {
        unsigned long long Entries[TM_VDSO_DYNNUM][2] =
        {
            { 4, 0 },
            { 5, 0 },
            { 6, 0 },
            { 10, 0 },
            { 11, 24 },
            { 14, 0 },
            { 0x6ffffff0, 0 },
            { 0x6ffffffc, 0 },
            { 0x6ffffffd, 2 },
            { 0, 0 },
        };

        Entries[0][1] = Hash;
        Entries[1][1] = Dynstr;
        Entries[2][1] = Dynsym;
        Entries[3][1] = StrSize;
        Entries[5][1] = SonameAt;
        Entries[6][1] = Versym;
        Entries[7][1] = Verdef;
        for (i = 0; i < TM_VDSO_DYNNUM; i++, W.Pos += 16)
        {
            TmVdsoPut(&W, W.Pos, Entries[i][0], 8);
            TmVdsoPut(&W, W.Pos + 8, Entries[i][1], 8);
        }
    }

    Text = TmVdsoAlign(&W, 16);
    TmVdsoBytes(&W, Code, CodeSize);
    for (i = 0; i < Count; i++)
    {
        TmVdsoPut(&W, Dynsym + 24 * (i + 1) + 8, Text + Symbols[i].Offset, 8);
    }

    Shstrtab = W.Pos;
    TmVdsoBytes(&W, TmVdsoShstrtab, sizeof(TmVdsoShstrtab));

    Shdr = TmVdsoAlign(&W, 8);
    W.Pos += TM_VDSO_SHNUM * 64;
    Total = W.Pos;
    if (W.Bad || Total > OutSize)
    {
        return 0;
    }

    TmVdsoSection(&W, Shdr, 1, 5, 2, Hash, Dynsym - Hash, 2, 0, 8, 4);
    TmVdsoSection(&W, Shdr, 2, 11, 2, Dynsym, 24 * (TM_VDSO_SZ)Nsyms, 3, 1, 8, 24);
    TmVdsoSection(&W, Shdr, 3, 3, 2, Dynstr, StrSize, 0, 0, 1, 0);
    TmVdsoSection(&W, Shdr, 4, 0x6fffffff, 2, Versym, 2 * (TM_VDSO_SZ)Nsyms, 2, 0, 2, 2);
    TmVdsoSection(&W, Shdr, 5, 0x6ffffffd, 2, Verdef, 56, 3, 2, 8, 0);
    TmVdsoSection(&W, Shdr, 6, 7, 2, Note, 24, 0, 0, 4, 0);
    TmVdsoSection(&W, Shdr, 7, 6, 2, Dynamic, TM_VDSO_DYNNUM * 16, 3, 0, 8, 16);
    TmVdsoSection(&W, Shdr, 8, 1, 6, Text, CodeSize, 0, 0, 16, 0);
    TmVdsoSection(&W, Shdr, 9, 3, 0, Shstrtab, sizeof(TmVdsoShstrtab), 0, 0, 1, 0);

    TmVdsoProgram(&W, 0, 1, 5, 0, Text + CodeSize, 4096);
    TmVdsoProgram(&W, 1, 2, 4, Dynamic, TM_VDSO_DYNNUM * 16, 8);
    TmVdsoProgram(&W, 2, 4, 4, Note, 24, 4);
    TmVdsoProgram(&W, 3, 0x6474e551, 6, 0, 0, 16);

    for (i = 0; i < 16; i++)
    {
        Out[i] = Ident[i];
    }
    TmVdsoPut(&W, 16, 3, 2);
    TmVdsoPut(&W, 18, 62, 2);
    TmVdsoPut(&W, 20, 1, 4);
    TmVdsoPut(&W, 24, Text, 8);
    TmVdsoPut(&W, 32, 64, 8);
    TmVdsoPut(&W, 40, Shdr, 8);
    TmVdsoPut(&W, 48, 0, 4);
    TmVdsoPut(&W, 52, 64, 2);
    TmVdsoPut(&W, 54, 56, 2);
    TmVdsoPut(&W, 56, TM_VDSO_PHNUM, 2);
    TmVdsoPut(&W, 58, 64, 2);
    TmVdsoPut(&W, 60, TM_VDSO_SHNUM, 2);
    TmVdsoPut(&W, 62, TM_VDSO_SHNUM - 1, 2);
    if (W.Bad)
    {
        return 0;
    }
    return Total;
}

unsigned int
TmVdsoMakeSymbols(const unsigned int *Table, unsigned int GetcpuIndex, TM_VDSO_SYMBOL Out[10])
{
    static const char *const Names[TM_VDSO_FUNCTIONS] =
    {
        "clock_gettime", "gettimeofday", "time", "getcpu", "clock_getres"
    };
    static const char *const Prefixed[TM_VDSO_FUNCTIONS] =
    {
        "__vdso_clock_gettime", "__vdso_gettimeofday", "__vdso_time", "__vdso_getcpu", "__vdso_clock_getres"
    };
    unsigned int i;

    for (i = 0; i < TM_VDSO_FUNCTIONS; i++)
    {
        unsigned int Index = (i == TM_VDSO_GETCPU_SYSCALL) ? GetcpuIndex : i;
        unsigned int Next = (Index == TM_VDSO_CLOCK_GETRES) ? TM_VDSO_GETCPU_RDPID :
                            (Index == TM_VDSO_GETCPU_RDPID || Index == TM_VDSO_GETCPU_RDTSCP) ? TM_VDSO_END :
                            Index + 1;

        Out[2 * i].Name = Prefixed[i];
        Out[2 * i + 1].Name = Names[i];
        Out[2 * i].Offset = Out[2 * i + 1].Offset = Table[Index];
        Out[2 * i].Size = Out[2 * i + 1].Size = Table[Next] - Table[Index];
        Out[2 * i].Weak = 0;
        Out[2 * i + 1].Weak = 1;
    }
    return 2 * TM_VDSO_FUNCTIONS;
}
