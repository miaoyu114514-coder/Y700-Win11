/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "lamp.h"
#include "i2c.h"
static void drive(void *ctx,unsigned pin,int releaseLine) {
    Board *b=ctx;
    wr(b,pin,0,(b->saved[pin][0]&~0x3ffu)|3u|(releaseLine ? 0u : OE));
}
static int sense(void *ctx,unsigned pin) { return rd(ctx,pin,1)&1; }
static void delay(unsigned us) { KeStallExecutionProcessor(us); }
static unsigned operate(Board *b,Request req) {
    unsigned result=save_pins(b);
    if(result!=Y_OK) return result;
    if(b->d.levels!=3) return Y_BUSY;
    b->claimed=TRUE;
    for(unsigned i=0;i<2;i++) {
        drive(b,i,1); wr(b,i,1,0);
        if((rd(b,i,0)&0x3ff)!=3) return Y_MUX;
    }
    delay(12);
    if(!sense(b,0) || !sense(b,1)) return Y_BUSY;
    Wire bus={b,drive,sense,delay};
    Lamp lamp={&bus,read_reg,write_reg};
    return apply_level(&lamp,&b->d,req.command==Y_LEVEL,req.value);
}
static NTSTATUS handle(Board *b,WDFREQUEST r,Request req) {
    UNREFERENCED_PARAMETER(r);
    if(req.command==Y_STATUS) return STATUS_SUCCESS;
    if(req.command!=Y_PROBE && req.command!=Y_LEVEL) return STATUS_INVALID_DEVICE_REQUEST;
    b->d=(Diagnostics){.version=Y_VERSION};
    b->d.result=operate(b,req); restore(b);
    return STATUS_SUCCESS;
}
