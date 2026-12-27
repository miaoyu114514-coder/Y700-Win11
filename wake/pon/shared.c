// SPDX-License-Identifier: BSD-2-Clause-Patent
// W1C is limited to inspection and a single timed desktop experiment.
// No HID, wake requests, S0-idle registration, user IOCTL, ACPI or GPIO writes.
#include "../common/w1.h"
#include "shared.h"
#define Y7_SHARED_ONLY 1
#include "provider.h"
#include "arbiter.h"
typedef struct {
    WDFWAITLOCK lock,logger;
    WDFWORKITEM stats;
    WDFTIMER timeout;
    WDFINTERRUPT irq;
    SharedIo io;
    Shared session;
    PairHw hw;
    ULONG mode;
    ULONGLONG start;
} SharedDevice;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SharedDevice,sharedOf)

static ULONG elapsed(SharedDevice *d){
    return (ULONG)((KeQueryInterruptTime()-d->start)/10000);
}
static void logInitial(PonSnapshot *s){
    wkLog(L"WkPonRaw",s->rt);wkLog(L"WkPonType",s->type);wkLog(L"WkPonHigh",s->high);
    wkLog(L"WkPonLow",s->low);wkLog(L"WkPonEnable",s->en);wkLog(L"WkPonLatch",s->latch);
    wkLog(L"WkPonGate",s->enabled);wkLog(L"WkPonPending",s->pending);
}
static void report(SharedDevice *d){
    // Copy protected state only. Never touch the registry while servicing IRQs.
    WdfWaitLockAcquire(d->logger,NULL);
    WdfWaitLockAcquire(d->lock,NULL);
    Shared q=d->session;
    PairHw h=d->hw;
    WdfWaitLockRelease(d->lock);
    wkLog(L"WkArbVersion",h.route.version);wkLog(L"WkApidCount",h.route.count);
    wkLog(L"WkPpidMatches",h.route.ppids);wkLog(L"WkIrqOwners",h.route.irqOwners);
    wkLog(L"WkEe0Count",h.route.local);wkLog(L"WkApid",h.route.apid);
    wkLog(L"WkApidMap",h.route.map);wkLog(L"WkOwner",h.route.owner);
    wkLog(L"WkDirectGate",h.directGate);wkLog(L"WkDirectPending",h.directPending);
    wkLog(L"WkRouteMatch",h.matched);wkLog(L"WkAckMask",h.ackMask);
    wkLog(L"WkAckCount",h.ackCount);wkLog(L"WkAckPolls",h.ackPolls);
    wkLog(L"WkLatchCount",h.latchCount);wkLog(L"WkLatchStatus",h.writeStatus);
    wkLog(L"WkOldBits",q.stale);wkLog(L"WkPairMask",q.mask);
    wkLog(L"WkMinusDown",q.minusDown);wkLog(L"WkMinusUp",q.minusUp);
    wkLog(L"WkPowerDown",q.powerDown);wkLog(L"WkPowerUp",q.powerUp);
    wkLog(L"WkPairSequence",q.sequence);wkLog(L"WkSameLevel",q.same);
    wkLog(L"WkEdge1Ms",q.at[0]);wkLog(L"WkEdge2Ms",q.at[1]);
    wkLog(L"WkEdge3Ms",q.at[2]);wkLog(L"WkEdge4Ms",q.at[3]);
    wkLog(L"WkPonArm",q.fail?P_IO:(q.attempted?P_OK:P_DISABLED));
    wkLog(L"WkPonHits",q.hits);wkLog(L"WkPonForeign",q.foreign);
    wkLog(L"WkPonErrors",q.fail);wkLog(L"WkPonRestored",q.restored);
    wkLog(L"WkPonRestoreErrors",q.closeErrors);wkLog(L"WkCloseTries",q.closeAttempts);
    wkLog(L"WkFinalValid",q.finalValid);wkLog(L"WkFinalType",q.final.type);
    wkLog(L"WkFinalHigh",q.final.high);wkLog(L"WkFinalLow",q.final.low);
    wkLog(L"WkFinalEnable",q.final.en);wkLog(L"WkFinalGate",q.final.enabled);
    wkLog(L"WkFinalRaw",q.final.rt);wkLog(L"WkFinalPending",q.final.pending);
    wkLog(L"WkFinalLatch",q.final.latch);wkLog(L"WkLastRt",q.lastRt);
    wkLog(L"WkLastPending",q.lastPending);wkLog(L"WkLastLatch",q.lastLatch);
    wkLog(L"WkPonWakeRequests",0);wkLog(L"WkWakeHidReports",0);
    wkLog(L"WkPonExpired",q.reason==S_TIMEOUT);wkLog(L"WkEndReason",q.reason);
    wkLog(L"WkLimitMs",S_LIMIT_MS);wkLog(L"WkElapsedMs",q.activeMs);
    wkLog(L"WkGateOwned",q.owned);wkLog(L"WkPairPassed",pairPass(&q));
    wkLog(L"WkPairArmed",q.armed);
    WdfWaitLockRelease(d->logger);
}
static void statsWorker(WDFWORKITEM item){
    report(sharedOf((WDFDEVICE)WdfWorkItemGetParentObject(item)));
}
// KMDF holds the provided passive WaitLock in all three interrupt callbacks.
static NTSTATUS onEnable(WDFINTERRUPT irq,WDFDEVICE dev){
    (void)irq;
    SharedDevice *d=sharedOf(dev);
    if(d->mode!=WkDesktop||d->session.attempted||d->session.reason)return STATUS_SUCCESS;
    d->start=KeQueryInterruptTime();
    WdfTimerStart(d->timeout,WDF_REL_TIMEOUT_IN_MS(S_LIMIT_MS));
    (void)pairStart(&d->session,&d->io);
    if(!d->session.armed)d->session.activeMs=elapsed(d);
    WdfWorkItemEnqueue(d->stats);
    // A declined experiment leaves a working but inactive diagnostic device.
    return d->session.owned&&!d->session.armed?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS;
}
static NTSTATUS onDisable(WDFINTERRUPT irq,WDFDEVICE dev){
    (void)irq;
    SharedDevice *d=sharedOf(dev);
    if(d->session.armed)d->session.activeMs=elapsed(d);
    return pairStop(&d->session,&d->io,S_D0EXIT)?STATUS_SUCCESS:STATUS_IO_DEVICE_ERROR;
}
static BOOLEAN onInterrupt(WDFINTERRUPT irq,ULONG message){
    (void)message;
    SharedDevice *d=sharedOf(WdfInterruptGetDevice(irq));
    if(!d->session.armed)return FALSE;
    int result=pairEvent(&d->session,&d->io,elapsed(d));
    if(!d->session.armed)d->session.activeMs=elapsed(d);
    if(result!=P_FOREIGN||!d->session.armed)WdfWorkItemEnqueue(d->stats);
    return result!=P_FOREIGN;
}
static void expire(WDFTIMER t){
    SharedDevice *d=sharedOf((WDFDEVICE)WdfTimerGetParentObject(t));
    WdfWaitLockAcquire(d->lock,NULL);
    if(d->session.owned){
        (void)pairStop(&d->session,&d->io,S_TIMEOUT);
        d->session.activeMs=elapsed(d);
    }
    WdfWaitLockRelease(d->lock);
    WdfWorkItemEnqueue(d->stats);
}
static NTSTATUS prepareInner(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST tr){
    SharedDevice *d=sharedOf(dev);
    WkResources r;
    wkLog(L"WkVersion",0x0104);wkLog(L"WkStep",4);wkLog(L"WkMode",0);
    wkLog(L"WkSnapshotValid",0);wkLog(L"WkInspectPassed",0);
    WK_CHECK(wkResources(raw,tr,TRUE,&r));
    wkLog(L"WkWakeHint",r.wakeHint);wkLog(L"WkStep",5);
    NTSTATUS ticket=wkTicket(TRUE,&d->mode);
    if(ticket==STATUS_OBJECT_NAME_NOT_FOUND||ticket==STATUS_OBJECT_PATH_NOT_FOUND||
       ticket==STATUS_NOT_FOUND)return STATUS_SUCCESS;
    WK_CHECK(ticket);
    if(d->mode!=WkInspect&&d->mode!=WkDesktop)return STATUS_NOT_SUPPORTED;
    wkLog(L"WkMode",d->mode);wkLog(L"WkStep",6);
    PVOID base=NULL;
    WK_CHECK(wkModules(TRUE,&base));
    wkLog(L"WkStep",7);
    WK_CHECK(openPon(&d->hw.bus,dev,base,d->mode==WkInspect));
    PonSnapshot s={0};
    PonOps io={&d->hw.bus,readPon,NULL,NULL,statePon,NULL,NULL};
    wkLog(L"WkStep",8);
    if(!ponRead(&io,&s))return STATUS_IO_DEVICE_ERROR;
    logInitial(&s);wkLog(L"WkSnapshotValid",1);
    NTSTATUS mapped=mapPonIrq(&d->hw,d->mode==WkDesktop);
    wkLog(L"WkRouteStatus",mapped);
    PonSnapshot a={0};
    int valid=NT_SUCCESS(mapped)&&pairReady(&s)&&pairSnapHw(&d->hw,&a)&&
              pairReady(&a)&&a.pending==s.pending;
    if(d->mode==WkInspect){
        disconnectPair(&d->hw);
        wkLog(L"WkStep",9);
        if(valid){
            wkLog(L"WkInspectPassed",1);
            wkProof(TRUE,WkInspect);
        }
        return STATUS_SUCCESS;
    }
    wkLog(L"WkStep",10);
    if(!valid)return STATUS_DEVICE_BUSY;
    SharedIo ops={&d->hw,pairSnapHw,pairGateHw,pairClearHw};
    d->io=ops;
    WDF_INTERRUPT_CONFIG c;
    wkIrqConfig(&c,&r,WkDesktop,onInterrupt,onEnable,onDisable);
    // EvtDevicePrepareHardware inherits sharing from the verified ACPI descriptors.
    c.WaitLock=d->lock;
    NTSTATUS created=WdfInterruptCreate(dev,&c,WDF_NO_OBJECT_ATTRIBUTES,&d->irq);
    wkLog(L"WkDesktopCreate",created);
    WK_CHECK(created);
    wkLog(L"WkStep",11);
    return STATUS_SUCCESS;
}
static NTSTATUS prepare(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST tr){
    SharedDevice *d=sharedOf(dev);
    RtlZeroMemory(&d->session,sizeof(d->session));
    RtlZeroMemory(&d->hw,sizeof(d->hw));
    d->mode=0;d->start=0;
    NTSTATUS rc=prepareInner(dev,raw,tr);
    if(d->mode==WkDesktop)wkLog(L"WkDesktopPrepare",rc);
    wkLog(L"WkPrepare",rc);report(d);
    return rc;
}
static NTSTATUS release(WDFDEVICE dev,WDFCMRESLIST tr){
    (void)tr;
    SharedDevice *d=sharedOf(dev);
    WdfTimerStop(d->timeout,TRUE);
    WdfWorkItemFlush(d->stats);
    if(d->session.owned)(void)pairStop(&d->session,&d->io,S_D0EXIT);
    report(d);
    disconnectPair(&d->hw);
    d->irq=NULL;
    return d->session.owned?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS;
}
static NTSTATUS add(WDFDRIVER driver,PWDFDEVICE_INIT init){
    (void)driver;
    WDF_PNPPOWER_EVENT_CALLBACKS cb;WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware=prepare;cb.EvtDeviceReleaseHardware=release;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&cb);
    WDF_OBJECT_ATTRIBUTES a;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,SharedDevice);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    WDFDEVICE dev;WK_CHECK(WdfDeviceCreate(&init,&a,&dev));
    WDF_OBJECT_ATTRIBUTES_INIT(&a);a.ParentObject=dev;
    WK_CHECK(WdfWaitLockCreate(&a,&sharedOf(dev)->lock));
    WK_CHECK(WdfWaitLockCreate(&a,&sharedOf(dev)->logger));
    WDF_WORKITEM_CONFIG w;WDF_WORKITEM_CONFIG_INIT(&w,statsWorker);w.AutomaticSerialization=FALSE;
    wkLog(L"WkStep",2);
    WK_CHECK(WdfWorkItemCreate(&w,&a,&sharedOf(dev)->stats));
    wkLog(L"WkStep",3);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    WDF_TIMER_CONFIG t;WDF_TIMER_CONFIG_INIT(&t,expire);t.AutomaticSerialization=FALSE;
    return WdfTimerCreate(&t,&a,&sharedOf(dev)->timeout);
}
DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT object,PUNICODE_STRING path){
    WK_CHECK(AuxKlibInitialize());
    WDF_DRIVER_CONFIG c;WDF_DRIVER_CONFIG_INIT(&c,add);
    return WdfDriverCreate(object,path,WDF_NO_OBJECT_ATTRIBUTES,&c,WDF_NO_HANDLE);
}
