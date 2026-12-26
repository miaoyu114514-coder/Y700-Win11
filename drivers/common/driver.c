/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared KMDF lifecycle. Only exact ACPI-assigned page ranges can be mapped. */
#include <ntddk.h>
/* Keep WDF type metadata in its own RW section with Clang COFF. */
#define WDF_TYPE_DEFAULT_SECTION_NAME ".wdfctx"
#include <wdf.h>
#include "api.h"
#ifdef Y_TOUCH_BUILD
#include <vhf.h>
#include "../touch/contacts.h"
static const GUID interfaceId=Y_TOUCH_GUID;
static const unsigned pins[]={48,49,50,51,162};
#else
static const GUID interfaceId=Y_LIGHT_GUID;
static const unsigned pins[]={8,9};
#endif
#define NPINS RTL_NUMBER_OF(pins)
#define PAGE_BYTES 4096u
#define OE 0x200u

typedef struct {
    volatile ULONG *pin[NPINS];
    uint32_t saved[NPINS][3];
    Diagnostics d;
    WDFWAITLOCK lock;
    BOOLEAN active, claimed;
#ifdef Y_TOUCH_BUILD
    WDFTIMER timer;
    VHFHANDLE vhf;
    WDFREQUEST pending;
    Contacts last;
    unsigned failures;
    ULONGLONG lastRead;
#endif
} Board;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Board, boardOf)
static uint32_t rd(Board *b,unsigned n,unsigned reg) { return READ_REGISTER_ULONG(b->pin[n]+reg); }
static void wr(Board *b,unsigned n,unsigned reg,uint32_t val) { WRITE_REGISTER_ULONG(b->pin[n]+reg,val); }
static unsigned save_pins(Board *b) {
    b->d.levels=0;
    for(unsigned i=0;i<NPINS;i++) {
        uint32_t ctl=rd(b,i,0),io=rd(b,i,1);
        b->saved[i][0]=b->d.ctl[i]=ctl; b->saved[i][1]=io&2;
        b->saved[i][2]=rd(b,i,2); b->d.levels|=(io&1)<<i;
        if(ctl==UINT32_MAX || (ctl&0x1800)==0x800) return Y_OWNED;
    }
    return Y_OK;
}
static void restore(Board *b) {
    if(!b->claimed) return;
    for(unsigned i=NPINS;i--;) {
        wr(b,i,0,rd(b,i,0)&~OE);
        wr(b,i,1,b->saved[i][1]);
#ifdef Y_TOUCH_BUILD
        wr(b,i,2,b->saved[i][2]);
        if(i==4) wr(b,i,3,0);
#endif
        wr(b,i,0,b->saved[i][0]);
    }
    b->claimed=FALSE;
}
#ifdef Y_TOUCH_BUILD
#include "../touch/device.h"
#else
#include "../backlight/device.h"
#endif

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD add_device;
EVT_WDF_DEVICE_PREPARE_HARDWARE prepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE release;
EVT_WDF_DEVICE_D0_ENTRY enter_d0;
EVT_WDF_DEVICE_D0_EXIT exit_d0;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL control;

