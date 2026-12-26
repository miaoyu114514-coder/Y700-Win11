// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the real Windows request handler and SMMU writer with instrumented OS calls.
#define PCM_HOST_TEST
#include "../window.cpp"
#include "../permit.h"
#include <cstdio>
static void *ctx;
static PcmRequest req;
static int op(unsigned action){
    req.action=action;return pcmHandle(&ctx,regs,&req);
}
static void reset(){
    assert(!ctx);
    // Simulated reboot is the only time we reclaim an exposed allocation.
    free(pages);pages=nullptr;lowPower=false;
    reads=writes=allocs=frees=dropAt=0;
    req={};req.rev=PCM_REV;
    memset(regs,0,sizeof(regs));
    regs[kIdr0/4]=kIdr0S1ts|128;regs[kIdr1/4]=80|(5u<<28);regs[kIdr2/4]=kIdr2Ptfs4k|0x10;
    for(unsigned i=0;i<3;i++)regs[smrOffset(i)/4]=0x80001401+i;
    regs[s2crOffset(0)/4]=78;
    regs[s2crOffset(6)/4]=0x0300006e;
}
static void haltPinned(){
    lowPower=true;pcmHalt(&ctx);
    assert(!ctx&&!frees&&allocs==1&&pages);
    reset();
}
static void leases(){
    reset();
    req.rev=0x50434d31;
    assert(op(PcmSurvey)!=0&&!ctx&&!writes);
    req.rev=PCM_REV;
    assert(op(PcmAllocate)!=0);
    assert(op(PcmSurvey)==0&&!writes);
    uint64_t bound=0;unsigned prev=0;
    for(unsigned i=0;i<4096;i++){
        assert(!op(PcmSurvey)&&!op(PcmAllocate)&&req.lease&&req.lease!=prev);
        assert(req.reuses==i && req.matches==4 && req.bank==77);
        if(!i)bound=writes;
        assert(writes==bound && bound>0 && allocs==1 && !frees);
        assert(op(PcmSurvey)!=0 && op(PcmAllocate)!=0);
        unsigned curr=req.lease;
        req.lease=prev;assert(op(PcmRelease)!=0 && op(PcmTransfer)!=0);
        req.lease=curr;prev=curr;
        req.slot=SLOT_COUNT;assert(op(PcmTransfer)!=0);
        req.slot=i%SLOT_COUNT;
        req.samples[0]=0x3456;
        assert(!op(PcmTransfer));
        assert(*(uint16_t*)(pages+12288+req.slot*SLOT_BYTES)==0x3456);
        // Any SMMU read or write now aborts the host test.
        lowPower=true;
        assert(!op(PcmRelease)&&!req.lease);
        assert(op(PcmRelease)!=0 && op(PcmTransfer)!=0);
        lowPower=false;
        if(i%64==0)for(unsigned j=12288;j<allocation;j++)assert(!pages[j]);
        assert(writes==bound && regs[0xc18/4]==0x0300006e);
    }
    assert(((uint64_t*)pages)[1]==(0x12346000|kDescTable));
    haltPinned();
    puts("PASS 4096 leases, 1 allocation, stop/halt with MMIO forbidden, clean buffers, stale lease + PCM1 rejected");
}
static void faults(){
    reset();assert(!op(PcmSurvey)&&!op(PcmAllocate));
    req.samples[0]=1;assert(!op(PcmTransfer));lowPower=true;
    assert(!op(PcmAbandon)&&pages[12288]==1);
    assert(op(PcmSurvey)!=0&&op(PcmAllocate)!=0&&op(PcmRelease)!=0);haltPinned();
    assert(!op(PcmSurvey)&&!op(PcmAllocate));
    unsigned cb=((Board*)ctx)->cb;
    regs[(cb+kCbFsr)/4]=2;
    assert(op(PcmTransfer)!=0);haltPinned();
    assert(!op(PcmSurvey)&&!op(PcmAllocate)&&!op(PcmRelease));
    regs[(cb+kCbTtbr0Lo)/4]^=4096;uint64_t old=writes;
    assert(op(PcmSurvey)!=0&&writes==old);haltPinned();
    assert(!op(PcmSurvey));
    regs[smrOffset(6)/4]=0x80001001;
    assert(op(PcmAllocate)!=0 && !writes && frees==1 && !pages);
    pcmHalt(&ctx);reset();
    assert(!op(PcmSurvey));
    regs[(cb+kCbTlbStatus)/4]=1;
    assert(op(PcmAllocate)!=0 && op(PcmSurvey)!=0);haltPinned();
    assert(!op(PcmSurvey));dropAt=1;
    assert(op(PcmAllocate)!=0 && op(PcmSurvey)!=0);haltPinned();
    // All free entries return the faulting value. Only a new bank number
    // may ever be written. Slot 6 and the Wi-Fi slot stay unmodified.
    for(unsigned i=3;i<128;i++)regs[s2crOffset(i)/4]=0x0300006e;
    assert(!op(PcmSurvey)&&!op(PcmAllocate));
    assert(regs[0xc18/4]==0x0300006e && !regs[smrOffset(6)/4]);
    lowPower=true;assert(!op(PcmRelease));haltPinned();
    // Drop one SMR or S2CR write after at least one routing entry was changed.
    assert(!op(PcmSurvey)&&!op(PcmAllocate));
    unsigned lastRoute=writes-2;
    haltPinned();
    for(unsigned j=0;j<6;j++){
        assert(!op(PcmSurvey));dropAt=lastRoute-j;
        assert(op(PcmAllocate)!=0 && op(PcmSurvey)!=0 && writes<=dropAt+1);
        haltPinned();
    }
    puts("PASS DSP abandon, SMMU fault, owner change, failed preflight, TLB timeout and partial binding without restore/free");
}
static void gates(){
    PlaybackPermit grant={7,15000,ModeCheck};
    assert(permitMode(&grant,7,0)==ModeCheck);
    assert(!permitMode(&grant,0,0)&&!permitMode(&grant,8,0));
    assert(!permitMode(&grant,7,15000)&&!permitMode(&grant,7,15001));
    grant.untilMs=15001;assert(!permitMode(&grant,7,0));
    grant.mode=ModeBench;assert(permitMode(&grant,7,1)==ModeBench);
    grant.mode=ModeListen;grant.untilMs=120000;
    assert(permitMode(&grant,7,0)==ModeListen);
    grant.untilMs++;assert(!permitMode(&grant,7,0));
    grant.mode=4;assert(!permitMode(&grant,7,10));
    grant={};assert(!permitMode(&grant,7,0));
    puts("PASS gate off by default, stale epoch, reboot, invalid mode and deadline rejection");
}
int main(){leases();faults();gates();}
