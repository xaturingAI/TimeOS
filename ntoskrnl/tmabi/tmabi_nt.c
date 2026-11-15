/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_nt.c
 * PURPOSE:         NT ABI personality
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#define NDEBUG
#include <debug.h>

#define TMP_DOS_SIGNATURE       0x5A4D
#define TMP_DOS_E_LFANEW        0x3C
#define TMP_NT_SIGNATURE        0x00004550
#define TMP_DOS_HEADER_SIZE     0x40

static
BOOLEAN
NTAPI
NtAbiProbe(
    _In_reads_bytes_(Length) const UCHAR *Header,
    _In_ SIZE_T Length)
{
    ULONG NtHeaderOffset;
    ULONG Signature;

    if (Header == NULL || Length < TMP_DOS_HEADER_SIZE) return FALSE;

    if (Header[0] != (UCHAR)(TMP_DOS_SIGNATURE & 0xFF) ||
        Header[1] != (UCHAR)(TMP_DOS_SIGNATURE >> 8))
    {
        return FALSE;
    }

    NtHeaderOffset = *(const ULONG UNALIGNED *)(Header + TMP_DOS_E_LFANEW);

    if (NtHeaderOffset > Length || (Length - NtHeaderOffset) < sizeof(ULONG))
    {
        return FALSE;
    }

    Signature = *(const ULONG UNALIGNED *)(Header + NtHeaderOffset);
    return Signature == TMP_NT_SIGNATURE;
}

static const TM_ABI_PERSONALITY TmpNtPersonality =
{
    TM_ABI_FRAMEWORK_VERSION,
    TM_ABI_ID_NT,
    "nt",
    NtAbiProbe,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    TM_ABI_FLAG_NONE
};

PTM_ABI_PERSONALITY
NTAPI
TmAbiNtPersonality(VOID)
{
    return (PTM_ABI_PERSONALITY)&TmpNtPersonality;
}
