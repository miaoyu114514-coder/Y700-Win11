/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>
// All three fields are read in one REG_BINARY query. The epoch is local to
// this hardware preparation, never derived from a value stored on disk.
typedef struct { uint64_t epoch,untilMs,mode; } PlaybackPermit;
enum {ModeOff=0,ModeCheck=1,ModeBench=2,ModeListen=3};
static inline unsigned permitMode(const PlaybackPermit *p,uint64_t epoch,uint64_t now){
    if(!epoch||p->epoch!=epoch||p->untilMs<=now)return ModeOff;
    if(p->mode!=ModeCheck&&p->mode!=ModeBench&&p->mode!=ModeListen)return ModeOff;
    if(p->untilMs-now>(p->mode==ModeListen?120000u:15000u))return ModeOff;
    return (unsigned)p->mode;
}
