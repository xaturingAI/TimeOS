/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmcpio_core.c
 * PURPOSE:         Reader for cpio "newc" archives. Written from the format
 *                  description in cpio(5) (110-byte header of "070701" and 13
 *                  eight-digit hexadecimal fields, name and data each padded
 *                  to 4 bytes, "TRAILER!!!" last). Checked by tests/host/tmcpio.
 */

#include "tmcpio_core.h"

#define TM_CPIO_HEADER 110

static int
TmCpioHex(const unsigned char *Text, unsigned int *Value)
{
    unsigned int v = 0, i;

    for (i = 0; i < 8; i++)
    {
        unsigned char c = Text[i];

        v <<= 4;
        if (c >= '0' && c <= '9')
        {
            v |= (unsigned int)(c - '0');
        }
        else if (c >= 'a' && c <= 'f')
        {
            v |= (unsigned int)(c - 'a' + 10);
        }
        else if (c >= 'A' && c <= 'F')
        {
            v |= (unsigned int)(c - 'A' + 10);
        }
        else
        {
            return 0;
        }
    }
    *Value = v;
    return 1;
}

static TM_CPIO_SZ
TmCpioPad(TM_CPIO_SZ Offset)
{
    return (Offset + 3) & ~(TM_CPIO_SZ)3;
}

int
TmCpioWalk(const unsigned char *Archive, TM_CPIO_SZ Size, TM_CPIO_CALLBACK Callback, void *Context)
{
    static const unsigned char Magic[6] = { '0', '7', '0', '7', '0', '1' };
    static const char Trailer[] = "TRAILER!!!";
    TM_CPIO_SZ Pos = 0;

    for (;;)
    {
        unsigned int Fields[13], i;
        TM_CPIO_SZ NameStart, NameEnd, DataStart;
        TM_CPIO_ENTRY Entry;

        if (Pos > Size || Size - Pos < TM_CPIO_HEADER)
        {
            return TM_CPIO_TRUNCATED;
        }
        for (i = 0; i < 6; i++)
        {
            if (Archive[Pos + i] != Magic[i])
            {
                return TM_CPIO_BAD_MAGIC;
            }
        }
        for (i = 0; i < 13; i++)
        {
            if (!TmCpioHex(Archive + Pos + 6 + 8 * i, &Fields[i]))
            {
                return TM_CPIO_BAD_MAGIC;
            }
        }
        NameStart = Pos + TM_CPIO_HEADER;
        if (Fields[11] == 0 || Fields[11] > 4096 || Fields[11] > Size - NameStart)
        {
            return Fields[11] == 0 || Fields[11] > 4096 ? TM_CPIO_BAD_NAME : TM_CPIO_TRUNCATED;
        }
        NameEnd = NameStart + Fields[11];
        if (Archive[NameEnd - 1] != 0)
        {
            return TM_CPIO_BAD_NAME;
        }
        for (i = 0; i + 1 < Fields[11]; i++)
        {
            if (Archive[NameStart + i] == 0)
            {
                return TM_CPIO_BAD_NAME;
            }
        }
        DataStart = TmCpioPad(NameEnd);
        if (DataStart > Size || Fields[6] > Size - DataStart)
        {
            return TM_CPIO_TRUNCATED;
        }

        Entry.Name = (const char *)Archive + NameStart;
        Entry.NameLength = Fields[11] - 1;
        if (Entry.NameLength == sizeof(Trailer) - 1)
        {
            for (i = 0; i < Entry.NameLength && Entry.Name[i] == Trailer[i]; i++)
            {
            }
            if (i == Entry.NameLength)
            {
                return TM_CPIO_OK;
            }
        }
        Entry.Mode = Fields[1];
        Entry.Nlink = Fields[4];
        Entry.Mtime = Fields[5];
        Entry.Data = Archive + DataStart;
        Entry.DataSize = Fields[6];
        if (Callback(Context, &Entry) != 0)
        {
            return TM_CPIO_STOPPED;
        }
        Pos = TmCpioPad(DataStart + Fields[6]);
        if (Pos >= Size)
        {
            return TM_CPIO_NO_TRAILER;
        }
    }
}
