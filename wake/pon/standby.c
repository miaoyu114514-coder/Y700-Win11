// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y7WK0002, W2. No writes to the PMIC configuration, GPIOs, power policy,
// long-press reset, ACPI, or the old HID buttons device.
#define Y7_PON_W2 1
#define Y7_SHARED_ONLY 1
#include "../common/w1.h"
#include "standby.h"
#include "provider.h"
#include "arbiter.h"
#include <vhf.h>
#define W2_VERSION 0x0201u
enum { ProbeInitial,ProbeWait,ProbeRequest,ProbeReturned,ProbeComplete,ProbeFailed };
typedef struct {
    ULONG enabled,entered,ready,enterCount,exitCount,enableCount,disableCount;
    ULONG idleArms,idleDisarms,triggers,deviceArmed,previous,target,armAt,triggerAt,entryAt,exitAt;
    ULONG probe,proof,held,refCount,releaseCount,requestAt,refError,refStatus;
    ULONG requests,delivered,skipped,hidOk,hidDown,hidUp,sentAt,irqAt;
} PowerLog;
typedef struct {
    WDFWAITLOCK lock,workerLock;
    WDFWORKITEM work;
    WDFTIMER timer;
    WDFINTERRUPT irq;
    PVOID notification;
    VHFHANDLE hid;
    ULONG mode;
    PairHw hw;
    SharedIo io;
    Standby w;
    PowerLog log;
    volatile LONG running,closing,phase,display,seenBright,offCount,onCount,claim;
    volatile LONG offAt,onAt;
} W2;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(W2,deviceOf)
static const GUID consoleState={0x6fe69556,0x704a,0x47a0,{0x8f,0x24,0xc2,0x8d,0x93,0x6f,0xda,0x47}};
static ULONG msec(void){return (ULONG)(KeQueryInterruptTime()/10000);}
static LONG loadWord(volatile LONG *p){return InterlockedCompareExchange(p,0,0);}
static ULONG phase(W2 *d){return (ULONG)loadWord(&d->phase);}
static void schedule(W2 *d){
    if(loadWord(&d->running)&&!loadWord(&d->closing))WdfWorkItemEnqueue(d->work);
}
static NTSTATUS displayChanged(LPCGUID guid,PVOID buffer,ULONG size,PVOID context){
    W2 *d=context;
    if(!guid||!buffer||size!=sizeof(ULONG)||!IsEqualGUID(guid,&consoleState)||loadWord(&d->closing))
        return STATUS_SUCCESS;
    ULONG val;
    RtlCopyMemory(&val,buffer,sizeof(val));
    if(val>2)return STATUS_SUCCESS;
    LONG last=InterlockedExchange(&d->display,(LONG)val);
    if(val)InterlockedExchange(&d->seenBright,1);
    if(!loadWord(&d->seenBright))return STATUS_SUCCESS;
    LONG old,next;
    do{
        old=(LONG)phase(d);next=(LONG)ponDisplay((uint32_t)old,val);
    }while(InterlockedCompareExchange(&d->phase,next,old)!=old);
    if(old!=next){
        if(!val){
            InterlockedIncrement(&d->offCount);
            InterlockedExchange(&d->offAt,(LONG)msec());
        }else{
            InterlockedIncrement(&d->onCount);
            InterlockedExchange(&d->onAt,(LONG)msec());
        }
    }
    if(old!=next||last!=(LONG)val)schedule(d);
    return STATUS_SUCCESS;
}
// Log only outside the interrupt lock. Uptime timestamps use the low 32 bits
// of interrupt time in ms. End markers permit detection of a torn snapshot.
static void logDword(WDFKEY key,PCWSTR name,ULONG value){
    UNICODE_STRING n;
    RtlInitUnicodeString(&n,name);
    (void)WdfRegistryAssignULong(key,&n,value);
}
static void report(W2 *d){
    WdfWaitLockAcquire(d->lock,NULL);
    PowerLog x=d->log;Standby w=d->w;PairHw h=d->hw;
    WdfWaitLockRelease(d->lock);
    Shared p=w.pair;
    ULONG tick=msec();
    WDFKEY key;
    if(!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(),KEY_SET_VALUE,
                                                      WDF_NO_OBJECT_ATTRIBUTES,&key)))return;
