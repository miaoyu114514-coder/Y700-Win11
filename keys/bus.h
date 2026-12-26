// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pinned TB322FU / SM8750 provider ABI. Only the one-byte read method is typed.
#include <stddef.h>
#include <aux_klib.h>
static const GUID spmiApi={0x72c96e71,0xeb2d,0x48e3,{0x99,0xac,0x98,0x94,0xa5,0x9f,0x9c,0x4c}};
typedef struct {
    INTERFACE header;
    PVOID client;
    ULONG (*read)(PVOID,ULONG,ULONG,PUCHAR,ULONG,PULONG);
    PVOID unused[8];
} SpmiApi;
_Static_assert(sizeof(SpmiApi)==0x70 && offsetof(SpmiApi,read)==0x28,"SPMI v1");
typedef struct {
    WDFIOTARGET target;
    BOOLEAN open,queried;
    SpmiApi api;
} Bus;
static BOOLEAN suffix(const AUX_MODULE_EXTENDED_INFO *m,const char *s){
    unsigned n=0;
    while(n<sizeof(m->FullPathName)&&m->FullPathName[n])n++;
    ANSI_STRING a,b;RtlInitAnsiString(&a,s);
    if(n==sizeof(m->FullPathName)||n<a.Length)return FALSE;
    b.Length=b.MaximumLength=a.Length;b.Buffer=(PCHAR)m->FullPathName+n-a.Length;
    return RtlEqualString(&a,&b,TRUE);
}
static NTSTATUS provider(void){
    ULONG size=0;
    CHECK(AuxKlibQueryModuleInformation(&size,sizeof(AUX_MODULE_EXTENDED_INFO),NULL));
    if(!size||size>8388608)return STATUS_INVALID_BUFFER_SIZE;
    ULONG bytes=size,mask=0;
    AUX_MODULE_EXTENDED_INFO *modules=ExAllocatePool2(POOL_FLAG_PAGED,size,'K7AY');
    if(!modules)return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS rc=AuxKlibQueryModuleInformation(&bytes,sizeof(*modules),modules);
    if(NT_SUCCESS(rc)&&bytes<=size){
        for(ULONG i=0;i<bytes/sizeof(*modules);i++){
            const AUX_MODULE_EXTENDED_INFO *m=modules+i;
            if(suffix(m,"\\qcspmi8750.inf_arm64_8414bcf5db18c82c\\qcspmi8750.sys"))mask|=1;
            if(suffix(m,"\\qcpmicgpio8750.sys"))mask|=2;
        }
    }
    ExFreePool(modules);
    logValue(L"BusProvider",mask);
    return mask==1?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;
}
static void closeBus(Bus *b){
    if(b->queried&&b->api.header.InterfaceDereference)
        b->api.header.InterfaceDereference(b->api.header.Context);
    if(b->open)WdfIoTargetClose(b->target);
    if(b->target)WdfObjectDelete(b->target);
    RtlZeroMemory(b,sizeof(*b));
}
static NTSTATUS openBus(Bus *b,WDFDEVICE dev){
    // Same named endpoint as the in-box board PMIC client. No raw MMIO,
    // PnP arrival callbacks, register-write routines or user IOCTLs.
    DECLARE_CONST_UNICODE_STRING(name,L"\\Device\\Spmi\\SUPERUSER");
    CHECK(provider());
    logValue(L"Step",10);
    CHECK(WdfIoTargetCreate(dev,WDF_NO_OBJECT_ATTRIBUTES,&b->target));
    WDF_IO_TARGET_OPEN_PARAMS p;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&p,&name,GENERIC_READ);
    p.CreateOptions=FILE_NON_DIRECTORY_FILE;
    p.FileAttributes=FILE_ATTRIBUTE_NORMAL;
    logValue(L"Step",11);
    CHECK(WdfIoTargetOpen(b->target,&p));
    b->open=TRUE;
    logValue(L"Step",12);
    CHECK(WdfIoTargetQueryForInterface(b->target,&spmiApi,&b->api.header,sizeof(b->api),1,b->target));
    b->queried=TRUE;
    logValue(L"ApiSize",b->api.header.Size);logValue(L"ApiVersion",b->api.header.Version);
    if(b->api.header.Size!=sizeof(b->api)||b->api.header.Version!=1||
       b->api.header.Context!=&b->api||!b->api.header.InterfaceDereference||!b->api.client||!b->api.read)
        return STATUS_REVISION_MISMATCH;
    logValue(L"Step",13);
    return STATUS_SUCCESS;
}
static NTSTATUS sampleKeys(Bus *b,PUCHAR pon,PUCHAR gpio){
    if(!b->queried||KeGetCurrentIrql()!=PASSIVE_LEVEL||WdfIoTargetGetState(b->target)!=WdfIoTargetStarted)
        return STATUS_DEVICE_NOT_READY;
    ULONG got=0,rc;
    rc=b->api.read(b->api.client,0,0x01310,pon,1,&got);
    if(rc||got!=1){logValue(L"PonError",rc);return STATUS_IO_DEVICE_ERROR;}
    got=0;
    rc=b->api.read(b->api.client,0,0x18d10,gpio,1,&got);
    if(rc||got!=1){logValue(L"GpioError",rc);return STATUS_IO_DEVICE_ERROR;}
    if(*pon==0xff||*gpio==0xff)return STATUS_DEVICE_DATA_ERROR;
    return STATUS_SUCCESS;
}
