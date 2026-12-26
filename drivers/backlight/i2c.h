/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include "../common/api.h"
/* True means release (open drain), false means pull low. */
typedef struct {
    void *ctx;
    void (*drive)(void*,unsigned,int);
    int (*sense)(void*,unsigned);
    void (*delay)(unsigned);
} Wire;
static void sda(Wire *b,int release) { b->drive(b->ctx,0,release); b->delay(5); }
static int scl(Wire *b,int release) {
    b->drive(b->ctx,1,release);
    if(release) {
        unsigned n=0;
        while(!b->sense(b->ctx,1)) { if(n++>=400) return 0; b->delay(5); }
    }
    b->delay(5); return 1;
}
static int start_i2c(Wire *b) {
    sda(b,1); if(!scl(b,1) || !b->sense(b->ctx,0)) return 0;
    sda(b,0); return scl(b,0);
}
static int stop_i2c(Wire *b) {
    scl(b,0); sda(b,0); int ok=scl(b,1); sda(b,1);
    return ok && b->sense(b->ctx,0);
}
static int send_byte(Wire *b,uint8_t v) {
    for(unsigned mask=128;mask;mask>>=1) {
        sda(b,(v&mask)!=0); if(!scl(b,1)) return 0;
        if((v&mask) && !b->sense(b->ctx,0)) return 0;
        scl(b,0);
    }
    sda(b,1); if(!scl(b,1)) return 0;
    int ack=!b->sense(b->ctx,0); scl(b,0); return ack;
}
static int read_byte(Wire *b,uint8_t *value) {
    uint8_t out=0; sda(b,1);
    for(unsigned i=0;i<8;i++) {
        if(!scl(b,1)) return 0;
        out=(uint8_t)((out<<1)|b->sense(b->ctx,0)); scl(b,0);
    }
    if(!scl(b,1)) return 0; /* final NACK */
    scl(b,0); *value=out; return 1;
}
static int read_reg(void *ctx,uint8_t reg,uint8_t *value) {
    Wire *b=ctx;
    int ok=start_i2c(b) && send_byte(b,Y700_BL_I2C_ADDR<<1) && send_byte(b,reg) &&
        start_i2c(b) && send_byte(b,(Y700_BL_I2C_ADDR<<1)|1) && read_byte(b,value);
    return stop_i2c(b) && ok;
}
static int write_reg(void *ctx,uint8_t reg,uint8_t value) {
    Wire *b=ctx;
    if(reg!=Y700_BL_REG_BRT_HI && reg!=Y700_BL_REG_BRT_LO) return 0;
    int ok=start_i2c(b) && send_byte(b,Y700_BL_I2C_ADDR<<1) && send_byte(b,reg) && send_byte(b,value);
    return stop_i2c(b) && ok;
}