#define LOG(n,v) logDword(key,L"W2" L##n,(ULONG)(v))
    LOG("Begin",tick);
    LOG("Console",loadWord(&d->display));LOG("BrightSeen",loadWord(&d->seenBright));
    LOG("Phase",phase(d));LOG("Offs",loadWord(&d->offCount));LOG("Ons",loadWord(&d->onCount));
    LOG("OffMs",loadWord(&d->offAt));LOG("OnMs",loadWord(&d->onAt));
    LOG("D0",x.entered);LOG("Ready",x.ready);LOG("Enabled",x.enabled);
    LOG("Entries",x.enterCount);LOG("Exits",x.exitCount);LOG("Prev",x.previous);LOG("Target",x.target);
    LOG("Enables",x.enableCount);LOG("Disables",x.disableCount);
    LOG("IdleArms",x.idleArms);LOG("IdleDisarms",x.idleDisarms);LOG("Triggers",x.triggers);
    LOG("IdleArmed",x.deviceArmed);LOG("ArmS0Ms",x.armAt);LOG("TriggerMs",x.triggerAt);
    LOG("EntryMs",x.entryAt);LOG("ExitMs",x.exitAt);
    LOG("Probe",x.probe);LOG("Proof",x.proof);
    LOG("RefHeld",x.held);LOG("Refs",x.refCount);LOG("Unrefs",x.releaseCount);
    LOG("RefError",x.refError);LOG("RefStatus",x.refStatus);LOG("RefMs",x.requestAt);
    LOG("VhfPresent",d->hid!=NULL);LOG("Claimed",x.requests);LOG("Signals",x.delivered);
    LOG("Skipped",x.skipped);LOG("Reports",x.hidOk);LOG("HidDown",x.hidDown);LOG("HidUp",x.hidUp);
    LOG("SentMs",x.sentAt);LOG("IrqMs",x.irqAt);
    LOG("Arbiter",h.route.version);LOG("Apid",h.route.apid);LOG("Map",h.route.map);
    LOG("Owner",h.route.owner);LOG("Routes",h.route.ppids);LOG("Matched",h.matched);
    LOG("GateRead",h.directGate);LOG("PendingRead",h.directPending);LOG("AckCount",h.ackCount);
    LOG("AckMask",h.ackMask);LOG("AckPolls",h.ackPolls);LOG("LatchClears",h.latchCount);
    LOG("WriteStatus",h.writeStatus);LOG("Writable",h.writable);LOG("GateOwned",p.owned);
    LOG("Armed",p.armed);LOG("Epoch",w.epoch);LOG("Attempts",w.attempts);
    LOG("Opened",w.successful);LOG("GateMs",w.armMs);LOG("AckMs",w.ackMs);LOG("ClosedMs",w.closeMs);
    LOG("Stale",p.stale);LOG("Irqs",w.irqCount);LOG("Foreign",w.unknown);
    LOG("PowerHigh",w.pressed);LOG("PowerReleased",w.released);LOG("Volume",w.volume);
    LOG("Discarded",w.discarded);LOG("LastRt",p.lastRt);LOG("LastPending",p.lastPending);
    LOG("LastLatch",p.lastLatch);LOG("Restored",p.restored);LOG("CloseErrors",p.closeErrors);
    LOG("EndReason",p.reason);LOG("FinalValid",p.finalValid);LOG("FinalGate",p.final.enabled);
    LOG("FinalEnable",p.final.en);LOG("FinalPending",p.final.pending);LOG("FinalLatch",p.final.latch);
    LOG("Errors",w.failures);LOG("Blocked",w.blocked);LOG("LastError",w.lastError);
    LOG("End",tick);
#undef LOG
    WdfRegistryClose(key);
}


