// SPDX-License-Identifier: BSD-2-Clause-Patent
// PMK8550 PON pair on TB322FU. Never program type, polarity or enable bits.
// PASSIVE interrupt lock serializes this state with the watchdog and D0 exit.
#pragma once
#include "sequence.h"
enum { S_MINUS=0x40, S_POWER=0x80, S_KEYS=0xc0, S_LIMIT_MS=45000, S_LIMIT_IRQ=24 };
enum { S_NONE, S_COMPLETE, S_TIMEOUT, S_D0EXIT, S_FAILED, S_TOO_MANY, S_OPEN_ERROR };
enum { S_NOERR, S_BAD_START, S_STALE_CLEAR, S_NOT_QUIET, S_OPEN, S_CHECK_GATE,
       S_BAD_EVENT, S_CLEAR, S_RECHECK, S_CLOSE, S_TOO_NOISY };
typedef struct {
    void *arg;
    int (*snap)(void *,PonSnapshot *);
    int (*gate)(void *,int);
    int (*clear)(void *,uint8_t);
} SharedIo;
typedef struct {
    PonSnapshot final;
    uint32_t armed,owned,attempted,reason,fail,restored,closeErrors,closeAttempts,finalValid;
    uint32_t hits,foreign,stale,mask,levels,same,minusDown,minusUp,powerDown,powerUp;
    uint32_t sequence,at[4],activeMs,lastPending,lastLatch,lastRt;
} Shared;
static inline int pairMask(uint32_t bits){
    return bits && !(bits&~(uint32_t)S_KEYS);
}
static inline int pairProfile(const PonSnapshot *s){
    return s->type==S_KEYS && s->high==S_KEYS && s->low==S_KEYS && s->en==S_KEYS &&
           (s->rt&~S_KEYS)==0x10 && !(s->pending&~(uint32_t)S_KEYS) &&
           !(s->latch&~S_KEYS) && s->enabled<=1;
}
static inline int pairReady(const PonSnapshot *s){
    return pairProfile(s) && !s->enabled && s->pending==s->latch && !(s->rt&S_KEYS);
}
static inline int pairComplete(const Shared *q){
    return q->minusDown && q->minusDown==q->minusUp && q->powerDown &&
           q->powerDown==q->powerUp && !q->levels;
}
static inline int pairPass(const Shared *q){
    return q->reason==S_COMPLETE && pairComplete(q) && q->restored && q->finalValid &&
           !q->armed && !q->owned && !q->fail && !q->closeErrors &&
           pairReady(&q->final) && !q->final.pending;
}
// Do not alter latches on timeout or clear a newly arrived key at shutdown.
// Only close a gate we tried to open, even if the enable returned an error.
static inline int pairStop(Shared *q,SharedIo *io,unsigned why){
    q->armed=0;
    if(!q->reason)q->reason=why;
    if(!q->owned)return 1;
    for(unsigned i=0;i<3;i++){
        ++q->closeAttempts;
        int ok=io->gate(io->arg,0);
        PonSnapshot s={0};
        q->finalValid=io->snap(io->arg,&s);
        q->final=s;
        if(!ok||!q->finalValid||s.enabled)++q->closeErrors;
        if(q->finalValid&&!s.enabled){
            q->owned=0;
            q->restored=pairProfile(&s);
            if(!q->restored&&!q->fail)q->fail=S_CLOSE;
            return 1;
        }
    }
    if(!q->fail)q->fail=S_CLOSE;
    return 0;
}
static inline int pairStart(Shared *q,SharedIo *io){
    if(q->attempted || q->reason || q->owned)return 0;
    q->attempted=1;
    PonSnapshot a={0};
    if(!io->snap(io->arg,&a)||!pairReady(&a)){q->fail=S_BAD_START;goto fail;}
    if(a.pending){
        q->stale=a.pending;
        if(!io->clear(io->arg,(uint8_t)a.pending)){q->fail=S_STALE_CLEAR;goto fail;}
    }
    if(!io->snap(io->arg,&a)||!pairReady(&a)||a.pending){q->fail=S_NOT_QUIET;goto fail;}
    q->owned=1;
    if(!io->gate(io->arg,1)){q->fail=S_OPEN;goto fail;}
    if(!io->snap(io->arg,&a)||!pairProfile(&a)||!a.enabled||a.pending||a.latch||(a.rt&S_KEYS)){
        q->fail=S_CHECK_GATE;goto fail;
    }
    q->armed=1;
    return 1;
fail:
    (void)pairStop(q,io,S_OPEN_ERROR);
    return 0;
}
static inline void pairCount(Shared *q,unsigned bit,uint32_t level,uint32_t ms){
    if(!((level^q->levels)&bit)){++q->same;return;}
    unsigned code;
    if(bit==S_MINUS){
        if(level&bit){++q->minusDown;code=1;}else{++q->minusUp;code=2;}
    }else{
        if(level&bit){++q->powerDown;code=3;}else{++q->powerUp;code=4;}
    }
    unsigned total=q->minusDown+q->minusUp+q->powerDown+q->powerUp;
    if(total<=4)q->at[total-1]=ms;
    q->sequence=(q->sequence<<4)|code;
    q->levels=(q->levels&~bit)|(level&bit);
}
static inline int pairEvent(Shared *q,SharedIo *io,uint32_t ms){
    if(!q->armed)return P_FOREIGN;
    if(ms>=S_LIMIT_MS){(void)pairStop(q,io,S_TIMEOUT);return P_FOREIGN;}
    if(q->hits+q->foreign>=S_LIMIT_IRQ){
        q->fail=S_TOO_NOISY;(void)pairStop(q,io,S_TOO_MANY);return P_FOREIGN;
    }
    PonSnapshot s={0};
    // A second key can arrive between the PMIC latch and APID status reads.
    // Repeat once for skew. Refuse unrelated bits and never claim their IRQ.
    int mine=0;
    for(unsigned i=0;i<2;i++){
        if(!io->snap(io->arg,&s)||!pairProfile(&s)||!s.enabled){q->fail=S_BAD_EVENT;goto fail;}
        if(s.pending==s.latch)break;
    }
    q->lastPending=s.pending;q->lastLatch=s.latch;q->lastRt=s.rt;
    if(!s.pending&&!s.latch){++q->foreign;return P_FOREIGN;}
    if(!pairMask(s.pending)||s.pending!=s.latch){q->fail=S_BAD_EVENT;goto fail;}
    mine=1;
    if(!io->clear(io->arg,(uint8_t)s.pending)){q->fail=S_CLEAR;goto fail;}
    PonSnapshot a={0};
    if(!io->snap(io->arg,&a)||!pairProfile(&a)||!a.enabled||
        ((a.pending|a.latch)&s.pending)){
        q->fail=S_RECHECK;goto fail;
    }
    ++q->hits;q->mask|=s.pending;
    if(s.pending&S_MINUS)pairCount(q,S_MINUS,s.rt,ms);
    if(s.pending&S_POWER)pairCount(q,S_POWER,s.rt,ms);
    if(pairComplete(q)&&!(a.rt&S_KEYS)&&!a.latch&&!a.pending)(void)pairStop(q,io,S_COMPLETE);
    return P_HANDLED;
fail:
    (void)pairStop(q,io,S_FAILED);
    return mine?P_ERROR:P_FOREIGN;
}
