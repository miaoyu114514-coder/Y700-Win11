/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>
#include "board.h"
/* A stereo Windows endpoint feeds the verified four-lane stream ABI. The DSP
 * MFC folds L,R,L,R to two distinct MI2S slots. Limit initial output to 1/8. */
static inline void convertPeriod(int16_t *dest,const int16_t *src,uint32_t frames,uint32_t peak[2]){
    for(unsigned i=0;i<PERIOD_FRAMES;i++){
        for(unsigned c=0;c<2;c++){
            int16_t v=i<frames?(int16_t)(src[2*i+c]/8):0;
            uint32_t absval=v<0?(unsigned)-v:(unsigned)v;
            if(absval>peak[c])peak[c]=absval;
            dest[i*4+c]=dest[i*4+2+c]=v;
        }
    }
}

/* Integer Q15, one step of -0.5 dB per iteration. No floating point in kernel. */
static inline int32_t speakerGain(int32_t db16,int mute){
    if(mute||db16<=-96*65536)return 0;
    if(db16>=0)return 32768;
    uint64_t amp=1u<<28;
    for(unsigned i=0;i<(unsigned)(-db16+16384)/32768;i++)amp=(amp*30935+16384)>>15;
    return (int32_t)((amp+4096)>>13);
}
