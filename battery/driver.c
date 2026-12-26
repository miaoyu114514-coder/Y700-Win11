/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <ntddk.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".wdfctx"
#include <wdf.h>
#include <wmistr.h>
#include <wmilib.h>
#include <batclass.h>
#include "engine.h"
static const GUID diagId=METER_GUID;
static const struct { ULONG base,size; } windows[]={
    {0x81d00000,SMEM_BYTES},{0x00406000,0x1000},{0x01f43000,0x1000}
};
typedef struct {
    volatile ULONG *mapping[3];
    WDFWAITLOCK life;
#ifdef Y700_AUDIO_MUX
    WDFWAITLOCK glinkLock;
#endif
    WDFSPINLOCK lock;
    WDFTIMER tick;
    PVOID handle;
    WMILIB_CONTEXT wmi;
    BOOLEAN registered;
    volatile LONG running;
    MeterReport visible;
    Meter meter;
#ifdef Y700_ROOT
    PHYSICAL_ADDRESS granted[3];
    BOOLEAN assigned,enabled;
#endif
} Device;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Device,ctxOf)
#ifdef Y700_ROOT
#include "root/resources.h"
#endif
static UNICODE_STRING servicePath;
static int take(void *p) {
    Device *d=p;
    for(unsigned n=0;n<32;n++) {
        WRITE_REGISTER_ULONG(d->mapping[2],1);
        if(READ_REGISTER_ULONG(d->mapping[2])==1) return 1;
        KeStallExecutionProcessor(5);
    }
    return 0;
}
static void give(void *p) { WRITE_REGISTER_ULONG(((Device*)p)->mapping[2],0); }
static void ring(void *p) { WRITE_REGISTER_ULONG(((Device*)p)->mapping[1]+3,3u<<16); }
static MeterReport snapshot(Device *d) {
    WdfSpinLockAcquire(d->lock);
    MeterReport r=d->visible;
    WdfSpinLockRelease(d->lock);
    return r;
}
static void publish(Device *d,MeterReport *r) {
    WdfSpinLockAcquire(d->lock);
    MeterReport *prev=&d->visible;
    BOOLEAN change=prev->valid!=r->valid || (r->valid &&
        (prev->tag!=r->tag || prev->soc100!=r->soc100 || powerFlags(prev)!=powerFlags(r)));
    r->published=prev->published+change;
    d->visible=*r;
    WdfSpinLockRelease(d->lock);
    if(change) {
        WdfWaitLockAcquire(d->life,NULL);
        if(d->handle) (void)BatteryClassStatusNotify(d->handle);
        WdfWaitLockRelease(d->life);
    }
}
static NTSTATUS tag(PVOID p,PULONG value) {
    MeterReport r=snapshot(p);
    *value=r.valid?r.tag:BATTERY_TAG_INVALID;
    return r.valid?STATUS_SUCCESS:STATUS_NO_SUCH_DEVICE;
}
static NTSTATUS status(PVOID p,ULONG t,PBATTERY_STATUS out) {
    MeterReport r=snapshot(p);
    if(!r.valid || t!=r.tag) return STATUS_NO_SUCH_DEVICE;
    *out=(BATTERY_STATUS){powerFlags(&r),r.soc100,(r.voltageUv+500)/1000,(LONG)BATTERY_UNKNOWN_RATE};
    return STATUS_SUCCESS;
}
static NTSTATUS info(PVOID p,ULONG t,BATTERY_QUERY_INFORMATION_LEVEL level,LONG rate,
                     PVOID buffer,ULONG len,PULONG size) {
    UNREFERENCED_PARAMETER(rate);
    MeterReport r=snapshot(p); *size=0;
    if(!r.valid || t!=r.tag) return STATUS_NO_SUCH_DEVICE;
    static const BATTERY_INFORMATION bi={
        .Capabilities=BATTERY_SYSTEM_BATTERY|BATTERY_CAPACITY_RELATIVE,
        .Technology=1,.Chemistry={'L','I','O','N'},.DesignedCapacity=10000,
        .FullChargedCapacity=10000,.DefaultAlert1=500,.DefaultAlert2=1000
    };
    static const BATTERY_REPORTING_SCALE scale={1,10000};
    static const WCHAR name[]=L"Y700 TB322FU",maker[]=L"Lenovo",uid[]=L"Y700-TB322FU-internal";
    static const ULONG unknown=BATTERY_UNKNOWN_TIME;
    const void *src;
    switch(level) {
        case BatteryInformation: src=&bi; *size=sizeof(bi); break;
        case BatteryGranularityInformation: src=&scale; *size=sizeof(scale); break;
        case BatteryDeviceName: src=name; *size=sizeof(name); break;
        case BatteryManufactureName: src=maker; *size=sizeof(maker); break;
        case BatteryUniqueID: src=uid; *size=sizeof(uid); break;
        case BatteryEstimatedTime: src=&unknown; *size=sizeof(unknown); break;
        default: return STATUS_NOT_SUPPORTED;
    }
    if(len<*size) return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(buffer,src,*size); return STATUS_SUCCESS;
}
static NTSTATUS noSet(PVOID p,ULONG t,BATTERY_SET_INFORMATION_LEVEL level,PVOID buf) {
    (void)p; (void)t; (void)level; (void)buf; return STATUS_NOT_SUPPORTED;
}
static NTSTATUS notify(PVOID p,ULONG t,PBATTERY_NOTIFY nt) {
    (void)nt;
    MeterReport r=snapshot(p);
    return r.valid && r.tag==t?STATUS_SUCCESS:STATUS_NO_SUCH_DEVICE;
}
static NTSTATUS unnotify(PVOID p) { (void)p; return STATUS_SUCCESS; }
static NTSTATUS regInfo(PDEVICE_OBJECT obj,PULONG flags,PUNICODE_STRING name,PUNICODE_STRING *key,
                        PUNICODE_STRING resource,PDEVICE_OBJECT *pdo) {
    (void)name; (void)resource; *flags=WMIREG_FLAG_INSTANCE_PDO; *key=&servicePath;
    *pdo=WdfDeviceWdmGetPhysicalDevice(WdfWdmDeviceGetWdfDeviceHandle(obj));
    return STATUS_SUCCESS;
}
static NTSTATUS dataBlock(PDEVICE_OBJECT obj,PIRP irp,ULONG guid,ULONG index,ULONG count,
                          PULONG lens,ULONG size,PUCHAR bytes) {
    (void)index; (void)count;
    Device *d=ctxOf(WdfWdmDeviceGetWdfDeviceHandle(obj));
    NTSTATUS s=BatteryClassQueryWmiDataBlock(d->handle,obj,irp,guid,lens,size,bytes);
    if(s==STATUS_WMI_GUID_NOT_FOUND) return WmiCompleteRequest(obj,irp,s,0,IO_NO_INCREMENT);
    return s;
}
#ifdef Y700_AUDIO_MUX
/* Only the kernel audio miniport can exchange GPR packets. No user-mode IOCTL. */
static NTSTATUS exchange(WDFDEVICE dev,PIRP irp) {
    PIO_STACK_LOCATION io=IoGetCurrentIrpStackLocation(irp);
    if(io->Parameters.DeviceIoControl.IoControlCode!=ADSP_EXCHANGE) {
        IoSkipCurrentIrpStackLocation(irp);
        return WdfDeviceWdmDispatchPreprocessedIrp(dev,irp);
    }
    Device *d=ctxOf(dev); DspExchange *x=irp->AssociatedIrp.SystemBuffer;
    NTSTATUS rc=STATUS_INVALID_PARAMETER;
    if(irp->RequestorMode==KernelMode && KeGetCurrentIrql()==PASSIVE_LEVEL && x &&
        io->Parameters.DeviceIoControl.InputBufferLength==sizeof(*x) &&
        io->Parameters.DeviceIoControl.OutputBufferLength==sizeof(*x) && x->version==ADSP_REV &&
        x->tx.size<=ADSP_MAX && (!x->tx.size || x->tx.size>=24)) {
        rc=STATUS_DEVICE_NOT_READY;
        WdfWaitLockAcquire(d->glinkLock,NULL);
        if(d->running && d->enabled && d->meter.active && d->meter.r.valid) {
            x->sent=x->up=x->pending=x->rx.size=0;
            d->meter.audio.request=x;
            unsigned ms=meterPoll(&d->meter,KeQueryInterruptTime()/10000);
            d->meter.audio.request=NULL;
            x->phase=d->meter.r.phase;
            if(ms && d->meter.r.valid)rc=STATUS_SUCCESS;
        }
        WdfWaitLockRelease(d->glinkLock);
    }
    irp->IoStatus.Status=rc;irp->IoStatus.Information=NT_SUCCESS(rc)?sizeof(*x):0;
    IoCompleteRequest(irp,IO_NO_INCREMENT);return rc;
}
#endif
static NTSTATUS dispatch(WDFDEVICE dev,PIRP irp) {
    Device *d=ctxOf(dev);
    PIO_STACK_LOCATION io=IoGetCurrentIrpStackLocation(irp);
    if(io->MajorFunction==IRP_MJ_DEVICE_CONTROL && io->Parameters.DeviceIoControl.IoControlCode==METER_DIAG) {
        NTSTATUS s=STATUS_BUFFER_TOO_SMALL;
        if(io->Parameters.DeviceIoControl.OutputBufferLength>=sizeof(MeterReport)) {
            *(MeterReport *)irp->AssociatedIrp.SystemBuffer=snapshot(d); s=STATUS_SUCCESS;
        }
        irp->IoStatus.Information=NT_SUCCESS(s)?sizeof(MeterReport):0;
        irp->IoStatus.Status=s; IoCompleteRequest(irp,IO_NO_INCREMENT); return s;
    }
    if(KeGetCurrentIrql()==PASSIVE_LEVEL) {
        SYSCTL_IRP_DISPOSITION how=IrpForward;
        NTSTATUS s=STATUS_NOT_SUPPORTED;
        WdfWaitLockAcquire(d->life,NULL);
        if(d->handle) {
            if(io->MajorFunction==IRP_MJ_SYSTEM_CONTROL)
                s=BatteryClassSystemControl(d->handle,&d->wmi,WdfDeviceWdmGetDeviceObject(dev),irp,&how);
            else {
                s=BatteryClassIoctl(d->handle,irp);
                if(s!=STATUS_NOT_SUPPORTED) how=IrpProcessed;
            }
        }
        WdfWaitLockRelease(d->life);
        if(how==IrpNotCompleted) IoCompleteRequest(irp,IO_NO_INCREMENT);
        if(how==IrpProcessed || how==IrpNotCompleted) return s;
    }
    IoSkipCurrentIrpStackLocation(irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(dev,irp);
}
static NTSTATUS initializeClass(WDFDEVICE dev) {
    Device *d=ctxOf(dev);
    BATTERY_MINIPORT_INFO_V1_1 init={
        .MajorVersion=BATTERY_CLASS_MAJOR_VERSION,.MinorVersion=BATTERY_CLASS_MINOR_VERSION_1,
        .Context=d,.QueryTag=tag,.QueryInformation=info,.SetInformation=noSet,
        .QueryStatus=status,.SetStatusNotify=notify,.DisableStatusNotify=unnotify,
        .Pdo=WdfDeviceWdmGetPhysicalDevice(dev),.Fdo=WdfDeviceWdmGetDeviceObject(dev)
    };
    d->wmi.QueryWmiRegInfo=regInfo; d->wmi.QueryWmiDataBlock=dataBlock;
    WdfWaitLockAcquire(d->life,NULL);
    NTSTATUS s=BatteryClassInitializeDevice((PBATTERY_MINIPORT_INFO)&init,&d->handle);
    WdfWaitLockRelease(d->life);
    if(NT_SUCCESS(s)) {
        d->registered=NT_SUCCESS(IoWMIRegistrationControl(init.Fdo,WMIREG_ACTION_REGISTER));
        if(snapshot(d).valid) (void)BatteryClassStatusNotify(d->handle);
    }
    return s;
}
static void cleanupClass(WDFDEVICE dev) {
    Device *d=ctxOf(dev);
    if(d->registered) {
        IoWMIRegistrationControl(WdfDeviceWdmGetDeviceObject(dev),WMIREG_ACTION_DEREGISTER);
        d->registered=FALSE;
    }
    WdfWaitLockAcquire(d->life,NULL);
    if(d->handle) { (void)BatteryClassUnload(d->handle); d->handle=NULL; }
    WdfWaitLockRelease(d->life);
}
static NTSTATUS prepare(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST list) {
    (void)raw; Device *d=ctxOf(dev);
#ifdef Y700_ROOT
    ULONG count=list?WdfCmResourceListGetCount(list):0;
    step((d->assigned?500:600)+count);
    if(!d->assigned || (count && count!=RTL_NUMBER_OF(windows))) return STATUS_DEVICE_CONFIGURATION_ERROR;
    /* KMDF can retain the pre-filter list for the FDO, even after we
       stripped the bus driver's copy in EvtDeviceRemoveAddedResources. */
    for(ULONG k=0;k<count;k++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t=WdfCmResourceListGetDescriptor(list,k);
        if(!t || t->Type!=CmResourceTypeMemory || t->ShareDisposition==CmResourceShareShared)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        unsigned i=0;
        while(i<RTL_NUMBER_OF(windows) && (t->u.Memory.Start.QuadPart!=d->granted[i].QuadPart ||
            t->u.Memory.Length!=windows[i].size)) i++;
        if(i==RTL_NUMBER_OF(windows)) return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    d->enabled=FALSE;
    for(unsigned i=0;i<RTL_NUMBER_OF(windows);i++) {
        d->mapping[i]=MmMapIoSpaceEx(d->granted[i],windows[i].size,PAGE_READWRITE|PAGE_NOCACHE);
        if(!d->mapping[i]) return STATUS_INSUFFICIENT_RESOURCES;
    }
    step(700);
#else
    if(WdfCmResourceListGetCount(list)!=RTL_NUMBER_OF(windows)) return STATUS_DEVICE_CONFIGURATION_ERROR;
    for(unsigned k=0;k<RTL_NUMBER_OF(windows);k++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR rr=WdfCmResourceListGetDescriptor(list,k);
        if(!rr || rr->Type!=CmResourceTypeMemory || rr->ShareDisposition==CmResourceShareShared) return STATUS_DEVICE_CONFIGURATION_ERROR;
        unsigned i=0;
        while(i<RTL_NUMBER_OF(windows) && (rr->u.Memory.Start.QuadPart!=windows[i].base ||
              rr->u.Memory.Length!=windows[i].size)) i++;
        if(i==RTL_NUMBER_OF(windows) || d->mapping[i]) return STATUS_DEVICE_CONFIGURATION_ERROR;
        d->mapping[i]=MmMapIoSpaceEx(rr->u.Memory.Start,windows[i].size,PAGE_READWRITE|PAGE_NOCACHE);
        if(!d->mapping[i]) return STATUS_INSUFFICIENT_RESOURCES;
    }
#endif
    Bus bus={(volatile uint32_t*)d->mapping[0],d,take,give,ring};
    meterInit(&d->meter,bus);
    d->meter.r.tag=snapshot(d).tag;
    return STATUS_SUCCESS;
}
static NTSTATUS release(WDFDEVICE dev,WDFCMRESLIST list) {
    (void)list; Device *d=ctxOf(dev);
    for(unsigned i=0;i<RTL_NUMBER_OF(windows);i++) if(d->mapping[i]) {
        MmUnmapIoSpace((PVOID)d->mapping[i],windows[i].size); d->mapping[i]=NULL;
    }
    return STATUS_SUCCESS;
}
static void poll(WDFTIMER timer) {
    Device *d=ctxOf((WDFDEVICE)WdfTimerGetParentObject(timer));
    if(!d->running) return;
    unsigned ms;
#ifdef Y700_AUDIO_MUX
    WdfWaitLockAcquire(d->glinkLock,NULL);
#endif
#ifdef Y700_ROOT
    if(!d->enabled) d->enabled=(BOOLEAN)allowQuery();
    if(!d->enabled) { meterSurvey(&d->meter); ms=2000; }
    else
#endif
    ms=meterPoll(&d->meter,KeQueryInterruptTime()/10000);
#ifdef Y700_AUDIO_MUX
    MeterReport report=d->meter.r;
    WdfWaitLockRelease(d->glinkLock);
    publish(d,&report);
#else
    publish(d,&d->meter.r);
#endif
    if(ms && d->running) WdfTimerStart(timer,WDF_REL_TIMEOUT_IN_MS(ms));
}
static NTSTATUS resume(WDFDEVICE dev,WDF_POWER_DEVICE_STATE old) {
    (void)old; Device *d=ctxOf(dev);
    InterlockedExchange(&d->running,1);
    WdfTimerStart(d->tick,WDF_REL_TIMEOUT_IN_MS(1200)); return STATUS_SUCCESS;
}
static NTSTATUS suspend(WDFDEVICE dev,WDF_POWER_DEVICE_STATE next) {
    (void)next; Device *d=ctxOf(dev);
    InterlockedExchange(&d->running,0);
    WdfTimerStop(d->tick,TRUE);
#ifdef Y700_AUDIO_MUX
    WdfWaitLockAcquire(d->glinkLock,NULL);
    WdfWaitLockRelease(d->glinkLock);
#endif
    d->meter.r.valid=0;
    if(d->meter.r.phase!=LinkLost && d->meter.r.phase!=LinkBusy && d->meter.r.phase!=InvalidLayout)
        d->meter.r.phase=Off;
    publish(d,&d->meter.r);
    return STATUS_SUCCESS;
}
static NTSTATUS addDevice(WDFDRIVER driver,PWDFDEVICE_INIT init) {
    (void)driver;
    WDF_PNPPOWER_EVENT_CALLBACKS cb;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware=prepare; cb.EvtDeviceReleaseHardware=release;
    cb.EvtDeviceD0Entry=resume; cb.EvtDeviceD0Exit=suspend;
    cb.EvtDeviceSelfManagedIoInit=initializeClass; cb.EvtDeviceSelfManagedIoCleanup=cleanupClass;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&cb);
#ifdef Y700_ROOT
    WDF_FDO_EVENT_CALLBACKS hooks;
    WDF_FDO_EVENT_CALLBACKS_INIT(&hooks);
    hooks.EvtDeviceFilterAddResourceRequirements=addRequirements;
    hooks.EvtDeviceRemoveAddedResources=removeAdded;
    WdfFdoInitSetEventCallbacks(init,&hooks);
#endif
    WdfDeviceInitSetDeviceType(init,FILE_DEVICE_BATTERY);
    NTSTATUS s=WdfDeviceInitAssignWdmIrpPreprocessCallback(init,dispatch,IRP_MJ_DEVICE_CONTROL,NULL,0);
    if(!NT_SUCCESS(s)) return s;
#ifdef Y700_AUDIO_MUX
    s=WdfDeviceInitAssignWdmIrpPreprocessCallback(init,exchange,IRP_MJ_INTERNAL_DEVICE_CONTROL,NULL,0);
    if(!NT_SUCCESS(s)) return s;
#endif
    s=WdfDeviceInitAssignWdmIrpPreprocessCallback(init,dispatch,IRP_MJ_SYSTEM_CONTROL,NULL,0);
    if(!NT_SUCCESS(s)) return s;
    WDF_OBJECT_ATTRIBUTES a; WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,Device);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    WDFDEVICE dev; s=WdfDeviceCreate(&init,&a,&dev);
    if(!NT_SUCCESS(s)) return s;
    Device *d=ctxOf(dev); d->visible.version=METER_VERSION;
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject=dev;
#ifdef Y700_AUDIO_MUX
    s=WdfWaitLockCreate(&a,&d->glinkLock); if(!NT_SUCCESS(s)) return s;
#endif
    s=WdfWaitLockCreate(&a,&d->life); if(!NT_SUCCESS(s)) return s;
    s=WdfSpinLockCreate(&a,&d->lock); if(!NT_SUCCESS(s)) return s;
    WDF_TIMER_CONFIG timer; WDF_TIMER_CONFIG_INIT(&timer,poll);
    timer.AutomaticSerialization=FALSE; a.ExecutionLevel=WdfExecutionLevelPassive;
    s=WdfTimerCreate(&timer,&a,&d->tick); if(!NT_SUCCESS(s)) return s;
    return WdfDeviceCreateDeviceInterface(dev,&diagId,NULL);
}
DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT obj,PUNICODE_STRING path) {
    WDF_DRIVER_CONFIG cfg; WDF_DRIVER_CONFIG_INIT(&cfg,addDevice);
    WDFDRIVER driver;
    NTSTATUS s=WdfDriverCreate(obj,path,WDF_NO_OBJECT_ATTRIBUTES,&cfg,&driver);
    if(NT_SUCCESS(s)) RtlInitUnicodeString(&servicePath,WdfDriverGetRegistryPath(driver));
    return s;
}
