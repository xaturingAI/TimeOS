/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_creds.c
 * PURPOSE:         Linux personality: process credentials (step 1 of
 *                  docs/design/linux-users.md): real, effective, saved and
 *                  filesystem user and group ids, supplementary groups, and
 *                  the capability changes that go with them
 * PROGRAMMER:      TimeOS contributors
 *
 * Written from credentials(7), capabilities(7), setuid(2), setreuid(2),
 * setresuid(2), setfsuid(2), getgroups(2) and prctl(2) (PR_SET_KEEPCAPS);
 * checked by tests/linux-abi/l34_creds.c, whose reference run is real
 * Linux 7.3 as root of a user namespace with uids and gids 0-65536 mapped
 * (unshare --map-root-user --map-auto), where these rules are the same as
 * for real root.
 *
 * Kept per process (shared by its threads), copied by fork and kept by
 * execve. A process that does not come from a Linux parent starts as root
 * (all ids 0). Changing ids needs CAP_SETUID / CAP_SETGID in the effective
 * set, or the new id must be one the process already has, as on Linux.
 * Set-user-ID files have no effect at execve (design 3.4).
 *
 * Capabilities on uid changes: leaving effective uid 0 clears the effective
 * set; when no uid is 0 any more the permitted set is cleared too (unless
 * PR_SET_KEEPCAPS); becoming effective uid 0 again gives effective =
 * permitted; filesystem uid 0 -> other clears the file capabilities from
 * the effective set and the reverse restores them from permitted. At
 * execve: real or effective uid 0 gets all capabilities permitted (and
 * effective if the effective uid is 0); others get none (no ambient set
 * and no file capabilities yet).
 *
 * Nothing checks file permissions yet: that is step 2.
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_EPERM        1
#define TM_ENOMEM       12
#define TM_EFAULT       14
#define TM_EINVAL       22

#define TM_CAP_CHOWN            0
#define TM_CAP_DAC_OVERRIDE     1
#define TM_CAP_DAC_READ_SEARCH  2
#define TM_CAP_FOWNER           3
#define TM_CAP_FSETID           4
#define TM_CAP_SETGID           6
#define TM_CAP_SETUID           7
#define TM_CAP_LINUX_IMMUTABLE  9
#define TM_CAP_MKNOD            27
#define TM_CAP_MAC_OVERRIDE     32
#define TM_CAP_FS_MASK  ((1ULL << TM_CAP_CHOWN) | (1ULL << TM_CAP_DAC_OVERRIDE) | (1ULL << TM_CAP_DAC_READ_SEARCH) | \
                         (1ULL << TM_CAP_FOWNER) | (1ULL << TM_CAP_FSETID) | (1ULL << TM_CAP_LINUX_IMMUTABLE) | \
                         (1ULL << TM_CAP_MKNOD) | (1ULL << TM_CAP_MAC_OVERRIDE))

#define TM_NGROUPS_MAX  65536
#define TM_NO_ID        0xFFFFFFFF
#define TM_GROUPS_TAG   'rGmT'

typedef struct _TM_LINUX_GROUPS
{
    volatile LONG Refs;
    ULONG Count;
    ULONG Ids[ANYSIZE_ARRAY];
} TM_LINUX_GROUPS, *PTM_LINUX_GROUPS;

enum { TmReal = 0, TmEffective = 1, TmSaved = 2, TmFs = 3 };

static
PTM_LINUX_PROCESS_DATA
TmCredsData(VOID)
{
    return PsGetCurrentProcess()->AbiProcessData;
}

/* ------------------------------------------------------------------ groups */

VOID
TmLinuxGroupsReference(
    _In_opt_ PVOID Groups)
{
    if (Groups != NULL)
    {
        InterlockedIncrement(&((PTM_LINUX_GROUPS)Groups)->Refs);
    }
}

VOID
TmLinuxGroupsRelease(
    _In_opt_ PVOID Groups)
{
    if (Groups != NULL && InterlockedDecrement(&((PTM_LINUX_GROUPS)Groups)->Refs) == 0)
    {
        ExFreePoolWithTag(Groups, TM_GROUPS_TAG);
    }
}

/* Is Gid the filesystem group or a supplementary group of Data? */
BOOLEAN
TmLinuxInGroup(
    _In_ PTM_LINUX_PROCESS_DATA Data,
    _In_ ULONG Gid)
{
    PTM_LINUX_GROUPS Groups;
    ULONG Low, High;

    if (Data->Gid[TmFs] == Gid)
    {
        return TRUE;
    }
    Groups = Data->Groups;
    if (Groups == NULL)
    {
        return FALSE;
    }
    /* Sorted: a binary search */
    Low = 0;
    High = Groups->Count;
    while (Low < High)
    {
        ULONG Middle = (Low + High) / 2;

        if (Groups->Ids[Middle] == Gid) return TRUE;
        if (Groups->Ids[Middle] < Gid) Low = Middle + 1; else High = Middle;
    }
    return FALSE;
}

