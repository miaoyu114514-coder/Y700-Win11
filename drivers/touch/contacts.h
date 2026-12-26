/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include "../common/api.h"
typedef struct { uint16_t x,y; } Point;
typedef struct { uint16_t mask; Point point[Y_MAX]; } Contacts;
#pragma pack(push,1)
typedef struct { uint8_t tip,id; uint16_t x,y; } Finger;
typedef struct { uint8_t id; Finger finger[Y_MAX]; uint16_t scan; uint8_t count; } Report;
#pragma pack(pop)
_Static_assert(sizeof(Report)==64,"HID report size");

static unsigned decode(const uint8_t f[Y_FRAME], unsigned wide, unsigned flip, Contacts *next) {
    unsigned i,sum=0;
    for(i=0;i<6 && f[i]==0x77;i++) {}
    if(i==6) return Y_RECOVERY;
    for(i=0;i<Y_FRAME;i++) sum+=f[i];
    if(sum&255) return Y_BAD_FRAMES;
    *next=(Contacts){0};
    for(i=0;i<Y_MAX;i++) {
        const uint8_t *p=f+i*6;
        unsigned id=p[0]>>3, phase=p[0]&7;
        if(!id || id>Y_MAX || (phase!=1 && phase!=2)) continue;
        unsigned bit=1u<<(id-1);
        if(next->mask&bit) continue;
        unsigned x=wide ? (p[1]*256u+p[2])/10 : p[1]*16u+(p[3]>>4);
        unsigned y=wide ? (p[3]*256u+p[4])/10 : p[2]*16u+(p[3]&15);
        if(x>=Y700_TOUCH_WIDTH_PX || y>=Y700_TOUCH_HEIGHT_PX) continue;
        next->mask|=bit;
        next->point[id-1].x=(uint16_t)(flip ? Y700_TOUCH_WIDTH_PX-1-x : x);
        next->point[id-1].y=(uint16_t)(flip ? Y700_TOUCH_HEIGHT_PX-1-y : y);
    }
    return Y_OK;
}
/* Keep released contacts in exactly one report at their last coordinates. */
static Report make_report(const Contacts *old,const Contacts *next,uint16_t scan) {
    Report out={0}; out.id=1; out.scan=scan;
    for(unsigned i=0;i<Y_MAX;i++) {
        unsigned bit=1u<<i;
        if(!((old->mask|next->mask)&bit)) continue;
        unsigned down=(next->mask&bit)!=0;
        Point p=(down ? next : old)->point[i];
        out.finger[out.count++]=(Finger){(uint8_t)down,(uint8_t)(i+1),p.x,p.y};
    }
    return out;
}
