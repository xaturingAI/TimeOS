/*
 * PROJECT:         TimeOS
 * LICENSE:         GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:            ntoskrnl/tmabi/tmabi_linux_pexec.c
 * PURPOSE:         Linux personality: execve of a Windows (PE) program; the
 *                  Linux process stands in for the NT process it starts
 *                  (docs/design/linux-pe-exec.md)
 * PROGRAMMER:      TimeOS contributors
 */

#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include "tmabi_linux_internal.h"
#define NDEBUG
#include <debug.h>

#define TM_PEX_TAG              'xPmT'
#define TM_ENOEXEC              8
#define TM_ENOMEM               12
#define TM_E2BIG                7
#define TM_PEX_CMDLINE_MAX      32766
#define TM_PEX_CHUNK            4096
#define TM_PEX_POLL_100NS       (-100000LL)

NTSYSAPI
NTSTATUS
NTAPI
ZwCreateUserProcess(
    _Out_ PHANDLE ProcessHandle,
    _Out_ PHANDLE ThreadHandle,
    _In_ ACCESS_MASK ProcessDesiredAccess,
    _In_ ACCESS_MASK ThreadDesiredAccess,
    _In_opt_ POBJECT_ATTRIBUTES ProcessObjectAttributes,
    _In_opt_ POBJECT_ATTRIBUTES ThreadObjectAttributes,
    _In_ ULONG ProcessFlags,
    _In_ ULONG ThreadFlags,
    _In_opt_ PRTL_USER_PROCESS_PARAMETERS ProcessParameters,
    _Inout_ PPS_CREATE_INFO CreateInfo,
    _In_opt_ PPS_ATTRIBUTE_LIST AttributeList);

static volatile LONG TmPexPipeCounter;

typedef struct _TM_PEX_BUILDER
{
    PWCHAR Buffer;
    ULONG Used;
    ULONG Capacity;
    BOOLEAN Overflow;
} TM_PEX_BUILDER, *PTM_PEX_BUILDER;

static
VOID
TmPexPut(
    _Inout_ PTM_PEX_BUILDER B,
    _In_ WCHAR Char)
{
    if (B->Used + 1 < B->Capacity)
    {
        B->Buffer[B->Used++] = Char;
    }
    else
    {
        B->Overflow = TRUE;
    }
}

static
VOID
TmPexPutString(
    _Inout_ PTM_PEX_BUILDER B,
    _In_ PCWSTR Text)
{
    while (*Text != 0)
    {
        TmPexPut(B, *Text++);
    }
}

static
VOID
TmPexPutUtf8(
    _Inout_ PTM_PEX_BUILDER B,
    _In_ PCSTR Text,
    _In_ BOOLEAN Quote)
{
    ULONG Length = (ULONG)strlen(Text), i, Bytes = 0, Backslashes = 0;
    BOOLEAN NeedQuote = !Quote ? FALSE : (Length == 0);
    PWCHAR Wide;

    for (i = 0; Quote && i < Length; i++)
    {
        if (Text[i] == ' ' || Text[i] == '\t' || Text[i] == '"')
        {
            NeedQuote = TRUE;
        }
    }
    Wide = ExAllocatePoolWithTag(PagedPool, (Length + 1) * sizeof(WCHAR), TM_PEX_TAG);
    if (Wide == NULL)
    {
        B->Overflow = TRUE;
        return;
    }
    if (!NT_SUCCESS(RtlUTF8ToUnicodeN(Wide, Length * sizeof(WCHAR), &Bytes, Text, Length)))
    {
        Bytes = 0;
    }
    Length = Bytes / sizeof(WCHAR);
    if (NeedQuote)
    {
        TmPexPut(B, L'"');
    }
    for (i = 0; i < Length; i++)
    {
        if (Wide[i] == L'\\')
        {
            Backslashes++;
            continue;
        }
        if (NeedQuote && Wide[i] == L'"')
        {
            Backslashes = Backslashes * 2 + 1;
        }
        while (Backslashes != 0)
        {
            TmPexPut(B, L'\\');
            Backslashes--;
        }
        TmPexPut(B, Wide[i]);
    }
    if (NeedQuote)
    {
        Backslashes *= 2;
    }
    while (Backslashes != 0)
    {
        TmPexPut(B, L'\\');
        Backslashes--;
    }
    if (NeedQuote)
    {
        TmPexPut(B, L'"');
    }
    ExFreePoolWithTag(Wide, TM_PEX_TAG);
}