LONG_PTR
TmLinuxSysGetgroups(
    _In_ LONG Size,
    _Out_opt_ PULONG UserList)
{
    PTM_LINUX_PROCESS_DATA Data = TmCredsData();
    PTM_LINUX_GROUPS Groups = (Data != NULL) ? Data->Groups : NULL;
    ULONG Count = (Groups != NULL) ? Groups->Count : 0;

    if (Size < 0)
    {
        return -TM_EINVAL;
    }
    if (Size == 0)
    {
        return (LONG_PTR)Count;
    }
    if ((ULONG)Size < Count)
    {
        return -TM_EINVAL;
    }
    if (Count != 0 && TmLinuxCopyToUser(UserList, Groups->Ids, Count * sizeof(ULONG), 4) != 0)
    {
        return -TM_EFAULT;
    }
    return (LONG_PTR)Count;
}

static
VOID
TmGroupsSort(
    _Inout_updates_(Count) PULONG Ids,
    _In_ ULONG Count)
{
    ULONG Gap, i, j;

    /* Shell sort: up to 65536 ids, no recursion */
    for (Gap = Count / 2; Gap > 0; Gap /= 2)
    {
        for (i = Gap; i < Count; i++)
        {
            ULONG Value = Ids[i];

            for (j = i; j >= Gap && Ids[j - Gap] > Value; j -= Gap)
            {
                Ids[j] = Ids[j - Gap];
            }
            Ids[j] = Value;
        }
    }
}

LONG_PTR
TmLinuxSysSetgroups(
    _In_ LONG Size,
    _In_opt_ PULONG UserList)
{
    PTM_LINUX_PROCESS_DATA Data = TmCredsData();
    PTM_LINUX_GROUPS Groups = NULL, Old;
    ULONG i;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    if (Size < 0 || Size > TM_NGROUPS_MAX)
    {
        return -TM_EINVAL;
    }
    if (!TmLinuxCapable(TM_CAP_SETGID))
    {
        return -TM_EPERM;
    }
    if (Size != 0)
    {
        Groups = ExAllocatePoolWithTag(PagedPool, FIELD_OFFSET(TM_LINUX_GROUPS, Ids) + (SIZE_T)Size * sizeof(ULONG),
                                       TM_GROUPS_TAG);
        if (Groups == NULL)
        {
            return -TM_ENOMEM;
        }
        Groups->Refs = 1;
        Groups->Count = (ULONG)Size;
        if (TmLinuxCopyFromUser(Groups->Ids, UserList, (SIZE_T)Size * sizeof(ULONG), 4) != 0)
        {
            ExFreePoolWithTag(Groups, TM_GROUPS_TAG);
            return -TM_EFAULT;
        }
        for (i = 0; i < Groups->Count; i++)
        {
            if (Groups->Ids[i] == TM_NO_ID)
            {
                ExFreePoolWithTag(Groups, TM_GROUPS_TAG);
                return -TM_EINVAL;
            }
        }
        TmGroupsSort(Groups->Ids, Groups->Count);
    }
    /* Others may be reading the list (/proc/<pid>/status) */
    TmLinuxSignalLockProcessData();
    Old = Data->Groups;
    Data->Groups = Groups;
    TmLinuxSignalUnlockProcessData();
    TmLinuxGroupsRelease(Old);
    return 0;
}

/* ------------------------------------------------------------- ids, caps */

/* The capability changes for a uid change (capabilities(7)) */
static
VOID
TmCredsFixCaps(
    _Inout_ PTM_LINUX_PROCESS_DATA Data,
    _In_reads_(4) const ULONG *Old)
{
    ULONG64 Sets[3];
    const ULONG *New = Data->Uid;

    TmLinuxCapsGet(Data, Sets);
    if ((Old[TmReal] == 0 || Old[TmEffective] == 0 || Old[TmSaved] == 0) &&
        New[TmReal] != 0 && New[TmEffective] != 0 && New[TmSaved] != 0)
    {
        if (!Data->KeepCaps)
        {
            Sets[1] = 0;
        }
        Sets[0] = 0;
    }
    if (Old[TmEffective] == 0 && New[TmEffective] != 0)
    {
        Sets[0] = 0;
    }
    if (Old[TmEffective] != 0 && New[TmEffective] == 0)
    {
        Sets[0] = Sets[1];
    }
    if (Old[TmFs] == 0 && New[TmFs] != 0)
    {
        Sets[0] &= ~TM_CAP_FS_MASK;
    }
    if (Old[TmFs] != 0 && New[TmFs] == 0)
    {
        Sets[0] |= Sets[1] & TM_CAP_FS_MASK;
    }
    TmLinuxCapsPut(Data, Sets);
}

