// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
enum { KUp=1,KDown=2,KPower=4,KAll=7 };
enum { Disabled=0,Observe=1,VolumeOnly=2,Buttons=3 };
typedef struct {
    uint8_t candidate,hits,idle,stable,ready,volume,power;
    uint32_t pressTime,pulseTime;
} Filter;
// PMK8550 PON INT_RT_STS bits 7 and 6, PM8550 GPIO6 INT_RT_STS bit 0.
static inline unsigned decode(uint8_t pon,uint8_t gpio){
    return (gpio&1?0:KUp)|(pon&0x40?KDown:0)|(pon&0x80?KPower:0);
}
static inline void advance(Filter *f,unsigned raw,uint32_t now,unsigned mode){
    if(!f->ready){
        f->idle=raw?0:f->idle+1;
        if(f->idle>=5)f->ready=1;
        return;
    }
    if(raw!=f->candidate){f->candidate=(uint8_t)raw;f->hits=1;}
    else if(f->hits<2)f->hits++;
    if(f->power&&now-f->pulseTime>=80)f->power=0;
    if(f->hits<2||f->stable==raw)return;
    unsigned changed=f->stable^raw;
    f->stable=(uint8_t)raw;
    if(mode>=VolumeOnly)f->volume=(uint8_t)(raw&3);
    if(changed&KPower){
        if(raw&KPower)f->pressTime=now;
        else if(mode==Buttons&&now-f->pressTime<1000){
            // One bounded system-button pulse per debounced short release.
            f->power=1;f->pulseTime=now;
        }
    }
}
