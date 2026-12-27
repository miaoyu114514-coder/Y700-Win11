// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
typedef struct {
    PonSnapshot s;
    unsigned flips,reads,writes,masks,openFail,badRead,closeFail,clearFail,stuck,skew,glitch;
    uint8_t ack[32];
} Fake;
static int snapshot(void *c,PonSnapshot *s){
    Fake *f=c;
    if(++f->reads==f->badRead)return 0;
    *s=f->s;
    if(f->skew){s->latch^=0x40;f->skew--;}
    return 1;
}
static int gate(void *c,int on){
    Fake *f=c;
    ++f->flips;
    if(!on&&f->closeFail){--f->closeFail;return 0;}
    f->s.enabled=!!on;
    if(on&&f->glitch)f->s.pending=0x80;
    return !on||!f->openFail;
}
static int clear(void *c,uint8_t bits){
    Fake *f=c;
    assert(pairMask(bits)&&bits==f->s.pending&&bits==f->s.latch&&f->writes<32);
    f->ack[f->writes++]=bits;f->masks|=bits;
    if(f->clearFail)return 0;
    if(!f->stuck)f->s.pending=f->s.latch=0;
    return 1;
}
static SharedIo start(Fake *f,Shared *q,unsigned old){
    *f=(Fake){.s={0x10,192,192,192,192,(uint8_t)old,0,old}};
    *q=(Shared){0};
    return (SharedIo){f,snapshot,gate,clear};
}
