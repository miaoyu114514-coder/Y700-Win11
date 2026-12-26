// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// Count only ACX packet notifications, not DSP priming buffers.
// Interrupt time is in 100 ns. No user audio or hardware pointers in logs.
typedef struct {
    uint64_t origin,previous;
    uint32_t padding,firstUs,minUs,maxUs,shortGaps,longGaps,multiReturns,notifyErrors;
} AuxTiming;
static inline int primeOnly(AuxTiming *t,uint64_t now){
    // Initial acknowledgements may arrive while Run is still priming the
    // queue. Keep the first 5 ms silent. Never consume an ACX packet twice.
    if(t->previous||now-t->origin>=50000||t->padding>=4)return 0;
    ++t->padding;return 1;
}
static inline void noteNotify(AuxTiming *t,uint64_t now){
    if(!t->previous)t->firstUs=(uint32_t)((now-t->origin)/10);
    else{
        uint32_t gap=(uint32_t)((now-t->previous)/10);
        if(!t->minUs||gap<t->minUs)t->minUs=gap;
        if(gap>t->maxUs)t->maxUs=gap;
        if(gap<3000)t->shortGaps++;
        if(gap>15000)t->longGaps++;
    }
    t->previous=now;
}
