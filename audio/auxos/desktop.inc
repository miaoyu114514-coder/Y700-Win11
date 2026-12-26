// SPDX-License-Identifier: BSD-2-Clause-Patent
// Normal Windows rendering is independent of the single-use diagnostic grant.
// Opening a stream is the only operation which may acquire a DMA lease.
#include <aux_klib.h>
#define DESKTOP_BUILD 0x1041u
static BOOLEAN endsWithPackage(const AUX_MODULE_EXTENDED_INFO *m,const char *package){
    unsigned length=0;
    while(length<sizeof(m->FullPathName)&&m->FullPathName[length])++length;
    ANSI_STRING expected,tail;
    RtlInitAnsiString(&expected,package);
    if(length==sizeof(m->FullPathName)||length<expected.Length)return FALSE;
    tail.Length=tail.MaximumLength=expected.Length;
    tail.Buffer=(PCHAR)m->FullPathName+length-tail.Length;
    return RtlEqualString(&tail,&expected,TRUE);
}
static NTSTATUS desktopProviders(void){
    // Compare only package names from the snapshot. Never use image pointers.
    ULONG bytes=0,mask=0;
    CHECK(AuxKlibQueryModuleInformation(&bytes,sizeof(AUX_MODULE_EXTENDED_INFO),NULL));
    if(!bytes||bytes>8*1024*1024)return STATUS_DEVICE_CONFIGURATION_ERROR;
    ULONG size=bytes;
    AUX_MODULE_EXTENDED_INFO *items=ExAllocatePool2(POOL_FLAG_PAGED,bytes,TAG_AUDIO);
    if(!items)return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS rc=AuxKlibQueryModuleInformation(&size,sizeof(*items),items);
    if(NT_SUCCESS(rc)&&size<=bytes){
        for(ULONG i=0;i<size/sizeof(*items);++i){
            const AUX_MODULE_EXTENDED_INFO *m=items+i;
            if(endsWithPackage(m,"\\qcsmmu8750.inf_arm64_dcb48876eca8d2d7\\qcsmmu8750.sys"))mask|=1;
            else if(endsWithPackage(m,"\\qcglink8750.inf_arm64_d74e77b0ce4fb4bf\\qcglink8750.sys"))mask|=2;
            else if(endsWithPackage(m,"\\qcadcm8750.sys")||endsWithPackage(m,"\\qcasd8750.sys")||
                    endsWithPackage(m,"\\qcaucd8750.sys")||endsWithPackage(m,"\\Y700Wifi.sys")||
                    endsWithPackage(m,"\\Y700BatteryRoot.sys"))mask|=4;
        }
    }
    ExFreePool(items);
    record(L"ProviderMask",mask);
    return mask==3?STATUS_SUCCESS:STATUS_DEVICE_CONFIGURATION_ERROR;
}
static NTSTATUS desktopBusy(ULONG value){
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(busy,L"DesktopBusy");
    CHECK(WdfDriverOpenParametersRegistryKey(WdfGetDriver(),KEY_SET_VALUE|KEY_QUERY_VALUE,
                                             WDF_NO_OBJECT_ATTRIBUTES,&key));
    NTSTATUS rc=WdfRegistryAssignULong(key,&busy,value);
    // Commit the interlock before any DMA work. A lost clear is fail-closed.
    if(NT_SUCCESS(rc)&&value)rc=ZwFlushKey(WdfRegistryWdmGetHandle(key));
    WdfRegistryClose(key);
    return rc;
}
static NTSTATUS desktopBegin(Device *d){
    if(!d->epoch||d->quarantined||KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_DEVICE_NOT_READY;
    WDFKEY key;ULONG build=0,busy=1,type=0,size=0;ULONGLONG approved=0;
    DECLARE_CONST_UNICODE_STRING(enabled,L"DesktopBuild");
    DECLARE_CONST_UNICODE_STRING(active,L"DesktopBusy");
    DECLARE_CONST_UNICODE_STRING(session,L"DesktopEpoch");
    CHECK(WdfDriverOpenParametersRegistryKey(WdfGetDriver(),KEY_QUERY_VALUE,WDF_NO_OBJECT_ATTRIBUTES,&key));
    NTSTATUS rc=WdfRegistryQueryULong(key,&active,&busy);
    if(!NT_SUCCESS(WdfRegistryQueryULong(key,&enabled,&build)))build=0;
    WdfRegistryClose(key);
    if(!NT_SUCCESS(rc)||busy)return STATUS_DEVICE_NOT_READY;
    if(build!=DESKTOP_BUILD){
        if(d->verified<2||!d->mapOK||!d->routeOK)return STATUS_DEVICE_NOT_READY;
        CHECK(gateKey(FALSE,&key));
        rc=WdfRegistryQueryValue(key,&session,sizeof(approved),&approved,&size,&type);
        WdfRegistryClose(key);
        if(!NT_SUCCESS(rc)||type!=REG_QWORD||size!=sizeof(approved)||approved!=d->epoch)
            return STATUS_DEVICE_NOT_READY;
    }
    CHECK(desktopProviders());
    CHECK(desktopBusy(1));
    d->desktopActive=TRUE;
    return STATUS_SUCCESS;
}
static void desktopEnd(Device *d,NTSTATUS rc){
    if(!d->desktopActive)return;
    d->desktopActive=FALSE;
    if(!NT_SUCCESS(rc)||d->quarantined)return; // require a new manual verification
    if(NT_SUCCESS(desktopBusy(0)))record(L"DesktopClean",++d->desktopClean);
}
