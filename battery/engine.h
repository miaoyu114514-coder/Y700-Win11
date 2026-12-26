/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include "meter.h"
#include "vendor/QcomGlink.h"
#ifdef Y700_AUDIO_MUX
#include "../audio/mux.h"
#endif
#define SMEM_BYTES 0x200000u
typedef struct {
    volatile uint32_t *smem;
    void *ctx;
    int (*take)(void *);
    void (*give)(void *);
    void (*ring)(void *);
} Bus;
typedef struct {
    uint32_t offset,bytes;
} Slice;
typedef struct {
    Slice in,desc,tx,rx;
    uint32_t start,end,freeAt,limit;
} Layout;
typedef struct {
    Bus bus;
    Layout layout;
    MeterReport r;
    QcomGlink gl;
#ifdef Y700_AUDIO_MUX
    AdspMux audio;
#endif
    QcomGlinkChannel *channel;
    uint8_t buffers[8*1024];
    uint32_t cursors[4], sample[5], mask, awaiting, active, kick, scanning, waiting, oldHead,oldTail;
    uint64_t now,lastGood,next,deadline,startAt;
} Meter;
void meterInit(Meter *m,Bus bus);
void meterSurvey(Meter *m);
unsigned meterPoll(Meter *m,uint64_t ms);
