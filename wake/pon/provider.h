// SPDX-License-Identifier: BSD-2-Clause-Patent
// Private v1 interface of the exact qcspmi8750 build checked by the board preflight.
// No public bus operations, no arbitrary address argument, no raw SPMI mapping.
#pragma once
typedef struct {
    INTERFACE header;
    PVOID client;
    ULONG (*read)(PVOID,ULONG,ULONG,PUCHAR,ULONG,PULONG);
    ULONG (*write)(PVOID,ULONG,ULONG,PUCHAR,ULONG);
    ULONG (*rmw)(PVOID,ULONG,ULONG,ULONG,ULONG,PUCHAR);
    ULONG (*enable)(PVOID,ULONG);
    ULONG (*disable)(PVOID,ULONG);
    ULONG (*clear)(PVOID,ULONG,ULONG);
    ULONG (*pending)(PVOID,ULONG,PULONG);
    ULONG (*enabled)(PVOID,ULONG,PULONG);
    PVOID unused;
} PonProvider;
_Static_assert(sizeof(PonProvider)==0x70 && FIELD_OFFSET(PonProvider,read)==0x28 &&
               FIELD_OFFSET(PonProvider,enable)==0x40 && FIELD_OFFSET(PonProvider,pending)==0x58,
               "qcspmi8750 #8414 v1 ABI");
typedef struct {
    WDFIOTARGET target;
    BOOLEAN opened,queried;
    PonProvider f;
} PonBus;
static const GUID ponGuid={0x72c96e71,0xeb2d,0x48e3,{0x99,0xac,0x98,0x94,0xa5,0x9f,0x9c,0x4c}};
static BOOLEAN live(PonBus *b){
    return KeGetCurrentIrql()==PASSIVE_LEVEL && b->queried && b->target &&
           WdfIoTargetGetState(b->target)==WdfIoTargetStarted;
}
static int readPon(void *ctx,unsigned index,uint8_t *data){
    PonBus *b=ctx;
    if(!live(b)||!data||!(index==P_RT||index==P_TYPE||index==P_HIGH||index==P_LOW||
                          index==P_EN||index==P_LATCH))return 0;
    ULONG got=0;
    return !b->f.read(b->f.client,0,0x1300u+index,data,1,&got)&&got==1;
}

#ifndef Y7_SHARED_ONLY
static int configPon(void *ctx,unsigned index,uint8_t data){
    PonBus *b=ctx;
    if(!live(b)||index<P_TYPE||index>P_LOW||(data&~P_BIT))return 0;
    UCHAR out=0;
    return !b->f.rmw(b->f.client,0,0x1300u+index,data,P_BIT,&out)&&((out&P_BIT)==data);
}
static int commandPon(void *ctx,unsigned index){
    PonBus *b=ctx;
    if(!live(b)||!(index==P_EN||index==P_DIS||index==P_LATCH_CLR))return 0;
    UCHAR data=P_BIT;
    return !b->f.write(b->f.client,0,0x1300u+index,&data,1);
}
#endif
static int statePon(void *ctx,uint32_t *gate,uint32_t *pending){
    PonBus *b=ctx;
    if(!live(b)||!gate||!pending)return 0;
    ULONG g=~0u,p=~0u;
    if(b->f.enabled(b->f.client,0x13,&g)||b->f.pending(b->f.client,0x13,&p)||g>1||p>255)return 0;
    *gate=(uint32_t)g;*pending=(uint32_t)p;
    return 1;
}
static int gatePon(void *ctx,int on){
    PonBus *b=ctx;
    if(!live(b))return 0;
    return !(on?b->f.enable(b->f.client,0x13):b->f.disable(b->f.client,0x13));
}
#ifndef Y7_SHARED_ONLY
static int ackPon(void *ctx){
    PonBus *b=ctx;
    return live(b)&&!b->f.clear(b->f.client,0x13,P_BIT);
}
#endif
static NTSTATUS openPon(PonBus *b,WDFDEVICE device,PVOID base,BOOLEAN inspect){
    DECLARE_CONST_UNICODE_STRING(path,L"\\Device\\Spmi\\SUPERUSER");
    WK_CHECK(WdfIoTargetCreate(device,WDF_NO_OBJECT_ATTRIBUTES,&b->target));
    WDF_IO_TARGET_OPEN_PARAMS opts;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&opts,&path,inspect?GENERIC_READ:GENERIC_READ|GENERIC_WRITE);
    opts.CreateOptions=FILE_NON_DIRECTORY_FILE;
    opts.FileAttributes=FILE_ATTRIBUTE_NORMAL;
    WK_CHECK(WdfIoTargetOpen(b->target,&opts));
    b->opened=TRUE;
    PonProvider *f=&b->f;
    WK_CHECK(WdfIoTargetQueryForInterface(b->target,&ponGuid,&f->header,sizeof(*f),1,b->target));
    b->queried=TRUE;
    if(!base||f->header.Size!=0x70||f->header.Version!=1||f->header.Context!=f||
       !f->client||!f->header.InterfaceDereference)return STATUS_REVISION_MISMATCH;
    // Only compare while the provider's referenced interface pins the implementation.
    const ULONG rva[]={0x13a0,0x16a0,0x19a0,0x1ca0,0x1e80,0x2240,0x2060,0x2420};
    for(unsigned i=0;i<RTL_NUMBER_OF(rva);i++){
        ULONG_PTR address=0;
        RtlCopyMemory(&address,(PUCHAR)f+0x28+sizeof(PVOID)*i,sizeof(address));
        if(address!=(ULONG_PTR)base+rva[i])return STATUS_REVISION_MISMATCH;
    }
    return STATUS_SUCCESS;
}
static void releasePon(PonBus *b){
    if(b->queried&&b->f.header.InterfaceDereference)
        b->f.header.InterfaceDereference(b->f.header.Context);
    if(b->opened)WdfIoTargetClose(b->target);
    if(b->target)WdfObjectDelete(b->target);
    RtlZeroMemory(b,sizeof(*b));
}