/*
 * setuid, setreuid, setresuid, setfsuid and the gid forms: Number is the
 * syscall number (105, 113, 117, 122 for uids; 106, 114, 119, 123 for gids)
 */
LONG_PTR
TmLinuxSysSetIds(
    _In_ ULONG Number,
    _In_ ULONG A,
    _In_ ULONG B,
    _In_ ULONG C)
{
    PTM_LINUX_PROCESS_DATA Data = TmCredsData();
    BOOLEAN IsUid = (Number == 105 || Number == 113 || Number == 117 || Number == 122);
    BOOLEAN Privileged = TmLinuxCapable(IsUid ? TM_CAP_SETUID : TM_CAP_SETGID);
    ULONG Old[4], New[4], i;
    PULONG Ids;

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    Ids = IsUid ? Data->Uid : Data->Gid;
    RtlCopyMemory(Old, Ids, sizeof(Old));
    RtlCopyMemory(New, Ids, sizeof(New));

#define TM_HAS(x) ((x) == Old[TmReal] || (x) == Old[TmEffective] || (x) == Old[TmSaved])
    switch (Number)
    {
        case 105:   /* setuid */
        case 106:   /* setgid */
            if (A == TM_NO_ID)
            {
                return -TM_EINVAL;
            }
            if (Privileged)
            {
                New[TmReal] = New[TmEffective] = New[TmSaved] = New[TmFs] = A;
            }
            else if (A == Old[TmReal] || A == Old[TmSaved])
            {
                New[TmEffective] = New[TmFs] = A;
            }
            else
            {
                return -TM_EPERM;
            }
            break;

        case 113:   /* setreuid */
        case 114:   /* setregid */
            if (A != TM_NO_ID)
            {
                if (!Privileged && A != Old[TmReal] && A != Old[TmEffective])
                {
                    return -TM_EPERM;
                }
                New[TmReal] = A;
            }
            if (B != TM_NO_ID)
            {
                if (!Privileged && !TM_HAS(B))
                {
                    return -TM_EPERM;
                }
                New[TmEffective] = B;
            }
            /* The saved id follows the effective one when the real id is
             * set, or the effective one is set to other than the old real */
            if (A != TM_NO_ID || (B != TM_NO_ID && B != Old[TmReal]))
            {
                New[TmSaved] = New[TmEffective];
            }
            New[TmFs] = New[TmEffective];
            break;

        case 117:   /* setresuid */
        case 119:   /* setresgid */
        {
            ULONG Want[3] = { A, B, C };

            for (i = 0; i < 3; i++)
            {
                if (Want[i] != TM_NO_ID && !Privileged && !TM_HAS(Want[i]))
                {
                    return -TM_EPERM;
                }
            }
            for (i = 0; i < 3; i++)
            {
                if (Want[i] != TM_NO_ID)
                {
                    New[i] = Want[i];
                }
            }
            New[TmFs] = New[TmEffective];
            break;
        }

        case 122:   /* setfsuid: returns the old one, whatever happens */
        case 123:   /* setfsgid */
            if (A != TM_NO_ID && (Privileged || TM_HAS(A) || A == Old[TmFs]))
            {
                New[TmFs] = A;
            }
            else
            {
                return (LONG_PTR)Old[TmFs];
            }
            break;

        default:
            return -TM_EINVAL;
    }
#undef TM_HAS

    TmLinuxSignalLockProcessData();
    RtlCopyMemory(Ids, New, sizeof(New));
    TmLinuxSignalUnlockProcessData();
    if (IsUid)
    {
        TmCredsFixCaps(Data, Old);
    }
    return (Number == 122 || Number == 123) ? (LONG_PTR)Old[TmFs] : 0;
}

/* getuid, geteuid, getgid, getegid */
LONG_PTR
TmLinuxSysGetId(
    _In_ ULONG Number)
{
    PTM_LINUX_PROCESS_DATA Data = TmCredsData();

    if (Data == NULL)
    {
        return 0;
    }
    switch (Number)
    {
        case 102: return Data->Uid[TmReal];
        case 107: return Data->Uid[TmEffective];
        case 104: return Data->Gid[TmReal];
        case 108: return Data->Gid[TmEffective];
        default:  return -TM_EINVAL;
    }
}

