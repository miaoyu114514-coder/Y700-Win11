// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the actual portSend, portPoll, H4 decoder and callback, including TX interleaving.
#include <cassert>
#include <cstdio>
#ifndef __cdecl
#define __cdecl
#endif
#ifdef BEFORE
#include "../../out/wake-work/previous/bt_core.cpp"
#else
#include "../../bt/bt_core.cpp"
#endif
namespace {
using namespace geni;
struct Io {
    uint32_t index=0,limit=0,irqPolls=0,events=0,acl=0;
    uint64_t now=0;
    bool timeout=false;
    const uint8_t data[16]={0x04,0x0e,0x04,0x01,0x0c,0x20,0x00,0x02,0x01,0x20,0x04,0x00,0xaa,0x55,0x19,0x20};
};
uint32_t read(void* ctx,unsigned win,uint32_t off){
    auto &m=*static_cast<Io*>(ctx);assert(win==kWinSe);
    if(off==kMIrqStatus)return (!m.timeout&&m.irqPolls++)?kMCmdDone:0;
    if(off==kRxFifoStatus){
        unsigned left=m.limit-m.index;
        return left?kRxLast|((left%4)<<kRxLastValidShift)|((left+3)/4):0;
    }
    if(off==kRxFifo){
        uint32_t word=0;
        for(unsigned i=0;i<4&&m.index<m.limit;i++)word|=uint32_t(m.data[m.index++])<<(8*i);
        return word;
    }
    return 0;
}
void receive(void *ctx,uint8_t type,const uint8_t* data,uint32_t size){
    Io &m=*static_cast<Io*>(ctx);
    if(type==kH4Event){
        assert(size==6&&m.events==0&&m.acl==0);
        for(unsigned j=0;j<size;j++)assert(data[j]==m.data[j+1]);
        m.events++;
    }else{
        assert(type==kH4Acl&&size==8&&m.events==1&&m.acl==0);
        for(unsigned j=0;j<size;j++)assert(data[j]==m.data[j+8]);
        m.acl++;
    }
}
void test(unsigned split,bool timeout){
    static BtCore core{};
    core.ready=true;core.rxDec.reset();
    core.rxEvents=core.rxBytes=core.rxAcls=0;
    Io m;
    m.timeout=timeout;m.limit=split;
    core.hw.ctx=&m;core.hw.read=read;
    core.hw.write=[](void*,unsigned,uint32_t,uint32_t,const char*){};
    core.hw.udelay=[](void* ctx,unsigned){static_cast<Io*>(ctx)->now+=500000;};
    core.hw.nowUs=[](void *ctx){return static_cast<Io*>(ctx)->now;};
    core.os.ctx=&m;core.os.on_rx_hci=receive;
    auto &p=core.bringup.port;
    p.hw=&core.hw;p.raw=core.rawRxBuf;p.rawCap=sizeof(core.rawRxBuf);
    p.rawHave=0;p.txDepth=16;p.rxOn=true;
    uint8_t tx[]={0x0c,0x20,0x02,0,0};
    int result=bt_core_send_hci(&core,kH4Command,tx,sizeof(tx));
    assert((result!=0)==timeout);
    assert(m.index==split);
    m.limit=sizeof(m.data);
    (void)bt_core_poll_rx(&core);
    (void)bt_core_poll_rx(&core);
#ifdef BEFORE
    std::printf("before: %u bytes read in portSend; event=%u ACL=%u, counted bytes=%llu\n",
                split,m.events,m.acl,(unsigned long long)core.rxBytes);
    assert(m.events==0&&m.acl==0&&core.rxBytes==0);
#else
    assert(m.events==1&&m.acl==1&&core.rxBytes==sizeof(m.data)&&!p.rawHave);
#endif
}
}
int main(){
#ifdef BEFORE
    test(16,false);
#else
#ifdef Y700_IRQ_TRANSPORT
    struct Check {unsigned gcc=0,uart=0;bool ready=false;};
    static Check probe;
    static BtCore bus{};
    bus.ready=true;bus.os.ctx=&probe;bus.os.delay_us=[](void*,unsigned){};
    bus.os.rd32=[](void *ctx,unsigned region,uint32_t off)->uint32_t {
        Check *t=static_cast<Check*>(ctx);
        if(region==BT_REG_GCC){t->gcc++;return t->ready?(off==kGccQup2Vote?kVoteBits:0):UINT32_MAX;}
        assert(region==BT_REG_SE6&&t->ready);
        t->uart++;
        return off==kFwRevision?2u<<8:1u<<12;
    };
    assert(bt_core_retention(&bus)==kBtBranch&&probe.gcc==200&&!probe.uart);
    probe.ready=true;
    assert(!bt_core_retention(&bus)&&probe.uart==2);
    bt_core_abandon(&bus);
    assert(bt_core_retention(&bus)==kBtArgument&&probe.uart==2);
    puts("BT: no SE6 access on 200 failed clock checks, retained UART and lost-owner stop passed");
#endif
    for(unsigned s=0;s<=16;s++){test(s,false);test(s,true);}
    puts("TX/RX: HCI response + ACL, all 17 splits with TX success and timeout, ordered and once");
#endif
}
