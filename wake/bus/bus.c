// SPDX-License-Identifier: BSD-2-Clause-Patent
// ACPI Y7WK0001 owns the SE6 resources. Its static PDO is a BthX transport for BthMini.
#include "../common/w1.h"
#include <bthxddi.h>
#include "bridge.h"
#include "logic.h"
#include "w1_host.h"
int bt_core_retention(BtCore *core);
void bt_core_abandon(BtCore *core);

typedef struct {
    Y7BtExt hal;
    BtCore *core;
    WDFWAITLOCK lock;
    WDFWORKITEM pump,stats;
    WDFTIMER retry;
    WDFINTERRUPT irq;
    WDFDEVICE child;
    WDFQUEUE readers[2];
    HciRing rx[2];
    WakePipe pipe;
    RxGate gate;
    ULONG mode,irqHits,spurious,emptyRun,failures,rxPackets,dropped,txOk,txFail,delivered,armCount;
    ULONG d0,d2,signals,resumes,signalErrors,lastSignal,queuedD2,previousIrq,queryCaps;
    BOOLEAN ready,active,paused,removing,childD0,poisoned,published,servicing,again;
} Bus;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Bus,busOf)
typedef struct {Bus *bus;WDFQUEUE reads[2];} Radio;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Radio,radioOf)
static void lockBus(Bus *b){(void)WdfWaitLockAcquire(b->lock,NULL);}
static void unlockBus(Bus *b){WdfWaitLockRelease(b->lock);}
#define RX_HEADER FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT,Data)
static void record(Bus *b){
    wkLog(L"WkRxIrq",b->irqHits);wkLog(L"WkSpurious",b->spurious);
    wkLog(L"WkIrqErrors",b->failures);wkLog(L"WkRxFrames",b->rxPackets);
    wkLog(L"WkDrops",b->dropped);wkLog(L"WkReadDelivered",b->delivered);
    wkLog(L"WkTxOk",b->txOk);wkLog(L"WkTxFail",b->txFail);
    wkLog(L"WkQueryCaps",b->queryCaps);wkLog(L"WkArm",b->armCount);
    wkLog(L"WkD0",b->d0);wkLog(L"WkD2",b->d2);wkLog(L"WkSignals",b->signals);
    wkLog(L"WkIndicateFailures",b->signalErrors);wkLog(L"WkSignalStatus",b->lastSignal);
    wkLog(L"WkD2Frames",b->queuedD2);wkLog(L"WkReturnedFromD2",b->resumes);
}
static void statsWork(WDFWORKITEM item){
    Bus *b=busOf((WDFDEVICE)WdfWorkItemGetParentObject(item));
    record(b); // Diagnostic counters only. No IRPs, packet bytes, addresses or keys.
}
static uint32_t readUart(void *ctx,unsigned off){return os_rd32(ctx,BT_REG_SE6,off);}
static void writeUart(void *ctx,unsigned off,uint32_t v){os_wr32(ctx,BT_REG_SE6,off,v);}
static void receive(void *ctx,uint8_t type,const uint8_t *bytes,uint32_t length){
    Bus *b=CONTAINING_RECORD((Y7BtExt*)ctx,Bus,hal);
    // The core is serialized. Never retire a BthMini READ from inside the decoder.
    if(!b->pipe.online||!pushFrame(&b->rx[type==BtHciAcl],type,bytes,length)){
        ++b->dropped;
        return;
    }
    ++b->rxPackets;
    if(b->pipe.d2)++b->queuedD2;
    newFrame(&b->pipe);
}
static void gateFailure(Bus *b){
    b->poisoned=TRUE;
    ++b->failures;
    (void)gateOff(&b->gate);
    WdfWorkItemEnqueue(b->stats);
}
// An all-ones MMIO read is not an interrupt. Drop the mapping's ownership
// without trying to write a gate mask into a potentially powered-off engine.
static void invalidWindow(Bus *b){
    b->gate.owned=0;b->ready=b->active=FALSE;
    bt_core_abandon(b->core);
    gateFailure(b);
}
static NTSTATUS enable(WDFINTERRUPT irq,WDFDEVICE dev){
    (void)irq;
    Bus *b=busOf(dev);
    lockBus(b);
    BOOLEAN ok=b->ready&&!b->poisoned&&(b->gate.owned?
        (!b->gate.muted||gateOn(&b->gate)):gateClaim(&b->gate));
    if(ok)b->active=TRUE;
    else gateFailure(b);
    unlockBus(b);
    return ok?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;
}
static NTSTATUS disable(WDFINTERRUPT irq,WDFDEVICE dev){
    (void)irq;
    Bus *b=busOf(dev);
    lockBus(b);b->active=FALSE;
    int ok=gateRestore(&b->gate);
    unlockBus(b);
    return ok?STATUS_SUCCESS:STATUS_IO_DEVICE_ERROR;
}
static BOOLEAN interrupt(WDFINTERRUPT irq,ULONG message){
    (void)message;
    Bus *b=busOf(WdfInterruptGetDevice(irq));
    lockBus(b);
    int hit=0;
    if(b->active&&b->ready&&!b->removing&&!b->poisoned&&!b->paused){
        hit=gateIrq(&b->gate);
        if(hit>0){
            ++b->irqHits;b->emptyRun=0;
            WdfWorkItemEnqueue(b->pump);
        }else if(hit==-2)invalidWindow(b);
        else if(hit<0)gateFailure(b);
        else{++b->spurious;if(++b->emptyRun>=8)gateFailure(b);}
    }
    unlockBus(b);
    return hit>0;
}
static void retryWake(WDFTIMER timer){
    Bus *b=busOf((WDFDEVICE)WdfTimerGetParentObject(timer));
    lockBus(b);
    if(!b->removing&&b->pipe.d2&&b->pipe.pending)WdfWorkItemEnqueue(b->pump);
    unlockBus(b);
}
static void pumpOnce(Bus *b){
    WDFDEVICE child=NULL;
    uint32_t serial=0;
    lockBus(b);
    if(!b->ready||b->removing||b->poisoned){unlockBus(b);return;}
    // A queued frame may require software wait/wake completion even while
    // the parent is idle. Do not touch the SE6 registers until parent D0.
    if(b->active&&!b->paused&&b->gate.muted){
        ULONG before=b->rxPackets;
        for(unsigned i=0;i<24;i++)if(!bt_core_poll_rx(b->core))break;
        uint32_t fifo=readUart(&b->hal,G_FIFO);
        if(fifo==UINT32_MAX){invalidWindow(b);unlockBus(b);return;}
        if(!(fifo&0x1ffffffu)){
            // Clear only latched RX conditions. Recheck after the W1C to cover new bytes.
            uint32_t s=readUart(&b->hal,G_SECONDARY);
            if(s==UINT32_MAX){invalidWindow(b);unlockBus(b);return;}
            if(s&G_RX_MASK)writeUart(&b->hal,G_CLEAR,s&G_RX_MASK);
            fifo=readUart(&b->hal,G_FIFO);
            if(fifo==UINT32_MAX){invalidWindow(b);unlockBus(b);return;}
            if(fifo&0x1ffffffu)(void)bt_core_poll_rx(b->core);
        }
        if(!gateOn(&b->gate)){gateFailure(b);unlockBus(b);return;}
        if(b->previousIrq==b->irqHits&&before==b->rxPackets)++b->spurious;
        b->previousIrq=b->irqHits;
        if(b->irqHits<=2||(b->irqHits&255)==0||b->pipe.d2)WdfWorkItemEnqueue(b->stats);
    }
    if(b->child&&beginWake(&b->pipe,&serial)){
        child=b->child;
        WdfObjectReference(child);
    }
    unlockBus(b);
    if(child){
        // WDF may synchronously call back for D0 or disarm. Do not hold the bus lock.
        NTSTATUS st=WdfDeviceIndicateWakeStatus(child,STATUS_SUCCESS);
        WdfObjectDereference(child);
        lockBus(b);
        b->lastSignal=st;
        if(NT_SUCCESS(st))++b->signals;
        else ++b->signalErrors;
        if(finishWake(&b->pipe,serial,NT_SUCCESS(st))&&!b->removing)
            WdfTimerStart(b->retry,WDF_REL_TIMEOUT_IN_MS(10));
        WdfWorkItemEnqueue(b->stats);
        unlockBus(b);
    }
    for(unsigned pass=0;pass<2;pass++){
        for(unsigned count=0;count<BtDepth;count++){
            WDFREQUEST request=NULL;
            NTSTATUS st;
            ULONG_PTR size=0;
            lockBus(b);
            HciRing *r=&b->rx[pass];
            HciFrame *f=frontFrame(r);
            if(!b->childD0||!b->pipe.online||!b->ready||!b->active||b->removing||b->paused||!f||
               !b->readers[pass]||!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(b->readers[pass],&request))){
                unlockBus(b);break;
            }
            PBTHX_HCI_READ_WRITE_CONTEXT reply=NULL;
            st=WdfRequestRetrieveOutputBuffer(request,RX_HEADER+f->size,(PVOID*)&reply,NULL);
            if(NT_SUCCESS(st)){
                reply->Type=(BTHX_HCI_PACKET_TYPE)f->type;reply->DataLen=f->size;
                RtlCopyMemory(reply->Data,f->data,f->size);
                size=RX_HEADER+f->size;
                ++r->first;++b->delivered;
                if(!frontFrame(&b->rx[0])&&!frontFrame(&b->rx[1]))b->pipe.pending=0;
            }
            unlockBus(b);
            WdfRequestCompleteWithInformation(request,st,size);
            if(count+1==BtDepth)WdfWorkItemEnqueue(b->pump);
        }
    }
}
static void pump(WDFWORKITEM item){
    Bus *b=busOf((WDFDEVICE)WdfWorkItemGetParentObject(item));
    lockBus(b);
    if(b->removing){unlockBus(b);return;}
    if(b->servicing){b->again=TRUE;unlockBus(b);return;}
    b->servicing=TRUE;
    unlockBus(b);
    // WdfWorkItemEnqueue can requeue a running work item. Serialize completions
    // without holding a WDF lock across either request or wake completion.
    for(unsigned pass=0;;pass++){
        pumpOnce(b);
        lockBus(b);
        BOOLEAN again=b->again&&!b->removing;
        b->again=FALSE;
        if(!again||pass==7){
            b->servicing=FALSE;
            if(again)WdfWorkItemEnqueue(b->pump);
            unlockBus(b);
            return;
        }
        unlockBus(b);
    }
}
#include "child.h"

