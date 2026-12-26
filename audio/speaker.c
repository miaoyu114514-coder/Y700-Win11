/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <ntddk.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".wdfctx"
#include <wdf.h>
#include "board.h"
#ifndef ID_ONLY
#include "render.h"
#include "controls.h"
#endif
static const struct {ULONG base,size;} windows[]={
    {0x0f104000,0x2000},{0x0f179000,0x4000}
};
typedef struct {
    BOOLEAN assigned;
    PHYSICAL_ADDRESS granted[2];
    volatile ULONG *mapping[2];
    void *board;
    BoardInfo info;
#ifndef ID_ONLY
    ACXCIRCUIT circuit;
    Controls controls;
    BOOLEAN added;
    volatile LONG owner;
    ULONG generation,verified;
#ifdef AUX_NATIVE
    ULONGLONG lastGrant;
    BOOLEAN routeOK,mapOK,desktopActive;
    ULONG desktopClean;
#endif
    ULONGLONG epoch;
    BOOLEAN quarantined;
#endif
} Device;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Device,ctxOf)
#include "resources.h"
static void record(PCWSTR field,ULONG value){
    WDFKEY key;UNICODE_STRING name;RtlInitUnicodeString(&name,field);
    if(NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(),KEY_SET_VALUE,WDF_NO_OBJECT_ATTRIBUTES,&key))){
        (void)WdfRegistryAssignULong(key,&name,value);WdfRegistryClose(key);
    }
}
static void report(Device *d){
    BoardInfo *r=&d->info;
    record(L"Chip34",r->id[0]);record(L"Chip37",r->id[1]);record(L"BoardError",r->error);
    record(L"Ctl34",r->ctl[0]);record(L"Ctl37",r->ctl[1]);
    record(L"Fmt34",r->fmt[0]);record(L"Fmt37",r->fmt[1]);record(L"Sys34",r->status[0]);record(L"Sys37",r->status[1]);
    record(L"SmmuBank",r->bank);record(L"SmmuMatches",r->matches);record(L"SmmuFault",r->fsr);record(L"Powered",r->powered);
}
#ifndef ID_ONLY
#include "render.inc"
#endif
static NTSTATUS prepare(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST list){
    (void)raw; Device *d=ctxOf(dev);
#ifdef AUX_NATIVE
    // QCOM0E0C owns the GPIO controller under AuxOS. No legacy PnP claims.
    // No GPIO activity at start-up, including after an interrupted test.
    (void)list;
    d->assigned=FALSE;
#else
    ULONG count=list?WdfCmResourceListGetCount(list):0;
    step((d->assigned?500:600)+count);
    if(!d->assigned || (count && count!=RTL_NUMBER_OF(windows)))return STATUS_DEVICE_CONFIGURATION_ERROR;
    for(ULONG k=0;k<count;k++){
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t=WdfCmResourceListGetDescriptor(list,k);
        if(!t||t->Type!=CmResourceTypeMemory||t->ShareDisposition==CmResourceShareShared)return STATUS_DEVICE_CONFIGURATION_ERROR;
        unsigned i=0;
        while(i<RTL_NUMBER_OF(windows) && (t->u.Memory.Start.QuadPart!=d->granted[i].QuadPart || t->u.Memory.Length!=windows[i].size))i++;
        if(i==RTL_NUMBER_OF(windows))return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    for(unsigned i=0;i<RTL_NUMBER_OF(windows);i++){
        d->mapping[i]=MmMapIoSpaceEx(d->granted[i],windows[i].size,PAGE_READWRITE|PAGE_NOCACHE);
        if(!d->mapping[i])return STATUS_INSUFFICIENT_RESOURCES;
    }
    step(700);
    d->board=boardCreate(d->mapping[0],d->mapping[1],&d->info);
    if(!d->board)return STATUS_INSUFFICIENT_RESOURCES;
    int rc=boardIdentify(d->board);report(d);
    if(rc)return STATUS_DEVICE_HARDWARE_ERROR;
    step(710);
#endif
#ifndef ID_ONLY
    d->verified=0;
    NTSTATUS status=resetGate(d);
    record(L"GateStatus",status);
#ifdef AUX_NATIVE
    d->routeOK=d->mapOK=FALSE;d->desktopClean=0;
    record(L"DesktopClean",0);record(L"PlaybackVersion",DESKTOP_BUILD);
    record(L"Quarantined",d->quarantined);
    record(L"Session",0);record(L"BenchPackets",0);
#endif
    if(!NT_SUCCESS(status))return status;
    record(L"EnablePlayback",0); // Retire legacy persistent setting. Never read it.
    record(L"WindowPinned",d->quarantined);
    record(L"SilentChecks",0);record(L"WindowIdle",0);record(L"LastMode",0);
    status=AcxDeviceAddCircuit(dev,d->circuit);
    if(!NT_SUCCESS(status))return status;
    d->added=TRUE;step(720);
#endif
    return STATUS_SUCCESS;
}
static NTSTATUS release(WDFDEVICE dev,WDFCMRESLIST list){
    (void)list; Device *d=ctxOf(dev);
#ifndef ID_ONLY
    d->epoch=0;
    if(d->added){(void)AcxDeviceRemoveCircuit(dev,d->circuit);d->added=FALSE;}
#endif
    boardFree(d->board);d->board=NULL;
    for(unsigned i=0;i<RTL_NUMBER_OF(windows);i++)if(d->mapping[i]){
        MmUnmapIoSpace((PVOID)d->mapping[i],windows[i].size);d->mapping[i]=NULL;
    }
    return STATUS_SUCCESS;
}
static NTSTATUS addDevice(WDFDRIVER driver,PWDFDEVICE_INIT init){
    (void)driver;NTSTATUS status;
#ifndef ID_ONLY
    step(11); ACX_DEVICEINIT_CONFIG cfg;ACX_DEVICEINIT_CONFIG_INIT(&cfg);
    status=AcxDeviceInitInitialize(init,&cfg);if(!NT_SUCCESS(status))return status;
#endif
    step(12); WDF_PNPPOWER_EVENT_CALLBACKS cb;WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware=prepare;cb.EvtDeviceReleaseHardware=release;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&cb);
#ifndef AUX_NATIVE
    WDF_FDO_EVENT_CALLBACKS hooks;WDF_FDO_EVENT_CALLBACKS_INIT(&hooks);
    hooks.EvtDeviceFilterAddResourceRequirements=addRequirements;
    hooks.EvtDeviceRemoveAddedResources=removeAdded;
    WdfFdoInitSetEventCallbacks(init,&hooks);
#endif
    WDF_OBJECT_ATTRIBUTES a; WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,Device);
    WDFDEVICE dev; status=WdfDeviceCreate(&init,&a,&dev);if(!NT_SUCCESS(status))return status;
#ifndef ID_ONLY
    step(13); ACX_DEVICE_CONFIG dc;ACX_DEVICE_CONFIG_INIT(&dc);
    status=AcxDeviceInitialize(dev,&dc);if(!NT_SUCCESS(status))return status;
    step(14); status=makeCircuit(dev); record(L"MakeStatus",status);return status;
#else
    return STATUS_SUCCESS;
#endif
}
DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT obj,PUNICODE_STRING path){
#ifdef AUX_NATIVE
    CHECK(AuxKlibInitialize());
#endif
    WDF_DRIVER_CONFIG cfg; WDF_DRIVER_CONFIG_INIT(&cfg,addDevice);
    WDFDRIVER driver;NTSTATUS s=WdfDriverCreate(obj,path,WDF_NO_OBJECT_ATTRIBUTES,&cfg,&driver);
#ifndef ID_ONLY
    if(NT_SUCCESS(s)){
        ACX_DRIVER_CONFIG ac;ACX_DRIVER_CONFIG_INIT(&ac);s=AcxDriverInitialize(driver,&ac);
    }
#endif
    return s;
}
