/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Y700TouchAux v0.2.0.2: Root-enumerated (ROOT\Y700TOUCH) auto-starting touch driver for AuxiliaryOS.
 * Fixes long-uptime / display-blanking touch death on dual-chip cascade Novatek NT36536 TDDI:
 *   1. Detects cascade slave desync (consecutive Y_BAD_FRAMES >= 24) even when L12B keeps
 *      Master SRAM passive boot-signature bytes (0x130960/0x130978) stale-valid.
 *   2. Tracks GUID_CONSOLE_DISPLAY_STATE to pause SPI during DCS 0x10 panel sleep and
 *      unconditionally reload Master+Slave cascade SRAM on display wake (DCS 0x11).
 *   3. Runs firmware reloads on a dedicated WDFWORKITEM with 2s retry backoff instead of
 *      blocking WDFTIMER or permanently calling stop_touch() on transient errors.
 */
#include <ntddk.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".wdfctx"
#include <wdf.h>
#include <vhf.h>
#include "../../drivers/common/api.h"
#include "../../drivers/touch/contacts.h"
#include "../../drivers/touch/novatek.h"
#include "../../drivers/touch/hid.h"

static const GUID acpiTouchGuid = Y_TOUCH_GUID;
static const GUID auxTouchGuid  = {0x401725ad,0xa1ce,0x4ec1,{0x8f,0x65,0x3f,0xd3,0x18,0x70,0x01,0x99}};
/* GUID_CONSOLE_DISPLAY_STATE: {6FE69556-704A-47A0-8F24-C28D936FDA47} */
static const GUID kGuidConsoleDisplayState = {0x6fe69556,0x704a,0x47a0,{0x8f,0x24,0xc2,0x8d,0x93,0x6f,0xda,0x47}};
static const unsigned pins[]    = {48,49,50,51,162};
#define NPINS RTL_NUMBER_OF(pins)
#define PAGE_BYTES 4096u
#define OE 0x200u
#define CASCADE_DESYNC_BAD_LIMIT 24u

typedef struct {
    volatile ULONG *pin[NPINS];
    uint32_t saved[NPINS][3];
    Diagnostics d;
    WDFWAITLOCK lock;
    BOOLEAN active, claimed;
    volatile LONG isActive;
    volatile LONG displayOff;
    volatile LONG needReload;
    volatile LONG reloading;
    PVOID powerReg;
    WDFTIMER timer;
    WDFWORKITEM initWork;
    WDFWORKITEM reloadWork;
    VHFHANDLE vhf;
    WDFREQUEST pending;
    Contacts last;
    unsigned failures;
    ULONGLONG lastRead;
    ULONGLONG retryReloadAt;
} Board;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Board, boardOf)

static uint32_t rd(Board *b,unsigned n,unsigned reg) { return READ_REGISTER_ULONG(b->pin[n]+reg); }
static void wr(Board *b,unsigned n,unsigned reg,uint32_t val) { WRITE_REGISTER_ULONG(b->pin[n]+reg,val); }

static void sleep_ms(unsigned ms) {
    LARGE_INTEGER dt; dt.QuadPart=-(LONGLONG)ms*10000;
    KeDelayExecutionThread(KernelMode,FALSE,&dt);
}

static int cancelled_req(void *ctx) {
    Board *b=ctx;
    return !InterlockedCompareExchange(&b->isActive,0,0) || (b->pending && WdfRequestIsCanceled(b->pending));
}

static int cancel_on_stop_or_sleep(void *ctx) {
    Board *b=ctx;
    return !InterlockedCompareExchange(&b->isActive,0,0) || InterlockedCompareExchange(&b->displayOff,0,0)!=0;
}

static unsigned save_pins(Board *b) {
    b->d.levels=0;
    for(unsigned i=0;i<NPINS;i++) {
        uint32_t ctl=rd(b,i,0),io=rd(b,i,1);
        b->saved[i][0]=b->d.ctl[i]=ctl; b->saved[i][1]=io&2;
        b->saved[i][2]=rd(b,i,2); b->d.levels|=(io&1)<<i;
        if(ctl==UINT32_MAX || (ctl&0x1800u)==0x800u) return Y_OWNED;
    }
    return Y_OK;
}

