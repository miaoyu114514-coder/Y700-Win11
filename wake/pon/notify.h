// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// A real display-off edge creates one delivery slot. Duplicate notifications,
// including repeated "off" after an acknowledged wake, don't create another.
static inline uint32_t ponDisplay(uint32_t state,uint32_t display){
    if(display>2)return state;
    if(display==0)return (state&3u)?state:state+5;
    return state&~3u;
}
static inline uint32_t ponClaim(uint32_t state){
    return (state&3u)==1?state+1:0;
}
static inline int ponDeliver(uint32_t state,uint32_t claim){
    return (claim&3u)==2&&state==claim;
}
// Generic Desktop / System Control / System Wake Up. Never Power Down or Sleep.
static const uint8_t ponDescriptor[]={
    0x05,0x01,0x09,0x80,0xa1,0x01,0x85,0x01,
    0x09,0x83,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x01,
    0x81,0x02,0x75,0x07,0x95,0x01,0x81,0x03,0xc0
};
