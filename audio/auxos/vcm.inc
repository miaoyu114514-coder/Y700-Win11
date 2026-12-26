// SPDX-License-Identifier: BSD-2-Clause-Patent
// Private ARM64 ABI of the pinned 8750 Apps SMMU provider only. PASSIVE_LEVEL.
// No CB register access, ISR replacement, physical address input or fallback.
static const GUID appsSmmu={0x36079ae4,0x78e8,0x452d,{0xaf,0x50,0x0c,0xff,0x78,0xb2,0xf1,0xca}};
static const GUID smmuApi={0xc178bd17,0x15dc,0x4145,{0xa9,0x07,0x61,0x32,0x7e,0xc6,0x28,0x4d}};
typedef struct {
    ULONG64 count;
    struct {ULONG id,pad; PVOID bank; ULONG kind,reserved;} entry[12];
} AuxBanks;
typedef NTSTATUS (*VcmOp)(PVOID);
typedef struct {
    INTERFACE h;
    ULONG magic,pad;
    PVOID unused28;
    NTSTATUS (*banks)(PVOID,ULONG,AuxBanks*);
    PVOID unused38[3];
    PVOID (*create)(ULONG64,ULONG64,ULONG);
    VcmOp destroy;
    PVOID unused60;
    PVOID (*reserve)(PVOID,SIZE_T,ULONG,ULONG);
    PVOID unused70;
    VcmOp unreserve;
    PVOID unused80[2];
    NTSTATUS (*back)(PVOID,PMDL);
    VcmOp unback;
    PVOID (*associate)(PVOID,PVOID,ULONG);
    VcmOp disassociate,activate,deactivate;
    ULONG64 (*address)(PVOID);
    PVOID unusedC8[23];
    BOOLEAN (*atcu)(void);
    PVOID unused188[2];
    NTSTATUS (*power)(PVOID,BOOLEAN,ULONG);
} AuxV5;
_Static_assert(sizeof(AuxBanks)==0x128 && sizeof(AuxV5)==0x1a0,"SMMU ABI");
_Static_assert(offsetof(AuxV5,banks)==0x30 && offsetof(AuxV5,create)==0x50 &&
    offsetof(AuxV5,reserve)==0x68 && offsetof(AuxV5,back)==0x90 &&
    offsetof(AuxV5,associate)==0xa0 && offsetof(AuxV5,address)==0xc0 &&
    offsetof(AuxV5,atcu)==0x180 && offsetof(AuxV5,power)==0x198,"SMMU methods");