static NTSTATUS prepareInner(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST tr){
    Bus *b=busOf(dev);
    WkResources r;
    wkLog(L"WkRetention",0);
    WK_CHECK(wkResources(raw,tr,FALSE,&r));
    WK_CHECK(wkTicket(FALSE,&b->mode));
    wkLog(L"WkMode",b->mode);
    NTSTATUS noOwner=wkModules(FALSE,NULL);
    if(b->mode==WkInspect){
        wkProof(FALSE,WkInspect); // no mapping or controller IO in inspect mode
        return STATUS_SUCCESS;
    }
    WK_CHECK(noOwner);
    if(b->mode==WkWake&&!r.wakeHint)return STATUS_NOT_SUPPORTED;
    if(b->published)return STATUS_DEVICE_BUSY; // never re-enable an old child on a rebalance
    WK_CHECK(wkIdle(dev,b->mode));
    WDF_INTERRUPT_CONFIG c;
    wkIrqConfig(&c,&r,b->mode,interrupt,enable,disable);
    // EvtDevicePrepareHardware must leave sharing at the framework default.
    WK_CHECK(WdfInterruptCreate(dev,&c,WDF_NO_OBJECT_ATTRIBUTES,&b->irq));
    for(unsigned i=0;i<BT_REG_COUNT;++i){
        if(i==BT_REG_RSC)continue; // W1 never votes on PEP-owned DRV-2
        PHYSICAL_ADDRESS pa;
        pa.QuadPart=(LONGLONG)kRegions[i].phys;
        if(i==BT_REG_SE6)pa=r.pa;
        b->hal.reg[i]=(volatile uint8_t*)MmMapIoSpaceEx(pa,kRegions[i].len,PAGE_READWRITE|PAGE_NOCACHE);
        if(!b->hal.reg[i])return STATUS_INSUFFICIENT_RESOURCES;
    }
    BtOsOps ops={
        &b->hal,os_rd32,os_wr32,os_delay_us,os_sleep_ms,os_now_us,
        os_alloc_np,os_free_np,os_map_io,os_unmap_io,os_rd_io32,os_wr_io32,
        os_file_size,os_file_read,receive
    };
    b->core=bt_core_create(&ops,kBtBdAddr);
    if(!b->core)return STATUS_INSUFFICIENT_RESOURCES;
    b->gate=(RxGate){&b->hal,readUart,writeUart,0,0,0};
    b->removing=FALSE;
    return STATUS_SUCCESS;
}
static NTSTATUS prepare(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST tr){
    NTSTATUS st=prepareInner(dev,raw,tr);
    wkLog(L"WkPrepare",st);
    return st;
}
static NTSTATUS enter(WDFDEVICE dev,WDF_POWER_DEVICE_STATE previous){
    (void)previous;
    Bus *b=busOf(dev);
    if(b->mode==WkInspect)return STATUS_SUCCESS;
    if(!b->core||b->removing||b->poisoned)return STATUS_DEVICE_NOT_READY;
    if(!b->ready){
        WK_CHECK(wkModules(FALSE,NULL));
        int rc=bt_core_start(b->core);
        wkLog(L"WkBootRc",(ULONG)rc);
        if(rc)return STATUS_DEVICE_NOT_READY;
        b->ready=TRUE;
    }
    lockBus(b);
    int retained=bt_core_retention(b->core);
    if(!retained && b->gate.owned) {
        uint32_t actual=readUart(&b->hal,G_IRQ);
        if(readUart(&b->hal,G_ENABLE)!=G_RX_MASK||
           (actual!=G_S_OUT&&actual!=0))retained=-102;
        else if(!actual && !b->gate.muted){
            b->gate.muted=1;
            if(!gateOn(&b->gate))retained=-103;
        }
    }
    if(retained) {
        b->ready=b->active=FALSE;
        b->poisoned=TRUE;
        b->gate.owned=0;
        bt_core_abandon(b->core);
        unlockBus(b);
        wkLog(L"WkRetention",retained);
        return STATUS_DEVICE_POWER_FAILURE;
    }
    b->paused=FALSE;
    if(b->active&&b->gate.owned&&b->gate.muted)WdfWorkItemEnqueue(b->pump);
    unlockBus(b);
    return STATUS_SUCCESS;
}
static NTSTATUS startChild(WDFDEVICE dev){
    Bus *b=busOf(dev);
    if(b->mode==WkInspect)return STATUS_SUCCESS;
    if(!b->ready||!b->active||b->poisoned)return STATUS_DEVICE_NOT_READY;
    NTSTATUS st=addRadio(dev);
    wkLog(L"WkPdoStatus",st);
    return st;
}
static NTSTATUS leave(WDFDEVICE dev,WDF_POWER_DEVICE_STATE target){
    Bus *b=busOf(dev);
    lockBus(b);
    b->paused=TRUE;
    if(target==WdfPowerDeviceD3Final){
        b->removing=TRUE;
        b->active=FALSE;
        if(b->gate.owned)(void)gateRestore(&b->gate);
        if(b->core&&b->ready)bt_core_stop(b->core);
        b->ready=FALSE;
    }else if(b->active&&b->gate.owned&&b->gate.muted){
        // Prevent an IRQ/idle race from leaving the wake output masked.
        if(!gateOn(&b->gate))gateFailure(b);
    }
    unlockBus(b);
    return STATUS_SUCCESS;
}
static NTSTATUS release(WDFDEVICE dev,WDFCMRESLIST tr){
    (void)tr;
    Bus *b=busOf(dev);
    lockBus(b);
    b->removing=TRUE;b->active=b->ready=FALSE;
    cancelPipe(&b->pipe);
    unlockBus(b);
    WdfTimerStop(b->retry,TRUE);
    WdfWorkItemFlush(b->pump);
    WdfWorkItemFlush(b->stats);
    record(b);
    int restored=gateRestore(&b->gate);
    wkLog(L"WkRestored",restored);
    if(b->mode==WkDesktop&&restored&&b->irqHits&&b->txOk&&b->rxPackets&&b->delivered&&
       !b->failures&&!b->poisoned&&!b->dropped&&!b->txFail)
        wkProof(FALSE,WkDesktop);
    if(b->core){bt_core_destroy(b->core);b->core=NULL;}
    for(unsigned i=0;i<BT_REG_COUNT;++i){
        if(b->hal.reg[i])MmUnmapIoSpace((PVOID)b->hal.reg[i],kRegions[i].len);
        b->hal.reg[i]=NULL;
    }
    b->irq=NULL;
    return STATUS_SUCCESS;
}
static NTSTATUS add(WDFDRIVER driver,PWDFDEVICE_INIT init){
    (void)driver;
    WDF_PNPPOWER_EVENT_CALLBACKS cb;WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware=prepare;cb.EvtDeviceReleaseHardware=release;
    cb.EvtDeviceD0Entry=enter;cb.EvtDeviceD0Exit=leave;
    cb.EvtDeviceSelfManagedIoInit=startChild;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&cb);
    WdfDeviceInitSetDeviceType(init,FILE_DEVICE_BUS_EXTENDER);
    WDF_OBJECT_ATTRIBUTES a;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,Bus);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    WDFDEVICE dev;WK_CHECK(WdfDeviceCreate(&init,&a,&dev));
    Bus *b=busOf(dev);
    WDF_OBJECT_ATTRIBUTES_INIT(&a);a.ParentObject=dev;
    WK_CHECK(WdfWaitLockCreate(&a,&b->lock));
    // Work item attributes must inherit the execution level.
    WDF_WORKITEM_CONFIG w;WDF_WORKITEM_CONFIG_INIT(&w,pump);w.AutomaticSerialization=FALSE;
    WK_CHECK(WdfWorkItemCreate(&w,&a,&b->pump));
    WDF_WORKITEM_CONFIG_INIT(&w,statsWork);w.AutomaticSerialization=FALSE;
    WK_CHECK(WdfWorkItemCreate(&w,&a,&b->stats));
    a.ExecutionLevel=WdfExecutionLevelPassive;
    WDF_TIMER_CONFIG t;WDF_TIMER_CONFIG_INIT(&t,retryWake);t.AutomaticSerialization=FALSE;
    WK_CHECK(WdfTimerCreate(&t,&a,&b->retry));
    PNP_BUS_INFORMATION info={0};
    static const GUID id={0xa40a4a87,0x89cc,0x4ce0,{0x98,0xe9,0x98,0x3a,0x18,0x42,0xb9,0xd4}};
    info.BusNumber=14;info.BusTypeGuid=id;info.LegacyBusType=PNPBus;
    WdfDeviceSetBusInformationForChildren(dev,&info);
    return STATUS_SUCCESS;
}
DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT object,PUNICODE_STRING path){
    WK_CHECK(AuxKlibInitialize());
    WDF_DRIVER_CONFIG c;WDF_DRIVER_CONFIG_INIT(&c,add);
    return WdfDriverCreate(object,path,WDF_NO_OBJECT_ATTRIBUTES,&c,WDF_NO_HANDLE);
}
