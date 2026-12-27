// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../pon/shared.h"
#include "../pon/route.h"
#include "pair_fixture.h"
static int edge(Shared *q,SharedIo *io,unsigned bits,unsigned held,unsigned ms){
    Fake *f=io->arg;
    f->s.rt=0x10|held;f->s.pending=f->s.latch=bits;
    return pairEvent(q,io,ms);
}
static void safe(Fake *f,Shared *q){
    assert(!q->armed&&!q->owned&&!f->s.enabled);
    assert(f->s.type==192&&f->s.high==192&&f->s.low==192&&f->s.en==192);
    assert(!(f->masks&~192u));
}
static void mappings(void){
    PonRoute r={.version=0x70010000,.count=512};
    routeEntry(&r,3,0x01001400,0);assert(!routeValid(&r));
    routeEntry(&r,6,0x1300,2);assert(!routeValid(&r));
    routeEntry(&r,7,0x01001300,0);assert(routeValid(&r)&&r.apid==7);
    routeEntry(&r,9,0x01001300,1);assert(!routeValid(&r));
    r=(PonRoute){.version=0x70010000,.count=1024};
    routeEntry(&r,1024,0x01001300,0);assert(!routeValid(&r));
    routeEntry(&r,99,0x01001300,3);assert(!routeValid(&r));
    routeEntry(&r,32,0x1300,0);assert(!routeValid(&r));
    r.count=1025;assert(!routeRange(&r));r.count=1;r.version=0x80000000;assert(!routeRange(&r));
}
int main(void){
    mappings();Shared q;Fake f;SharedIo io;
    for(unsigned old=0;old<=255;old++){
        io=start(&f,&q,old);
        if(old&~192u){assert(!pairStart(&q,&io)&&!f.writes&&!f.flips);continue;}
        assert(pairStart(&q,&io)&&q.armed&&q.stale==old);assert(!q.hits&&!q.levels);
        assert(!pairStart(&q,&io)&&f.writes==!!old);
        assert(pairEvent(&q,&io,2)==P_FOREIGN&&q.armed&&q.foreign==1);
        f.skew=1;
        assert(edge(&q,&io,64,64,40)==P_HANDLED);
        assert(edge(&q,&io,64,0,240)==P_HANDLED);
        assert(edge(&q,&io,128,128,1240)==P_HANDLED);
        assert(edge(&q,&io,128,0,1440)==P_HANDLED);
        assert(q.sequence==0x1234&&q.at[3]==1440&&q.hits==4&&q.mask==192&&pairPass(&q));
        assert(f.writes==4+!!old&&f.flips==2&&!q.same);
        assert(f.ack[f.writes-1]==128&&f.ack[f.writes-3]==64);
        assert(!pairStart(&q,&io)&&pairStop(&q,&io,S_D0EXIT)&&pairPass(&q));
        assert(edge(&q,&io,128,128,2000)==P_FOREIGN&&f.writes==4+!!old);
        safe(&f,&q);
    }
    // Every possible input mask, including simultaneous edges and foreign bits.
    for(unsigned bits=0;bits<256;bits++){
        io=start(&f,&q,0);assert(pairStart(&q,&io));
        int res=edge(&q,&io,bits,bits&192,2);
        if(!bits)assert(res==P_FOREIGN&&q.armed&&!f.writes);
        else if(bits&~192u)assert(res==P_FOREIGN&&!f.writes&&!q.armed);
        else{
            assert(res==P_HANDLED&&f.writes==1&&q.levels==bits);
            assert(edge(&q,&io,bits,bits,4)==P_HANDLED&&q.same);
            assert(edge(&q,&io,bits,0,6)==P_HANDLED);
            assert(pairPass(&q)==(bits==192));
        }
        assert(pairStop(&q,&io,S_TIMEOUT));safe(&f,&q);
    }
    // Refuse to touch even one changed bit in the required baseline.
    for(int i=0;i<8;i++)for(int bit=0;bit<8;bit++){
        io=start(&f,&q,0);
        switch(i){
        case 0:f.s.rt^=1u<<bit;break;
        case 1:f.s.type^=1u<<bit;break;
        case 2:f.s.high^=1u<<bit;break;
        case 3:f.s.low^=1u<<bit;break;
        case 4:f.s.en^=1u<<bit;break;
        case 5:f.s.enabled^=1u<<bit;break;
        case 6:f.s.pending^=1u<<bit;break;
        case 7:f.s.latch^=1u<<bit;break;
        }
        assert(!pairStart(&q,&io)&&!f.flips&&!f.writes);
    }
    io=start(&f,&q,192);f.clearFail=1;
    assert(!pairStart(&q,&io)&&!f.flips&&q.fail==S_STALE_CLEAR);
    io=start(&f,&q,192);f.stuck=1;
    assert(!pairStart(&q,&io)&&!f.flips&&q.fail==S_NOT_QUIET);
    for(unsigned i=1;i<=5;i++){
        io=start(&f,&q,192);f.badRead=i;
        if(i<=3)assert(!pairStart(&q,&io));
        else {assert(pairStart(&q,&io));(void)edge(&q,&io,64,64,5);}
        safe(&f,&q);assert(q.fail);
    }
    io=start(&f,&q,0);f.openFail=1;
    assert(!pairStart(&q,&io)&&q.fail==S_OPEN);safe(&f,&q);
    io=start(&f,&q,0);f.glitch=1;
    assert(!pairStart(&q,&io)&&q.fail==S_CHECK_GATE);safe(&f,&q);
    io=start(&f,&q,0);assert(pairStart(&q,&io));f.stuck=1;
    assert(edge(&q,&io,64,64,88)==P_ERROR&&q.fail==S_RECHECK);safe(&f,&q);
    io=start(&f,&q,0);assert(pairStart(&q,&io));f.clearFail=1;
    assert(edge(&q,&io,128,128,88)==P_ERROR&&q.fail==S_CLEAR);safe(&f,&q);
    io=start(&f,&q,0);assert(pairStart(&q,&io));f.closeFail=3;
    assert(!pairStop(&q,&io,S_TIMEOUT)&&q.owned&&q.closeAttempts==3);
    assert(pairStop(&q,&io,S_D0EXIT)&&!pairPass(&q));safe(&f,&q);
    io=start(&f,&q,0);assert(pairStart(&q,&io));
    assert(edge(&q,&io,64,0,S_LIMIT_MS)==P_FOREIGN&&q.reason==S_TIMEOUT&&!f.writes);safe(&f,&q);
    io=start(&f,&q,0);assert(pairStart(&q,&io));
    for(int i=0;i<32;i++)(void)pairEvent(&q,&io,i);
    assert(q.reason==S_TOO_MANY&&q.foreign==S_LIMIT_IRQ);safe(&f,&q);
    io=start(&f,&q,128);assert(pairStart(&q,&io));
    assert(pairStop(&q,&io,S_D0EXIT)&&!pairStart(&q,&io)&&!pairPass(&q));safe(&f,&q);
    puts("W1C PASS: route, all 256 stale masks, 256 IRQ masks, 64 altered profiles, 4 edges, coalescing, expiry, errors and cleanup");
}