static void restore(Board *b) {
    if(!b->claimed) return;
    for(unsigned i=NPINS;i--;) {
        wr(b,i,0,rd(b,i,0)&~OE);
        wr(b,i,1,b->saved[i][1]);
        wr(b,i,2,b->saved[i][2]);
        if(i==4) wr(b,i,3,0);
        wr(b,i,0,b->saved[i][0]);
    }
    b->claimed=FALSE;
}

static unsigned apply_spi_pin_config(Board *b) {
    for(unsigned i=0;i<NPINS;i++) {
        uint32_t strength = i==4 ? 3u : ((i&1u) ? 1u : 2u);
        uint32_t egpio = (b->saved[i][0] & 0x800u) ? 0x1000u : 0u;
        wr(b,i,0,(b->saved[i][0]&~0x3ffu)|(strength<<6)|egpio);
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

static int spi_pins_intact(Board *b) {
    for(unsigned i=0;i<NPINS;i++) {
        uint32_t ctl=rd(b,i,0);
        if(ctl==UINT32_MAX || (ctl&(0x3cu|OE))!=((i>=1 && i<=3)?OE:0)) return 0;
    }
    return (rd(b,4,2)&0x31Au)==0x31Au;
}

static unsigned claim_spi(Board *b) {
    unsigned result=save_pins(b);
    if(result!=Y_OK) return result;
    b->claimed=TRUE;
    return apply_spi_pin_config(b);
}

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
    if(!NT_SUCCESS(st)) {
        /* Record transient VHF error but do NOT permanently kill touch! */
        b->d.hidError=(uint32_t)st;
        return 0;
    }
    b->last=*next; b->d.reports++; b->d.contacts=0;
    for(unsigned i=0;i<rpt.count;i++) if(rpt.finger[i].tip) {
        if(!b->d.contacts++) { b->d.lastX=rpt.finger[i].x; b->d.lastY=rpt.finger[i].y; }
    }
    return 1;
}

static void lift_contacts_quiet(Board *b) {
    if(b->last.mask) {
        if(!submit(b,&(Contacts){0})) b->last=(Contacts){0};
    }
}

static void stop_touch(Board *b) {
    b->d.running=0;
    b->retryReloadAt=0;
    InterlockedExchange(&b->needReload,0);
    lift_contacts_quiet(b);
    restore(b);
}

static int fw_alive(Board *b) {
    uint8_t st=0, pair[2]={0,0};
    spi_read(b,0x130960,&st,1,0);
    spi_read(b,0x130978,pair,2,0);
    if(st<0xa0 || st>0xaf || !pair[0] || pair[0]==0xff || (unsigned)pair[0]+pair[1]!=255u) return 0;
    if(b->d.firmware && pair[0]!=b->d.firmware) return 0;
    return 1;
}

static void schedule_reload(Board *b) {
    b->failures=0;
    b->retryReloadAt=0;
    lift_contacts_quiet(b);
    InterlockedExchange(&b->needReload,1);
    if(!InterlockedCompareExchange(&b->reloading,0,0)) {
        WdfWorkItemEnqueue(b->reloadWork);
    }
}

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD add_device;
EVT_WDF_DEVICE_PREPARE_HARDWARE prepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE release;
EVT_WDF_DEVICE_D0_ENTRY enter_d0;
EVT_WDF_DEVICE_D0_EXIT exit_d0;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL control;
EVT_WDF_WORKITEM autostart_work;
EVT_WDF_WORKITEM reload_work;
EVT_WDF_TIMER poll;
POWER_SETTING_CALLBACK on_display_state;

NTSTATUS on_display_state(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context) {
    if(!SettingGuid || !Value || ValueLength<sizeof(ULONG) || !Context) return STATUS_SUCCESS;
    if(!IsEqualGUID(SettingGuid,&kGuidConsoleDisplayState)) return STATUS_SUCCESS;
    Board *b=(Board *)Context;
    ULONG state=*(const ULONG *)Value;
    if(state==0) {
        /* Display turned OFF (DCS 0x10): pause SPI polling until wake */
        InterlockedExchange(&b->displayOff,1);
    } else {
        /* Display turned ON / Dimmed (DCS 0x11): if waking from OFF, force cascade SRAM reload! */
        LONG wasOff=InterlockedExchange(&b->displayOff,0);
        if(wasOff && InterlockedCompareExchange(&b->isActive,0,0)) {
            InterlockedExchange(&b->needReload,1);
            WdfWorkItemEnqueue(b->reloadWork);
        }
    }
    return STATUS_SUCCESS;
}

void reload_work(WDFWORKITEM item) {
    WDFDEVICE device=(WDFDEVICE)WdfWorkItemGetParentObject(item);
    Board *b=boardOf(device);
    if(!InterlockedCompareExchange(&b->isActive,0,0) || InterlockedCompareExchange(&b->displayOff,0,0)!=0) {
        return;
    }
    if(InterlockedCompareExchange(&b->reloading,1,0)!=0) {
        return;
    }
    WdfWaitLockAcquire(b->lock,NULL);
    if(b->active && b->d.running && InterlockedExchange(&b->needReload,0)!=0 &&
       InterlockedCompareExchange(&b->displayOff,0,0)==0) {
        lift_contacts_quiet(b);
        unsigned pinRes = b->claimed ? apply_spi_pin_config(b) : claim_spi(b);
        unsigned r = pinRes;
        if(r==Y_OK) {
            Transport t={b,spi_write,spi_read,sleep_ms,cancel_on_stop_or_sleep};
            ULONGLONG t0=KeQueryInterruptTime();
            r=boot_touch(&t,&b->d);
            b->d.elapsedMs=(uint32_t)((KeQueryInterruptTime()-t0)/10000);
            wr(b,4,3,0);
        }
        b->failures=0;
        b->lastRead=KeQueryInterruptTime();
        if(r==Y_OK) {
            b->d.result=Y_OK;
            b->retryReloadAt=0;
        } else if(r!=Y_CANCELLED) {
            /* Keep running=1 and retry automatically in 2s (e.g. if DSI panel was still waking) */
            b->d.result=r;
            b->retryReloadAt=b->lastRead+20000000ULL;
        }
        if(b->active && b->d.running) {
            WdfTimerStart(b->timer,WDF_REL_TIMEOUT_IN_MS(8));
        }
    }
    InterlockedExchange(&b->reloading,0);
    WdfWaitLockRelease(b->lock);
}

void poll(WDFTIMER timer) {
    Board *b=boardOf((WDFDEVICE)WdfTimerGetParentObject(timer));
    if(!InterlockedCompareExchange(&b->isActive,0,0)) return;
    if(InterlockedCompareExchange(&b->reloading,0,0)!=0) {
        WdfTimerStart(timer,WDF_REL_TIMEOUT_IN_MS(50));
        return;
    }
    WdfWaitLockAcquire(b->lock,NULL);
    if(b->active && b->d.running) {
        if(InterlockedCompareExchange(&b->displayOff,0,0)!=0) {
            lift_contacts_quiet(b);
            b->failures=0;
            wr(b,4,3,0);
            WdfTimerStart(timer,WDF_REL_TIMEOUT_IN_MS(200));
            WdfWaitLockRelease(b->lock);
            return;
        }
        ULONGLONG now=KeQueryInterruptTime();
        if(InterlockedCompareExchange(&b->needReload,0,0)!=0 ||
           (b->retryReloadAt!=0 && now>=b->retryReloadAt)) {
            b->retryReloadAt=0;
            InterlockedExchange(&b->needReload,1);
            WdfWorkItemEnqueue(b->reloadWork);
            WdfTimerStart(timer,WDF_REL_TIMEOUT_IN_MS(50));
            WdfWaitLockRelease(b->lock);
            return;
        }

        uint32_t latched=rd(b,4,3)&1u;
        b->d.irq=(uint8_t)latched;
        if(latched) {
            wr(b,4,3,0); /* clear edge latch before reading frame */
            b->lastRead=now;
            uint8_t f[Y_FRAME]; Contacts next;
            spi_read(b,0x130900,f,sizeof(f),0);
            unsigned result=decode(f,b->d.wide,b->d.flip,&next);
            if(result!=Y_OK) {
                b->d.bad++;
                b->failures++;
                /* Reload immediately on 0x77 recovery signature, at 8 bad frames if master boot
                 * signature died, OR unconditionally at 24 consecutive bad frames (~192 ms) when
                 * L12B keeps master SRAM stale-valid while cascade slave TDDI desynced! */
                if(result==Y_RECOVERY ||
                   (b->failures==8u && !fw_alive(b)) ||
                   b->failures>=CASCADE_DESYNC_BAD_LIMIT) {
                    schedule_reload(b);
                    WdfTimerStart(timer,WDF_REL_TIMEOUT_IN_MS(50));
                    WdfWaitLockRelease(b->lock);
                    return;
                }
            } else {
                b->failures=0; b->d.good++;
                (void)submit(b,&next);
            }
        } else if(b->last.mask && now-b->lastRead>=1500000ULL) {
            /* Safety lift if finger went silent for 150ms */
            lift_contacts_quiet(b);
        } else if(now-b->lastRead>=20000000ULL) {
            /* Every 2s while idle, check pin mux & chip liveness and reload if needed */
            b->lastRead=now;
            if(!spi_pins_intact(b) || !fw_alive(b)) {
                schedule_reload(b);
                WdfTimerStart(timer,WDF_REL_TIMEOUT_IN_MS(50));
                WdfWaitLockRelease(b->lock);
                return;
            }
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
        lift_contacts_quiet(b);
        b->d.flip=req.value;
        return STATUS_SUCCESS;
    }
    if(req.command!=Y_PROBE && req.command!=Y_START) return STATUS_INVALID_DEVICE_REQUEST;
    if(b->d.running) return STATUS_DEVICE_BUSY;
    lift_contacts_quiet(b);
    unsigned flip=b->d.flip;
    b->d=(Diagnostics){.version=Y_VERSION,.flip=flip};
    ULONGLONG start=KeQueryInterruptTime();
    b->d.result=claim_spi(b);
    if(b->d.result==Y_OK) {
        Transport t={b,spi_write,spi_read,sleep_ms,cancelled_req}; b->pending=r;
        b->d.result=req.command==Y_START ? boot_touch(&t,&b->d) : identify(&t,&b->d);
        b->pending=NULL;
    }
    b->d.elapsedMs=(uint32_t)((KeQueryInterruptTime()-start)/10000);
    if(b->d.result==Y_OK && req.command==Y_START && !WdfRequestIsCanceled(r)) {
        wr(b,4,3,0);
        b->d.running=1; b->failures=0; b->retryReloadAt=0;
        InterlockedExchange(&b->needReload,0);
        b->lastRead=KeQueryInterruptTime();
        WdfTimerStart(b->timer,WDF_REL_TIMEOUT_IN_MS(8));
    } else {
        if(WdfRequestIsCanceled(r)) b->d.result=Y_CANCELLED;
        restore(b);
    }
    return STATUS_SUCCESS;
}

static BOOLEAN acpi_touch_is_active(void) {
    PZZWSTR links = NULL;
    NTSTATUS st = IoGetDeviceInterfaces(&acpiTouchGuid, NULL, 0, &links);
    if (!NT_SUCCESS(st) || !links) return FALSE;
    BOOLEAN present = (links[0] != L'\0');
    ExFreePool(links);
    return present;
}

void autostart_work(WDFWORKITEM item) {
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(item);
    Board *b = boardOf(device);
    /* Give ACPI\YLEN7001 time to register under Mu UEFI before claiming pins */
    sleep_ms(3000);
    if (!InterlockedCompareExchange(&b->isActive, 0, 0) || acpi_touch_is_active()) return;

    for (unsigned attempt = 0; attempt < 5; attempt++) {
        if (!InterlockedCompareExchange(&b->isActive, 0, 0)) return;
        WdfWaitLockAcquire(b->lock, NULL);
        if (!b->active || b->d.running) {
            WdfWaitLockRelease(b->lock);
            return;
        }
        unsigned flip = b->d.flip;
        b->d = (Diagnostics){.version = Y_VERSION, .flip = flip};
        ULONGLONG start = KeQueryInterruptTime();
        b->d.result = claim_spi(b);
        if (b->d.result == Y_OK) {
            Transport t = {b, spi_write, spi_read, sleep_ms, cancel_on_stop_or_sleep};
            b->d.result = boot_touch(&t, &b->d);
        }
        b->d.elapsedMs = (uint32_t)((KeQueryInterruptTime() - start) / 10000);
        if (b->d.result == Y_OK && b->active) {
            wr(b, 4, 3, 0);
            b->d.running = 1;
            b->failures = 0;
            b->retryReloadAt = 0;
            InterlockedExchange(&b->needReload, 0);
            b->lastRead = KeQueryInterruptTime();
            WdfTimerStart(b->timer, WDF_REL_TIMEOUT_IN_MS(8));
            WdfWaitLockRelease(b->lock);
            return;
        }
        restore(b);
        WdfWaitLockRelease(b->lock);
        sleep_ms(1500);
    }
}

NTSTATUS prepare(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST list) {
    UNREFERENCED_PARAMETER(raw);
    UNREFERENCED_PARAMETER(list);
    Board *b = boardOf(device);
    for (unsigned i = 0; i < NPINS; i++) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = (LONGLONG)(Y700_TLMM_BASE + PAGE_BYTES * pins[i]);
        b->pin[i] = MmMapIoSpaceEx(pa, PAGE_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
        if (!b->pin[i]) {
            for (unsigned j = 0; j < i; j++) {
                MmUnmapIoSpace((PVOID)b->pin[j], PAGE_BYTES);
                b->pin[j] = NULL;
            }
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    NTSTATUS st = create_hid(device, b);
    if (!NT_SUCCESS(st)) {
        for (unsigned i = 0; i < NPINS; i++) {
            MmUnmapIoSpace((PVOID)b->pin[i], PAGE_BYTES);
            b->pin[i] = NULL;
        }
        return st;
    }
    (void)PoRegisterPowerSettingCallback(
        WdfDeviceWdmGetDeviceObject(device),
        &kGuidConsoleDisplayState,
        on_display_state,
        b,
        &b->powerReg);
    return STATUS_SUCCESS;
}

NTSTATUS release(WDFDEVICE device, WDFCMRESLIST list) {
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(list);
    Board *b = boardOf(device);
    if (b->powerReg) {
        (void)PoUnregisterPowerSettingCallback(b->powerReg);
        b->powerReg = NULL;
    }
    WdfWorkItemFlush(b->reloadWork);
    if (b->vhf) { VhfDelete(b->vhf, TRUE); b->vhf = NULL; }
    for (unsigned i = 0; i < NPINS; i++) if (b->pin[i]) {
        MmUnmapIoSpace((PVOID)b->pin[i], PAGE_BYTES); b->pin[i] = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS enter_d0(WDFDEVICE device, WDF_POWER_DEVICE_STATE prev) {
    UNREFERENCED_PARAMETER(prev);
    Board *b = boardOf(device);
    b->active = TRUE;
    InterlockedExchange(&b->isActive, 1);
    WdfWorkItemEnqueue(b->initWork);
    return STATUS_SUCCESS;
}

NTSTATUS exit_d0(WDFDEVICE device, WDF_POWER_DEVICE_STATE next) {
    UNREFERENCED_PARAMETER(next);
    Board *b = boardOf(device);
    InterlockedExchange(&b->isActive, 0);
    WdfWaitLockAcquire(b->lock, NULL);
    b->active = FALSE;
    WdfWaitLockRelease(b->lock);
    WdfTimerStop(b->timer, TRUE);
    WdfWorkItemFlush(b->initWork);
    WdfWorkItemFlush(b->reloadWork);
    WdfWaitLockAcquire(b->lock, NULL);
    stop_touch(b);
    restore(b);
    WdfWaitLockRelease(b->lock);
    return STATUS_SUCCESS;
}

void control(WDFQUEUE q, WDFREQUEST r, size_t outSize, size_t inSize, ULONG code) {
    Request *in; Diagnostics *out;
    Board *b = boardOf(WdfIoQueueGetDevice(q));
    if (code != Y_CONTROL || inSize != sizeof(Request) || outSize != sizeof(Diagnostics) ||
        !NT_SUCCESS(WdfRequestRetrieveInputBuffer(r, sizeof(Request), (PVOID*)&in, NULL)) ||
        !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(r, sizeof(Diagnostics), (PVOID*)&out, NULL)) ||
        in->version != Y_VERSION) { WdfRequestComplete(r, STATUS_INVALID_PARAMETER); return; }
    Request request = *in;
    WdfWaitLockAcquire(b->lock, NULL);
    NTSTATUS status = b->active ? handle(b, r, request) : STATUS_DEVICE_NOT_READY;
    if (NT_SUCCESS(status)) *out = b->d;
    WdfWaitLockRelease(b->lock);
    WdfRequestCompleteWithInformation(r, status, NT_SUCCESS(status) ? sizeof(*out) : 0);
}

NTSTATUS add_device(WDFDRIVER driver, PWDFDEVICE_INIT init) {
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS cb; WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware = prepare; cb.EvtDeviceReleaseHardware = release;
    cb.EvtDeviceD0Entry = enter_d0; cb.EvtDeviceD0Exit = exit_d0;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &cb);
    WdfDeviceInitSetDeviceType(init, FILE_DEVICE_UNKNOWN);
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, TRUE);
    WDF_OBJECT_ATTRIBUTES a; WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, Board);
    a.ExecutionLevel = WdfExecutionLevelPassive;
    WDFDEVICE device;
    NTSTATUS st = WdfDeviceCreate(&init, &a, &device);
    if (!NT_SUCCESS(st)) return st;
    Board *b = boardOf(device); b->d.version = Y_VERSION;
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = device;
    st = WdfWaitLockCreate(&a, &b->lock);
    if (!NT_SUCCESS(st)) return st;
    WDF_TIMER_CONFIG timer; WDF_TIMER_CONFIG_INIT(&timer, poll);
    timer.AutomaticSerialization = FALSE; a.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfTimerCreate(&timer, &a, &b->timer);
    if (!NT_SUCCESS(st)) return st;
    WDF_WORKITEM_CONFIG wcfg; WDF_WORKITEM_CONFIG_INIT(&wcfg, autostart_work);
    WDF_OBJECT_ATTRIBUTES wa; WDF_OBJECT_ATTRIBUTES_INIT(&wa); wa.ParentObject = device;
    st = WdfWorkItemCreate(&wcfg, &wa, &b->initWork);
    if (!NT_SUCCESS(st)) return st;
    WDF_WORKITEM_CONFIG rcfg; WDF_WORKITEM_CONFIG_INIT(&rcfg, reload_work);
    WDF_OBJECT_ATTRIBUTES ra; WDF_OBJECT_ATTRIBUTES_INIT(&ra); ra.ParentObject = device;
    st = WdfWorkItemCreate(&rcfg, &ra, &b->reloadWork);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG queue;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchSequential);
    queue.EvtIoDeviceControl = control;
    st = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) return st;
    return WdfDeviceCreateDeviceInterface(device, &auxTouchGuid, NULL);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT obj, PUNICODE_STRING key) {
    WDF_DRIVER_CONFIG config; WDF_DRIVER_CONFIG_INIT(&config, add_device);
    return WdfDriverCreate(obj, key, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
