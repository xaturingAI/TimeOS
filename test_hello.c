#include <ntoskrnl.h>
#include <internal/tmabi.h>
#include <stdio.h>

VOID
TestHello(
    _In_ PVOID Argument)
{
    DPRINT1("Hello World from test process!\n");
    PsTerminateSystemThread(0);
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    PEPROCESS Process;
    NTSTATUS Status;
    HANDLE ThreadHandle;
    
    DPRINT1("test_hello: DriverEntry called\n");
    
    /* Create a test thread */
    Status = PsCreateSystemThread(
        &ThreadHandle,
        THREAD_ALL_ACCESS,
        NULL,
        NULL,
        NULL,
        TestHello,
        NULL
    );
    
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("test_hello: Failed to create test thread: 0x%lx\n", Status);
        return Status;
    }
    
    /* Wait for the thread to complete */
    NtWaitForSingleObject(ThreadHandle, FALSE, NULL);
    
    /* Close the thread handle */
    NtClose(ThreadHandle);
    
    DPRINT1("test_hello: Test completed successfully\n");
    return STATUS_SUCCESS;
}