typedef struct {
    WDFIOTARGET target;
    BOOLEAN opened,queried,active,backed,uncertain;
    AuxV5 api;
    AuxBanks banks;
    PVOID vcm,assoc,res;
    PMDL mdl;
    volatile int16_t *samples;
    ULONG iova;
} AuxDma;
enum { AudioClientId=7, AudioBank=0x36 };
static NTSTATUS vcmStatus(NTSTATUS rc){
    // These methods only define zero as success.
    if(rc)record(L"VcmError",(ULONG)rc);
    return rc?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS;
}
static NTSTATUS vcmQuery(AuxDma *m,WDFDEVICE dev){
    PWSTR paths=NULL;UNICODE_STRING name;
    DECLARE_CONST_UNICODE_STRING(prefix,L"\\??\\ACPI#QCOMF114#0#");
    step(900);CHECK(IoGetDeviceInterfaces(&appsSmmu,NULL,0,&paths));
    RtlInitUnicodeString(&name,paths);
    if(!paths||!*paths||paths[name.Length/sizeof(WCHAR)+1]||!RtlPrefixUnicodeString(&prefix,&name,TRUE)){
        if(paths)ExFreePool(paths);
        return STATUS_NO_SUCH_DEVICE;
    }
    NTSTATUS rc=WdfIoTargetCreate(dev,WDF_NO_OBJECT_ATTRIBUTES,&m->target);
    if(NT_SUCCESS(rc)){
        WDF_IO_TARGET_OPEN_PARAMS p;
        WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&p,&name,STANDARD_RIGHTS_ALL);
        step(901);rc=WdfIoTargetOpen(m->target,&p);
    }
    ExFreePool(paths);
    if(!NT_SUCCESS(rc))return rc;
    m->opened=TRUE;
    AuxV5 *a=&m->api;
    step(902);rc=WdfIoTargetQueryForInterface(m->target,&smmuApi,&a->h,sizeof(*a),2,NULL);
    record(L"VcmQuery",rc);
    if(!NT_SUCCESS(rc))return rc;
    m->queried=TRUE;
    record(L"VcmSize",a->h.Size);record(L"VcmVersion",a->h.Version);record(L"VcmMagic",a->magic);
    if(a->h.Size!=sizeof(*a)||a->h.Version!=2||!a->h.Context||a->magic!=0x49554d4d||
       !a->h.InterfaceDereference||!a->banks||!a->create||!a->destroy||!a->reserve||!a->unreserve||
       !a->back||!a->unback||!a->associate||!a->disassociate||!a->activate||!a->deactivate||
       !a->address||!a->atcu||!a->power)return STATUS_REVISION_MISMATCH;
    step(903);if(a->atcu())return STATUS_NOT_SUPPORTED;
    step(904);CHECK(vcmStatus(a->banks(a->h.Context,AudioClientId,&m->banks)));
    record(L"VcmCount",(ULONG)m->banks.count);record(L"VcmBank",m->banks.entry[0].id);
    record(L"VcmKind",m->banks.entry[0].kind);
    if(m->banks.count!=1||m->banks.entry[0].id!=AudioBank||!m->banks.entry[0].bank||
        m->banks.entry[0].kind!=4)return STATUS_DEVICE_CONFIGURATION_ERROR;
    step(905);return STATUS_SUCCESS;
}
// A failed transition is not safely reversible. Retain the entire object
// including its MDL, target and handles if the provider's state is unknown.
static NTSTATUS vcmTransition(AuxDma *m,VcmOp op,PVOID obj){
    AuxV5 *a=&m->api;
    CHECK(vcmStatus(a->power(a->h.Context,TRUE,AudioClientId)));
    NTSTATUS rc=op?op(obj):a->back(m->res,m->mdl);
    NTSTATUS off=a->power(a->h.Context,FALSE,AudioClientId);
    if(rc||off)m->uncertain=TRUE;
    return vcmStatus(rc?rc:off);
}
static NTSTATUS vcmMap(AuxDma *m){
    AuxV5 *a=&m->api;
    PHYSICAL_ADDRESS low={0},high={0},skip={0};
    low.QuadPart=0x80000000ULL;high.QuadPart=0xffffffffULL;
    step(910);
    m->mdl=MmAllocatePagesForMdlEx(low,high,skip,SPEAKER_BYTES,MmWriteCombined,
        MM_ALLOCATE_FULLY_REQUIRED|MM_ALLOCATE_PREFER_CONTIGUOUS);
    if(!m->mdl||MmGetMdlByteCount(m->mdl)!=SPEAKER_BYTES||MmGetMdlByteOffset(m->mdl))
        return STATUS_INSUFFICIENT_RESOURCES;
    m->samples=MmMapLockedPagesSpecifyCache(m->mdl,KernelMode,MmWriteCombined,NULL,FALSE,
        NormalPagePriority|MdlMappingNoExecute);
    if(!m->samples)return STATUS_INSUFFICIENT_RESOURCES;
    for(unsigned i=0;i<SPEAKER_BYTES/8;i++)((volatile ULONG64*)m->samples)[i]=0;
    KeMemoryBarrier();
    // Stay inside the ADCM aperture, excluding the null page.
    step(911);m->vcm=a->create(0x1000000,0x1000000,0);
    if(!m->vcm)return STATUS_INSUFFICIENT_RESOURCES;
    step(912);m->assoc=a->associate(m->vcm,m->banks.entry[0].bank,0);
    if(!m->assoc)return STATUS_DEVICE_BUSY;
    step(913);CHECK(vcmTransition(m,a->activate,m->assoc));m->active=TRUE;
    step(914);m->res=a->reserve(m->vcm,SPEAKER_BYTES,2,0x1e1);
    if(!m->res)return STATUS_INSUFFICIENT_RESOURCES;
    step(915);CHECK(vcmTransition(m,NULL,NULL));m->backed=TRUE;
    ULONG64 addr=a->address(m->res);
    if(addr<0x1000000||addr>0x2000000-SPEAKER_BYTES||(addr&4095))return STATUS_INVALID_ADDRESS;
    m->iova=(ULONG)addr;record(L"VcmIova",m->iova);step(916);
    return STATUS_SUCCESS;
}
static NTSTATUS vcmClose(AuxDma *m){
    AuxV5 *a=&m->api;
    if(m->uncertain)return STATUS_DEVICE_HARDWARE_ERROR;
    if(m->backed){step(940);CHECK(vcmTransition(m,a->unback,m->res));record(L"VcmUnback",1);}
    if(m->res){step(941);CHECK(vcmStatus(a->unreserve(m->res)));}
    if(m->active){step(942);CHECK(vcmTransition(m,a->deactivate,m->assoc));}
    if(m->assoc){step(943);CHECK(vcmStatus(a->disassociate(m->assoc)));}
    if(m->vcm){step(944);CHECK(vcmStatus(a->destroy(m->vcm)));}
    if(m->samples)MmUnmapLockedPages((PVOID)m->samples,m->mdl);
    if(m->mdl){MmFreePagesFromMdl(m->mdl);ExFreePool(m->mdl);}
    if(m->queried&&a->h.InterfaceDereference)a->h.InterfaceDereference(a->h.Context);
    if(m->opened)WdfIoTargetClose(m->target);
    if(m->target)WdfObjectDelete(m->target);
    record(L"VcmClosed",1);
    return STATUS_SUCCESS;
}
