// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../pon/sequence.h"
#include "../pon/notify.h"
typedef struct {
    uint8_t old[32],reg[32];
    uint32_t gate,pend;
    int calls,writes,fail,before;
} Mock;
static int bad(Mock *m) {return ++m->calls==m->fail;}
static int rd(void *ctx,unsigned off,uint8_t *v){
    Mock *m=ctx;
    assert(off==P_RT||off==P_TYPE||off==P_HIGH||off==P_LOW||off==P_LATCH||off==P_EN);
    if(bad(m))return 0;
    *v=m->reg[off];return 1;
}
static int cfg(void *ctx,unsigned off,uint8_t val){
    Mock *m=ctx;
    int fail=bad(m);
    if(fail&&m->before)return 0;
    assert((val==0||val==P_BIT)&&off>=P_TYPE&&off<=P_LOW);
    m->writes++;
    m->reg[off]=(m->reg[off]&127)|val;
    return !fail;
}
static int cmd(void *ctx,unsigned off){
    Mock *m=ctx;
    int fail=bad(m);
    if(fail&&m->before)return 0;
    m->writes++;
    if(off==P_EN)m->reg[P_EN]|=P_BIT;
    else if(off==P_DIS)m->reg[P_EN]&=127;
    else {assert(off==P_LATCH_CLR);m->reg[P_LATCH]&=127;}
    return !fail;
}
static int state(void *ctx,uint32_t *g,uint32_t *pending){
    Mock *m=ctx;
    if(bad(m))return 0;
    *g=m->gate;*pending=m->pend;return 1;
}
static int gate(void *ctx,int on){
    Mock *m=ctx;
    int fail=bad(m);
    if(fail&&m->before)return 0;
    m->gate=on;
    m->writes++;
    return !fail;
}
static int ack(void *ctx){
    Mock *m=ctx;
    int fail=bad(m);
    if(fail&&m->before)return 0;
    m->pend&=127;m->writes++;return !fail;
}
static PonOps init(Mock *m){
    memset(m,0,sizeof(*m));
    m->reg[P_TYPE]=0x07;
    m->reg[P_HIGH]=0x56;
    m->reg[P_LOW]=0x97;
    m->reg[P_LATCH]=0x40;
    memcpy(m->old,m->reg,sizeof(m->old));
    return (PonOps){m,rd,cfg,cmd,state,gate,ack};
}
static void checkRestored(Mock *m,PonSession *s){
    assert(!s->armed&&ponClean(s)&&!m->gate&&!m->pend);
    assert(!memcmp(m->reg,m->old,sizeof(m->old)));
}
static void run(int fail,int before){
    Mock m;PonOps io=init(&m);PonSession s={0};
    m.fail=fail;m.before=before;
    if(ponArm(&s,&io)==P_OK){
        assert(s.armed&&m.reg[P_TYPE]==0x87&&m.reg[P_HIGH]==0xd6&&m.reg[P_LOW]==0x17);
        assert(ponArm(&s,&io)==P_DISABLED);
        m.pend=P_BIT;m.reg[P_LATCH]|=P_BIT;
        int rc=ponInterrupt(&s,&io);
        if(rc==P_HANDLED)assert(s.qualified==1);
        else assert(rc==P_ERROR&&!s.qualified);
    }
    (void)ponClose(&s,&io);
    assert(ponClose(&s,&io)==P_OK);
    checkRestored(&m,&s);
}
static void displayCases(void){
    uint32_t state=0;
    assert(!ponClaim(state));
    for(unsigned n=0;n<10000;n++){
        uint32_t off=ponDisplay(state,0);
        assert(off!=state&&ponDisplay(off,0)==off);
        uint32_t ticket=ponClaim(off);
        assert(ticket&&ponDeliver(ticket,ticket)&&!ponClaim(ticket));
        assert(!ponClaim(ponDisplay(ticket,0)));
        state=ponDisplay(ticket,n&1?1:2);
        assert(!ponDeliver(state,ticket)&&!ponClaim(state));
        assert(!ponDeliver(ponClaim(ponDisplay(state,0)),ticket));
    }
    assert(!ponDeliver(0,0));
    assert(ponClaim(ponDisplay(0xfffffffcu,0))==2);
    assert(ponDescriptor[9]==0x83);
    for(unsigned i=0;i+1<sizeof(ponDescriptor);i++)
        if(ponDescriptor[i]==9)assert(ponDescriptor[i+1]!=0x81&&ponDescriptor[i+1]!=0x82);
    puts("PON: 10000 display epochs, stale and duplicate signal suppression, HID usage 0x83 only");
}
int main(void){
    displayCases();
    for(int i=0;i<70;i++)for(int b=0;b<=1;b++)run(i,b);
    for(unsigned i=0;i<4;i++){
        Mock m;PonOps io=init(&m);PonSession s={0};
        if(i==0)m.gate=1;
        if(i==1)m.pend=2;
        if(i==2)m.reg[P_EN]=0x40;
        if(i==3)m.reg[P_RT]=P_BIT;
        assert(ponArm(&s,&io)==P_BUSY&&!m.writes);
    }
    Mock m;PonOps io=init(&m);PonSession s={0};
    m.reg[P_LATCH]|=P_BIT;
    assert(ponArm(&s,&io)==P_OK);
    assert(!(m.reg[P_LATCH]&P_BIT));
    m.pend=0x40;
    int before=m.writes;
    assert(ponInterrupt(&s,&io)==P_FOREIGN&&m.writes==before&&s.foreign==1);
    m.pend=0;
    for(int i=0;i<2000;i++){
        m.pend=P_BIT;m.reg[P_LATCH]|=P_BIT;
        assert(ponInterrupt(&s,&io)==P_HANDLED&&!m.pend);
        assert(ponInterrupt(&s,&io)==P_FOREIGN);
    }
    assert(s.qualified==2000);
    assert(ponClose(&s,&io)==P_OK);checkRestored(&m,&s);
    puts("PON: 140 failure injection runs, conflicts, stale/foreign IRQs, 2000 press + replay pairs passed");
}
