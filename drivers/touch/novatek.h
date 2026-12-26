/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include "../common/api.h"
typedef struct { uint32_t dst, offset, length, crc; } Part;
#include "firmware.inc"
/* Only the fixed Novatek protocol below can reach the bus. */
typedef struct {
    void *ctx;
    void (*write)(void*,uint32_t,const uint8_t*,unsigned);
    void (*read)(void*,uint32_t,uint8_t*,unsigned,int);
    void (*sleep)(unsigned);
    int (*cancel)(void*);
} Transport;
static void word(Transport *t,uint32_t addr,uint32_t v,unsigned len) {
    uint8_t buf[4];
    for(unsigned i=0;i<len;i++) buf[i]=(uint8_t)(v>>(i*8));
    t->write(t->ctx,addr,buf,len);
}
static void soft_reset(Transport *t) {
    word(t,0x1fb43e,0x69,1); t->sleep(5);
}
static unsigned identify(Transport *t,Diagnostics *d) {
    const uint8_t pad[6]={0};
    t->sleep(500);
    if(t->cancel(t->ctx)) return Y_CANCELLED;
    soft_reset(t);
    t->write(t->ctx,0x1fb104,pad,6);
    t->read(t->ctx,0x1fb104,d->id,6,1); /* retain trim page */
    if(d->id[0]!=0x15 || d->id[1]!=0x0e || d->id[3]!=0x23 || d->id[4]!=0x65 || d->id[5]!=3) return Y_ID;
    t->read(t->ctx,0x1fb12c,&d->cascade,1,0);
    return (d->cascade&1) ? Y_CASCADE : Y_OK;
}
static unsigned boot_touch(Transport *t, Diagnostics *d) {
    unsigned result=identify(t,d);
    if(result!=Y_OK) return result;
    soft_reset(t);
    for(unsigned i=0;i<2;i++) {
        uint32_t reg=0x1fcc30+16*i;
        word(t,reg,parts[i].dst,3); word(t,reg+4,parts[i].length-1,3); word(t,reg+8,parts[i].crc,4);
    }
    word(t,0x1fc825,0x56,1);
    for(unsigned i=0;i<4;i++) {
        const Part *p=parts+i;
        for(unsigned n=0;n<p->length;n+=1024) {
            if(t->cancel(t->ctx)) return Y_CANCELLED;
            unsigned chunk=p->length-n;
            if(chunk>1024) chunk=1024;
            t->write(t->ctx,p->dst+n,image+p->offset+n,chunk);
            d->bytesSent+=chunk;
        }
    }
    for(unsigned i=0;i<200;i++) {
        t->read(t->ctx,0x1fc825,&d->boot,1,0);
        if(!d->boot) break;
        t->sleep(1);
    }
    if(d->boot) return Y_COPY;
    word(t,0x130960,0,1); word(t,0x130950,0xae,1); word(t,0x1fb50d,1,1);
    for(unsigned i=0;i<11;i++) {
        t->sleep(10); t->read(t->ctx,0x130960,&d->boot,1,0);
        if(d->boot>=0xa0 && d->boot<=0xaf) break;
    }
    if(d->boot<0xa0 || d->boot>0xaf) return Y_BOOT;
    uint8_t info[38];
    t->read(t->ctx,0x130978,info,sizeof(info),0);
    if(info[0]+info[1]!=255) return Y_INFO;
    d->firmware=info[0]; d->wide=info[12]==0xf1;
    t->sleep(35);
    return Y_OK;
}
