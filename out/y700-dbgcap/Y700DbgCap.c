/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Y700DbgCap v5: Clean FILE_WRITE_THROUGH DbgPrint logger + TrEE/PassThrough/SCMActivation PnP watchers */
#include <ntddk.h>
#include <initguid.h>
#include <wdmguid.h>

#define BUF_SIZE (512u * 1024u)

static KSPIN_LOCK g_lock;
static UCHAR *g_buf = NULL;
static ULONG g_writePos = 0;
static ULONG g_flushPos = 0;
static volatile LONG g_stopping = 0;
static PETHREAD g_threadObj = NULL;
static PVOID g_notTree = NULL;
static PVOID g_notPass = NULL;
static PVOID g_notScm  = NULL;

static const GUID GUID_TREE_IFACE = { 0x742e7313, 0x2543, 0x4eb8, { 0xbb, 0xeb, 0xc5, 0xb7, 0x59, 0x45, 0x06, 0x3c } };
static const GUID GUID_PASS_IFACE = { 0xae865c08, 0x4a07, 0x404d, { 0xbe, 0x51, 0xd9, 0xa0, 0x46, 0x5e, 0x23, 0xe5 } };
static const GUID GUID_SCM_ACT    = { 0x41c66d2a, 0xa9f1, 0x40ca, { 0xa3, 0x29, 0xae, 0x09, 0x6c, 0x03, 0xee, 0x68 } };

static VOID AppendBytes(const CHAR *s, ULONG len) {
    if (!s || len == 0 || !g_buf) return;
    KIRQL oldIrql;
    KeAcquireSpinLock(&g_lock, &oldIrql);
    ULONG space = (g_writePos < BUF_SIZE) ? (BUF_SIZE - g_writePos) : 0;
    if (len > space) len = space;
    if (len > 0) {
        RtlCopyMemory(g_buf + g_writePos, s, len);
        g_writePos += len;
    }
    KeReleaseSpinLock(&g_lock, oldIrql);
}

static VOID AppendStr(const CHAR *s) {
    ULONG len = 0;
    while (s[len]) len++;
    AppendBytes(s, len);
}

static VOID DbgCallback(IN PSTRING Output, IN ULONG ComponentId, IN ULONG Level) {
    UNREFERENCED_PARAMETER(ComponentId);
    UNREFERENCED_PARAMETER(Level);
    if (!Output || !Output->Buffer || Output->Length == 0) return;
    AppendBytes(Output->Buffer, Output->Length);
}

static NTSTATUS PnpNotifyCb(IN PVOID NotificationStructure, IN PVOID Context) {
    PDEVICE_INTERFACE_CHANGE_NOTIFICATION n = (PDEVICE_INTERFACE_CHANGE_NOTIFICATION)NotificationStructure;
    const CHAR *tag = (const CHAR *)Context;
    if (n && InlineIsEqualGUID(&n->Event, &GUID_DEVICE_INTERFACE_ARRIVAL)) {
        AppendStr("[Y700DbgCap] PNP_ARRIVAL: ");
        AppendStr(tag);
        AppendStr("\n");
    }
    return STATUS_SUCCESS;
}

static VOID FlushToDisk(VOID) {
    ULONG snapWrite = 0;
    KIRQL oldIrql;
    KeAcquireSpinLock(&g_lock, &oldIrql);
    snapWrite = g_writePos;
    KeReleaseSpinLock(&g_lock, oldIrql);

    if (snapWrite <= g_flushPos) return;

    UNICODE_STRING path;
    RtlInitUnicodeString(&path, L"\\??\\C:\\Y700AuxOS\\kmd_dbgprint.txt");
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    HANDLE hFile = NULL;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st = ZwCreateFile(
        &hFile,
        FILE_APPEND_DATA | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN_IF,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH,
        NULL,
        0
    );
    if (!NT_SUCCESS(st)) return;

    ULONG toWrite = snapWrite - g_flushPos;
    st = ZwWriteFile(hFile, NULL, NULL, NULL, &iosb, g_buf + g_flushPos, toWrite, NULL, NULL);
    if (NT_SUCCESS(st)) g_flushPos = snapWrite;
    ZwClose(hFile);
}

static VOID FlushThread(IN PVOID Context) {
    UNREFERENCED_PARAMETER(Context);
    LARGE_INTEGER delay;
    delay.QuadPart = -5000000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);

    while (!InterlockedCompareExchange(&g_stopping, 0, 0)) {
        FlushToDisk();
        delay.QuadPart = -5000000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    FlushToDisk();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID DriverUnload(IN PDRIVER_OBJECT DriverObject) {
    UNREFERENCED_PARAMETER(DriverObject);
    InterlockedExchange(&g_stopping, 1);
    if (g_notTree) { IoUnregisterPlugPlayNotification(g_notTree); g_notTree = NULL; }
    if (g_notPass) { IoUnregisterPlugPlayNotification(g_notPass); g_notPass = NULL; }
    if (g_notScm)  { IoUnregisterPlugPlayNotification(g_notScm);  g_notScm  = NULL; }
    DbgSetDebugPrintCallback(DbgCallback, FALSE);
    if (g_threadObj) {
        KeWaitForSingleObject(g_threadObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_threadObj);
        g_threadObj = NULL;
    }
    if (g_buf) { ExFreePoolWithTag(g_buf, 'gbdY'); g_buf = NULL; }
}

NTSTATUS DriverEntry(IN PDRIVER_OBJECT DriverObject, IN PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverUnload = DriverUnload;
    KeInitializeSpinLock(&g_lock);

    g_buf = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, BUF_SIZE, 'gbdY');
    if (!g_buf) return STATUS_INSUFFICIENT_RESOURCES;

    DbgSetDebugPrintCallback(DbgCallback, TRUE);

    IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
        PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
        (PVOID)&GUID_TREE_IFACE, DriverObject, PnpNotifyCb, (PVOID)"TrEE(742e7313)", &g_notTree);
    IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
        PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
        (PVOID)&GUID_PASS_IFACE, DriverObject, PnpNotifyCb, (PVOID)"PassThrough(ae865c08)", &g_notPass);
    IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
        PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
        (PVOID)&GUID_SCM_ACT, DriverObject, PnpNotifyCb, (PVOID)"SCMActivation(41c66d2a)", &g_notScm);

    HANDLE hThread = NULL;
    NTSTATUS st = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, FlushThread, NULL);
    if (NT_SUCCESS(st)) {
        ObReferenceObjectByHandle(hThread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_threadObj, NULL);
        ZwClose(hThread);
    }

    AppendStr("[Y700DbgCap] v5 Active (Clean Logger + TrEE/PassThrough/SCMActivation Watchers)\n");
    return STATUS_SUCCESS;
}
