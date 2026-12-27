// SPDX-License-Identifier: BSD-2-Clause-Patent
// Only the selected PPID's IRQ_CLEAR may be written via MMIO. qcspmi8750
// owns the transaction engine and ACC_ENABLE. Do not use its unbounded
// IRQ_CLEAR busy wait (8414bcf5db18c82c, RVA 0x73f4..0x7430).
#pragma once
#include "route.h"
typedef struct {
    PonBus bus;
    PonRoute route;
    PULONG irq;
    BOOLEAN writable,gateAttempted;
    ULONG directGate,directPending,matched,ackMask,ackCount,latchCount,ackPolls,writeStatus;
} PairHw;

static NTSTATUS mapPonIrq(PairHw *h,BOOLEAN active){
    // QCOMF101 _CRS = 0x0c400000..0x0c8fffff. Use only bus 0.
    if(!live(&h->bus)||h->irq)return STATUS_INVALID_DEVICE_STATE;
    PHYSICAL_ADDRESS a;
    a.QuadPart=0x0c400000;
    PULONG core=MmMapIoSpaceEx(a,0x3000,PAGE_READONLY|PAGE_NOCACHE);
    if(!core)return STATUS_INSUFFICIENT_RESOURCES;
    a.QuadPart=0x0c42d000;
    PULONG owners=MmMapIoSpaceEx(a,0x1000,PAGE_READONLY|PAGE_NOCACHE);
    PonRoute *r=&h->route;
    r->version=READ_REGISTER_ULONG(core);
    r->count=READ_REGISTER_ULONG(core+1)&0x7ff;
    if(owners&&routeRange(r)){
        for(ULONG i=0;i<r->count;i++){
            ULONG m=READ_REGISTER_ULONG(core+0x2000/4+i);
            if(routeMatch(m))routeEntry(r,i,m,READ_REGISTER_ULONG(owners+i));
        }
    }
    if(owners)MmUnmapIoSpace(owners,0x1000);
    MmUnmapIoSpace(core,0x3000);
    if(!routeValid(r))return STATUS_DEVICE_CONFIGURATION_ERROR;
    // W1B read-only discovery on this board, additionally pin the write path.
    if(active&&(r->version!=0x70020000||r->count!=896||r->ppids!=1||
                r->apid!=581||r->map!=0x01001300))return STATUS_REVISION_MISMATCH;
    a.QuadPart=0x0c500100ULL+0x1000ULL*r->apid;
    h->irq=MmMapIoSpaceEx(a,12,(active?PAGE_READWRITE:PAGE_READONLY)|PAGE_NOCACHE);
    if(!h->irq)return STATUS_INSUFFICIENT_RESOURCES;
    h->writable=active;
    return STATUS_SUCCESS;
}
static void disconnectPair(PairHw *h){
    h->writable=FALSE;
    if(h->irq){MmUnmapIoSpace(h->irq,12);h->irq=NULL;}
    releasePon(&h->bus);
}
static int pairSnapHw(void *ctx,PonSnapshot *s){
    PairHw *h=ctx;
    PonOps io={&h->bus,readPon,NULL,NULL,statePon,NULL,NULL};
    if(!h->irq||!ponRead(&io,s))return 0;
    h->directGate=READ_REGISTER_ULONG(h->irq);
    h->directPending=READ_REGISTER_ULONG(h->irq+1);
    h->matched=h->directGate==s->enabled && h->directPending==s->pending;
    return (int)h->matched;
}
static int pairGateHw(void *ctx,int on){
    PairHw *h=ctx;
    if(!h->writable||!h->irq||!routeValid(&h->route))return 0;
    if(on&&(!h->matched||READ_REGISTER_ULONG(h->irq)||READ_REGISTER_ULONG(h->irq+1)))return 0;
    if(on)h->gateAttempted=TRUE;
    if(!h->gateAttempted)return 0;
    int applied=gatePon(&h->bus,on);
    if(!on&&applied&&!READ_REGISTER_ULONG(h->irq))h->gateAttempted=FALSE;
    return applied;
}
static int pairClearHw(void *ctx,uint8_t bits){
    PairHw *h=ctx;
    if(!h->writable||!h->irq||!h->matched||!live(&h->bus)||!routeValid(&h->route)||
       !pairMask(bits)||h->directPending!=bits||READ_REGISTER_ULONG(h->irq)!=h->directGate||
       READ_REGISTER_ULONG(h->irq+1)!=bits)return 0;
    // W1C: ACK only sampled bits, then PMIC LATCHED_CLR through the live provider.
    WRITE_REGISTER_ULONG(h->irq+2,(ULONG)bits);
    ++h->ackCount;h->ackMask|=bits;
    for(ULONG n=0;n<16;n++){
        ++h->ackPolls;
        if(!(READ_REGISTER_ULONG(h->irq+1)&bits)){
            UCHAR data=bits;
            h->writeStatus=h->bus.f.write(h->bus.f.client,0,0x1314,&data,1);
            if(!h->writeStatus)++h->latchCount;
            return !h->writeStatus;
        }
        KeStallExecutionProcessor(1);
    }
    return 0;
}