// No Power Down, Sleep, synthetic keyboard, forced display mode or long-lived
// execution request. Every press must be backed by a newly acknowledged IRQ.
static void notifyUser(W2 *d){
    ULONG request=(ULONG)InterlockedExchange(&d->claim,0);
    if(!request)return;
    if(!d->hid||d->mode!=WkWake||loadWord(&d->closing)||!ponDeliver(phase(d),request)){
        ++d->log.skipped;
        return;
    }
    UCHAR bytes[2]={1,1};
    HID_XFER_PACKET packet={bytes,sizeof(bytes),1};
    d->log.sentAt=msec();
    NTSTATUS a=VhfReadReportSubmit(d->hid,&packet),b=STATUS_NOT_FOUND;
    if(NT_SUCCESS(a)){
        bytes[1]=0;
        b=VhfReadReportSubmit(d->hid,&packet);
        if(NT_SUCCESS(b))++d->log.hidOk;
    }
    d->log.hidDown=a;d->log.hidUp=b;
    if(ponDeliver(phase(d),request)&&!loadWord(&d->closing))
        PoSetSystemState(ES_USER_PRESENT|ES_DISPLAY_REQUIRED);
    ++d->log.delivered;
}
// A StopIdle(FALSE) request is made only for an actual console transition
// or the read-only D3 -> D0 -> D3 desktop check. Never block a power callback.
// The worker lock serializes worker invocations and balances each reference.
static int needsD0(W2 *d){
    if(d->mode==WkDesktop)return d->log.probe==ProbeRequest;
    return d->mode==WkWake&&standbyNeeds(&d->w,phase(d));
}
static void reconcile(W2 *d,WDFDEVICE dev){
    PowerLog *x=&d->log;
    WdfWaitLockAcquire(d->lock,NULL);
    int get=!x->held&&needsD0(d)&&!x->refError;
    WdfWaitLockRelease(d->lock);
    if(get&&!loadWord(&d->closing)){
        x->requestAt=msec();
        NTSTATUS st=WdfDeviceStopIdle(dev,FALSE);
        x->refStatus=st;
        if(NT_SUCCESS(st)){
            x->held=1;++x->refCount;
        }else x->refError=st;
    }
    BOOLEAN drop=FALSE;
    WdfWaitLockAcquire(d->lock,NULL);
    if(x->held){
        if(!needsD0(d)||loadWord(&d->closing))drop=TRUE;
        else if(x->ready&&x->entered&&x->enabled){
            drop=TRUE;
            if(d->mode==WkDesktop){
                PonSnapshot check={0};
                x->probe=(x->enterCount>=2 && x->previous==WdfPowerDeviceD3 &&
                          !d->hw.writable && loadWord(&d->display)>0 && !loadWord(&d->offCount) &&
                          pairSnapHw(&d->hw,&check)&&pairReady(&check))?ProbeReturned:ProbeFailed;
            }else if(d->mode==WkWake){
                ULONG p=phase(d);
                if((p&3u)!=1 || (loadWord(&d->seenBright)&&!loadWord(&d->display)))
                    (void)standbyApply(&d->w,&d->io,p,msec());
                if(d->w.pair.owned&&phase(d)!=p)
                    (void)standbyClose(&d->w,&d->io,W2_OTHER_EPOCH,msec());
            }
        }else if((ULONG)(msec()-x->requestAt)>=3000){
            drop=TRUE;x->refError=STATUS_IO_TIMEOUT;
            if(d->mode==WkDesktop)x->probe=ProbeFailed;
        }
        if(drop){x->held=0;++x->releaseCount;}
    }
    WdfWaitLockRelease(d->lock);
    if(drop){
        WdfTimerStop(d->timer,FALSE);
        WdfDeviceResumeIdle(dev);
    }else if(get&&x->held)WdfTimerStart(d->timer,WDF_REL_TIMEOUT_IN_MS(3100));
}
static void worker(WDFWORKITEM item){
    WDFDEVICE dev=(WDFDEVICE)WdfWorkItemGetParentObject(item);
    W2 *d=deviceOf(dev);
    WdfWaitLockAcquire(d->workerLock,NULL);
    if(!loadWord(&d->closing)){
        notifyUser(d);
        reconcile(d,dev);
        WdfWaitLockAcquire(d->lock,NULL);
        BOOLEAN proof=d->mode==WkDesktop&&d->log.probe==ProbeComplete&&!d->log.proof&&
              !d->log.held&&!d->log.refError&&d->log.enableCount&&d->log.enabled&&
              d->log.idleArms>=2&&!d->hw.ackCount&&!d->hw.gateAttempted&&!d->w.attempts&&
              !loadWord(&d->offCount)&&loadWord(&d->display)>0;
        if(proof)d->log.proof=1;
        WdfWaitLockRelease(d->lock);
        if(proof)wkProof(TRUE,WkDesktop);
        report(d);
    }
    WdfWaitLockRelease(d->workerLock);
}
static void timerTick(WDFTIMER timer){
    W2 *d=deviceOf((WDFDEVICE)WdfTimerGetParentObject(timer));
    if(loadWord(&d->closing))return;
    WdfWaitLockAcquire(d->lock,NULL);
    if(d->mode==WkDesktop&&d->log.probe==ProbeWait)
        d->log.probe=(loadWord(&d->display)>0&&!loadWord(&d->offCount))?ProbeRequest:ProbeFailed;
    WdfWaitLockRelease(d->lock);
    schedule(d);
}
// All three interrupt callbacks run under the same passive wait lock.
static NTSTATUS enableIrq(WDFINTERRUPT irq,WDFDEVICE dev){
    (void)irq;W2 *d=deviceOf(dev);
    d->log.enabled=1;++d->log.enableCount;
    return STATUS_SUCCESS;
}
static NTSTATUS disableIrq(WDFINTERRUPT irq,WDFDEVICE dev){
    (void)irq;W2 *d=deviceOf(dev);
    d->log.enabled=0;++d->log.disableCount;
    return standbyClose(&d->w,&d->io,W2_TEARDOWN,msec())?STATUS_SUCCESS:STATUS_IO_DEVICE_ERROR;
}
static BOOLEAN handleIrq(WDFINTERRUPT irq,ULONG message){
    (void)message;
    W2 *d=deviceOf(WdfInterruptGetDevice(irq));
    if(d->mode!=WkWake||!d->w.pair.armed||!d->log.enabled)return FALSE;
    ULONG p=phase(d);
    d->log.irqAt=msec();
    int r=standbyIrq(&d->w,&d->io,p,d->log.irqAt,(ULONG)(KeQueryInterruptTime()/10));
    if(r==W2_SIGNAL){
        LONG req=(LONG)ponClaim(p);
        if(req&&!loadWord(&d->closing)&&
           InterlockedCompareExchange(&d->phase,req,(LONG)p)==(LONG)p){
            ++d->log.requests;
            InterlockedExchange(&d->claim,req);
        }else ++d->w.discarded;
    }
    if(r!=W2_IGNORE||d->w.blocked)schedule(d);
    return r!=W2_IGNORE;
}