NTSTATUS prepare(WDFDEVICE device,WDFCMRESLIST raw,WDFCMRESLIST list) {
    UNREFERENCED_PARAMETER(raw);
    Board *b=boardOf(device);
    unsigned count=WdfCmResourceListGetCount(list);
    if(count!=NPINS) return STATUS_DEVICE_CONFIGURATION_ERROR;
    for(unsigned n=0;n<count;n++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r=WdfCmResourceListGetDescriptor(list,n);
        if(!r || r->Type!=CmResourceTypeMemory || r->u.Memory.Length!=PAGE_BYTES ||
           r->ShareDisposition==CmResourceShareShared) return STATUS_DEVICE_CONFIGURATION_ERROR;
        unsigned i=0;
        while(i<NPINS && (uint64_t)r->u.Memory.Start.QuadPart!=Y700_TLMM_BASE+PAGE_BYTES*pins[i]) ++i;
        if(i==NPINS || b->pin[i]) return STATUS_DEVICE_CONFIGURATION_ERROR;
        b->pin[i]=MmMapIoSpaceEx(r->u.Memory.Start,PAGE_BYTES,PAGE_READWRITE|PAGE_NOCACHE);
        if(!b->pin[i]) return STATUS_INSUFFICIENT_RESOURCES;
    }
#ifdef Y_TOUCH_BUILD
    return create_hid(device,b);
#else
    return STATUS_SUCCESS;
#endif
}
NTSTATUS release(WDFDEVICE device,WDFCMRESLIST list) {
    UNREFERENCED_PARAMETER(list);
    Board *b=boardOf(device);
#ifdef Y_TOUCH_BUILD
    if(b->vhf) { VhfDelete(b->vhf,TRUE); b->vhf=NULL; }
#endif
    for(unsigned i=0;i<NPINS;i++) if(b->pin[i]) {
        MmUnmapIoSpace((PVOID)b->pin[i],PAGE_BYTES); b->pin[i]=NULL;
    }
    return STATUS_SUCCESS;
}
NTSTATUS enter_d0(WDFDEVICE device,WDF_POWER_DEVICE_STATE prev) {
    UNREFERENCED_PARAMETER(prev);
    Board *b=boardOf(device);
    b->active=TRUE;
    return STATUS_SUCCESS;
}
NTSTATUS exit_d0(WDFDEVICE device,WDF_POWER_DEVICE_STATE next) {
    UNREFERENCED_PARAMETER(next);
    Board *b=boardOf(device);
    WdfWaitLockAcquire(b->lock,NULL);
    b->active=FALSE;
#ifdef Y_TOUCH_BUILD
    stop_touch(b);
#endif
    restore(b);
    WdfWaitLockRelease(b->lock);
#ifdef Y_TOUCH_BUILD
    WdfTimerStop(b->timer,TRUE);
#endif
    return STATUS_SUCCESS;
}
void control(WDFQUEUE q,WDFREQUEST r,size_t outSize,size_t inSize,ULONG code) {
    Request *in; Diagnostics *out;
    Board *b=boardOf(WdfIoQueueGetDevice(q));
    if(code!=Y_CONTROL || inSize!=sizeof(Request) || outSize!=sizeof(Diagnostics) ||
       !NT_SUCCESS(WdfRequestRetrieveInputBuffer(r,sizeof(Request),(PVOID*)&in,NULL)) ||
       !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(r,sizeof(Diagnostics),(PVOID*)&out,NULL)) ||
       in->version!=Y_VERSION) { WdfRequestComplete(r,STATUS_INVALID_PARAMETER); return; }
    Request request=*in; /* METHOD_BUFFERED aliases the in/out buffer */
    WdfWaitLockAcquire(b->lock,NULL);
    NTSTATUS status=b->active ? handle(b,r,request) : STATUS_DEVICE_NOT_READY;
    if(NT_SUCCESS(status)) *out=b->d;
    WdfWaitLockRelease(b->lock);
    WdfRequestCompleteWithInformation(r,status,NT_SUCCESS(status)?sizeof(*out):0);
}
NTSTATUS add_device(WDFDRIVER driver,PWDFDEVICE_INIT init) {
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS cb; WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware=prepare; cb.EvtDeviceReleaseHardware=release;
    cb.EvtDeviceD0Entry=enter_d0; cb.EvtDeviceD0Exit=exit_d0;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&cb);
    WdfDeviceInitSetDeviceType(init,FILE_DEVICE_UNKNOWN);
    WdfDeviceInitSetCharacteristics(init,FILE_DEVICE_SECURE_OPEN,TRUE);
    WDF_OBJECT_ATTRIBUTES a; WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,Board);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    WDFDEVICE device;
    NTSTATUS st=WdfDeviceCreate(&init,&a,&device);
    if(!NT_SUCCESS(st)) return st;
    Board *b=boardOf(device); b->d.version=Y_VERSION;
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject=device;
    st=WdfWaitLockCreate(&a,&b->lock);
    if(!NT_SUCCESS(st)) return st;
#ifdef Y_TOUCH_BUILD
    WDF_TIMER_CONFIG timer; WDF_TIMER_CONFIG_INIT(&timer,poll);
    timer.AutomaticSerialization=FALSE; a.ExecutionLevel=WdfExecutionLevelPassive;
    st=WdfTimerCreate(&timer,&a,&b->timer);
    if(!NT_SUCCESS(st)) return st;
#endif
    WDF_IO_QUEUE_CONFIG queue;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue,WdfIoQueueDispatchSequential);
    queue.EvtIoDeviceControl=control;
    st=WdfIoQueueCreate(device,&queue,WDF_NO_OBJECT_ATTRIBUTES,WDF_NO_HANDLE);
    if(!NT_SUCCESS(st)) return st;
    return WdfDeviceCreateDeviceInterface(device,&interfaceId,NULL);
}
NTSTATUS DriverEntry(PDRIVER_OBJECT obj,PUNICODE_STRING key) {
    WDF_DRIVER_CONFIG config; WDF_DRIVER_CONFIG_INIT(&config,add_device);
    return WdfDriverCreate(obj,key,WDF_NO_OBJECT_ATTRIBUTES,&config,WDF_NO_HANDLE);
}