static
NTSTATUS
TmPexCreatePipe(
    _In_ ULONG Number,
    _Out_ PHANDLE ReadEnd,
    _Out_ PHANDLE WriteEnd)
{
    WCHAR NameBuffer[96];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    _snwprintf(NameBuffer, RTL_NUMBER_OF(NameBuffer), L"\\Device\\NamedPipe\\TmPeExec.%lu.%lu",
               HandleToUlong(PsGetCurrentProcessId()), Number);
    NameBuffer[RTL_NUMBER_OF(NameBuffer) - 1] = 0;
    RtlInitUnicodeString(&Name, NameBuffer);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Timeout.QuadPart = -1200000000LL;
    Status = ZwCreateNamedPipeFile(ReadEnd, GENERIC_READ | SYNCHRONIZE | FILE_WRITE_ATTRIBUTES, &Attributes, &Io,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_CREATE, FILE_SYNCHRONOUS_IO_NONALERT,
                                   FILE_PIPE_BYTE_STREAM_TYPE, FILE_PIPE_BYTE_STREAM_MODE, FILE_PIPE_QUEUE_OPERATION,
                                   1, TM_PEX_CHUNK, TM_PEX_CHUNK, &Timeout);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_INHERIT, NULL, NULL);
    Status = ZwOpenFile(WriteEnd, GENERIC_WRITE | SYNCHRONIZE | FILE_READ_ATTRIBUTES, &Attributes, &Io,
                        FILE_SHARE_READ, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status))
    {
        ZwClose(*ReadEnd);
        *ReadEnd = NULL;
    }
    return Status;
}

static
BOOLEAN
TmPexPump(
    _In_opt_ HANDLE Pipe,
    _In_ LONG Fd,
    _Inout_ PUCHAR UserChunk,
    _Out_ PBOOLEAN Broken)
{
    FILE_PIPE_PEEK_BUFFER Peek;
    IO_STATUS_BLOCK Io;
    UCHAR Data[TM_PEX_CHUNK];
    NTSTATUS Status;

    *Broken = FALSE;
    if (Pipe == NULL)
    {
        *Broken = TRUE;
        return FALSE;
    }
    RtlZeroMemory(&Peek, sizeof(Peek));
    Status = ZwFsControlFile(Pipe, NULL, NULL, NULL, &Io, FSCTL_PIPE_PEEK, NULL, 0, &Peek, sizeof(Peek));
    if (!NT_SUCCESS(Status) && Status != STATUS_BUFFER_OVERFLOW)
    {
        *Broken = TRUE;
        return FALSE;
    }
    if (Peek.ReadDataAvailable == 0)
    {
        if (Peek.NamedPipeState == FILE_PIPE_CLOSING_STATE)
        {
            *Broken = TRUE;
        }
        return FALSE;
    }
    Status = ZwReadFile(Pipe, NULL, NULL, NULL, &Io, Data, min(Peek.ReadDataAvailable, (ULONG)sizeof(Data)),
                        NULL, NULL);
    if (!NT_SUCCESS(Status) || Io.Information == 0)
    {
        *Broken = TRUE;
        return FALSE;
    }
    __try
    {
        RtlCopyMemory(UserChunk, Data, Io.Information);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return FALSE;
    }
    TmLinuxSysWrite(Fd, UserChunk, Io.Information);
    return TRUE;
}

