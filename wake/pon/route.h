// SPDX-License-Identifier: BSD-2-Clause-Patent
// Fixed SM8750 bus 0 mapping. The PPID and EE are not configurable.
#pragma once
#include <stdint.h>
typedef struct {
    uint32_t version,count,ppids,irqOwners,local,apid,map,owner;
} PonRoute;
static inline int routeRange(const PonRoute *r){
    return (r->version>>28)==7 && r->count && r->count<=1024;
}
static inline int routeMatch(uint32_t map){
    return ((map>>8)&0xfff)==0x13;
}
static inline void routeEntry(PonRoute *r,uint32_t i,uint32_t map,uint32_t owner){
    if(!routeRange(r)||i>=r->count||!routeMatch(map))return;
    ++r->ppids;
    if(map&0x1000000)++r->irqOwners;
    if(!(owner&7))++r->local;
    if(r->ppids==1||!(owner&7)){
        r->apid=i;r->map=map;r->owner=owner&7;
    }
}
static inline int routeValid(const PonRoute *r){
    return routeRange(r)&&r->local==1&&r->irqOwners==1&&r->apid<r->count&&
           routeMatch(r->map)&&(r->map&0x1000000)&&!r->owner;
}
