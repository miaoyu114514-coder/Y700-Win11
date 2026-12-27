// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include "../pon/standby.h"
#include "pair_fixture.h"
#include "../../keys/screen_guard.h"
#include "../../keys/buttons.h"
static int irq(Standby *w,SharedIo *io,uint32_t screen,unsigned pending,unsigned held,uint32_t ms){
    Fake *f=io->arg;
    f->s.rt=0x10|held;f->s.pending=f->s.latch=pending;
    return standbyIrq(w,io,screen,ms,ms*1000u);
}
static SharedIo run(Standby *w,Fake *f,uint32_t screen,unsigned old){
    *w=(Standby){0};
    SharedIo io=start(f,&w->pair,old);
    assert(standbyApply(w,&io,screen,0));
    assert(w->pair.armed&&w->pair.owned&&w->attempts==1&&f->flips==1);
    return io;
}
static void normal(void){
    assert(ponDescriptor[9]==0x83);
    uint32_t screen=0,key=0,seen=0,n=0;
    Standby w={0};Fake f;SharedIo io=start(&f,&w.pair,192);
    for(unsigned i=0;i<12000;i++){
        f.writes=0;
        Filter filter={0};
        // A backlight toggle never creates a Windows console-off epoch.
        screen=ponDisplay(screen,1);key=screenTransition(key,1);
        assert(standbyApply(&w,&io,screen,0)&&!w.pair.armed);
        assert(!standbyNeeds(&w,screen));
        for(unsigned t=0;t<7;t++)advance(&filter,0,t*15,Buttons);
        for(unsigned t=7;t<16;t++)advance(&filter,KPower,t*15,Buttons);
        for(unsigned t=16;t<18;t++)advance(&filter,0,t*15,Buttons);
        assert(filter.power&&!f.s.enabled);
        screen=ponDisplay(screen,0);key=screenTransition(key,0);
        assert(screenPoll(&seen,key)==ScreenReset);filter=(Filter){0};
        assert(screenPoll(&seen,key)==ScreenSkip);
        f.s.pending=f.s.latch=(i%4)*64;f.s.rt=16;
        assert(standbyApply(&w,&io,screen,7)&&w.pair.armed&&!f.s.pending);
        unsigned flips=f.flips;
        assert(standbyApply(&w,&io,ponDisplay(screen,0),13)&&flips==f.flips);
        uint32_t now=i%3==0?0xffffffecu:(i%3==1?55000u:3600500u);
        assert(irq(&w,&io,screen,0,0,now)==W2_IGNORE);
        assert(irq(&w,&io,screen,64,64,now+3)==W2_ACK);
        assert(irq(&w,&io,screen,64,0,now+99)==W2_ACK&&w.pair.armed);
        assert(irq(&w,&io,screen,(i%2?128:192),(i%3?128:0),now+200)==W2_SIGNAL);
        assert(!w.pair.armed&&!w.pair.owned&&!f.s.enabled);
        uint32_t claim=ponClaim(screen);assert(claim);screen=claim;
        assert(!ponClaim(screen)&&ponDeliver(screen,claim));n++;
        assert(!standbyNeeds(&w,ponDisplay(screen,0)));
        assert(irq(&w,&io,screen,128,0,now+400)==W2_IGNORE);
        screen=ponDisplay(screen,1);key=screenTransition(key,1);
        assert(!ponDeliver(screen,claim));
        assert((screenPoll(&seen,key)&ScreenReset)!=0);
        // A held key through resume, then release, must not blank the panel.
        for(unsigned t=0;t<70;t++){
            advance(&filter,t<60?KPower:0,t*15,Buttons);
            assert(!filter.power&&!filter.volume);
        }
        assert(filter.ready&&w.successful==n&&!w.failures);
    }
    assert(w.pressed+w.released==12000&&w.released==4000&&n==12000);
}
int main(void){
    normal();
    Standby w;Fake f;
    uint32_t off=ponDisplay(0,0);
    for(unsigned m=0;m<256;m++)for(unsigned held=0;held<4;held++){
        SharedIo io=run(&w,&f,off,192);
        int r=irq(&w,&io,off,m,held*64,55000);
        if(!m)assert(r==W2_IGNORE&&w.pair.armed);
        else if(m&63)assert(r==W2_IGNORE&&!w.pair.armed&&f.writes==1&&w.blocked);
        else if(m&128)assert(r==W2_SIGNAL&&!w.pair.armed&&f.writes==2);
        else assert(r==W2_ACK&&w.pair.armed);
        (void)standbyClose(&w,&io,W2_TEARDOWN,1);
        assert(!f.s.enabled&&!(f.masks&~192u));
    }
    SharedIo io=run(&w,&f,off,0);
    assert(irq(&w,&io,ponDisplay(off,1),128,128,2)==W2_ACK&&!f.s.enabled&&w.discarded);
    io=run(&w,&f,off,0);
    assert(standbyApply(&w,&io,ponDisplay(off,1),20)&&!f.s.enabled);
    io=run(&w,&f,off,0);
    assert(standbyApply(&w,&io,off+4,45)&&f.s.enabled&&f.flips==3);
    io=run(&w,&f,off,0);f.clearFail=1;
    assert(irq(&w,&io,off,128,128,7)==W2_FAULT&&!f.s.enabled&&w.blocked);
    assert(!standbyNeeds(&w,off+4));
    io=run(&w,&f,off,0);f.closeFail=3;
    assert(irq(&w,&io,off,128,128,7)==W2_FAULT&&w.pair.owned&&w.blocked);
    assert(!standbyClose(&w,&io,W2_TEARDOWN,9)&&!w.pair.owned&&!f.s.enabled);
    io=run(&w,&f,off,0);
    for(unsigned i=0;i<40;i++)assert(irq(&w,&io,off,0,0,i)==W2_IGNORE);
    assert(w.blocked&&!f.s.enabled);
    io=run(&w,&f,off,0);
    for(unsigned i=0;i<1000;i++)assert(irq(&w,&io,off,0,0,i*200u)==W2_IGNORE);
    assert(!w.blocked&&f.s.enabled);
    assert(irq(&w,&io,off,128,0,300000)==W2_SIGNAL);
    w=(Standby){0};io=start(&f,&w.pair,128);f.s.rt=0x90;
    assert(!standbyApply(&w,&io,off,5)&&!f.flips&&!f.writes&&!w.blocked);
    f.s.rt=0x10;assert(!standbyNeeds(&w,off));
    assert(standbyApply(&w,&io,off+4,500)&&f.writes==1);
    puts("W2: 12000 display epochs, 4000 completed taps, 1024 IRQ combinations, stale, held, teardown, storm and foreign cases passed");
}
