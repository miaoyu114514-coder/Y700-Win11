// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB322FU board-specific adaptation of y700_av and Erhai PcmDma. PASSIVE_LEVEL only.
#include <ntddk.h>
#include <stdint.h>
#include <string.h>
#include "board.h"
#include "vendor/Sm8750BitI2c.h"

namespace {
using namespace sm8750i2c;


struct Reg { uint16_t addr,value; };
#include "profile.inc"
constexpr uint8_t addr[]={0x34,0x37};
constexpr unsigned mute=0x0100, uls=0x8000, pwd=1, ampPd=2, feedback=0x2000;
constexpr unsigned quiet=0x3ff;
constexpr unsigned limit=11+96;
static_assert(profile[0][3].value==0x24e8 && profile[1][3].value==0x28e8);
using Ptr=volatile ULONG*;
static unsigned load(Ptr p){ return READ_REGISTER_ULONG(p); }
static void store(Ptr p,unsigned v){ WRITE_REGISTER_ULONG(p,v); }
static void stall(unsigned us){KeStallExecutionProcessor(us);}
static void sleepMs(unsigned ms){ LARGE_INTEGER t; t.QuadPart=-10000ll*ms; KeDelayExecutionThread(KernelMode,FALSE,&t); }
struct Wire {
    Ptr p;
    unsigned ctl,io,released;
    bool setup(Ptr v){
        p=v;ctl=load(p);io=load(p+1)&2;
        released=(ctl&~0x3ffu)|3u|((ctl&0x800)?0x1000u:0);
        return ctl!=0xffffffffu && (load(p+1)&1);
    }
    void line(bool high){store(p,high?released:released|0x200);}
    void start(){line(true);store(p+1,0);}
    void end(){line(true);store(p+1,io);store(p,ctl);}
};
struct Bus {
    Wire data,clock;
    BitI2c master;
    bool busy;
    bool open(Ptr p){
        if(!data.setup(p)||!clock.setup(p+1024))return false;
        data.start();clock.start();busy=true;
        master.configure({this,[](void *b,bool v){((Bus*)b)->data.line(v);},
            [](void *b,bool v){((Bus*)b)->clock.line(v);},
            [](void *b){return bool(load(((Bus*)b)->data.p+1)&1);},
            [](void *b){return bool(load(((Bus*)b)->clock.p+1)&1);},
            [](void*,unsigned t){stall(t);}},5,2000);
        stall(12);return true;
    }
    ~Bus(){if(busy){clock.end();data.end();}}
};
struct Amps {
    Bus amp;
    BoardInfo *r;
    bool read(unsigned n,uint8_t reg,unsigned &v){
        uint8_t b[2]={};
        if(amp.master.writeRead(addr[n],&reg,1,b,2)!=I2c::ok){r->error=0x1000+256*n+reg;return false;}
        v=(b[0]<<8)|b[1];return true;
    }
    bool write(unsigned n,uint8_t reg,unsigned v){
        uint8_t b[]={reg,uint8_t(v>>8),uint8_t(v)};
        for(unsigned i=0;i<3;i++){
            if(amp.master.write(addr[n],b,3)==I2c::ok)return true;
            stall(50);
        }
        r->error=0x2000+256*n+reg;return false;
    }
    bool change(unsigned n,uint8_t reg,unsigned mask,unsigned v){
        unsigned old;return read(n,reg,old)&&write(n,reg,(old&~mask)|(v&mask));
    }
    bool open(Ptr p, BoardInfo *info){
        r=info;
        if(!amp.open(p)){r->error=1;return false;}
        bool found=true;
        for(unsigned n=0;n<2;n++){
            r->id[n]=0;
            if(!read(n,0,r->id[n])||r->id[n]!=0x2308)found=false;
        }
        if(!found && !r->error)r->error=2;
        return found;
    }
    bool shutdown(){
        bool ok=true;
        for(unsigned n=0;n<2;n++){
            if(!change(n,5,quiet,quiet))ok=false;
            if(!change(n,4,mute|uls|feedback,mute|uls))ok=false;
        }
        sleepMs(1);
        for(unsigned n=0;n<2;n++){
            if(!change(n,4,pwd|ampPd,pwd|ampPd)||!read(n,4,r->ctl[n])||(r->ctl[n]&0x8103)!=0x8103)ok=false;
        }
        if(ok)r->powered=0;
        return ok;
    }
    bool configure(){
        for(unsigned n=0;n<2;n++){
            for(auto reg:profile[n]){
                unsigned v=reg.value;
                if(reg.addr==4)v=(v|pwd|ampPd|mute|uls)&~feedback;
                if(reg.addr==5)v|=quiet;
                if(!write(n,(uint8_t)reg.addr,v))return false;
            }
            if(!read(n,4,r->ctl[n])||!read(n,6,r->fmt[n])||(r->ctl[n]&0x8103)!=0x8103||r->fmt[n]!=profile[n][3].value){
                if(!r->error)r->error=3+n;
                return false;
            }
        }
        return true;
    }
    bool status(unsigned n,bool run){
        const unsigned need=run?0x211:0x11;
        for(unsigned i=0;i<12;i++){
            sleepMs(2);
            if(!read(n,1,r->status[n]))return false;
            if((r->status[n]&need)==need && r->status[n]!=0xffff)return true;
        }
        r->error=5+n+2*run;return false;
    }
    bool start(){
        for(unsigned n=0;n<2;n++)if(!change(n,4,pwd,0))return false;
        for(unsigned n=0;n<2;n++)if(!status(n,false))return false;
        for(unsigned n=0;n<2;n++)if(!change(n,4,ampPd,0))return false;
        for(unsigned n=0;n<2;n++)if(!status(n,true))return false;
        for(unsigned n=0;n<2;n++)if(!change(n,4,feedback|uls|mute,feedback))return false;
        for(unsigned v=512;;v=v>limit+64?v-64:limit){
            for(unsigned n=0;n<2;n++)if(!change(n,5,quiet,v))return false;
            if(v==limit)break;
            for(unsigned i=0;i<4;i++)stall(45);
        }
        for(unsigned n=0;n<2;n++){
            if(!read(n,4,r->ctl[n])||!read(n,5,r->gain[n])||(r->ctl[n]&0x8103)||(r->gain[n]&quiet)!=limit){
                if(!r->error)r->error=9+n;
                return false;
            }
        }
        r->powered=1;return true;
    }
};
struct Board {
    Ptr gpio,pins;
    BoardInfo *r;
    unsigned cfg[4],active;
    bool prepared,stuck;
    void pinsOff(){
        while(active){--active; store(pins+1024*active,cfg[active]);}
        r->pinCount=0;
    }
    bool pinsOn(){
        for(unsigned i=0;i<4;i++){
            Ptr p=pins+1024*i;
            cfg[i]=load(p);
            if(cfg[i]==0xffffffff || (cfg[i]&0x1800)==0x800){pinsOff();return false;}
            const auto v=(cfg[i]&~0x3ffu)|0xc4;
            store(p,v);++active;
            if(load(p)!=v){pinsOff();return false;}
        }
        r->pinCount=active;return true;
    }
};
}
extern "C" void *boardCreate(volatile void *gpio,volatile void *pins,BoardInfo *r){
    Board *b=(Board*)ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(Board),'B7AY');
    if(b){b->gpio=(Ptr)gpio;b->pins=(Ptr)pins;b->r=r;}
    return b;
}
extern "C" int boardIdentify(void *board){
    Board *b=(Board*)board;Amps a={};b->r->error=0;
    if(!a.open(b->gpio,b->r))return -1;
    return 0;
}
extern "C" int boardOpen(void *board){
    Board *b=(Board*)board;
    if(b->active||b->stuck||boardIdentify(b))return -1;
    if(!b->pinsOn()){b->r->error=13;return -1;}
    Amps a={};
    if(!a.open(b->gpio,b->r)){b->pinsOff();return -1;}
    b->r->status[0]=b->r->status[1]=0;
    if(!a.configure()){if(!a.shutdown())b->stuck=true;b->pinsOff();return -1;}
    b->prepared=true;return 0;
}
#ifdef AUX_NATIVE
extern "C" int boardCheckMutedClock(void *board){
    Board *b=(Board*)board;Amps a={};
    if(!b->prepared||!a.open(b->gpio,b->r))return -1;
    for(unsigned n=0;n<2;n++){
        unsigned ctl;
        if(!a.read(n,4,ctl)||(ctl&0x8103)!=0x8103)return -1;
        // Only the clock detector is needed. Keep AMP_PD and mute asserted.
        if(!a.change(n,4,pwd,0)||!a.read(n,4,ctl)||(ctl&0x8103)!=0x8102)return -1;
    }
    bool left=a.status(0,false),right=a.status(1,false);
    return left&&right?0:-1;
}
#endif
extern "C" int boardPowerOn(void *board){
    Board *b=(Board*)board;Amps a={};
    if(!b->prepared||!a.open(b->gpio,b->r))return -1;
    if(!a.start()){a.shutdown();return -1;}
    return 0;
}
extern "C" int boardPowerOff(void *board){
    Board *b=(Board*)board;
    if(!b->prepared)return 0;
    for(unsigned i=0;i<2;i++){
        Amps a={};
        if(a.open(b->gpio,b->r)&&a.shutdown()){b->prepared=false;return 0;}
    }
    b->stuck=true;return -1;
}
extern "C" void boardClose(void *board){
    Board *b=(Board*)board;
    boardPowerOff(b);b->pinsOff();
}
extern "C" void boardFree(void *board){
    Board *b=(Board*)board;if(!b)return;
    boardClose(b);
    ExFreePool(b);
}
