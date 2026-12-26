// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compiled into the optional WF00 build, the sole PnP owner of the Apps SMMU.
#ifdef PCM_HOST_TEST
#include "tests/window_os.h"
#else
#include <ntddk.h>
#endif
#include <string.h>
#include "pcm.h"
#include "vendor/StreamMap.h"
namespace {
using namespace sm8750wifi::iova;
using namespace erhai;
using Ptr=volatile ULONG*;
static unsigned load(Ptr p){ return READ_REGISTER_ULONG(p); }
static void store(Ptr p,unsigned v){ WRITE_REGISTER_ULONG(p,v); }
static void stall(unsigned us){KeStallExecutionProcessor(us);}
struct Regs {
    Ptr p;
    unsigned read(unsigned off)const{return load(p+off/4);}
    void write(unsigned off,unsigned v){store(p+off/4,v);}
    bool sync(unsigned cmd,unsigned busy){
        write(cmd,~0u);
        const auto end=KeQueryInterruptTime()+1000000;
        while(read(busy)&1){if(KeQueryInterruptTime()>=end)return false; stall(5);}
        return true;
    }
};
constexpr unsigned pcmSize=SPEAKER_BYTES;
constexpr unsigned allocation=pcmSize+3*PAGE_SIZE;
struct Board {
    Regs mmu;
    unsigned cb,bank,n,oas,fsr,lease,reuses;
    Match matches[count];
    uint64_t pa;
    uint8_t *pool;
    bool touched,valid,stuck,busy;
    void silence(){
        // Noncached ARM64 memory: aligned volatile writes, no vector memset.
        auto *data=(volatile uint64_t*)(pool+3*PAGE_SIZE);
        for(unsigned i=0;i<pcmSize/8;i++)data[i]=0;
        KeMemoryBarrier();
    }
    bool flush(){mmu.write(kTlbiAllNsNh,~0u);return mmu.sync(kTlbGSync,kTlbGStatus);}
    bool own(){
        if(!valid||mmu.read(cb+kCbTtbr0Lo)!=uint32_t(pa)||mmu.read(cb+kCbTtbr0Hi)!=ttbr0Hi(pa,bank)||
          (mmu.read(cb+kCbSctlr)&kSctlrRequired)!=kSctlrRequired)return false;
        for(unsigned i=0;i<n;i++){
            const auto &m=matches[i];
            if(mmu.read(smrOffset(m.slot))!=m.desired||(mmu.read(s2crOffset(m.slot))&0x300ffu)!=bank)return false;
        }
        fsr=mmu.read(cb+kCbFsr)&kFsrFaults;
        return !fsr;
    }
    // The translation belongs to the adapter, never to an ACX stream.
    // PcmRelease, halt and failure paths must not write SMR/S2CR or disable
    // this bank. In particular a register readback is NOT a restore value.
    bool bind(){
        if(!findAudioBank(mmu,matches,n,bank,cb,oas))return false;
        if(!n||bank==0||mmu.read(cb+kCbFsr)&kFsrFaults)return false;
        Match check[count];unsigned n2,b2,c2,o2;
        if(!findAudioBank(mmu,check,n2,b2,c2,o2)||n!=n2||bank!=b2||cb!=c2||oas!=o2||memcmp(matches,check,n*sizeof(Match)))return false;
        if(mmu.read(cb+kCbSctlr)&kSctlrM)return false;
        touched=true;
        mmu.write(cba2rOffset(bank),1); mmu.write(cbarOffset(bank),kCbarStage1);
        mmu.write(cb+kCbTcr2,tcr2Window(oas));mmu.write(cb+kCbTcr,kTcrWindow);
        mmu.write(cb+kCbTtbr0Lo,uint32_t(pa));mmu.write(cb+kCbTtbr0Hi,ttbr0Hi(pa,bank));
        mmu.write(cb+kCbTtbr1Lo,0);mmu.write(cb+kCbTtbr1Lo+4,0);mmu.write(cb+kCbContextIdr,0);
        mmu.write(cb+kCbMair0,kMair0Nc);mmu.write(cb+kCbMair1,0);
        mmu.write(cb+kCbTlbiAll,~0u);
        if(!mmu.sync(cb+kCbTlbSync,cb+kCbTlbStatus))return false;
        mmu.write(cb+kCbSctlr,kSctlrWindow);
        if((mmu.read(cb+kCbSctlr)&kSctlrRequired)!=kSctlrRequired||mmu.read(cba2rOffset(bank))!=1||
           mmu.read(cbarOffset(bank))!=kCbarStage1||mmu.read(cb+kCbTtbr0Lo)!=uint32_t(pa)||
           mmu.read(cb+kCbTtbr0Hi)!=ttbr0Hi(pa,bank)||mmu.read(cb+kCbTcr)!=kTcrWindow)return false;
        for(unsigned i=0;i<n;i++){
            const auto &m=matches[i];
            if(mmu.read(smrOffset(m.slot))!=m.oldSmr||mmu.read(s2crOffset(m.slot))!=m.oldS2cr)return false;
            mmu.write(s2crOffset(m.slot),bank);
            if(m.oldSmr!=m.desired)mmu.write(smrOffset(m.slot),m.desired);
            if((mmu.read(s2crOffset(m.slot))&0x300ffu)!=bank||mmu.read(smrOffset(m.slot))!=m.desired)return false;
        }
        valid=flush();return own();
    }
    bool memory(){
        if(valid){
            if(!own()){stuck=true;return false;}
            ++reuses;
            return true;
        }
        if(stuck||pool)return false;
        PHYSICAL_ADDRESS lo={},hi={},boundary={};hi.QuadPart=(1ll<<36)-1;
        pool=(uint8_t*)MmAllocateContiguousMemorySpecifyCache(allocation,lo,hi,boundary,MmNonCached);
        if(!pool)return false;
        pa=MmGetPhysicalAddress(pool).QuadPart;
        if(pa && !(pa&4095) && pa+allocation<=1ull<<36){
            volatile auto *t=(volatile uint64_t*)pool;
            for(unsigned i=0;i<allocation/8;i++)t[i]=0;
            t[SPEAKER_IOVA>>30]=(pa+4096)|kDescTable;
            t[512+((SPEAKER_IOVA>>21)&511)]=(pa+8192)|kDescTable;
            for(unsigned i=0;i<pcmSize/4096;i++)t[1024+i]=(pa+12288+i*4096)|kLeafRw|3;
            KeMemoryBarrier();
            if(bind())return true;
        }
        // Once programming has begun, we may no longer be able to prove
        // that a device cannot DMA into these pages. Fail closed until reboot.
        if(touched)stuck=true;
        else {MmFreeContiguousMemorySpecifyCache(pool,allocation,MmNonCached);pool=nullptr;}
        return false;
    }
};
static_assert(PAGE_SIZE==4096 && SLOT_COUNT*SLOT_BYTES<=pcmSize,"PCM layout");
}
extern "C" void pcmHalt(void **context){
    Board *b=(Board*)*context;if(!b)return;
    // No live restore on PnP removal. A still-reachable allocation (76 KiB)
    // stays pinned until reset. No pointer to the freed metadata is in a PTE.
    if(!b->touched&&b->pool)MmFreeContiguousMemorySpecifyCache(b->pool,allocation,MmNonCached);
    ExFreePool(b);*context=nullptr;
}
extern "C" int pcmHandle(void **context,volatile void *mmu,PcmRequest *req){
    if(!mmu||req->rev!=PCM_REV)return -1;
    Board *b=(Board*)*context;
    if(!b && req->action==PcmSurvey){
        b=(Board*)ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(Board),'M7AY');
        if(!b)return -1;
        b->mmu.p=(Ptr)mmu;*context=b;
    }
    if(!b||b->stuck||b->mmu.p!=mmu)return -1;
    if(req->action==PcmSurvey){
        if(b->busy)return -1;
        if(b->valid){
            if(!b->own()){b->stuck=true;return -1;}
        }else if(!findAudioBank(b->mmu,b->matches,b->n,b->bank,b->cb,b->oas))return -1;
        req->lease=0;
    }else if(req->action==PcmAllocate){
        if(req->lease||b->busy||!b->memory())return -1;
        if(!++b->lease)++b->lease;
        req->lease=b->lease;
        b->busy=true;
    }else{
        if(!b->busy||!req->lease||req->lease!=b->lease)return -1;
        if(req->action==PcmTransfer){
            if(req->slot>=SLOT_COUNT)return -1;
            if(!b->own()){b->stuck=true;return -1;}
            volatile int16_t *dst=(volatile int16_t*)(b->pool+3*PAGE_SIZE+req->slot*SLOT_BYTES);
            for(unsigned i=0;i<SLOT_BYTES/2;i++)dst[i]=req->samples[i];
            KeMemoryBarrier();
        }else if(req->action==PcmRelease){
            // Only after all WRITE_DONE and MEM_UNMAP replies. No MMIO
            // (even reads) after clocks have been removed.
            b->silence();
            b->busy=false;
            req->lease=0;
        }else if(req->action==PcmAbandon){
            // No clearing, reuse or free while the DSP might still own it.
            b->stuck=true;
        }else return -1;
    }
    req->bank=b->bank;req->matches=b->n;req->fsr=b->fsr;req->reuses=b->reuses;
    return 0;
}
