// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 PMK8550 PON, SID 0, PPID 0x13. No reset, watchdog, shutdown or GPIO writes.
#pragma once
#include <stdint.h>
enum { P_RT=0x10, P_TYPE=0x11, P_HIGH=0x12, P_LOW=0x13, P_LATCH_CLR=0x14,
       P_EN=0x15, P_DIS=0x16, P_LATCH=0x18, P_BIT=0x80 };
typedef struct {
    void *ctx;
    int (*read)(void *,unsigned,uint8_t *);
    int (*cfg)(void *,unsigned,uint8_t); // RMW of bit 7 only
    int (*command)(void *,unsigned);      // write-one bit 7 only
    int (*state)(void *,uint32_t *,uint32_t *);
    int (*gate)(void *,int);
    int (*ack)(void *);
} PonOps;
typedef struct {
    uint8_t rt,type,high,low,en,latch;
    uint32_t enabled,pending;
} PonSnapshot;
typedef struct {
    PonSnapshot before;
    uint8_t armed,ownedGate,ownedEnable,changed;
    uint32_t qualified,foreign,failed,restoreErrors;
} PonSession;
enum { P_OK, P_BUSY, P_IO, P_INVALID, P_RESTORE, P_DISABLED };
enum { P_FOREIGN, P_HANDLED, P_ERROR };

static inline int ponRead(PonOps *io,PonSnapshot *s){
    return io->read(io->ctx,P_RT,&s->rt) && io->read(io->ctx,P_TYPE,&s->type) &&
           io->read(io->ctx,P_HIGH,&s->high) && io->read(io->ctx,P_LOW,&s->low) &&
           io->read(io->ctx,P_EN,&s->en) && io->read(io->ctx,P_LATCH,&s->latch) &&
           io->state(io->ctx,&s->enabled,&s->pending);
}
static inline int ponClean(const PonSession *p){
    return !p->ownedGate&&!p->ownedEnable&&!p->changed;
}
static inline int ponConfigBit(PonOps *io,unsigned off,uint8_t value){
    uint8_t v=0;
    return io->cfg(io->ctx,off,value&P_BIT) && io->read(io->ctx,off,&v) && !((v^value)&P_BIT);
}
// Release in reverse order. A failed operation might already have reached hardware.
// Keep its ownership bit for another cleanup attempt, never open a second session.
static inline int ponClose(PonSession *p,PonOps *io){
    uint8_t en=0;
    uint32_t gate=0,pend=0;
    p->armed=0;
    if(p->ownedEnable){
        if(io->command(io->ctx,P_DIS) && io->read(io->ctx,P_EN,&en) && !(en&P_BIT))
            p->ownedEnable=0;
    }
    if(p->ownedGate){
        if(io->read(io->ctx,P_EN,&en) && io->state(io->ctx,&gate,&pend) &&
           !(en&~P_BIT) && !(pend&~(uint32_t)P_BIT)){
            if(!gate || (io->gate(io->ctx,0)&&io->state(io->ctx,&gate,&pend)&&!gate))
                p->ownedGate=0;
        }
    }
    if(!p->ownedEnable&&!p->ownedGate){
        if(p->changed&8){
            if(io->ack(io->ctx)&&io->command(io->ctx,P_LATCH_CLR))p->changed&=~8u;
        }
        const uint8_t orig[]={p->before.type,p->before.high,p->before.low};
        for(int i=2;i>=0;i--){
            if((p->changed&(1u<<i))&&ponConfigBit(io,P_TYPE+i,orig[i]))
                p->changed&=~(1u<<i);
        }
    }
    if(ponClean(p))return P_OK;
    ++p->restoreErrors;
    return P_RESTORE;
}
static inline int ponArm(PonSession *p,PonOps *io){
    if(p->armed||!ponClean(p)||p->restoreErrors||p->failed)return P_DISABLED;
    PonSnapshot a={0};
    if(!ponRead(io,&a))return P_IO;
    if(a.enabled||a.en||a.pending||(a.rt&P_BIT))return P_BUSY;
    if(a.rt==0xff||a.latch==0xff||(a.type==0xff&&a.high==0xff&&a.low==0xff))return P_INVALID;
    p->before=a;
    // Only a rising edge reports a power press. Release never wakes a second time.
    const uint8_t old[]={a.type,a.high,a.low}, target[]={P_BIT,P_BIT,0};
    for(unsigned i=0;i<3;i++){
        if((old[i]^target[i])&P_BIT){
            p->changed|=(uint8_t)(1u<<i);
            if(!ponConfigBit(io,P_TYPE+i,target[i]))goto fail;
        }
    }
    // A stale latch is not a new press. Never clear a different peripheral or bit.
    uint8_t v=0;
    if(!io->command(io->ctx,P_LATCH_CLR)||!io->read(io->ctx,P_LATCH,&v)||(v&P_BIT)||
       !io->read(io->ctx,P_RT,&v)||(v&P_BIT)||!io->read(io->ctx,P_EN,&v)||v)goto fail;
    uint32_t gate=0,pend=0;
    if(!io->state(io->ctx,&gate,&pend)||gate||pend)goto fail;
    p->ownedGate=1;
    if(!io->gate(io->ctx,1)||!io->state(io->ctx,&gate,&pend)||gate!=1||pend)goto fail;
    p->ownedEnable=1;p->changed|=8;
    if(!io->command(io->ctx,P_EN)||!io->read(io->ctx,P_EN,&v)||v!=P_BIT)goto fail;
    p->armed=1;
    return P_OK;
fail:
    ++p->failed;
    return ponClose(p,io)==P_OK?P_IO:P_RESTORE;
}
static inline int ponInterrupt(PonSession *p,PonOps *io){
    if(!p->armed)return P_FOREIGN;
    uint32_t gate=0,pend=0;
    uint8_t latch=0;
    if(!io->state(io->ctx,&gate,&pend)||gate!=1)goto failed;
    if(!(pend&P_BIT)){++p->foreign;return P_FOREIGN;}
    if(!io->read(io->ctx,P_LATCH,&latch)||!(latch&P_BIT))goto failed;
    if(!io->ack(io->ctx)||!io->command(io->ctx,P_LATCH_CLR))goto failed;
    ++p->qualified;
    return P_HANDLED;
failed:
    ++p->failed;
    (void)ponClose(p,io);
    return P_ERROR;
}