static NTSTATUS armS0(WDFDEVICE dev){
    W2 *d=deviceOf(dev);
    WdfWaitLockAcquire(d->lock,NULL);
    d->log.deviceArmed=1;++d->log.idleArms;d->log.armAt=msec();
    WdfWaitLockRelease(d->lock);
    return STATUS_SUCCESS;
}
static void disarmS0(WDFDEVICE dev){
    W2 *d=deviceOf(dev);
    WdfWaitLockAcquire(d->lock,NULL);
    d->log.deviceArmed=0;++d->log.idleDisarms;
    WdfWaitLockRelease(d->lock);
}
static void triggered(WDFDEVICE dev){
    W2 *d=deviceOf(dev);
    WdfWaitLockAcquire(d->lock,NULL);
    ++d->log.triggers;d->log.triggerAt=msec();
    WdfWaitLockRelease(d->lock);
    schedule(d);
}
static NTSTATUS enterD0(WDFDEVICE dev,WDF_POWER_DEVICE_STATE old){
    W2 *d=deviceOf(dev);
    WdfWaitLockAcquire(d->lock,NULL);
    d->log.entered=1;++d->log.enterCount;d->log.previous=old;d->log.entryAt=msec();
    WdfWaitLockRelease(d->lock);
    return STATUS_SUCCESS;
}
static NTSTATUS afterEnter(WDFDEVICE dev,WDF_POWER_DEVICE_STATE old){
    (void)old;
    W2 *d=deviceOf(dev);
    if(!d->irq)return STATUS_SUCCESS;
    WdfWaitLockAcquire(d->lock,NULL);
    d->log.ready=1;
    WdfWaitLockRelease(d->lock);
    InterlockedExchange(&d->running,1);
    schedule(d);
    return STATUS_SUCCESS;
}
static NTSTATUS beforeLeave(WDFDEVICE dev,WDF_POWER_DEVICE_STATE target){
    W2 *d=deviceOf(dev);
    WdfWaitLockAcquire(d->lock,NULL);
    d->log.ready=0;
    if(target!=WdfPowerDeviceD3||!d->log.deviceArmed)
        (void)standbyClose(&d->w,&d->io,W2_TEARDOWN,msec());
    WdfWaitLockRelease(d->lock);
    return STATUS_SUCCESS;
}
static NTSTATUS leaveD0(WDFDEVICE dev,WDF_POWER_DEVICE_STATE target){
    W2 *d=deviceOf(dev);PowerLog *x=&d->log;
    WdfWaitLockAcquire(d->lock,NULL);
    x->entered=0;x->target=target;x->exitAt=msec();++x->exitCount;
    if(d->mode==WkDesktop&&target==WdfPowerDeviceD3&&x->deviceArmed&&x->enabled){
        if(x->probe==ProbeInitial){
            x->probe=ProbeWait;
            WdfTimerStart(d->timer,WDF_REL_TIMEOUT_IN_MS(300));
        }else if(x->probe==ProbeReturned)x->probe=ProbeComplete;
    }
    WdfWaitLockRelease(d->lock);
    schedule(d);
    return STATUS_SUCCESS;
}
static void baseline(PonSnapshot *s){
    wkLog(L"WkPonRaw",s->rt);wkLog(L"WkPonType",s->type);wkLog(L"WkPonHigh",s->high);
    wkLog(L"WkPonLow",s->low);wkLog(L"WkPonEnable",s->en);wkLog(L"WkPonLatch",s->latch);
    wkLog(L"WkPonGate",s->enabled);wkLog(L"WkPonPending",s->pending);
}
static NTSTATUS prepareInner(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST tr){
    W2 *d=deviceOf(dev);
    WkResources r;
    wkLog(L"WkVersion",W2_VERSION);wkLog(L"WkMode",0);wkLog(L"WkStep",4);
    wkLog(L"WkSnapshotValid",0);wkLog(L"WkInspectPassed",0);
    WK_CHECK(wkResources(raw,tr,TRUE,&r));
    wkLog(L"WkWakeHint",r.wakeHint);wkLog(L"WkStep",5);
    NTSTATUS st=wkTicket(TRUE,&d->mode);
    if(st==STATUS_OBJECT_NAME_NOT_FOUND||st==STATUS_OBJECT_PATH_NOT_FOUND||
       st==STATUS_NOT_FOUND)return STATUS_SUCCESS;
    WK_CHECK(st);
    wkLog(L"WkMode",d->mode);
    if(!(r.translatedIrq->Flags&CM_RESOURCE_INTERRUPT_WAKE_HINT)||
       !(r.rawIrq->Flags&CM_RESOURCE_INTERRUPT_WAKE_HINT)||
       r.translatedIrq->ShareDisposition!=CmResourceShareShared)return STATUS_NOT_SUPPORTED;
    wkLog(L"WkStep",6);
    PVOID base=NULL;
    WK_CHECK(wkModules(TRUE,&base));
    wkLog(L"WkStep",7);
    WK_CHECK(openPon(&d->hw.bus,dev,base,d->mode!=WkWake));
    wkLog(L"WkStep",8);
    WK_CHECK(mapPonIrq(&d->hw,d->mode==WkWake));
    PonSnapshot s={0};
    if(!pairSnapHw(&d->hw,&s))return STATUS_IO_DEVICE_ERROR;
    baseline(&s);wkLog(L"WkSnapshotValid",1);
    PonRoute *rte=&d->hw.route;
    BOOLEAN valid=pairReady(&s)&&rte->version==0x70020000&&rte->count==896&&
                     rte->ppids==1&&rte->apid==581&&rte->map==0x01001300;
    if(d->mode==WkInspect){
        disconnectPair(&d->hw);
        if(valid){wkProof(TRUE,WkInspect);wkLog(L"WkInspectPassed",1);}
        wkLog(L"WkStep",9);
        return STATUS_SUCCESS;
    }
    if(!valid)return STATUS_DEVICE_BUSY;
    SharedIo io={&d->hw,pairSnapHw,pairGateHw,pairClearHw};
    d->io=io;
    wkLog(L"WkStep",10);
    // Only S0 idle wake. This is not an S3, hibernation or power-off source.
    st=wkIdle(dev,WkWake);
    wkLog(L"W2IdleStatus",st);
    if(st==STATUS_POWER_STATE_INVALID){
        disconnectPair(&d->hw);d->mode=0;wkLog(L"WkMode",0);
        return STATUS_SUCCESS;
    }
    WK_CHECK(st);
    wkLog(L"WkStep",11);
    WDF_INTERRUPT_CONFIG c;
    wkIrqConfig(&c,&r,WkWake,handleIrq,enableIrq,disableIrq);
    c.WaitLock=d->lock;
    st=WdfInterruptCreate(dev,&c,WDF_NO_OBJECT_ATTRIBUTES,&d->irq);
    wkLog(L"W2Create",st);
    WK_CHECK(st);
    wkLog(L"WkStep",12);
    VHF_CONFIG cfg;
    VHF_CONFIG_INIT(&cfg,WdfDeviceWdmGetDeviceObject(dev),sizeof(ponDescriptor),(PUCHAR)ponDescriptor);
    cfg.VendorID=0x1209;cfg.ProductID=0x7014;cfg.VersionNumber=2;
    st=VhfCreate(&cfg,&d->hid);
    wkLog(L"W2VhfCreate",st);WK_CHECK(st);
    st=VhfStart(d->hid);
    wkLog(L"W2VhfStart",st);WK_CHECK(st);
    wkLog(L"WkStep",13);
    WK_CHECK(PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(dev),&consoleState,
                                            displayChanged,d,&d->notification));
    wkLog(L"WkStep",14);
    return STATUS_SUCCESS;
}
static NTSTATUS prepare(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST tr){
    W2 *d=deviceOf(dev);
    RtlZeroMemory(&d->hw,sizeof(d->hw));
    RtlZeroMemory(&d->w,sizeof(d->w));
    RtlZeroMemory(&d->log,sizeof(d->log));
    d->mode=0;d->phase=0;d->display=-1;d->seenBright=d->claim=d->running=d->closing=0;
    d->offCount=d->onCount=d->offAt=d->onAt=0;
    NTSTATUS st=prepareInner(dev,raw,tr);
    wkLog(L"WkPrepare",st);
    if(d->mode){wkLog(L"W2LastTicket",d->mode);wkLog(L"W2LastPrepare",st);}
    report(d);
    return st;
}
static NTSTATUS release(WDFDEVICE dev,WDFCMRESLIST tr){
    (void)tr;W2 *d=deviceOf(dev);
    InterlockedExchange(&d->closing,1);InterlockedExchange(&d->running,0);
    if(d->notification){PoUnregisterPowerSettingCallback(d->notification);d->notification=NULL;}
    WdfTimerStop(d->timer,TRUE);
    WdfWorkItemFlush(d->work);
    WdfTimerStop(d->timer,TRUE);
    if(d->log.held){
        WdfDeviceResumeIdle(dev);d->log.held=0;++d->log.releaseCount;
    }
    (void)standbyClose(&d->w,&d->io,W2_TEARDOWN,msec());
    if(d->hid){VhfDelete(d->hid,TRUE);d->hid=NULL;}
    disconnectPair(&d->hw);
    report(d);d->irq=NULL;
    return d->w.pair.owned?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS;
}
static NTSTATUS add(WDFDRIVER driver,PWDFDEVICE_INIT init){
    (void)driver;
    WDF_PNPPOWER_EVENT_CALLBACKS cb;WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware=prepare;cb.EvtDeviceReleaseHardware=release;
    cb.EvtDeviceD0Entry=enterD0;cb.EvtDeviceD0EntryPostInterruptsEnabled=afterEnter;
    cb.EvtDeviceD0ExitPreInterruptsDisabled=beforeLeave;cb.EvtDeviceD0Exit=leaveD0;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&cb);
    WDF_POWER_POLICY_EVENT_CALLBACKS policy;
    WDF_POWER_POLICY_EVENT_CALLBACKS_INIT(&policy);
    policy.EvtDeviceArmWakeFromS0=armS0;policy.EvtDeviceDisarmWakeFromS0=disarmS0;
    policy.EvtDeviceWakeFromS0Triggered=triggered;
    WdfDeviceInitSetPowerPolicyEventCallbacks(init,&policy);
    WDF_OBJECT_ATTRIBUTES a;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,W2);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    WDFDEVICE dev;WK_CHECK(WdfDeviceCreate(&init,&a,&dev));
    WDF_OBJECT_ATTRIBUTES_INIT(&a);a.ParentObject=dev;
    WK_CHECK(WdfWaitLockCreate(&a,&deviceOf(dev)->lock));
    WK_CHECK(WdfWaitLockCreate(&a,&deviceOf(dev)->workerLock));
    WDF_WORKITEM_CONFIG w;WDF_WORKITEM_CONFIG_INIT(&w,worker);w.AutomaticSerialization=FALSE;
    wkLog(L"WkStep",2);
    WK_CHECK(WdfWorkItemCreate(&w,&a,&deviceOf(dev)->work));
    wkLog(L"WkStep",3);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    WDF_TIMER_CONFIG t;WDF_TIMER_CONFIG_INIT(&t,timerTick);t.AutomaticSerialization=FALSE;
    return WdfTimerCreate(&t,&a,&deviceOf(dev)->timer);
}
DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT object,PUNICODE_STRING path){
    WK_CHECK(AuxKlibInitialize());
    WDF_DRIVER_CONFIG c;WDF_DRIVER_CONFIG_INIT(&c,add);
    return WdfDriverCreate(object,path,WDF_NO_OBJECT_ATTRIBUTES,&c,WDF_NO_HANDLE);
}
