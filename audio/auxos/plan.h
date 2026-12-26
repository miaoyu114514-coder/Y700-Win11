// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "AudioSequence.h"
// Control plane only: no DMA, GPR WRITE, unmute or stream memory mapping.
// Use exactly the known Y700 MI2S speaker plan, less MAP and the amps-on step.
#define AUX_STEPS 13
static inline int auxSteps(ArStep dest[AUX_STEPS]){
    unsigned n=0,idx=0;
    const ArStep *all=ar_speaker_steps(&n);
    if(n!=15||all[9].opcode!=AR_OP_MEM_MAP||!all[14].local)return -1;
    for(unsigned i=0;i<n-1;i++){
        if(i==9)continue;
        if(!all[i].build||all[i].local||all[i].undo_local||idx>=AUX_STEPS)return -1;
        dest[idx++]=all[i];
    }
    return idx==AUX_STEPS?0:-1;
}
