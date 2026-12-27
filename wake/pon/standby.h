// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB322FU PMK8550 W2. Serialize all hardware calls with the KMDF passive
// interrupt lock. The console epoch is independent of the panel's backlight.
#pragma once
#include "shared.h"
#include "notify.h"

enum { W2_IGNORE, W2_ACK, W2_SIGNAL, W2_FAULT };
enum { W2_POWER=10, W2_DISPLAY_ON, W2_OTHER_EPOCH, W2_TEARDOWN };
typedef struct {
    Shared pair;
    uint32_t epoch,attempts,blocked,successful,volume,pressed,released,discarded;
    uint32_t irqCount,unknown,failures,bursts,firstUs,ackMs,armMs,closeMs,lastError;
} Standby;

static inline int standbyClose(Standby *w,SharedIo *io,unsigned why,uint32_t ms){
    if(!w->pair.owned)return 1;
    int ok=pairStop(&w->pair,io,why);
    w->closeMs=ms;
    if(!ok||!w->pair.restored||w->pair.closeErrors){
        w->blocked=1;
        w->lastError=S_CLOSE;
        ++w->failures;
        return 0;
    }
    return 1;
}
// Epoch low bits: 0 = on/dim, 1 = off, 2 = one delivered/claimed press.
// No arm at install, on a stale display callback, or a second time per off.
static inline int standbyNeeds(const Standby *w,uint32_t state){
    if(w->pair.owned)return w->epoch!=state||!w->pair.armed;
    return (state&3u)==1 && !w->blocked && w->epoch!=state;
}
static inline int standbyApply(Standby *w,SharedIo *io,uint32_t state,uint32_t ms){
    if(!standbyNeeds(w,state))return 1;
    if(w->pair.owned&&!standbyClose(w,io,(state&3u)?W2_OTHER_EPOCH:W2_DISPLAY_ON,ms))return 0;
    if((state&3u)!=1||w->epoch==state||w->blocked)return 1;
    w->epoch=state;
    w->pair=(Shared){0};
    w->attempts++;
    w->bursts=w->firstUs=0;
    if(!pairStart(&w->pair,io)){
        w->lastError=w->pair.fail;
        ++w->failures;
        // A key held at screen-off can be retried on the NEXT off edge.
        // An I/O or cleanup error prevents any more attempts this boot.
        if(w->pair.fail!=S_BAD_START||w->pair.closeErrors||w->pair.owned)w->blocked=1;
        return 0;
    }
    ++w->successful;
    w->armMs=ms;
    return 1;
}
static inline int standbyFault(Standby *w,SharedIo *io,uint32_t ms,uint32_t error,int owned){
    w->pair.fail=error;w->lastError=error;w->blocked=1;++w->failures;
    (void)standbyClose(w,io,S_FAILED,ms);
    return owned?W2_FAULT:W2_IGNORE;
}
// W1C's 45 s bench timer is intentionally NOT used for system standby.
// Rate-limit IRQ storms in a sliding burst, not by duration asleep.
static inline int standbyIrq(Standby *w,SharedIo *io,uint32_t state,uint32_t ms,uint32_t us){
    Shared *p=&w->pair;
    if(!p->armed||!p->owned)return W2_IGNORE;
    ++w->irqCount;
    if(!w->bursts || (uint32_t)(us-w->firstUs)>=250000u){w->firstUs=us;w->bursts=0;}
    if(++w->bursts>24)return standbyFault(w,io,ms,S_TOO_NOISY,0);
    PonSnapshot s={0};
    // Two reads accommodate skew at an edge. A shared parent can also fire
    // for an unrelated PMIC. Never acknowledge an unowned bit.
    int valid=0;
    for(unsigned i=0;i<2;i++){
        if(!io->snap(io->arg,&s))continue;
        if(!pairProfile(&s)||s.enabled!=1)break;
        if(s.pending==s.latch){valid=1;break;}
    }
    p->lastPending=s.pending;p->lastLatch=s.latch;p->lastRt=s.rt;
    if(!valid)return standbyFault(w,io,ms,S_BAD_EVENT,0);
    if(!s.pending){++w->unknown;++p->foreign;return W2_IGNORE;}
    if(!pairMask(s.pending))return standbyFault(w,io,ms,S_BAD_EVENT,0);
    if(!io->clear(io->arg,(uint8_t)s.pending))return standbyFault(w,io,ms,S_CLEAR,1);
    ++p->hits;p->mask|=s.pending;w->ackMs=ms;
    if(s.pending&S_MINUS){++w->volume;pairCount(p,S_MINUS,s.rt,ms);}
    if(s.pending&S_POWER){
        // At arm both keys were released and both latches were drained.
        // If D0 entry outlasted a complete tap, its fresh power latch is
        // still evidence of a press, even with the real-time bit now low.
        if(s.rt&S_POWER)++w->pressed;else ++w->released;
        pairCount(p,S_POWER,s.rt,ms);
        if(!standbyClose(w,io,W2_POWER,ms))return W2_FAULT;
        if(state==w->epoch && ponClaim(state))return W2_SIGNAL;
        ++w->discarded;
        return W2_ACK;
    }
    if(state!=w->epoch){
        if(!standbyClose(w,io,W2_DISPLAY_ON,ms))return W2_FAULT;
        return W2_ACK;
    }
    // Leave the gate available for a later power press. A fresh edge while
    // clearing volume is serviced by the next invocation, bounded above.
    PonSnapshot after={0};
    if(!io->snap(io->arg,&after)||!pairProfile(&after)||after.enabled!=1)
        return standbyFault(w,io,ms,S_RECHECK,1);
    return W2_ACK;
}
