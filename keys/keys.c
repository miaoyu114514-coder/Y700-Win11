// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <ntddk.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".wdfctx"
#include <wdf.h>
#include <vhf.h>
#include "buttons.h"
#ifdef Y700_WAKE_GUARD
#include "screen_guard.h"
#endif
#define CHECK(x) do{NTSTATUS st_=(x);if(!NT_SUCCESS(st_))return st_;}while(0)
static NTSTATUS put(PCWSTR field,ULONG value,BOOLEAN flush){
    WDFKEY k;UNICODE_STRING n;RtlInitUnicodeString(&n,field);
    CHECK(WdfDriverOpenParametersRegistryKey(WdfGetDriver(),KEY_SET_VALUE|KEY_QUERY_VALUE,WDF_NO_OBJECT_ATTRIBUTES,&k));
    NTSTATUS rc=WdfRegistryAssignULong(k,&n,value);
    if(flush&&NT_SUCCESS(rc))rc=ZwFlushKey(WdfRegistryWdmGetHandle(k));
    WdfRegistryClose(k);return rc;
}
static void logValue(PCWSTR field,ULONG value){(void)put(field,value,FALSE);}
static ULONG get(WDFKEY key,PCWSTR field,ULONG fallback){
    UNICODE_STRING n;RtlInitUnicodeString(&n,field);
    ULONG value=0;return NT_SUCCESS(WdfRegistryQueryULong(key,&n,&value))?value:fallback;
}
#include "bus.h"
#include "lampclient.h"
static UCHAR descriptor[]={
    // Consumer Control. Volume Increment, Volume Decrement.
    0x05,0x0c,0x09,0x01,0xa1,0x01,0x85,0x01,0x15,0x00,0x25,0x01,
    0x09,0xe9,0x09,0xea,0x75,0x01,0x95,0x02,0x81,0x02,
    0x75,0x06,0x95,0x01,0x81,0x03,0xc0,
    // Power is handled by the brightness driver. Never request S0 idle.
};
typedef struct {
    VHFHANDLE hid;
    WDFTIMER timer;
    WDFKEY gate;
    volatile LONG running;
    Bus bus;
    Filter filter;
    ULONG toggles;
    ULONG mode,samples,failures,reports,seen,pressed,press[3],release[3];
    ULONG nextCheck,nextLog,started;
    BOOLEAN blocked,daily,arming;
    UCHAR pon,gpio,volume,power;
#ifdef Y700_WAKE_GUARD
    PVOID displayCallback;
    volatile LONG displayState;
    uint32_t sampledState;
#endif
} Keys;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Keys,keysOf)
#ifdef Y700_WAKE_GUARD
static const GUID screenGuid={0x6fe69556,0x704a,0x47a0,{0x8f,0x24,0xc2,0x8d,0x93,0x6f,0xda,0x47}};
static NTSTATUS screenChange(LPCGUID id,PVOID value,ULONG size,PVOID context){
    Keys *k=context;
    if(!value||size!=sizeof(ULONG)||!IsEqualGUID(id,&screenGuid))return STATUS_SUCCESS;
    ULONG state;RtlCopyMemory(&state,value,sizeof(state));
    LONG old,next;
    do{
        old=InterlockedCompareExchange(&k->displayState,0,0);
        next=(LONG)screenTransition((uint32_t)old,state);
    }while(InterlockedCompareExchange(&k->displayState,next,old)!=old);
    if(next!=old&&InterlockedCompareExchange(&k->running,0,0))
        WdfTimerStart(k->timer,WDF_REL_TIMEOUT_IN_MS(15));
    return STATUS_SUCCESS;
}
#endif
#define DAILY_VERSION 0x70010002u
static void snapshot(Keys *k){
    logValue(L"Pon",k->pon);logValue(L"Gpio",k->gpio);
    logValue(L"Stable",k->filter.stable);logValue(L"Ready",k->filter.ready);
    logValue(L"Samples",k->samples);logValue(L"Reports",k->reports);
    logValue(L"Seen",k->seen);logValue(L"Failures",k->failures);
    logValue(L"VolUpDown",k->press[0]);logValue(L"VolUpUp",k->release[0]);
    logValue(L"VolDownDown",k->press[1]);logValue(L"VolDownUp",k->release[1]);
    logValue(L"PowerDown",k->press[2]);logValue(L"PowerUp",k->release[2]);
    logValue(L"Toggles",k->toggles);logValue(L"Mode",k->mode);
}
static NTSTATUS report(Keys *k,UCHAR id,UCHAR value,UCHAR *last){
    if(value==*last)return STATUS_SUCCESS;
    UCHAR data[2]={id,value};
    HID_XFER_PACKET packet={data,sizeof(data),id};
    NTSTATUS rc=VhfReadReportSubmit(k->hid,&packet);
    if(NT_SUCCESS(rc)){*last=value;k->reports++;}
    return rc;
}
static void resetInput(Keys *k){
    if(k->hid){
        (void)report(k,1,0,&k->volume);
        k->power=0;
    }
    RtlZeroMemory(&k->filter,sizeof(k->filter));k->pressed=0;
}
static void stop(Keys *k){
    resetInput(k);closeBus(&k->bus);
    k->mode=0;k->arming=FALSE;
}
static ULONG desired(Keys *k){
    ULONG m=get(k->gate,L"Mode",0);
    if(m==0&&k->daily)m=Buttons;
    if(m>Buttons)return Disabled;
    if(m>=VolumeOnly&&!k->daily&&k->seen!=KAll)return Disabled;
    return m;
}
static NTSTATUS updateMode(Keys *k,WDFDEVICE dev,ULONG now){
    unsigned m=desired(k);
    if(m==k->mode)return STATUS_SUCCESS;
    resetInput(k);
    if(!m){stop(k);snapshot(k);return STATUS_SUCCESS;}
    if(!k->bus.open){
        // For a previously confirmed everyday configuration, fail closed
        // on a crash during initial open. Diagnostics are volatile only.
        if(k->daily){
            CHECK(put(L"Starting",1,TRUE));k->arming=TRUE;
        }
        CHECK(openBus(&k->bus,dev));
    }
    logValue(L"Result",0);k->mode=m;k->started=now;k->nextLog=now+3500;
    logValue(L"Step",14);snapshot(k);return STATUS_SUCCESS;
}
static NTSTATUS pollButtons(Keys *k,ULONG now){
#ifdef Y700_WAKE_GUARD
    uint32_t epoch=(uint32_t)InterlockedCompareExchange(&k->displayState,0,0);
    unsigned action=screenPoll(&k->sampledState,epoch);
    if(action&ScreenReset){
        // Discard any pre-sleep press. The existing startup filter then needs
        // five released samples before it can emit another button action.
        resetInput(k);
        logValue(L"WkScreenEpoch",epoch);
    }
    if(!(action&ScreenSample))return STATUS_SUCCESS;
#endif
    UCHAR before=k->filter.stable,ready=k->filter.ready,activePower=k->power;
    CHECK(sampleKeys(&k->bus,&k->pon,&k->gpio));
#ifdef Y700_WAKE_GUARD
    if((uint32_t)InterlockedCompareExchange(&k->displayState,0,0)!=epoch)return STATUS_SUCCESS;
#endif
    ++k->samples;
    advance(&k->filter,decode(k->pon,k->gpio),now,k->mode);
    unsigned changed=k->filter.stable^before;
    for(unsigned i=0;i<3;i++){
        unsigned bit=1u<<i;
        if(!(changed&bit))continue;
        if(k->filter.stable&bit){k->press[i]++;k->pressed|=bit;}
        else{
            k->release[i]++;
            if(k->mode==Observe&&(k->pressed&bit))k->seen|=bit;
            k->pressed&=~bit;
        }
    }
    if(k->mode>=VolumeOnly)CHECK(report(k,1,k->filter.volume,&k->volume));
    if(k->mode==Buttons&&k->filter.power&&!k->power){
        Diagnostics reply={0};
        WDFDEVICE dev=(WDFDEVICE)WdfObjectContextGetObject(k);
        BOOLEAN permanent=k->daily||get(k->gate,L"Confirmed",0)==DAILY_VERSION;
#ifdef Y700_WAKE_GUARD
        if((uint32_t)InterlockedCompareExchange(&k->displayState,0,0)!=epoch)return STATUS_SUCCESS;
#endif
        NTSTATUS rc=switchBacklight(dev,permanent?Y_BLANK_TOGGLE:Y_BLANK_SAFE,&reply);
        if(NT_SUCCESS(rc))k->toggles++;
        logValue(L"LampStatus",rc);logValue(L"LampResult",reply.result);
        logValue(L"LastBlank",reply.flip);logValue(L"LastLevel",reply.level);
        logValue(L"SavedLevel",reply.previous);
    }
    k->power=k->filter.power;
    if(changed){
        if(k->filter.stable){
            logValue(L"LastDown",k->filter.stable);logValue(L"DownPon",k->pon);logValue(L"DownGpio",k->gpio);
        }
        logValue(L"TransitionMs",now);
    }
    if(k->arming&&now-k->started>=10000&&k->filter.ready){logValue(L"Starting",0);k->arming=FALSE;}
    if(k->samples==1||changed||activePower!=k->power||ready!=k->filter.ready||
       ((LONG)(now-k->nextLog)>=0&&(k->mode==Observe||k->samples<600))){
        k->nextLog=now+3500;snapshot(k);
    }
    return STATUS_SUCCESS;
}
static void poll(WDFTIMER timer){
    WDFDEVICE dev=(WDFDEVICE)WdfTimerGetParentObject(timer);Keys *k=keysOf(dev);
    if(!k->running||k->blocked)return;
#ifdef Y700_WAKE_GUARD
    // No recurring 14 ms timer or SPMI polling in a real display-off epoch.
    // screenChange schedules the next tick when Windows turns the display on.
    uint32_t epoch=(uint32_t)InterlockedCompareExchange(&k->displayState,0,0);
    if(epoch&1u){
        if(screenPoll(&k->sampledState,epoch)&ScreenReset)resetInput(k);
        return;
    }
#endif
    ULONG now=(ULONG)(KeQueryInterruptTime()/10000);
    NTSTATUS rc=STATUS_SUCCESS;
    if(!k->nextCheck||(LONG)(now-k->nextCheck)>=0){
        k->nextCheck=now+750;
        rc=updateMode(k,dev,now);
    }
    if(NT_SUCCESS(rc)&&k->mode)rc=pollButtons(k,now);
    if(!NT_SUCCESS(rc)){
        // A not-yet-present SPMI package at boot is safe to wait for.
        BOOLEAN wait=rc==STATUS_DEVICE_NOT_READY&&!k->bus.target&&k->daily;
        k->failures++;logValue(L"Result",rc);
        stop(k);snapshot(k);
        if(!wait||k->failures>=10){k->blocked=TRUE;return;}
        k->nextCheck=now+3000;
    }
    if(k->running)WdfTimerStart(timer,WDF_REL_TIMEOUT_IN_MS(k->mode?14:500));
}
static NTSTATUS prepare(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST translated){
    (void)raw;(void)translated;
    Keys *k=keysOf(dev);
    WDFKEY parent;DECLARE_CONST_UNICODE_STRING(session,L"Session");
    DECLARE_CONST_UNICODE_STRING(mode,L"Mode");
    CHECK(WdfDriverOpenParametersRegistryKey(WdfGetDriver(),KEY_QUERY_VALUE|KEY_CREATE_SUB_KEY,WDF_NO_OBJECT_ATTRIBUTES,&parent));
    k->daily=get(parent,L"Daily",0)==DAILY_VERSION&&!get(parent,L"Starting",0);
    NTSTATUS rc=WdfRegistryCreateKey(parent,&session,KEY_SET_VALUE|KEY_QUERY_VALUE,REG_OPTION_VOLATILE,NULL,
                                    WDF_NO_OBJECT_ATTRIBUTES,&k->gate);
    WdfRegistryClose(parent);if(!NT_SUCCESS(rc))return rc;
    CHECK(WdfRegistryAssignULong(k->gate,&mode,0));
    DECLARE_CONST_UNICODE_STRING(confirmed,L"Confirmed");
    CHECK(WdfRegistryAssignULong(k->gate,&confirmed,0));
    k->seen=0;k->toggles=0;
    logValue(L"Version",DAILY_VERSION);logValue(L"Step",1);logValue(L"Result",0);
    VHF_CONFIG cfg;VHF_CONFIG_INIT(&cfg,WdfDeviceWdmGetDeviceObject(dev),sizeof(descriptor),descriptor);
    cfg.VendorID=0x1209;cfg.ProductID=0x7004;cfg.VersionNumber=1;
    CHECK(VhfCreate(&cfg,&k->hid));
    CHECK(VhfStart(k->hid));
#ifdef Y700_WAKE_GUARD
    k->displayState=0;k->sampledState=0;
    CHECK(PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(dev),
          &screenGuid,screenChange,k,&k->displayCallback));
    logValue(L"WkGuardVersion",0x57310001u);
