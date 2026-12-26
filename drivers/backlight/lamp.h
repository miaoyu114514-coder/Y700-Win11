/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include "../common/api.h"
/* AW99706A. Never write the bias, enable or current registers. */
typedef struct {
    void *ctx;
    int (*read)(void*,uint8_t,uint8_t*);
    int (*write)(void*,uint8_t,uint8_t);
} Lamp;
static int read_level(Lamp *a,uint8_t *hi,uint8_t *lo) {
    return a->read(a->ctx,Y700_BL_REG_BRT_HI,hi) && a->read(a->ctx,Y700_BL_REG_BRT_LO,lo);
}
static int commit_level(Lamp *a,uint8_t hi,uint8_t lo) {
    uint8_t h,l;
    if(!a->write(a->ctx,Y700_BL_REG_BRT_HI,hi) || !a->write(a->ctx,Y700_BL_REG_BRT_LO,lo)) return 0;
    return read_level(a,&h,&l) && h==hi && l==lo;
}
static unsigned apply_level(Lamp *a,Diagnostics *d,int set,unsigned target) {
    uint8_t hi,lo;
    if(set && (target<10 || target>Y700_BL_MAX_LEVEL)) return Y_RANGE;
    if(!a->read(a->ctx,Y700_BL_REG_CHIP_ID,&d->id[0])) return Y_I2C;
    if(d->id[0]!=7) return Y_ID;
    if(!read_level(a,&hi,&lo)) return Y_I2C;
    d->level=d->previous=((hi&15u)<<8)|lo;
    if(!set || target==d->level) return Y_OK;
    if(!d->level) return Y_DARK;
    if(!commit_level(a,(uint8_t)((hi&0xf0)|(target>>8)),(uint8_t)target)) {
        if(commit_level(a,hi,lo)) return Y_ROLLBACK;
        d->level=UINT32_MAX;
        return Y_UNCERTAIN;
    }
    d->level=target;
    return Y_OK;
}
