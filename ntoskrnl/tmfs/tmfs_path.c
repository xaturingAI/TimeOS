/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-later)
 * FILE:            ntoskrnl/tmfs/tmfs_path.c
 * PURPOSE:         TimeOS In-Memory Filesystem - Path Resolution
 * PROGRAMMER:      TimeOS contributors
 */

#include "tmfs.h"
#define NDEBUG
#include <debug.h>

/*
 * TmfsUnicodeToAnsi
 * 
 * Convert a Unicode string to ANSI.
 */
NTSTATUS
TmfsUnicodeToAnsi(
    _In_ PUNICODE_STRING Unicode,
    _Out_ PCHAR *Ansi,
    _Out_ PULONG AnsiLength)
{
    ANSI_STRING AnsiStr;
    NTSTATUS Status;
    
    if (Unicode == NULL || Ansi == NULL || AnsiLength == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    /* Calculate required size (RtlUnicodeStringToAnsiSize takes one argument and
     * returns the size including the terminating NUL) */
    *AnsiLength = RtlUnicodeStringToAnsiSize(Unicode);
    
    /* Allocate buffer */
    *Ansi = ExAllocatePoolWithTag(NonPagedPool, *AnsiLength + 1, 'AfmT');
    if (*Ansi == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    /* Convert string */
    AnsiStr.Length = 0;
    AnsiStr.MaximumLength = (USHORT)(*AnsiLength + 1);
    AnsiStr.Buffer = *Ansi;
    
    Status = RtlUnicodeStringToAnsiString(&AnsiStr, Unicode, FALSE);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(*Ansi, 'AfmT');
        *Ansi = NULL;
        return Status;
    }
    
    /* Null-terminate */
    (*Ansi)[AnsiStr.Length] = '\0';
    *AnsiLength = AnsiStr.Length;
    
    return STATUS_SUCCESS;
}

/*
 * TmfsFreeAnsi
 * 
 * Free an ANSI string allocated by TmfsUnicodeToAnsi.
 */
VOID
TmfsFreeAnsi(
    _In_ PCHAR Ansi)
{
    if (Ansi != NULL)
    {
        ExFreePoolWithTag(Ansi, 'AfmT');
    }
}

/*
 * TmfsLookupPathAnsi
 *
 * Resolve a path to a dentry, the way Linux does: symbolic links in the
 * middle of the path are always followed, a symbolic link as the last
 * component is followed unless TMFS_LOOKUP_NOFOLLOW is given (and always when
 * the path ends in a slash). At most TMFS_MAX_SYMLINKS links per lookup.
 *
 * A path starting with '/' starts at the caller's root (its chroot, or the
 * root of its mount namespace), any other path at Base. Mount points of the
 * caller's namespace are crossed, and ".." never goes above the root. The
 * returned dentry is referenced.
 */
#define TMFS_LOOKUP_BUFFER  4096
#define TMFS_MAX_SYMLINKS   40
#define TMFS_MAX_CROSSINGS  16

PTMFS_DYNLINK_HOOK TmfsDynamicLinkHook;

BOOLEAN
TmfsLinkTarget(
    _In_ PTMFS_DENTRY Link,
    _Out_writes_(Size) PCHAR Target,
    _In_ ULONG Size)
{
    PTMFS_INODE Inode = Link->Inode;
    SIZE_T Length;

    if (Size == 0 || Inode == NULL || Inode->FileType != TMFS_FILE_SYMLINK)
    {
        return FALSE;
    }
    if (Inode->DevType == TMFS_DEV_DYNLINK)
    {
        return TmfsDynamicLinkHook != NULL && TmfsDynamicLinkHook(Link, Target, Size);
    }
    if (Inode->Data == NULL)
    {
        return FALSE;
    }
    Length = strlen((PCSTR)Inode->Data);
    if (Length + 1 > Size)
    {
        return FALSE;
    }
    RtlCopyMemory(Target, Inode->Data, Length + 1);
    return TRUE;
}

VOID
TmfsReleaseMountContext(
    _Inout_ PTMFS_MOUNT_CONTEXT Context)
{
    if (Context->MountPoint != NULL)
    {
        TmfsDereferenceDentry(Context->MountPoint);
    }
    if (Context->Root != NULL)
    {
        TmfsDereferenceDentry(Context->Root);
    }
    Context->MountPoint = NULL;
    Context->Root = NULL;
}

VOID
TmfsCopyMountContext(
    _Out_ PTMFS_MOUNT_CONTEXT To,
    _In_opt_ PCTMFS_MOUNT_CONTEXT From)
{
    To->MountPoint = NULL;
    To->Root = NULL;
    if (From != NULL && From->MountPoint != NULL && From->Root != NULL)
    {
        To->MountPoint = TmfsReferenceDentry(From->MountPoint);
        To->Root = TmfsReferenceDentry(From->Root);
    }
}

static
BOOLEAN
TmfsPlainUnder(
    _In_ PTMFS_DENTRY Dentry,
    _In_ PTMFS_DENTRY Root)
{
    ULONG Depth;

    for (Depth = 0; Dentry != NULL && Depth < 4096; Depth++, Dentry = Dentry->Parent)
    {
        if (Dentry == Root)
        {
            return TRUE;
        }
    }
    return FALSE;
}

static
VOID
TmfsCrossInto(
    _In_opt_ PTMNS_NAMESPACE Ns,
    _Inout_ PTMFS_DENTRY *Current,
    _Inout_updates_(TMFS_MAX_CROSSINGS) PTMFS_DENTRY *CrossedRoots,
    _Inout_updates_(TMFS_MAX_CROSSINGS) PTMFS_DENTRY *CrossedPoints,
    _Inout_ PULONG Crossings)
{
    PTMFS_DENTRY From = NULL, Root = TmNsCross(Ns, *Current, &From);

    if (Root == NULL)
    {
        return;
    }
    TmfsDereferenceDentry(*Current);
    *Current = Root;
    if (*Crossings < TMFS_MAX_CROSSINGS && From != NULL)
    {
        CrossedRoots[*Crossings] = TmfsReferenceDentry(Root);
        CrossedPoints[*Crossings] = From;
        (*Crossings)++;
    }
    else if (From != NULL)
    {
        TmfsDereferenceDentry(From);
    }
}

NTSTATUS
TmfsLookupPathAnsi(
    _In_ PTMFS_DENTRY Base,
    _In_ PCSTR Path,
    _In_ ULONG Flags,
    _Out_ PTMFS_DENTRY *Dentry)
{
    return TmfsLookupPathAnsiEx(Base, NULL, Path, Flags, Dentry, NULL);
}

NTSTATUS
TmfsLookupPathAnsiEx(
    _In_ PTMFS_DENTRY Base,
    _In_opt_ PCTMFS_MOUNT_CONTEXT BaseContext,
    _In_ PCSTR Path,
    _In_ ULONG Flags,
    _Out_ PTMFS_DENTRY *Dentry,
    _Out_opt_ PTMFS_MOUNT_CONTEXT Context)
{
    CHAR DynamicTarget[64];
    PTMFS_SUPERBLOCK Superblock = TmfsGetSuperblock();
    PTMFS_DENTRY FsRoot;
    PTMFS_DENTRY Current;
    PTMFS_DENTRY Next;
    PTMFS_DENTRY ViewRoot = NULL;
    PTMNS_NAMESPACE Ns = NULL;
    PTMFS_DENTRY CrossedRoots[TMFS_MAX_CROSSINGS], CrossedPoints[TMFS_MAX_CROSSINGS];
    ULONG Crossings = 0;
    PCHAR Work, Other, Position;
    SIZE_T Length;
    ULONG Links = 0;
    BOOLEAN MustBeDirectory = FALSE;
    NTSTATUS Status = STATUS_SUCCESS;

    if (Context != NULL)
    {
        Context->MountPoint = NULL;
        Context->Root = NULL;
    }
    if (Base == NULL || Path == NULL || Dentry == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *Dentry = NULL;

    Length = strlen(Path);
    if (Length >= TMFS_LOOKUP_BUFFER)
    {
        return STATUS_NAME_TOO_LONG;
    }

    /* Two buffers: the path still to walk, and room to splice a link target in */
    Work = ExAllocatePoolWithTag(PagedPool, 2 * TMFS_LOOKUP_BUFFER, 'AfmT');
    if (Work == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Other = Work + TMFS_LOOKUP_BUFFER;
    RtlCopyMemory(Work, Path, Length + 1);

    if (TmfsViewHook != NULL)
    {
        TmfsViewHook(&Ns, &ViewRoot);
    }
    FsRoot = (ViewRoot != NULL) ? ViewRoot :
             (Superblock != NULL && Superblock->Root != NULL) ? Superblock->Root : Base;

    Current = (Work[0] == '/') ? FsRoot : Base;
    TmfsReferenceDentry(Current);
    if (Work[0] != '/' && BaseContext != NULL && BaseContext->Root != NULL && BaseContext->MountPoint != NULL &&
        TmfsPlainUnder(Base, BaseContext->Root))
    {
        CrossedRoots[0] = TmfsReferenceDentry(BaseContext->Root);
        CrossedPoints[0] = TmfsReferenceDentry(BaseContext->MountPoint);
        Crossings = 1;
    }
    TmfsCrossInto(Ns, &Current, CrossedRoots, CrossedPoints, &Crossings);
    Position = Work;

    for (;;)
    {
        PCHAR Component, Rest;
        ULONG ComponentLength;
        BOOLEAN IsLast, SlashAfter;

        while (*Position == '/')
        {
            Position++;
        }
        if (*Position == '\0')
        {
            break;
        }
        Component = Position;
        while (*Position != '\0' && *Position != '/')
        {
            Position++;
        }
        ComponentLength = (ULONG)(Position - Component);
        SlashAfter = (*Position == '/');
        Rest = Position;
        while (*Rest == '/')
        {
            Rest++;
        }
        IsLast = (*Rest == '\0');
        MustBeDirectory = SlashAfter;

        if (Current->Inode == NULL || Current->Inode->FileType != TMFS_FILE_DIRECTORY)
        {
            Status = STATUS_NOT_A_DIRECTORY;
            break;
        }

        if (ComponentLength == 1 && Component[0] == '.')
        {
            continue;
        }
        if (ComponentLength == 2 && Component[0] == '.' && Component[1] == '.')
        {
            PTMFS_DENTRY Parent;

            if (Current == FsRoot)
            {
                continue;
            }
            while (Crossings != 0 && CrossedRoots[Crossings - 1] == Current)
            {
                Crossings--;
                TmfsDereferenceDentry(Current);
                Current = CrossedPoints[Crossings];
                TmfsDereferenceDentry(CrossedRoots[Crossings]);
                if (Current == FsRoot)
                {
                    break;
                }
            }
            if (Current == FsRoot)
            {
                continue;
            }
            Parent = TmNsViewParent(Ns, FsRoot, Current);
            TmfsDereferenceDentry(Current);
            Current = Parent;
            TmfsCrossInto(Ns, &Current, CrossedRoots, CrossedPoints, &Crossings);
            continue;
        }

        Next = TmfsLookupDentry(Current, Component, ComponentLength);
        if (Next == NULL)
        {
            Status = STATUS_OBJECT_NAME_NOT_FOUND;
            break;
        }

        if (Next->Inode != NULL && Next->Inode->FileType == TMFS_FILE_SYMLINK &&
            (!IsLast || SlashAfter || !(Flags & TMFS_LOOKUP_NOFOLLOW)))
        {
            PCSTR Target = (PCSTR)Next->Inode->Data;
            SIZE_T TargetLength, RestLength;
            PCHAR Swap;

            if (Next->Inode->DevType == TMFS_DEV_DYNLINK)
            {
                Target = TmfsLinkTarget(Next, DynamicTarget, sizeof(DynamicTarget)) ? DynamicTarget : NULL;
            }

            if (++Links > TMFS_MAX_SYMLINKS)
            {
                TmfsDereferenceDentry(Next);
                Status = STATUS_TOO_MANY_LINKS;
                break;
            }
            if (Target == NULL || Target[0] == '\0')
            {
                TmfsDereferenceDentry(Next);
                Status = STATUS_OBJECT_NAME_NOT_FOUND;
                break;
            }
            TargetLength = strlen(Target);
            RestLength = strlen(Position);      /* starts with '/' or is empty */
            if (TargetLength + RestLength >= TMFS_LOOKUP_BUFFER)
            {
                TmfsDereferenceDentry(Next);
                Status = STATUS_NAME_TOO_LONG;
                break;
            }
            RtlCopyMemory(Other, Target, TargetLength);
            RtlCopyMemory(Other + TargetLength, Position, RestLength + 1);
            TmfsDereferenceDentry(Next);

            Swap = Work; Work = Other; Other = Swap;
            Position = Work;
            if (Work[0] == '/')
            {
                TmfsDereferenceDentry(Current);
                Current = FsRoot;
                TmfsReferenceDentry(Current);
                TmfsCrossInto(Ns, &Current, CrossedRoots, CrossedPoints, &Crossings);
            }
            /* a relative target continues from the directory holding the link */
            continue;
        }

        TmfsDereferenceDentry(Current);
        Current = Next;
        TmfsCrossInto(Ns, &Current, CrossedRoots, CrossedPoints, &Crossings);
    }

    if (NT_SUCCESS(Status) && Context != NULL)
    {
        ULONG Index;

        for (Index = Crossings; Index > 0; Index--)
        {
            if (TmfsPlainUnder(Current, CrossedRoots[Index - 1]))
            {
                Context->Root = TmfsReferenceDentry(CrossedRoots[Index - 1]);
                Context->MountPoint = TmfsReferenceDentry(CrossedPoints[Index - 1]);
                break;
            }
        }
    }
    while (Crossings != 0)
    {
        Crossings--;
        TmfsDereferenceDentry(CrossedRoots[Crossings]);
        TmfsDereferenceDentry(CrossedPoints[Crossings]);
    }
    if (ViewRoot != NULL)
    {
        TmfsDereferenceDentry(ViewRoot);
    }
    TmNsRelease(Ns);

    if (NT_SUCCESS(Status) && MustBeDirectory &&
        (Current->Inode == NULL || Current->Inode->FileType != TMFS_FILE_DIRECTORY))
    {
        Status = STATUS_NOT_A_DIRECTORY;
    }

    ExFreePoolWithTag(Work < Other ? Work : Other, 'AfmT');

    if (!NT_SUCCESS(Status))
    {
        TmfsDereferenceDentry(Current);
        return Status;
    }
    *Dentry = Current;
    return STATUS_SUCCESS;
}

/*
 * TmfsLookupPath
 *
 * Resolve a path given as a counted Unicode string. Symbolic links are
 * followed (see TmfsLookupPathAnsi).
 */
NTSTATUS
TmfsLookupPath(
    _In_ PTMFS_DENTRY Root,
    _In_ PUNICODE_STRING Path,
    _Out_ PTMFS_DENTRY *Dentry)
{
    PCHAR AnsiPath;
    ULONG PathLength;
    NTSTATUS Status;

    if (Root == NULL || Path == NULL || Dentry == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Status = TmfsUnicodeToAnsi(Path, &AnsiPath, &PathLength);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMFS: Failed to convert path to ANSI: 0x%lx\n", Status);
        return Status;
    }
    Status = TmfsLookupPathAnsi(Root, AnsiPath, 0, Dentry);
    TmfsFreeAnsi(AnsiPath);
    return Status;
}
