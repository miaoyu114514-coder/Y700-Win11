// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include "StreamMap.h"
using namespace erhai;
struct Registers {unsigned data[1<<18]={}; unsigned read(unsigned off){assert(!(off%4) && off<sizeof(data));return data[off/4];}};
static Registers m;
int main(){
    unsigned bank,cb,n,oas;Match match[count];
    m.data[kIdr0/4]=kIdr0S1ts|128;m.data[kIdr1/4]=80|(5u<<28);m.data[kIdr2/4]=kIdr2Ptfs4k|0x10;
    m.data[smrOffset(0)/4]=0x80001401;m.data[s2crOffset(0)/4]=78;
    assert(findAudioBank(m,match,n,bank,cb,oas)&&bank==77&&n==4);
    for(unsigned i=0;i<n;i++)assert(match[i].slot!=0&&match[i].desired==(0x80000000u|erhai_audio_sids[i]));
    // Reproduce the observed S2CR[6] as both an existing and a vacant slot.
    m.data[smrOffset(6)/4]=0x80001001;
    m.data[s2crOffset(6)/4]=0x0300006e;
    assert(!findAudioBank(m,match,n,bank,cb,oas));
    m.data[smrOffset(6)/4]=0;
    for(unsigned i=1;i<=2;i++)m.data[smrOffset(i)/4]=0x80001410+i;
    assert(findAudioBank(m,match,n,bank,cb,oas));
    for(unsigned i=0;i<n;i++)assert(match[i].slot!=6);
    m.data[kIdr0/4]=kIdr0S1ts|7;
    assert(!findAudioBank(m,match,n,bank,cb,oas));
    m.data[kIdr0/4]=kIdr0S1ts|128;
    m.data[s2crOffset(6)/4]=0;
    assert(findAudioBank(m,match,n,bank,cb,oas));
    for(unsigned i=1;i<=2;i++)m.data[smrOffset(i)/4]=0;
    puts("PASS skip unsafe spare S2CR[6]=0x0300006e, reject live or insufficient slots");
    m.data[smrOffset(1)/4]=0x80ff1001;assert(!findAudioBank(m,match,n,bank,cb,oas));
    m.data[smrOffset(1)/4]=0x80801001;m.data[s2crOffset(1)/4]=7;
    assert(findAudioBank(m,match,n,bank,cb,oas)&&n==3);
    m.data[(64+7)*1024]=1;assert(!findAudioBank(m,match,n,bank,cb,oas));
    puts("PASS WF00 bank excluded, audio aliases, reject mixed SIDs and live mappings");
}