static
VOID
TmPexResetSignalHandlers(VOID)
{
    PTM_LINUX_PROCESS_DATA Data = PsGetCurrentProcess()->AbiProcessData;
    ULONG Signal;

    TmLinuxSignalLockProcessData();
    for (Signal = 1; Data != NULL && Signal < RTL_NUMBER_OF(Data->SignalHandlers); Signal++)
    {
        if ((ULONG_PTR)Data->SignalHandlers[Signal] > 1)
        {
            Data->SignalHandlers[Signal] = NULL;
        }
    }
    TmLinuxSignalUnlockProcessData();
}

LONG_PTR
TmLinuxExecPe(
    _In_ PTMFS_DENTRY Image,
    _In_ PCHAR ArgBlock,
    _In_ PULONG ArgOffsets,
    _In_ ULONG Argc)
{
    UNICODE_STRING NtPath = { 0, 0, NULL };
    PCWSTR Root = SharedUserData->NtSystemRoot;
    TM_PEX_BUILDER Command = { NULL, 0, TM_PEX_CMDLINE_MAX, FALSE };
    TM_PEX_BUILDER Env = { NULL, 0, 4096, FALSE };
    TM_PEX_BUILDER Dirs = { NULL, 0, 1024, FALSE };
    PRTL_USER_PROCESS_PARAMETERS Params = NULL;
    PS_CREATE_INFO CreateInfo;
    PS_ATTRIBUTE_LIST AttributeList;
    HANDLE Process = NULL, Thread = NULL, OutRead = NULL, OutWrite = NULL, ErrRead = NULL, ErrWrite = NULL;
    HANDLE NullIn = NULL;
    PEPROCESS Child = NULL;
    PUCHAR UserChunk = NULL;
    SIZE_T ChunkSize = TM_PEX_CHUNK;
    ULONG i, Number, ParamsSize, ExitCode;
    LONG_PTR Result = -TM_ENOMEM;
    NTSTATUS Status;
    PWCHAR p;

    Status = TmfsHostNtPath(Image, &NtPath);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: execve of a Windows program that is not on an NT drive: -ENOEXEC\n");
        return -TM_ENOEXEC;
    }

    Command.Buffer = ExAllocatePoolWithTag(PagedPool, Command.Capacity * sizeof(WCHAR), TM_PEX_TAG);
    Env.Buffer = ExAllocatePoolWithTag(PagedPool, Env.Capacity * sizeof(WCHAR), TM_PEX_TAG);
    Dirs.Buffer = ExAllocatePoolWithTag(PagedPool, Dirs.Capacity * sizeof(WCHAR), TM_PEX_TAG);
    if (Command.Buffer == NULL || Env.Buffer == NULL || Dirs.Buffer == NULL)
    {
        goto Done;
    }
    TmPexPut(&Command, L'"');
    for (i = (NtPath.Length >= 4 * sizeof(WCHAR) && NtPath.Buffer[1] == L'?') ? 4 : 0;
         i < NtPath.Length / sizeof(WCHAR); i++)
    {
        TmPexPut(&Command, NtPath.Buffer[i]);
    }
    TmPexPut(&Command, L'"');
    for (i = 1; i < Argc; i++)
    {
        TmPexPut(&Command, L' ');
        TmPexPutUtf8(&Command, ArgBlock + ArgOffsets[i], TRUE);
    }
    if (Command.Overflow)
    {
        Result = -TM_E2BIG;
        goto Done;
    }
    Command.Buffer[Command.Used] = 0;

    TmPexPutString(&Env, L"SystemRoot=");
    TmPexPutString(&Env, Root);
    TmPexPut(&Env, 0);
    TmPexPutString(&Env, L"windir=");
    TmPexPutString(&Env, Root);
    TmPexPut(&Env, 0);
    TmPexPutString(&Env, L"SystemDrive=");
    TmPexPut(&Env, Root[0]);
    TmPexPut(&Env, L':');
    TmPexPut(&Env, 0);
    TmPexPutString(&Env, L"Path=");
    TmPexPutString(&Env, Root);
    TmPexPutString(&Env, L"\\System32;");
    TmPexPutString(&Env, Root);
    TmPexPut(&Env, 0);
    TmPexPutString(&Env, L"ComSpec=");
    TmPexPutString(&Env, Root);
    TmPexPutString(&Env, L"\\System32\\cmd.exe");
    TmPexPut(&Env, 0);
    TmPexPut(&Env, 0);

    TmPexPutString(&Dirs, Root);
    TmPexPutString(&Dirs, L"\\System32\\");
    TmPexPut(&Dirs, 0);
    TmPexPutString(&Dirs, Root);
    TmPexPutString(&Dirs, L"\\System32;");
    TmPexPutString(&Dirs, Root);
    TmPexPut(&Dirs, 0);
    if (Env.Overflow || Dirs.Overflow)
    {
        goto Done;
    }

    ParamsSize = sizeof(*Params) + NtPath.Length + sizeof(WCHAR) + (Command.Used + 1) * sizeof(WCHAR) +
                 Dirs.Used * sizeof(WCHAR) + Env.Used * sizeof(WCHAR) + 16;
    Params = ExAllocatePoolWithTag(PagedPool, ParamsSize, TM_PEX_TAG);
    if (Params == NULL)
    {
        goto Done;
    }
    RtlZeroMemory(Params, ParamsSize);
    Params->MaximumLength = ParamsSize;
    Params->Length = ParamsSize;
    Params->Flags = RTL_USER_PROCESS_PARAMETERS_NORMALIZED;
    p = (PWCHAR)(Params + 1);
    RtlCopyMemory(p, NtPath.Buffer, NtPath.Length);
    Params->ImagePathName.Buffer = p;
    Params->ImagePathName.Length = NtPath.Length;
    Params->ImagePathName.MaximumLength = NtPath.Length + sizeof(WCHAR);
    p += NtPath.Length / sizeof(WCHAR) + 1;
    RtlCopyMemory(p, Command.Buffer, (Command.Used + 1) * sizeof(WCHAR));
    Params->CommandLine.Buffer = p;
    Params->CommandLine.Length = (USHORT)(Command.Used * sizeof(WCHAR));
    Params->CommandLine.MaximumLength = (USHORT)((Command.Used + 1) * sizeof(WCHAR));
    p += Command.Used + 1;
    RtlCopyMemory(p, Dirs.Buffer, Dirs.Used * sizeof(WCHAR));
    Params->CurrentDirectory.DosPath.Buffer = p;
    Params->CurrentDirectory.DosPath.Length = (USHORT)(wcslen(p) * sizeof(WCHAR));
    Params->CurrentDirectory.DosPath.MaximumLength = Params->CurrentDirectory.DosPath.Length + sizeof(WCHAR);
    p += wcslen(p) + 1;
    Params->DllPath.Buffer = p;
    Params->DllPath.Length = (USHORT)(wcslen(p) * sizeof(WCHAR));
    Params->DllPath.MaximumLength = Params->DllPath.Length + sizeof(WCHAR);
    p += wcslen(p) + 1;
    RtlCopyMemory(p, Env.Buffer, Env.Used * sizeof(WCHAR));
    Params->Environment = p;
    Params->ConsoleHandle = (HANDLE)(LONG_PTR)-4;
    Params->WindowFlags = 0x100;

    Number = (ULONG)InterlockedIncrement(&TmPexPipeCounter);
    Status = TmPexCreatePipe(Number * 2, &OutRead, &OutWrite);
    if (NT_SUCCESS(Status))
    {
        Status = TmPexCreatePipe(Number * 2 + 1, &ErrRead, &ErrWrite);
    }
    if (NT_SUCCESS(Status))
    {
        UNICODE_STRING NullName = RTL_CONSTANT_STRING(L"\\Device\\Null");
        OBJECT_ATTRIBUTES Attributes;
        IO_STATUS_BLOCK Io;

        InitializeObjectAttributes(&Attributes, &NullName, OBJ_CASE_INSENSITIVE | OBJ_INHERIT, NULL, NULL);
        Status = ZwOpenFile(&NullIn, GENERIC_READ | SYNCHRONIZE, &Attributes, &Io, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            FILE_SYNCHRONOUS_IO_NONALERT);
    }
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: execve of a Windows program: no pipes: 0x%lx\n", Status);
        goto Done;
    }
    Params->StandardInput = NullIn;
    Params->StandardOutput = OutWrite;
    Params->StandardError = ErrWrite;

    Status = ZwAllocateVirtualMemory(NtCurrentProcess(), (PVOID *)&UserChunk, 0, &ChunkSize, MEM_COMMIT | MEM_RESERVE,
                                     PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
    {
        UserChunk = NULL;
        goto Done;
    }

    RtlZeroMemory(&CreateInfo, sizeof(CreateInfo));
    CreateInfo.Size = sizeof(CreateInfo);
    CreateInfo.State = PsCreateInitialState;
    RtlZeroMemory(&AttributeList, sizeof(AttributeList));
    AttributeList.TotalLength = sizeof(AttributeList);
    AttributeList.Attributes[0].Attribute = PS_ATTRIBUTE_IMAGE_NAME;
    AttributeList.Attributes[0].Size = NtPath.Length;
    AttributeList.Attributes[0].ValuePtr = NtPath.Buffer;
    Status = ZwCreateUserProcess(&Process, &Thread, PROCESS_ALL_ACCESS, THREAD_ALL_ACCESS, NULL, NULL,
                                 PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 0, Params, &CreateInfo, &AttributeList);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("TMABI LINUX: execve of Windows program '%wZ' failed: 0x%lx\n", &NtPath, Status);
        Result = -TM_ENOEXEC;
        goto Done;
    }
    if (CreateInfo.State == PsCreateSuccess && CreateInfo.SuccessState.FileHandle != NULL)
    {
        ZwClose(CreateInfo.SuccessState.FileHandle);
    }
    ZwClose(OutWrite);
    OutWrite = NULL;
    ZwClose(ErrWrite);
    ErrWrite = NULL;
    ZwClose(NullIn);
    NullIn = NULL;
    if (!NT_SUCCESS(ObReferenceObjectByHandle(Process, SYNCHRONIZE, PsProcessType, KernelMode, (PVOID *)&Child, NULL)))
    {
        Child = NULL;
    }
    DPRINT1("TMABI LINUX: pid %lu runs Windows program '%wZ' as pid %lu\n",
            HandleToUlong(PsGetCurrentProcessId()), &NtPath, Child ? HandleToUlong(Child->UniqueProcessId) : 0);

    TmLinuxEndOtherThreads();
    TmLinuxVforkRelease(PsGetCurrentProcess(), TRUE);
    TmPexResetSignalHandlers();
    TmfsFdTableCloseOnExec(((PTM_LINUX_PROCESS_DATA)PsGetCurrentProcess()->AbiProcessData)->FdTable);

    for (;;)
    {
        BOOLEAN OutBroken, ErrBroken, Moved, Exited;
        LARGE_INTEGER Zero = { { 0, 0 } }, Delay;

        Moved = TmPexPump(OutRead, 1, UserChunk, &OutBroken);
        Moved |= TmPexPump(ErrRead, 2, UserChunk, &ErrBroken);
        Exited = (Child == NULL) || KeWaitForSingleObject(Child, Executive, KernelMode, FALSE, &Zero) == STATUS_SUCCESS;
        if (Exited && !Moved)
        {
            break;
        }
        if (TmLinuxSignalPendingForCurrent())
        {
            ZwTerminateProcess(Process, STATUS_CONTROL_C_EXIT);
            if (PsIsThreadTerminating(PsGetCurrentThread()))
            {
                Result = 0;
                goto Done;
            }
        }
        if (!Moved)
        {
            Delay.QuadPart = TM_PEX_POLL_100NS;
            KeDelayExecutionThread(UserMode, TRUE, &Delay);
        }
    }
    ExitCode = (Child != NULL) ? (ULONG)PsGetProcessExitStatus(Child) : 1;
    DPRINT1("TMABI LINUX: Windows program of pid %lu ended: 0x%lx\n", HandleToUlong(PsGetCurrentProcessId()), ExitCode);
    if (Child != NULL)
    {
        ObDereferenceObject(Child);
        Child = NULL;
    }
    ZwClose(Thread);
    ZwClose(Process);
    if (OutRead != NULL) ZwClose(OutRead);
    if (ErrRead != NULL) ZwClose(ErrRead);
    TmfsHostNtPathFree(&NtPath);
    ExFreePoolWithTag(Params, TM_PEX_TAG);
    ExFreePoolWithTag(Command.Buffer, TM_PEX_TAG);
    ExFreePoolWithTag(Env.Buffer, TM_PEX_TAG);
    ExFreePoolWithTag(Dirs.Buffer, TM_PEX_TAG);
    TmLinuxExit((LONG)(ExitCode & 0xff));
    return 0;

