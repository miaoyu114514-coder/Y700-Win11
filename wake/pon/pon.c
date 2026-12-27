// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../common/w1.h"
#include "sequence.h"
#include "provider.h"
#include <vhf.h>
#include "notify.h"
typedef struct {
    PonBus bus;
    PonSession session;
    PonOps ops;
    WDFINTERRUPT irq;
    WDFWORKITEM stats;
    WDFTIMER timeout;
    PVOID notification;
    VHFHANDLE wakeHid;
    volatile LONG sendEpoch,reportStatus,reportCount;
    ULONG mode;
    volatile LONG off,started,expired,notified,epoch,attempts,armResult;
} PonDevice;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PonDevice,ponOf)
static const GUID displayState={0x6fe69556,0x704a,0x47a0,{0x8f,0x24,0xc2,0x8d,0x93,0x6f,0xda,0x47}};

static NTSTATUS displayChanged(LPCGUID id,PVOID value,ULONG size,PVOID context){
    PonDevice *p=context;
    if(!value||size!=sizeof(ULONG)||!IsEqualGUID(id,&displayState))return STATUS_SUCCESS;
    ULONG state;
    RtlCopyMemory(&state,value,sizeof(state));
    LONG before,after;
    do{
        before=InterlockedCompareExchange(&p->off,0,0);
        after=(LONG)ponDisplay((uint32_t)before,state);
    }while(InterlockedCompareExchange(&p->off,after,before)!=before);
    if(state==0&&before!=after)InterlockedIncrement(&p->epoch);
    return STATUS_SUCCESS;
}
static void report(PonDevice *p){
    wkLog(L"WkPonArm",p->armResult);
    wkLog(L"WkPonHits",p->session.qualified);
    wkLog(L"WkPonForeign",p->session.foreign);
    wkLog(L"WkPonErrors",p->session.failed);
    wkLog(L"WkPonRestoreErrors",p->session.restoreErrors);
    wkLog(L"WkPonRestored",ponClean(&p->session));
    wkLog(L"WkPonDisplayEpoch",p->epoch);
    wkLog(L"WkPonWakeRequests",p->notified);
    wkLog(L"WkPonExpired",p->expired);
    wkLog(L"WkWakeHidStatus",p->reportStatus);
    wkLog(L"WkWakeHidReports",p->reportCount);
}
static void statsWorker(WDFWORKITEM item){
    PonDevice *p=ponOf((WDFDEVICE)WdfWorkItemGetParentObject(item));
    LONG claim=InterlockedExchange(&p->sendEpoch,0);
    if(claim&&p->wakeHid&&p->started&&!p->expired&&
       ponDeliver((uint32_t)InterlockedCompareExchange(&p->off,0,0),(uint32_t)claim)){
        UCHAR data[2]={1,1};
        HID_XFER_PACKET packet={data,sizeof(data),1};
        NTSTATUS st=VhfReadReportSubmit(p->wakeHid,&packet);
        if(NT_SUCCESS(st)){
            data[1]=0;
            st=VhfReadReportSubmit(p->wakeHid,&packet);
            if(NT_SUCCESS(st))InterlockedIncrement(&p->reportCount);
        }
        InterlockedExchange(&p->reportStatus,st);
        PoSetSystemState(ES_USER_PRESENT|ES_DISPLAY_REQUIRED);
    }
    report(p);
}
static NTSTATUS onEnable(WDFINTERRUPT irq,WDFDEVICE dev){
    (void)irq;PonDevice *p=ponOf(dev);
    if(p->expired||p->session.armed)return STATUS_SUCCESS;
    InterlockedIncrement(&p->attempts);
    p->armResult=ponArm(&p->session,&p->ops);
    WdfWorkItemEnqueue(p->stats);
    return p->armResult==P_OK?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;
}
static NTSTATUS onDisable(WDFINTERRUPT irq,WDFDEVICE dev){
    (void)irq;PonDevice *p=ponOf(dev);
    return ponClose(&p->session,&p->ops)==P_OK?STATUS_SUCCESS:STATUS_IO_DEVICE_ERROR;
}
static BOOLEAN onInterrupt(WDFINTERRUPT irq,ULONG message){
    (void)message;
    PonDevice *p=ponOf(WdfInterruptGetDevice(irq));
    int result=ponInterrupt(&p->session,&p->ops);
    if(result==P_FOREIGN)return FALSE;
    // Only real PMK8550 rising edges in a Windows display-off epoch count.
    // Neither a synthetic system-power toggle nor a periodic keep-awake request.
    if(result==P_HANDLED&&p->started&&p->mode==WkWake&&!p->expired){
        LONG prior=InterlockedCompareExchange(&p->off,0,0);
        LONG ticket=(LONG)ponClaim((uint32_t)prior);
        if(ticket&&InterlockedCompareExchange(&p->off,ticket,prior)==prior){
            InterlockedIncrement(&p->notified);
            InterlockedExchange(&p->sendEpoch,ticket);
        }
    }
    if(result==P_ERROR)InterlockedExchange(&p->expired,1);
    WdfWorkItemEnqueue(p->stats);
    return result==P_HANDLED;
}
static void expire(WDFTIMER timer){
    PonDevice *p=ponOf((WDFDEVICE)WdfTimerGetParentObject(timer));
    if(p->mode!=WkDesktop||!p->started||!p->irq)return;
    WdfInterruptAcquireLock(p->irq);
    InterlockedExchange(&p->expired,1);
    (void)ponClose(&p->session,&p->ops);
    BOOLEAN ok=p->session.qualified>0&&ponClean(&p->session)&&
               !p->session.failed&&!p->session.restoreErrors;
    WdfInterruptReleaseLock(p->irq);
    if(ok)wkProof(TRUE,WkDesktop);
    WdfWorkItemEnqueue(p->stats);
}
static NTSTATUS prepareInner(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST tr){
    PonDevice *p=ponOf(dev);
    WkResources r;
    wkLog(L"WkVersion",0x0102);
    wkLog(L"WkStep",4);
    wkLog(L"WkMode",0);
    wkLog(L"WkSnapshotValid",0);
    WK_CHECK(wkResources(raw,tr,TRUE,&r));
    wkLog(L"WkWakeHint",r.wakeHint);
    wkLog(L"WkStep",5);
    NTSTATUS ticket=wkTicket(TRUE,&p->mode);
    // No ticket: enumerate and stay inert. No SPMI target or interrupt connection.
    if(ticket==STATUS_OBJECT_NAME_NOT_FOUND||ticket==STATUS_OBJECT_PATH_NOT_FOUND||
       ticket==STATUS_NOT_FOUND)return STATUS_SUCCESS;
    WK_CHECK(ticket);
    wkLog(L"WkMode",p->mode);
    wkLog(L"WkStep",6);
    PVOID base=NULL;
    WK_CHECK(wkModules(TRUE,&base));
    if(p->mode==WkWake&&!r.wakeHint)return STATUS_NOT_SUPPORTED;
    wkLog(L"WkStep",7);
    WK_CHECK(openPon(&p->bus,dev,base,p->mode==WkInspect));
    wkLog(L"WkStep",8);
    PonOps ops={&p->bus,readPon,configPon,commandPon,statePon,gatePon,ackPon};
    p->ops=ops;
    PonSnapshot s={0};
    if(!ponRead(&p->ops,&s))return STATUS_IO_DEVICE_ERROR;
    wkLog(L"WkPonType",s.type);wkLog(L"WkPonHigh",s.high);wkLog(L"WkPonLow",s.low);
    wkLog(L"WkPonEnable",s.en);wkLog(L"WkPonGate",s.enabled);
    wkLog(L"WkPonPending",s.pending);wkLog(L"WkPonLatch",s.latch);wkLog(L"WkPonRaw",s.rt);
    wkLog(L"WkSnapshotValid",1);
    if(p->mode==WkInspect){
        // Release the referenced interface immediately. No timer, interrupt or
        // HID collection can be created by this path.
        releasePon(&p->bus);
        wkLog(L"WkStep",9);
        if(!s.enabled&&!s.en&&!s.pending&&!(s.rt&P_BIT))wkProof(TRUE,WkInspect);
        return STATUS_SUCCESS;
    }
    wkLog(L"WkStep",10);
    if(s.enabled||s.pending||s.en||(s.rt&P_BIT))return STATUS_DEVICE_BUSY;
    WK_CHECK(wkIdle(dev,p->mode));
    WDF_INTERRUPT_CONFIG c;
    wkIrqConfig(&c,&r,p->mode,onInterrupt,onEnable,onDisable);
    // EvtDevicePrepareHardware must leave sharing at the framework default.
    WK_CHECK(WdfInterruptCreate(dev,&c,WDF_NO_OBJECT_ATTRIBUTES,&p->irq));
    if(p->mode==WkWake){
        VHF_CONFIG hid;
        VHF_CONFIG_INIT(&hid,WdfDeviceWdmGetDeviceObject(dev),sizeof(ponDescriptor),(PUCHAR)ponDescriptor);
        hid.VendorID=0x1209;hid.ProductID=0x7014;hid.VersionNumber=1;
        WK_CHECK(VhfCreate(&hid,&p->wakeHid));
        WK_CHECK(VhfStart(p->wakeHid));
        WK_CHECK(PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(dev),
                       &displayState,displayChanged,p,&p->notification));
    }
    return STATUS_SUCCESS;
}
static NTSTATUS prepare(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST tr){
    PonDevice *p=ponOf(dev);
    RtlZeroMemory(&p->session,sizeof(p->session));
    p->mode=p->off=p->expired=p->epoch=p->notified=p->attempts=0;
    p->sendEpoch=p->reportStatus=p->reportCount=0;
    p->armResult=P_DISABLED;
    NTSTATUS rc=prepareInner(dev,raw,tr);
    wkLog(L"WkPrepare",rc);report(p);
    return rc;
}
static NTSTATUS enter(WDFDEVICE dev,WDF_POWER_DEVICE_STATE previous){
    (void)previous;
    PonDevice *p=ponOf(dev);
    InterlockedExchange(&p->started,1);
    if(p->mode==WkDesktop&&!p->expired)WdfTimerStart(p->timeout,WDF_REL_TIMEOUT_IN_MS(15000));
    return STATUS_SUCCESS;
}
static NTSTATUS leave(WDFDEVICE dev,WDF_POWER_DEVICE_STATE target){
    (void)target;
    PonDevice *p=ponOf(dev);
    InterlockedExchange(&p->started,0);
    WdfTimerStop(p->timeout,TRUE);
    return STATUS_SUCCESS;
}
static NTSTATUS release(WDFDEVICE dev,WDFCMRESLIST tr){
    (void)tr;
    PonDevice *p=ponOf(dev);
    InterlockedExchange(&p->started,0);
    WdfTimerStop(p->timeout,TRUE);
    if(p->notification){PoUnregisterPowerSettingCallback(p->notification);p->notification=NULL;}
    WdfWorkItemFlush(p->stats);
    if(p->wakeHid){VhfDelete(p->wakeHid,TRUE);p->wakeHid=NULL;}
    for(int i=0;i<2&&!ponClean(&p->session);++i)(void)ponClose(&p->session,&p->ops);
    report(p);
    releasePon(&p->bus);
    p->irq=NULL; // PrepareHardware-created interrupt is released by the framework.
    return ponClean(&p->session)?STATUS_SUCCESS:STATUS_IO_DEVICE_ERROR;
}
static NTSTATUS add(WDFDRIVER driver,PWDFDEVICE_INIT init){
    (void)driver;
    WDF_PNPPOWER_EVENT_CALLBACKS cb;WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware=prepare;cb.EvtDeviceReleaseHardware=release;
    cb.EvtDeviceD0Entry=enter;cb.EvtDeviceD0Exit=leave;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&cb);
    WDF_OBJECT_ATTRIBUTES a;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,PonDevice);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    WDFDEVICE dev;WK_CHECK(WdfDeviceCreate(&init,&a,&dev));
    // A KMDF work item is always passive. ExecutionLevel must remain inherited.
    WDF_OBJECT_ATTRIBUTES_INIT(&a);a.ParentObject=dev;
    WDF_WORKITEM_CONFIG w;WDF_WORKITEM_CONFIG_INIT(&w,statsWorker);w.AutomaticSerialization=FALSE;
    wkLog(L"WkStep",2);
    WK_CHECK(WdfWorkItemCreate(&w,&a,&ponOf(dev)->stats));
    wkLog(L"WkStep",3);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    WDF_TIMER_CONFIG t;WDF_TIMER_CONFIG_INIT(&t,expire);t.AutomaticSerialization=FALSE;
    return WdfTimerCreate(&t,&a,&ponOf(dev)->timeout);
}
DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT object,PUNICODE_STRING path){
    WK_CHECK(AuxKlibInitialize());
    WDF_DRIVER_CONFIG c;WDF_DRIVER_CONFIG_INIT(&c,add);
    return WdfDriverCreate(object,path,WDF_NO_OBJECT_ATTRIBUTES,&c,WDF_NO_HANDLE);
}