/* getresuid (118), getresgid (120) */
LONG_PTR
TmLinuxSysGetresid(
    _In_ ULONG Number,
    _Out_ PULONG UserReal,
    _Out_ PULONG UserEffective,
    _Out_ PULONG UserSaved)
{
    PTM_LINUX_PROCESS_DATA Data = TmCredsData();
    ULONG Ids[4] = { 0, 0, 0, 0 };

    if (Data != NULL)
    {
        RtlCopyMemory(Ids, (Number == 118) ? Data->Uid : Data->Gid, sizeof(Ids));
    }
    if (TmLinuxCopyToUser(UserReal, &Ids[TmReal], sizeof(ULONG), 4) != 0 ||
        TmLinuxCopyToUser(UserEffective, &Ids[TmEffective], sizeof(ULONG), 4) != 0 ||
        TmLinuxCopyToUser(UserSaved, &Ids[TmSaved], sizeof(ULONG), 4) != 0)
    {
        return -TM_EFAULT;
    }
    return 0;
}

/* The real uid of the current process (si_uid of the signals it sends) */
ULONG
TmLinuxCurrentUid(VOID)
{
    PTM_LINUX_PROCESS_DATA Data = TmCredsData();

    return (Data != NULL) ? Data->Uid[TmReal] : 0;
}

/* PR_GET_KEEPCAPS (7), PR_SET_KEEPCAPS (8) */
LONG_PTR
TmLinuxPrctlKeepCaps(
    _In_ LONG Option,
    _In_ ULONG64 Value)
{
    PTM_LINUX_PROCESS_DATA Data = TmCredsData();

    if (Data == NULL)
    {
        return -TM_EINVAL;
    }
    if (Option == 7)
    {
        return Data->KeepCaps ? 1 : 0;
    }
    if (Value > 1)
    {
        return -TM_EINVAL;
    }
    Data->KeepCaps = (BOOLEAN)Value;
    return 0;
}

/*
 * execve: the credentials move to the new process data. Ids and groups are
 * kept; KEEPCAPS is cleared; the capability sets are recomputed
 * (capabilities(7), with no file capabilities and no ambient set).
 */
VOID
TmLinuxCredsExec(
    _Inout_ PTM_LINUX_PROCESS_DATA New,
    _Inout_ PTM_LINUX_PROCESS_DATA Old)
{
    ULONG64 Sets[3];

    RtlCopyMemory(New->Uid, Old->Uid, sizeof(New->Uid));
    RtlCopyMemory(New->Gid, Old->Gid, sizeof(New->Gid));
    New->Groups = Old->Groups;
    Old->Groups = NULL;
    New->KeepCaps = FALSE;
    TmLinuxCapsGet(Old, Sets);
    if (New->Uid[TmReal] == 0 || New->Uid[TmEffective] == 0)
    {
        Sets[1] = TM_LINUX_CAP_ALL;     /* P' = inheritable | bounding (all) */
        Sets[0] = (New->Uid[TmEffective] == 0) ? Sets[1] : 0;
    }
    else
    {
        Sets[0] = Sets[1] = 0;
    }
    /* The filesystem ids follow the effective ones at execve */
    New->Uid[TmFs] = New->Uid[TmEffective];
    New->Gid[TmFs] = New->Gid[TmEffective];
    TmLinuxCapsPut(New, Sets);
}

/* /proc/<pid>/status: "Uid:\t..\nGid:\t..\nGroups:\t..\n" */
ULONG
TmLinuxCredsStatus(
    _In_ PTM_LINUX_PROCESS_DATA Data,
    _Out_writes_(Size) PCHAR Text,
    _In_ ULONG Size)
{
    PTM_LINUX_GROUPS Groups;
    ULONG Used, i;
    int Length;

    Length = _snprintf(Text, Size, "Uid:\t%lu\t%lu\t%lu\t%lu\nGid:\t%lu\t%lu\t%lu\t%lu\nGroups:\t",
                       Data->Uid[0], Data->Uid[1], Data->Uid[2], Data->Uid[3],
                       Data->Gid[0], Data->Gid[1], Data->Gid[2], Data->Gid[3]);
    Used = (Length < 0) ? 0 : (ULONG)Length;
    Groups = Data->Groups;
    for (i = 0; Groups != NULL && i < Groups->Count && Used + 13 < Size; i++)
    {
        Length = _snprintf(Text + Used, Size - Used, "%lu ", Groups->Ids[i]);
        Used += (Length < 0) ? 0 : (ULONG)Length;
    }
    if (Used + 1 < Size)
    {
        Text[Used++] = '\n';
    }
    Text[min(Used, Size - 1)] = '\0';
    return Used;
}