Done:
    if (Child != NULL) ObDereferenceObject(Child);
    if (Thread != NULL) ZwClose(Thread);
    if (Process != NULL) ZwClose(Process);
    if (OutRead != NULL) ZwClose(OutRead);
    if (OutWrite != NULL) ZwClose(OutWrite);
    if (ErrRead != NULL) ZwClose(ErrRead);
    if (ErrWrite != NULL) ZwClose(ErrWrite);
    if (NullIn != NULL) ZwClose(NullIn);
    if (UserChunk != NULL)
    {
        ChunkSize = 0;
        ZwFreeVirtualMemory(NtCurrentProcess(), (PVOID *)&UserChunk, &ChunkSize, MEM_RELEASE);
    }
    TmfsHostNtPathFree(&NtPath);
    if (Params != NULL) ExFreePoolWithTag(Params, TM_PEX_TAG);
    if (Command.Buffer != NULL) ExFreePoolWithTag(Command.Buffer, TM_PEX_TAG);
    if (Env.Buffer != NULL) ExFreePoolWithTag(Env.Buffer, TM_PEX_TAG);
    if (Dirs.Buffer != NULL) ExFreePoolWithTag(Dirs.Buffer, TM_PEX_TAG);
    return Result;
}

typedef struct _TM_NTFILE
{
    HANDLE Handle;
} TM_NTFILE, *PTM_NTFILE;

