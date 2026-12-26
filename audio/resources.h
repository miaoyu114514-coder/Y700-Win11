/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Arbitrate only the two GPIO windows for the speakers.
 * Never assume a root-enumerated device has the rights to access MMIO. */
static void step(ULONG code) {
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(name,L"ResourceStep");
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    if(NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(),KEY_SET_VALUE,WDF_NO_OBJECT_ATTRIBUTES,&key))) {
        (void)WdfRegistryAssignULong(key,&name,code);
        WdfRegistryClose(key);
    }
}
#ifndef AUX_NATIVE
static NTSTATUS addRequirements(WDFDEVICE dev,WDFIORESREQLIST req) {
    (void)dev;
    ULONG n=WdfIoResourceRequirementsListGetCount(req);
    step(100+n);
    if(n>1) return STATUS_DEVICE_CONFIGURATION_ERROR;
    WDFIORESLIST config;
    NTSTATUS rc;
    if(n) {
        config=WdfIoResourceRequirementsListGetIoResList(req,0);
        if(!config || WdfIoResourceListGetCount(config)) return STATUS_DEVICE_CONFIGURATION_ERROR;
    } else {
        rc=WdfIoResourceListCreate(req,WDF_NO_OBJECT_ATTRIBUTES,&config);
        if(!NT_SUCCESS(rc)) return rc;
    }
    WdfIoResourceRequirementsListSetInterfaceType(req,Internal);
    for(unsigned i=0;i<RTL_NUMBER_OF(windows);i++) {
        IO_RESOURCE_DESCRIPTOR r={0};
        r.Type=CmResourceTypeMemory;
        r.Flags=CM_RESOURCE_MEMORY_READ_WRITE;
        r.ShareDisposition=CmResourceShareDeviceExclusive;
        r.u.Memory.Length=windows[i].size;
        r.u.Memory.Alignment=4096;
        r.u.Memory.MinimumAddress.QuadPart=windows[i].base;
        r.u.Memory.MaximumAddress.QuadPart=(LONGLONG)windows[i].base+windows[i].size-1;
        rc=WdfIoResourceListAppendDescriptor(config,&r);
        if(!NT_SUCCESS(rc)) return rc;
    }
    rc=n?STATUS_SUCCESS:WdfIoResourceRequirementsListAppendIoResList(req,config);
    step(NT_SUCCESS(rc)?200:201);
    return rc;
}
static NTSTATUS removeAdded(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST translated) {
    Device *d=ctxOf(dev);
    d->assigned=FALSE;
    step(300+(raw?WdfCmResourceListGetCount(raw):9)*10+(translated?WdfCmResourceListGetCount(translated):9));
    if(!raw || !translated || WdfCmResourceListGetCount(raw)!=RTL_NUMBER_OF(windows) ||
       WdfCmResourceListGetCount(translated)!=RTL_NUMBER_OF(windows)) return STATUS_DEVICE_CONFIGURATION_ERROR;
    unsigned seen=0;
    for(unsigned k=0;k<RTL_NUMBER_OF(windows);k++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r=WdfCmResourceListGetDescriptor(raw,k);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t=WdfCmResourceListGetDescriptor(translated,k);
        if(!r || !t || r->Type!=CmResourceTypeMemory || t->Type!=CmResourceTypeMemory ||
            t->ShareDisposition==CmResourceShareShared || r->u.Memory.Start.QuadPart!=t->u.Memory.Start.QuadPart ||
            r->u.Memory.Length!=t->u.Memory.Length) return STATUS_DEVICE_CONFIGURATION_ERROR;
        unsigned i=0;
        while(i<RTL_NUMBER_OF(windows) && (t->u.Memory.Start.QuadPart!=windows[i].base ||
                t->u.Memory.Length!=windows[i].size)) i++;
        if(i==RTL_NUMBER_OF(windows) || (seen&(1u<<i))) return STATUS_DEVICE_CONFIGURATION_ERROR;
        seen|=1u<<i;
        d->granted[i]=t->u.Memory.Start;
    }
    for(unsigned k=RTL_NUMBER_OF(windows);k--;) {
        WdfCmResourceListRemove(raw,k);
        WdfCmResourceListRemove(translated,k);
    }
    d->assigned=TRUE;
    step(400);
    return STATUS_SUCCESS;
}
#endif
#ifndef ID_ONLY
#include "permit.h"
static NTSTATUS gateKey(BOOLEAN create,WDFKEY *out){
    WDFKEY parent;
    DECLARE_CONST_UNICODE_STRING(name,L"SessionV2");
    NTSTATUS rc=WdfDriverOpenParametersRegistryKey(WdfGetDriver(),
        create?KEY_CREATE_SUB_KEY:KEY_QUERY_VALUE,WDF_NO_OBJECT_ATTRIBUTES,&parent);
    if(!NT_SUCCESS(rc))return rc;
    if(create)rc=WdfRegistryCreateKey(parent,&name,KEY_SET_VALUE|KEY_QUERY_VALUE,
        REG_OPTION_VOLATILE,NULL,WDF_NO_OBJECT_ATTRIBUTES,out);
    else rc=WdfRegistryOpenKey(parent,&name,KEY_QUERY_VALUE,WDF_NO_OBJECT_ATTRIBUTES,out);
    WdfRegistryClose(parent);
    return rc;
}
static NTSTATUS resetGate(Device *d){
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(permit,L"Permit");
    DECLARE_CONST_UNICODE_STRING(tag,L"Epoch");
    d->epoch=0;
    NTSTATUS rc=gateKey(TRUE,&key);
    if(!NT_SUCCESS(rc))return rc;
    PlaybackPermit off={0};
    LARGE_INTEGER now;KeQuerySystemTimePrecise(&now);
    ULONGLONG epoch=((ULONGLONG)now.QuadPart^(ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart)|1ull;
    rc=WdfRegistryAssignValue(key,&permit,REG_BINARY,sizeof(off),&off);
    if(NT_SUCCESS(rc))rc=WdfRegistryAssignValue(key,&tag,REG_QWORD,sizeof(epoch),&epoch);
    WdfRegistryClose(key);
    if(NT_SUCCESS(rc))d->epoch=epoch;
    return rc;
}
static ULONG playbackMode(Device *d){
    DECLARE_CONST_UNICODE_STRING(permit,L"Permit");
    WDFKEY key;PlaybackPermit grant={0};
    ULONG size=0,type=0;
    if(!d->epoch||d->quarantined||!NT_SUCCESS(gateKey(FALSE,&key)))return ModeOff;
    NTSTATUS rc=WdfRegistryQueryValue(key,&permit,sizeof(grant),&grant,&size,&type);
    WdfRegistryClose(key);
    if(!NT_SUCCESS(rc)||size!=sizeof(grant)||type!=REG_BINARY)return ModeOff;
    ULONGLONG nowMs=KeQueryInterruptTime()/10000;
    unsigned mode=permitMode(&grant,d->epoch,nowMs);
#ifdef AUX_NATIVE
    // Bind output side to the atomic grant. A stale CheckStage can never
    // turn a control/zero-buffer check into a live test.
    if((grant.mode==6||grant.mode==7)&&d->verified>=2&&grant.epoch==d->epoch&&
       grant.untilMs>nowMs&&grant.untilMs-nowMs<=15000)mode=(unsigned)grant.mode;
    // A single hardware activation per permit. Repeated ACX opens cannot
    // retrigger the test if the client exits before its finally block.
    if(!mode||mode==ModeListen||grant.untilMs<=d->lastGrant)return ModeOff;
    d->lastGrant=grant.untilMs;
#endif
    return mode;
}
#endif
