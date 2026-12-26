// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../samples.h"
#define AUX_MAX_PEAK 1280
// Copy only the selected channel. No source reads for priming or stage 5.
static inline void auxPeriod(volatile int16_t *out,const int16_t *in,unsigned frames,
                             unsigned stage,int gain,uint32_t peak[2]){
    for(unsigned i=0;i<PERIOD_FRAMES;i++){
        for(unsigned c=0;c<2;c++){
            int v=0;
            if(i<frames&&stage==6+c){
                v=(in[i*2+c]/8)*gain/32768;
                if(v>AUX_MAX_PEAK)v=AUX_MAX_PEAK;
                if(v<-AUX_MAX_PEAK)v=-AUX_MAX_PEAK;
            }
            uint32_t mag=(uint32_t)(v<0?-v:v);
            if(mag>peak[c])peak[c]=mag;
            out[4*i+c]=out[4*i+c+2]=(int16_t)v;
        }
    }
}

#define AUX_DESKTOP 8u
typedef struct {
    int32_t gain[2];
    uint32_t mutedPeriods,mutedSignal,leaks,nonzero,changes;
    uint32_t minGain,maxGain,softPeak,loudPeak;
} StereoStats;
// Match the ACX endpoint's two independent Q16 dB controls. Only the
// diagnostic path clips to AUX_MAX_PEAK. Desktop keeps full linear headroom
// with the board attenuation and 1/8 digital scale. Mute takes effect on
// the next writable packet. Other level changes ramp for one 10 ms period.
static inline void stereoPeriod(volatile int16_t *out,const int16_t *in,unsigned frames,
                                const int32_t gain[2],StereoStats *stats,uint32_t peak[2]){
    unsigned input=0,output=0;
    int steady=gain[0]==stats->gain[0]&&gain[1]==stats->gain[1];
    if(!steady)stats->changes++;
    for(unsigned c=0;c<2;++c){
        int32_t old=stats->gain[c],delta=gain[c]-old;
        for(unsigned i=0;i<PERIOD_FRAMES;++i){
            int32_t x=i<frames?in[2*i+c]:0;
            int32_t scale=gain[c]==0?0:old+delta*(int32_t)(i+1)/(int32_t)PERIOD_FRAMES;
            int32_t v=(x*scale)/(8*32768);
            unsigned mag=(unsigned)(v<0?-v:v);
            if(mag>peak[c])peak[c]=mag;
            if(x)input=1;
            if(mag>output)output=mag;
            if(!gain[c]&&v)stats->leaks++;
            out[4*i+c]=out[4*i+c+2]=(int16_t)v;
        }
        stats->gain[c]=gain[c];
    }
    if(!gain[0]&&!gain[1]){
        stats->mutedPeriods++;
        if(input)stats->mutedSignal++;
    }
    if(output)stats->nonzero++;
    if(steady&&output&&gain[0]==gain[1]){
        unsigned g=(unsigned)gain[0];
        if(!stats->minGain||g<stats->minGain){stats->minGain=g;stats->softPeak=0;}
        if(g>stats->maxGain){stats->maxGain=g;stats->loudPeak=0;}
        if(g==stats->minGain&&stats->softPeak<output)stats->softPeak=output;
        if(g==stats->maxGain&&stats->loudPeak<output)stats->loudPeak=output;
    }
}