static
NTSTATUS
TmNtFileWait(
    _In_ HANDLE Handle,
    _In_ NTSTATUS Status)
{
    if (Status == STATUS_PENDING)
    {
        Status = ZwWaitForSingleObject(Handle, FALSE, NULL);
    }
    return Status;
}

PTMFS_FILE
TmLinuxNtFileCreate(
    _In_ PVOID FileObject,
    _In_ ULONG Flags)
{
    PTM_NTFILE Context = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Context), TM_PEX_TAG);
    PTMFS_FILE File;

    if (Context == NULL)
    {
        return NULL;
    }
    if (!NT_SUCCESS(ObOpenObjectByPointer(FileObject, OBJ_KERNEL_HANDLE, NULL,
                                          FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE,
                                          IoFileObjectType, KernelMode, &Context->Handle)))
    {
        ExFreePoolWithTag(Context, TM_PEX_TAG);
        return NULL;
    }
    File = TmLinuxCreateSpecialFile(TM_SPECIAL_NTFILE, Context, Flags, TMFS_FILE_FIFO);
    if (File == NULL)
    {
        ZwClose(Context->Handle);
        ExFreePoolWithTag(Context, TM_PEX_TAG);
    }
    return File;
}

VOID
TmLinuxNtFileClosed(
    _In_ PVOID Context)
{
    PTM_NTFILE NtFile = Context;

    ZwClose(NtFile->Handle);
    ExFreePoolWithTag(NtFile, TM_PEX_TAG);
}

