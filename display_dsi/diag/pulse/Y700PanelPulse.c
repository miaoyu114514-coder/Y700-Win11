/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * One bounded read-only TLMM recording. No device interface, PnP attachment,
 * GPIO interrupt or DSI access. One worker, synchronous join on unload.
 */
#include <ntifs.h>
#include "capture.h"

DRIVER_INITIALIZE DriverEntry;
static DRIVER_UNLOAD PulseUnload;
static KSTART_ROUTINE PulseWorker;
static Pulse ctx;
static HANDLE worker;
#define TAG 'PL7Y'

static NTSTATUS OpenRelative(HANDLE parent, PCUNICODE_STRING name, ACCESS_MASK rights, PHANDLE dest)
{
    OBJECT_ATTRIBUTES attrs;
    InitializeObjectAttributes(&attrs, (PUNICODE_STRING)name,
                               OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, parent, NULL);
    return ZwOpenKey(dest, rights, &attrs);
}

static NTSTATUS ExactValue(HANDLE key, PCWSTR field, ULONG type, PVOID data, ULONG size)
{
    UNICODE_STRING name;
    /* Local aligned buffer, only for the fixed-size values below. */
    union {
        ULONG64 align;
        UCHAR bytes[160];
    } buf;
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf.bytes;
    ULONG got = 0;
    RtlInitUnicodeString(&name, field);
    NTSTATUS s = ZwQueryValueKey(key, &name, KeyValuePartialInformation, info, sizeof(buf), &got);
    if (!NT_SUCCESS(s)) return s;
    if (got < FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + size ||
        info->Type != type || info->DataLength != size) return STATUS_DEVICE_CONFIGURATION_ERROR;
    RtlCopyMemory(data, info->Data, size);
    return STATUS_SUCCESS;
}

