// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
enum { BtHciAcl=2,BtHciEvent=4,BtDepth=64,BtMax=1028 };
typedef struct { uint16_t size;uint8_t type;uint8_t data[BtMax]; } HciFrame;
typedef struct { uint32_t first,next;HciFrame slot[BtDepth]; } HciRing;
typedef struct {
    uint8_t online,d2,armed,pending,inflight,delivered,retries;
    uint32_t serial;
    uint64_t arrived,claimed,reported;
} WakePipe;
static inline int goodFrame(uint8_t type,const uint8_t *buf,unsigned n){
    if(!buf||n>BtMax)return 0;
    if(type==1)return n>=3&&n==3u+buf[2];
    if(type==BtHciEvent)return n>=2&&n==2u+buf[1];
    if(type==BtHciAcl)return n>=4&&n==4u+buf[2]+256u*buf[3];
    return 0;
}
static inline int pushFrame(HciRing *r,uint8_t type,const uint8_t *buf,unsigned size){
    if((type!=BtHciAcl&&type!=BtHciEvent)||!goodFrame(type,buf,size)||
       r->next-r->first>=BtDepth)return 0;
    HciFrame *s=&r->slot[r->next%BtDepth];
    s->type=type;s->size=(uint16_t)size;
    for(unsigned i=0;i<size;i++)s->data[i]=buf[i];
    ++r->next;
    return 1;
}
static inline HciFrame *frontFrame(HciRing *r){
    return r->next==r->first?0:&r->slot[r->first%BtDepth];
}
// All transitions run under the bus's passive lock. Keep frames across D2.
// The token makes a late completion from one arm harmless in a later cycle.
static inline void cancelPipe(WakePipe *p){
    ++p->serial;p->armed=p->pending=p->delivered=p->inflight=p->retries=0;
}
static inline int armPipe(WakePipe *p){
    if(!p->online||p->armed)return 0;
    cancelPipe(p);p->armed=1;return 1;
}
static inline void newFrame(WakePipe *p){
    ++p->arrived;
    if(p->armed&&!p->delivered)p->pending=1;
}
static inline void syncQueuedWake(WakePipe *p,const HciRing *rx){
    // Both callback orderings are possible. Packets that are still in software
    // must not depend on a second physical interrupt to unstick them.
    if(p->online&&p->armed&&p->d2&&!p->delivered&&p->reported!=p->arrived&&
       (rx[0].first!=rx[0].next||rx[1].first!=rx[1].next))p->pending=1;
}
static inline void enterActive(WakePipe *p){
    // A synchronous D0 callback can precede finishWake. A retained unread frame
    // must not cause an immediate wake-loop in each subsequent D2 interval.
    if(p->d2)p->reported=p->arrived;
    p->d2=0;
    cancelPipe(p);
}
static inline int beginWake(WakePipe *p,uint32_t *serial){
    if(!p->online||!p->armed||!p->pending||p->inflight||!p->d2||p->delivered||p->retries>=3)return 0;
    p->inflight=1;p->claimed=p->arrived;
    *serial=p->serial;
    return 1;
}
static inline int finishWake(WakePipe *p,uint32_t serial,int ok){
    if(serial!=p->serial||!p->inflight)return 0;
    p->inflight=0;
    if(ok){p->reported=p->claimed;p->delivered=1;p->pending=0;return 0;}
    return ++p->retries<3&&p->d2&&p->armed;
}

// Only the GENI secondary (receive) interrupt is routed. Preserve the existing
// FIFO and flow control, leave TX and DMA interrupt outputs closed.
enum { G_STATUS=0x40,G_DMA=0x258,G_SECONDARY=0x640,G_ENABLE=0x644,G_CLEAR=0x648,
       G_FIFO=0x804,G_IRQ=0xe1c,G_RX_MASK=0x0c000000,G_S_OUT=8,G_RX_ACTIVE=0x1000 };
typedef struct {
    void *ctx;
    uint32_t (*read)(void *,unsigned);
    void (*write)(void *,unsigned,uint32_t);
    uint32_t prior;
    uint8_t owned,muted;
} RxGate;
static inline int gateOff(RxGate *g){
    if(!g->owned)return 1;
    g->write(g->ctx,G_IRQ,0);
    g->muted=1;
    return g->read(g->ctx,G_IRQ)==0;
}
static inline int gateRestore(RxGate *g){
    if(!g->owned)return 1;
    if(!gateOff(g))return 0;
    g->write(g->ctx,G_ENABLE,g->prior);
    if(g->read(g->ctx,G_ENABLE)!=g->prior)return 0;
    g->owned=0;return 1;
}
static inline int gateOn(RxGate *g){
    if(!g->owned||!g->muted||g->read(g->ctx,G_IRQ)!=0||
       g->read(g->ctx,G_ENABLE)!=G_RX_MASK)return 0;
    g->write(g->ctx,G_IRQ,G_S_OUT);
    if(g->read(g->ctx,G_IRQ)!=G_S_OUT){(void)gateOff(g);return 0;}
    g->muted=0;
    return 1;
}
static inline int gateClaim(RxGate *g){
    uint32_t status=g->read(g->ctx,G_STATUS);
    if(g->owned||status==UINT32_MAX||!(status&G_RX_ACTIVE)||
       (g->read(g->ctx,G_DMA)&1)||g->read(g->ctx,G_IRQ))return 0;
    g->prior=g->read(g->ctx,G_ENABLE);
    if(g->prior==UINT32_MAX||(g->prior&G_RX_MASK)!=G_RX_MASK)return 0;
    g->owned=1;g->muted=1;
    g->write(g->ctx,G_ENABLE,G_RX_MASK);
    if(!gateOn(g)){(void)gateRestore(g);return 0;}
    return 1;
}
// An empty status or an unrelated interrupt must never signal the Bluetooth PDO.
static inline int gateIrq(RxGate *g){
    if(!g->owned||g->muted)return 0;
    uint32_t s=g->read(g->ctx,G_SECONDARY);
    if(s==UINT32_MAX)return -2;
    if(!(s&G_RX_MASK))return 0;
    return gateOff(g)?1:-1;
}
