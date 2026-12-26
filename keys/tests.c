#include <assert.h>
#include <stdio.h>
#include "buttons.h"
int main(void){
    assert(decode(0,1)==0&&decode(0x80,1)==4&&decode(0x40,1)==2&&decode(0,0)==1);
    for(unsigned m=Observe;m<=Buttons;m++){
        Filter f={0};
        for(unsigned i=0;i<100;i++)advance(&f,KAll,14*i,m);
        assert(!f.ready&&!f.volume&&!f.power&&!f.stable);
        for(unsigned i=0;i<5;i++)advance(&f,0,1500+14*i,m);
        assert(f.ready);
        for(unsigned i=0;i<4000;i++){
            unsigned t=2000+i*400,raw=1u<<(i%3);
            advance(&f,raw,t,m);assert(!f.stable);
            advance(&f,0,t+14,m);advance(&f,raw,t+28,m);
            advance(&f,raw,t+42,m);
            assert(f.stable==raw&&f.volume==(m>=VolumeOnly?(raw&3):0)&&!f.power);
            advance(&f,0,t+56,m);advance(&f,0,t+70,m);
            assert(!f.stable&&!f.volume&&f.power==(m==Buttons&&raw==KPower));
            advance(&f,0,t+160,m);assert(!f.power);
        }
        advance(&f,4,0,m);advance(&f,4,20,m);advance(&f,0,2010,m);advance(&f,0,2030,m);
        assert(!f.power);
    }
    puts("PASS 12000 debounced press/release pairs, boot-held keys, observe-only, volume-only and power hold");
}