#endif
    logValue(L"Step",2);snapshot(k);return STATUS_SUCCESS;
}
static NTSTATUS enter(WDFDEVICE dev,WDF_POWER_DEVICE_STATE from){
    (void)from;Keys *k=keysOf(dev);k->nextCheck=0;
    InterlockedExchange(&k->running,1);WdfTimerStart(k->timer,WDF_REL_TIMEOUT_IN_MS(550));return STATUS_SUCCESS;
}
static NTSTATUS leave(WDFDEVICE dev,WDF_POWER_DEVICE_STATE to){
    (void)to;Keys *k=keysOf(dev);InterlockedExchange(&k->running,0);
    WdfTimerStop(k->timer,TRUE);stop(k);return STATUS_SUCCESS;
}
static NTSTATUS release(WDFDEVICE dev,WDFCMRESLIST translated){
    (void)translated;Keys *k=keysOf(dev);
#ifdef Y700_WAKE_GUARD
    if(k->displayCallback){PoUnregisterPowerSettingCallback(k->displayCallback);k->displayCallback=NULL;}
    WdfTimerStop(k->timer,TRUE);
#endif
    if(k->hid){VhfDelete(k->hid,TRUE);k->hid=NULL;}
    if(k->gate){WdfRegistryClose(k->gate);k->gate=NULL;}
    return STATUS_SUCCESS;
}
static NTSTATUS add(WDFDRIVER driver,PWDFDEVICE_INIT init){
    (void)driver;
    WDF_PNPPOWER_EVENT_CALLBACKS cb;WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware=prepare;cb.EvtDeviceReleaseHardware=release;
    cb.EvtDeviceD0Entry=enter;cb.EvtDeviceD0Exit=leave;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&cb);
    WDF_OBJECT_ATTRIBUTES a;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,Keys);
    a.ExecutionLevel=WdfExecutionLevelPassive;WDFDEVICE dev;
    CHECK(WdfDeviceCreate(&init,&a,&dev));
    WDF_TIMER_CONFIG t;WDF_TIMER_CONFIG_INIT(&t,poll);t.AutomaticSerialization=FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&a);a.ParentObject=dev;a.ExecutionLevel=WdfExecutionLevelPassive;
    return WdfTimerCreate(&t,&a,&keysOf(dev)->timer);
}
DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT obj,PUNICODE_STRING path){
    CHECK(AuxKlibInitialize());
    WDF_DRIVER_CONFIG cfg;WDF_DRIVER_CONFIG_INIT(&cfg,add);
    return WdfDriverCreate(obj,path,WDF_NO_OBJECT_ATTRIBUTES,&cfg,WDF_NO_HANDLE);
}
