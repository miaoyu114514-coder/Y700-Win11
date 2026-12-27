// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include "../../keys/screen_guard.h"
#include "../../keys/buttons.h"
static Filter f;
static uint32_t seen,epoch,now;
static unsigned toggles;
static void sample(unsigned mask){
    unsigned action=screenPoll(&seen,epoch);
    if(action&ScreenReset)f=(Filter){0};
    if(action&ScreenSample){
        unsigned old=f.power;
        advance(&f,mask,now,Buttons);
        toggles+=f.power&&!old;
    }
    now+=14;
}
static void settle(void){for(int i=0;i<10;i++)sample(0);}
static void key(void){sample(KPower);sample(KPower);settle();}
int main(void){
    settle();key();key();assert(toggles==2);
    for(unsigned n=0;n<1000;n++){
        unsigned start=toggles;
        sample(KPower);sample(KPower);
        epoch=screenTransition(epoch,0);
        if(n%2){sample(KPower);sample(0);sample(KPower);}
        epoch=screenTransition(epoch,1);
        if(n%3){sample(KPower);sample(KPower);}
        settle();
        assert(f.ready&&!f.power&&toggles==start);
        sample(KDown);sample(KDown);assert(f.volume==KDown);settle();
        key();assert(toggles==start+1);
    }
    epoch=0xfffffffe;
    assert(screenTransition(epoch,0)==1);
    assert(screenTransition(1,0)==1&&screenTransition(1,2)==2);
    assert(screenTransition(2,99)==2);
    puts("Keys: 1000 display off/on races incl. held release and skipped callbacks, volume and private backlight intact");
}