LONG_PTR
TmLinuxNtFileRead(
    _In_ PTMFS_FILE File,
    _Out_writes_bytes_(Length) PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTM_NTFILE NtFile = File->SpecialContext;
    UCHAR Data[TM_PEX_CHUNK];
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    if (Length == 0)
    {
        return 0;
    }
    Status = TmNtFileWait(NtFile->Handle, ZwReadFile(NtFile->Handle, NULL, NULL, NULL, &Io, Data,
                                                     (ULONG)min(Length, sizeof(Data)), NULL, NULL));
    if (Status == STATUS_END_OF_FILE || Status == STATUS_PIPE_BROKEN || Status == STATUS_PIPE_CLOSING ||
        Status == STATUS_PIPE_EMPTY)
    {
        return 0;
    }
    if (!NT_SUCCESS(Status))
    {
        return -5;
    }
    if (TmLinuxCopyToUser(UserBuffer, Data, Io.Information, 1) != 0)
    {
        return -14;
    }
    return (LONG_PTR)Io.Information;
}

LONG_PTR
TmLinuxNtFileWrite(
    _In_ PTMFS_FILE File,
    _In_reads_bytes_(Length) PVOID UserBuffer,
    _In_ SIZE_T Length)
{
    PTM_NTFILE NtFile = File->SpecialContext;
    UCHAR Data[TM_PEX_CHUNK];
    SIZE_T Done = 0;

    while (Done < Length)
    {
        ULONG Size = (ULONG)min(Length - Done, sizeof(Data));
        IO_STATUS_BLOCK Io;
        NTSTATUS Status;

        if (TmLinuxCopyFromUser(Data, (PUCHAR)UserBuffer + Done, Size, 1) != 0)
        {
            return Done != 0 ? (LONG_PTR)Done : -14;
        }
        Status = TmNtFileWait(NtFile->Handle, ZwWriteFile(NtFile->Handle, NULL, NULL, NULL, &Io, Data, Size,
                                                          NULL, NULL));
        if (!NT_SUCCESS(Status))
        {
            if (Done != 0)
            {
                break;
            }
            return (Status == STATUS_PIPE_BROKEN || Status == STATUS_PIPE_CLOSING ||
                    Status == STATUS_PIPE_DISCONNECTED) ? -32 : -5;
        }
        Done += Io.Information;
    }
    return (LONG_PTR)Done;
}

ULONG
TmLinuxNtFilePoll(
    _In_ PTMFS_FILE File)
{
    UNREFERENCED_PARAMETER(File);
    return 0x0001 | 0x0004;
}

NTSTATUS
TmLinuxNtFileStandardFds(
    _In_ PVOID FdTable,
    _In_reads_(3) PVOID *StdFiles)
{
    static const ULONG OpenFlags[3] = { 0, 1, 1 };
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Fd;

    for (Fd = 0; Fd < 3; Fd++)
    {
        PTMFS_FILE File;

        if (StdFiles[Fd] == NULL)
        {
            continue;
        }
        File = TmLinuxNtFileCreate(StdFiles[Fd], OpenFlags[Fd]);
        if (File == NULL)
        {
            continue;
        }
        Status = TmfsFdTableInstall(FdTable, File, Fd);
        if (!NT_SUCCESS(Status))
        {
            TmfsCloseFile(File);
        }
    }
    return STATUS_SUCCESS;
}