static NTSTATUS CheckModel(void)
{
    UNICODE_STRING bios;
    RtlInitUnicodeString(&bios, L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System\\BIOS");
    static const WCHAR expected[] = L"Lenovo Legion Y700 Gen 4";
    WCHAR got[RTL_NUMBER_OF(expected)];
    HANDLE key;
    NTSTATUS s = OpenRelative(NULL, &bios, KEY_QUERY_VALUE, &key);
    if (!NT_SUCCESS(s)) return s;
    s = ExactValue(key, L"SystemProductName", REG_SZ, got, sizeof(got));
    ZwClose(key);
    if (!NT_SUCCESS(s)) return s;
    return RtlCompareMemory(got, expected, sizeof(got)) == sizeof(got)
           ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

static NTSTATUS Store(HANDLE key,PCWSTR field,ULONG type,PVOID bytes,ULONG length)
{
    UNICODE_STRING name;
    RtlInitUnicodeString(&name,field);
    return ZwSetValueKey(key,&name,0,type,bytes,length);
}

static NTSTATUS MarkReady(Pulse *c)
{
    return Store(c->key,L"Ready",REG_QWORD,&c->ticket,sizeof(c->ticket));
}

static NTSTATUS CommitReport(Pulse *c)
{
    PulseLog *p=c->log;
    if (!p->h.count || !p->h.reason || p->h.count>c->maximum || p->h.changes>MAX_EDGES)
        return STATUS_DEVICE_DATA_ERROR;
    ULONG bytes=BytesNeeded(p->h.count);
    ULONG idx=0;
    for (ULONG off=0;off<bytes;off+=REPORT_CHUNK) {
        WCHAR name[]=L"Data00";
        if (idx>=100) return STATUS_BUFFER_OVERFLOW;
        name[4]=(WCHAR)(L'0'+idx/10);
        name[5]=(WCHAR)(L'0'+idx%10);
        ULONG size=bytes-off;
        if (size>REPORT_CHUNK) size=REPORT_CHUNK;
        NTSTATUS s=Store(c->key,name,REG_BINARY,(UCHAR *)p+off,size);
        if (s!=STATUS_SUCCESS) return s;
        ++idx;
    }
    return Store(c->key,L"Length",REG_DWORD,&bytes,sizeof(bytes));
}

static VOID PulseWorker(PVOID arg)
{
    Pulse *c=(Pulse *)arg;
    NTSTATUS s=Collect(c);
    /* Collect has already stopped/deleted the timer and released every mapping. */
    if (s==STATUS_SUCCESS) s=CommitReport(c);
    ExFreePoolWithTag(c->log,TAG);
    c->log=NULL;
    (void)Store(c->key,L"Done",REG_DWORD,&s,sizeof(s));
    ZwClose(c->key);
    c->key=NULL;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID PulseUnload(PDRIVER_OBJECT driver)
{
    UNREFERENCED_PARAMETER(driver);
    KeSetEvent(&ctx.halt,IO_NO_INCREMENT,FALSE);
    (void)ZwWaitForSingleObject(worker,FALSE,NULL);
    ZwClose(worker);
    worker=NULL;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver,PUNICODE_STRING path)
{
    if (!path || !path->Buffer || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    NTSTATUS s=CheckModel();
    if (s!=STATUS_SUCCESS) return s;
    HANDLE service=NULL;
    s=OpenRelative(NULL,path,KEY_QUERY_VALUE|KEY_ENUMERATE_SUB_KEYS,&service);
    if (s!=STATUS_SUCCESS) return s;
    ULONG start=0;
    s=ExactValue(service,L"Start",REG_DWORD,&start,sizeof(start));
    if (s==STATUS_SUCCESS && start!=3) s=STATUS_ACCESS_DENIED;
    UNICODE_STRING target,arm;
    if (s==STATUS_SUCCESS) {
        RtlInitUnicodeString(&target,L"Wake");
        ctx.session=SESSION_WAKE;
        s=OpenRelative(service,&target,KEY_QUERY_VALUE|KEY_SET_VALUE,&ctx.key);
        if (s==STATUS_OBJECT_NAME_NOT_FOUND) {
            RtlInitUnicodeString(&target,L"SelfTest");
            ctx.session=SESSION_TEST;
            s=OpenRelative(service,&target,KEY_QUERY_VALUE|KEY_SET_VALUE,&ctx.key);
        }
    }
    ZwClose(service);
    if (s!=STATUS_SUCCESS) return s;
    RtlInitUnicodeString(&arm,L"Arm");
    s=ExactValue(ctx.key,L"Arm",REG_QWORD,&ctx.ticket,sizeof(ctx.ticket));
    if (s==STATUS_SUCCESS) s=ZwDeleteValueKey(ctx.key,&arm);
    if (s==STATUS_SUCCESS && !Fresh(ctx.ticket)) s=STATUS_ACCESS_DENIED;
    if (s==STATUS_SUCCESS) {
        ctx.maximum=ctx.session==SESSION_TEST ? TEST_SAMPLES:WAKE_SAMPLES;
        ctx.log=(PulseLog *)ExAllocatePool2(POOL_FLAG_NON_PAGED,BytesNeeded(ctx.maximum),TAG);
        if (!ctx.log) s=STATUS_INSUFFICIENT_RESOURCES;
    }
    if (s==STATUS_SUCCESS) {
        OBJECT_ATTRIBUTES attr;
        InitializeObjectAttributes(&attr,NULL,OBJ_KERNEL_HANDLE,NULL,NULL);
        KeInitializeEvent(&ctx.halt,NotificationEvent,FALSE);
        s=PsCreateSystemThread(&worker,SYNCHRONIZE,&attr,NULL,NULL,PulseWorker,&ctx);
    }
    if (s!=STATUS_SUCCESS) {
        if (ctx.log) ExFreePoolWithTag(ctx.log,TAG);
        ZwClose(ctx.key);
        return NT_SUCCESS(s) ? STATUS_UNSUCCESSFUL:s;
    }
    driver->DriverUnload=PulseUnload;
    return STATUS_SUCCESS;
}
