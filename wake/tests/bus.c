// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include "../bus/logic.h"
typedef struct{uint32_t status,dma,irq,enable,latch,writes;int refuse;} Mock;
static uint32_t readReg(void *ctx,unsigned reg){
    Mock *m=ctx;
    switch(reg){
    case G_STATUS:return m->status;
    case G_DMA:return m->dma;
    case G_IRQ:return m->irq;
    case G_ENABLE:return m->enable;
    case G_SECONDARY:return m->latch;
    default:assert(0);return 0;
    }
}
static void writeReg(void *ctx,unsigned reg,uint32_t value){
    Mock *m=ctx;
    ++m->writes;
    if((int)m->writes==m->refuse)return;
    if(reg==G_IRQ){assert(value==0||value==G_S_OUT);m->irq=value;}
    else{assert(reg==G_ENABLE);m->enable=value;}
}
static void hardware(void){
    Mock m={.enable=G_RX_MASK|0x21};
    RxGate g={.ctx=&m,.read=readReg,.write=writeReg};
    assert(!gateClaim(&g));
    m.status=G_RX_ACTIVE;m.dma=1;assert(!gateClaim(&g));
    m.dma=0;m.irq=4;assert(!gateClaim(&g));
    m.irq=0;m.status=UINT32_MAX;assert(!gateClaim(&g));
    assert(m.writes==0);
    m.status=G_RX_ACTIVE;
    for(int i=1;i<=2;i++){
        m.refuse=i;m.writes=0;
        assert(!gateClaim(&g)&&!g.owned&&m.enable==(G_RX_MASK|0x21)&&!m.irq);
    }
    m.refuse=0;
    for(int i=0;i<4000;i++){
        assert(gateClaim(&g));
        assert(m.irq==8&&m.enable==G_RX_MASK);
        m.latch=UINT32_MAX;
        uint32_t writes=m.writes;
        assert(gateIrq(&g)==-2&&m.writes==writes);
        m.latch=4;assert(gateIrq(&g)==0&&m.irq==8);
        m.latch=i%2?1u<<26:1u<<27;
        assert(gateIrq(&g)==1&&!m.irq);
        assert(!gateIrq(&g));
        assert(gateOn(&g)&&m.irq==8);
        assert(gateRestore(&g)&&!g.owned&&!m.irq&&m.enable==(G_RX_MASK|0x21));
    }
}
static void lifecycle(void){
    uint32_t serial=0;
    WakePipe p={0};assert(!armPipe(&p));
    p.online=1;
    uint8_t acl[]={1,32,4,0,45,99,55,33};
    static HciRing ring;
    ring.first=ring.next=UINT32_MAX-40;
    for(unsigned i=0;i<10000;i++){
        assert(armPipe(&p)&&!armPipe(&p)&&!beginWake(&p,&serial));
        acl[4]=(uint8_t)i;
        if(i&1)p.d2=1;
        assert(pushFrame(&ring,BtHciAcl,acl,sizeof(acl)));newFrame(&p);
        if(!(i&1))assert(!beginWake(&p,&serial));
        p.d2=1;
        assert(beginWake(&p,&serial)&&!beginWake(&p,&serial));
        newFrame(&p);
        assert(!finishWake(&p,serial,1));
        assert(!beginWake(&p,&serial));
        p.d2=0;cancelPipe(&p);
        HciFrame *head=frontFrame(&ring);
        assert(head&&head->type==BtHciAcl&&head->data[4]==(uint8_t)i);
        ++ring.first;assert(!frontFrame(&ring));
    }
    p.d2=1;assert(armPipe(&p));newFrame(&p);assert(beginWake(&p,&serial));
    cancelPipe(&p);assert(armPipe(&p));newFrame(&p);
    uint32_t current=0;
    assert(beginWake(&p,&current));
    assert(!finishWake(&p,serial,1)&&p.inflight&&!p.delivered);
    assert(finishWake(&p,current,0));assert(beginWake(&p,&current));
    assert(finishWake(&p,current,0));assert(beginWake(&p,&current));
    assert(!finishWake(&p,current,0)&&!beginWake(&p,&current));
    cancelPipe(&p);
    assert(!goodFrame(1,acl,2)&&!goodFrame(BtHciAcl,acl,4)&&!goodFrame(43,acl,8));
    assert(!pushFrame(&ring,4,acl,8)&&!pushFrame(&ring,2,NULL,0));
    for(unsigned n=0;n<BtDepth;n++){acl[4]=(uint8_t)n;assert(pushFrame(&ring,2,acl,8));}
    assert(!pushFrame(&ring,2,acl,8));
    for(unsigned n=0;n<BtDepth;n++){assert(frontFrame(&ring)->data[4]==n);++ring.first;}
    assert(!frontFrame(&ring));
}
static void races(void){
    const char *event[]={"ADR","ARD","DAR","DRA","RAD","RDA"};
    static HciRing q[2];
    uint8_t eventData[]={0xe,4,1,0xc,0x20,0};
    uint8_t acl[]={1,32,2,0,5,2};
    for(int t=0;t<2;t++)for(unsigned i=0;i<6;i++){
        uint32_t epoch=0;
        WakePipe p={.online=1};
        for(int j=0;j<3;j++){
            switch(event[i][j]){
            case 'A':assert(armPipe(&p));syncQueuedWake(&p,q);break;
            case 'D':p.d2=1;syncQueuedWake(&p,q);break;
            case 'R':
                assert(pushFrame(&q[t],t?2:4,t?acl:eventData,6));
                newFrame(&p);
                break;
            }
            if(j<2)assert(!beginWake(&p,&epoch));
        }
        assert(beginWake(&p,&epoch)&&!finishWake(&p,epoch,1));
        syncQueuedWake(&p,q);assert(!beginWake(&p,&epoch));
        assert(frontFrame(&q[t]));
        enterActive(&p);assert(armPipe(&p));p.d2=1;
        syncQueuedWake(&p,q);assert(!beginWake(&p,&epoch));
        newFrame(&p);assert(beginWake(&p,&epoch));
        enterActive(&p);
        assert(!finishWake(&p,epoch,1));
        assert(armPipe(&p));p.d2=1;
        syncQueuedWake(&p,q);assert(!beginWake(&p,&epoch));
        ++q[t].first;
    }
    puts("BT: all 12 event/ACL arm, D2, RX orderings, synchronous D0, no wake loop on unread data passed");
}
int main(void){
    races();
    hardware();lifecycle();
    puts("BT: 4000 IRQ restore cycles, 10000 D2 transitions, early RX, stale token, bounded retry, ring wrap/overflow passed");
}
