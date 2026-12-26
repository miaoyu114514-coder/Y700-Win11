/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "novatek.h"
#include "hid.h"
static void sleep_ms(unsigned ms) {
    LARGE_INTEGER dt; dt.QuadPart=-(LONGLONG)ms*10000;
    KeDelayExecutionThread(KernelMode,FALSE,&dt);
}
static int cancelled(void *ctx) {
    Board *b=ctx; return WdfRequestIsCanceled(b->pending);
}
static unsigned claim_spi(Board *b) {
    unsigned result=save_pins(b);
    if(result!=Y_OK) return result;
    b->claimed=TRUE;
    for(unsigned i=0;i<NPINS;i++) {
        uint32_t strength=i==4 ? 3 : (i&1 ? 1 : 2);
        wr(b,i,0,(b->saved[i][0]&~0x3ffu)|(strength<<6));
        if(i<4) wr(b,i,2,b->saved[i][2]&~0x81u);
    }
    /* GPIO162 (pin 4): falling-edge raw-status latch into INTR_STATUS (+0x0C), INTR_ENABLE=0 */
    wr(b,4,2,(b->saved[4][2]&~0x79Fu)|0x31Au);
    wr(b,4,3,0);
    wr(b,3,1,2); wr(b,2,1,0); wr(b,1,1,0);
    for(unsigned i=3;i>0;i--) wr(b,i,0,rd(b,i,0)|OE);
    for(unsigned i=0;i<NPINS;i++) {
        if((rd(b,i,0)&(0x3cu|OE))!=((i>=1 && i<=3)?OE:0)) return Y_MUX;
    }
    return Y_OK;
}
/* Conservative mode 0. No access to GPIO98, GCC, QUP, or interrupt routing. */
static void select_spi(Board *b,int enable) {
    wr(b,3,1,enable?0:2); KeStallExecutionProcessor(2);
}
static uint8_t spi_byte(Board *b,uint8_t tx,int rx) {
    uint8_t v=0;
    for(unsigned bit=128;bit;bit>>=1) {
        wr(b,1,1,(tx&bit)?2:0); KeStallExecutionProcessor(1);
        wr(b,2,1,2); KeStallExecutionProcessor(1);
        if(rx) v=(uint8_t)((v<<1)|(rd(b,0,1)&1));
        wr(b,2,1,0);
    }
    return v;
}
static void page(Board *b,uint32_t addr) {
    select_spi(b,1); spi_byte(b,255,0); spi_byte(b,(uint8_t)(addr>>15),0);
    spi_byte(b,(uint8_t)(addr>>7),0); select_spi(b,0);
}
static void spi_write(void *ctx,uint32_t addr,const uint8_t *src,unsigned len) {
    Board *b=ctx;
    page(b,addr); select_spi(b,1); spi_byte(b,0x80|(addr&0x7f),0);
    for(unsigned i=0;i<len;i++) spi_byte(b,src[i],0);
    select_spi(b,0);
}
static void spi_read(void *ctx,uint32_t addr,uint8_t *dst,unsigned len,int samePage) {
    Board *b=ctx;
    if(!samePage) page(b,addr);
    select_spi(b,1); spi_byte(b,addr&0x7f,0); spi_byte(b,0,0);
    for(unsigned i=0;i<len;i++) dst[i]=spi_byte(b,0,1);
    select_spi(b,0);
}
static EVT_VHF_ASYNC_OPERATION feature;
static void feature(PVOID ctx,VHFOPERATIONHANDLE operation,PVOID opCtx,PHID_XFER_PACKET packet) {
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(opCtx);
    NTSTATUS st=STATUS_NOT_SUPPORTED;
    if(packet->reportId==2 && packet->reportBufferLen>=2 && packet->reportBuffer) {
        packet->reportBuffer[0]=2; packet->reportBuffer[1]=Y_MAX;
        packet->reportBufferLen=2; st=STATUS_SUCCESS;
    }
    VhfAsyncOperationComplete(operation,st);
}
static NTSTATUS create_hid(WDFDEVICE device,Board *b) {
    VHF_CONFIG cfg;
    VHF_CONFIG_INIT(&cfg,WdfDeviceWdmGetDeviceObject(device),sizeof(descriptor),descriptor);
    cfg.VhfClientContext=b; cfg.EvtVhfAsyncOperationGetFeature=feature;
    cfg.VendorID=0x1209; cfg.ProductID=0x7001; cfg.VersionNumber=1;
    NTSTATUS st=VhfCreate(&cfg,&b->vhf);
    if(!NT_SUCCESS(st)) return st;
    return VhfStart(b->vhf);
}
static int submit(Board *b,const Contacts *next) {
    Report rpt=make_report(&b->last,next,(uint16_t)(KeQueryInterruptTime()/1000));
    if(!rpt.count) return 1;
    HID_XFER_PACKET packet={(PUCHAR)&rpt,sizeof(rpt),1};
    NTSTATUS st=VhfReadReportSubmit(b->vhf,&packet);
    if(!NT_SUCCESS(st)) { b->d.hidError=(uint32_t)st; return 0; }
    b->last=*next; b->d.reports++; b->d.contacts=0;
    for(unsigned i=0;i<rpt.count;i++) if(rpt.finger[i].tip) {
        if(!b->d.contacts++) { b->d.lastX=rpt.finger[i].x; b->d.lastY=rpt.finger[i].y; }
    }
    return 1;
}
static void stop_touch(Board *b) {
    b->d.running=0;
    if(b->last.mask && !submit(b,&(Contacts){0})) b->d.result=Y_HID;
    restore(b);
}
static int never_cancel(void *ctx) {
    UNREFERENCED_PARAMETER(ctx); return 0;
}
static int fw_alive(Board *b) {
    uint8_t st=0, pair[2]={0,0};
    spi_read(b,0x130960,&st,1,0);
    spi_read(b,0x130978,pair,2,0);
    return (st>=0xa0 && st<=0xaf && pair[0] && pair[0]!=0xff && (unsigned)pair[0]+pair[1]==255u);
}
static void reload_fw(Board *b) {
    if(b->last.mask && !submit(b,&(Contacts){0})) { b->d.result=Y_HID; stop_touch(b); return; }
    Transport t={b,spi_write,spi_read,sleep_ms,never_cancel};
    unsigned r=boot_touch(&t,&b->d);
    wr(b,4,3,0);
    if(r!=Y_OK) { b->d.result=r; stop_touch(b); }
}
static EVT_WDF_TIMER poll;
static void poll(WDFTIMER timer) {
    Board *b=boardOf((WDFDEVICE)WdfTimerGetParentObject(timer));
    WdfWaitLockAcquire(b->lock,NULL);
    if(b->active && b->d.running) {
        uint32_t latched=rd(b,4,3)&1u;
        b->d.irq=(uint8_t)latched;
        ULONGLONG now=KeQueryInterruptTime();
        if(latched) {
            wr(b,4,3,0); /* clear edge latch before reading frame */
            b->lastRead=now;
            uint8_t f[Y_FRAME]; Contacts next;
            spi_read(b,0x130900,f,sizeof(f),0);
            unsigned result=decode(f,b->d.wide,b->d.flip,&next);
            if(result!=Y_OK) {
                b->d.bad++;
                if(result==Y_RECOVERY || ++b->failures>=8) {
                    if(b->last.mask && !submit(b,&(Contacts){0})) { b->d.result=Y_HID; stop_touch(b); }
                    if(b->d.running && (result==Y_RECOVERY || !fw_alive(b))) reload_fw(b);
                    b->failures=0;
                }
            } else {
                b->failures=0; b->d.good++;
                if(!submit(b,&next)) { b->d.result=Y_HID; stop_touch(b); }
            }
        } else if(b->last.mask && now-b->lastRead>=1500000) {
            /* Safety lift if finger went silent for 150ms */
            if(!submit(b,&(Contacts){0})) { b->d.result=Y_HID; stop_touch(b); }
        } else if(now-b->lastRead>=20000000) {
            /* Every 2s while idle, check chip liveness & auto-reload if ESD reset occurred */
            b->lastRead=now;
            if(!fw_alive(b)) reload_fw(b);
        }
        if(b->d.running) WdfTimerStart(timer,WDF_REL_TIMEOUT_IN_MS(8));
    }
    WdfWaitLockRelease(b->lock);
}
static NTSTATUS handle(Board *b,WDFREQUEST r,Request req) {
    if(req.command==Y_STATUS) return STATUS_SUCCESS;
    if(req.command==Y_STOP) { b->d.result=Y_OK; stop_touch(b); return STATUS_SUCCESS; }
    if(req.command==Y_FLIP) {
        if(req.value>1) return STATUS_INVALID_PARAMETER;
        if(b->last.mask && !submit(b,&(Contacts){0})) { b->d.result=Y_HID; stop_touch(b); }
        else b->d.flip=req.value;
        return STATUS_SUCCESS;
    }
    if(req.command!=Y_PROBE && req.command!=Y_START) return STATUS_INVALID_DEVICE_REQUEST;
    if(b->d.running) return STATUS_DEVICE_BUSY;
    if(b->last.mask && !submit(b,&(Contacts){0})) return STATUS_DEVICE_NOT_READY;
    unsigned flip=b->d.flip;
    b->d=(Diagnostics){.version=Y_VERSION,.flip=flip};
    ULONGLONG start=KeQueryInterruptTime();
    b->d.result=claim_spi(b);
    if(b->d.result==Y_OK) {
        Transport t={b,spi_write,spi_read,sleep_ms,cancelled}; b->pending=r;
        b->d.result=req.command==Y_START ? boot_touch(&t,&b->d) : identify(&t,&b->d);
        b->pending=NULL;
    }
    b->d.elapsedMs=(uint32_t)((KeQueryInterruptTime()-start)/10000);
    if(b->d.result==Y_OK && req.command==Y_START && !WdfRequestIsCanceled(r)) {
        wr(b,4,3,0);
        b->d.running=1; b->failures=0; b->lastRead=KeQueryInterruptTime();
        WdfTimerStart(b->timer,WDF_REL_TIMEOUT_IN_MS(8));
    } else {
        if(WdfRequestIsCanceled(r)) b->d.result=Y_CANCELLED;
        restore(b);
    }
    return STATUS_SUCCESS;
}
