// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <ntddk.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".wdfctx"
#include <wdf.h>
#include <aux_klib.h>

#define WK_CHECK(expr) do { NTSTATUS rc_=(expr); if(!NT_SUCCESS(rc_))return rc_; } while(0)
enum { WkInspect=1, WkDesktop=2, WkWake=3 };
#ifdef Y7_PON_W2
#define WK_COOKIE 0x57320000u
#define WK_TICKET_KEY L"\\Registry\\Machine\\HARDWARE\\Y700WakeW2"
#else
#define WK_COOKIE 0x57310000u
#define WK_TICKET_KEY L"\\Registry\\Machine\\HARDWARE\\Y700WakeW1"
#endif

// No user IOCTL or permanent enable. HARDWARE is recreated at every boot.
static PCWSTR wkProofName(BOOLEAN power){
    return power?L"PowerPassed":L"BluetoothPassed";
}
static void wkProof(BOOLEAN power,ULONG mode){
    DECLARE_CONST_UNICODE_STRING(path,WK_TICKET_KEY);
    UNICODE_STRING n;
    RtlInitUnicodeString(&n,wkProofName(power));
    WDFKEY key;
    if(NT_SUCCESS(WdfRegistryOpenKey(NULL,&path,KEY_SET_VALUE,WDF_NO_OBJECT_ATTRIBUTES,&key))){
        (void)WdfRegistryAssignULong(key,&n,mode);
        WdfRegistryClose(key);
    }
}
static NTSTATUS wkTicket(BOOLEAN power, ULONG *mode) {
    DECLARE_CONST_UNICODE_STRING(path,WK_TICKET_KEY);
    UNICODE_STRING value;
    RtlInitUnicodeString(&value,power?L"Power":L"Bluetooth");
    UNICODE_STRING proof;
    RtlInitUnicodeString(&proof,wkProofName(power));
    WDFKEY key;
    *mode=0;
    WK_CHECK(WdfRegistryOpenKey(NULL,&path,KEY_QUERY_VALUE|KEY_SET_VALUE,WDF_NO_OBJECT_ATTRIBUTES,&key));
    ULONG token=0;
    NTSTATUS status=WdfRegistryQueryULong(key,&value,&token);
    if(NT_SUCCESS(status)) status=WdfRegistryAssignULong(key,&value,0);
    ULONG passed=0;
    if(NT_SUCCESS(status)&&token>WK_COOKIE&&token<=WK_COOKIE+WkWake){
        (void)WdfRegistryQueryULong(key,&proof,&passed);
        status=WdfRegistryAssignULong(key,&proof,0);
    }
    WdfRegistryClose(key);
    WK_CHECK(status);
    if(!token)return STATUS_NOT_FOUND;
    if(token<=WK_COOKIE || token>WK_COOKIE+WkWake) return STATUS_ACCESS_DENIED;
    if(token!=WK_COOKIE+WkInspect&&passed!=(token-WK_COOKIE-1))return STATUS_ACCESS_DENIED;
    *mode=token-WK_COOKIE;
    return STATUS_SUCCESS;
}

static void wkLog(PCWSTR name,ULONG value){
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL)return;
    WDFKEY key;
    UNICODE_STRING n;
    RtlInitUnicodeString(&n,name);
    if(NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(),KEY_SET_VALUE,
                                                  WDF_NO_OBJECT_ATTRIBUTES,&key))){
        (void)WdfRegistryAssignULong(key,&n,value);
        WdfRegistryClose(key);
    }
}

static BOOLEAN wkSuffix(const AUX_MODULE_EXTENDED_INFO *m,PCSTR text){
    unsigned len=0;
    while(len<sizeof(m->FullPathName)&&m->FullPathName[len])++len;
    ANSI_STRING tail,match;
    RtlInitAnsiString(&match,text);
    if(len==sizeof(m->FullPathName)||len<match.Length)return FALSE;
    tail.Buffer=(PCHAR)m->FullPathName+len-match.Length;
    tail.Length=tail.MaximumLength=match.Length;
    return RtlEqualString(&tail,&match,TRUE);
}

static NTSTATUS wkModules(BOOLEAN pon,PVOID *spmiBase){
    ULONG bytes=0;
    WK_CHECK(AuxKlibQueryModuleInformation(&bytes,sizeof(AUX_MODULE_EXTENDED_INFO),NULL));
    if(!bytes||bytes>8*1024*1024)return STATUS_INVALID_BUFFER_SIZE;
    AUX_MODULE_EXTENDED_INFO *mods=ExAllocatePool2(POOL_FLAG_PAGED,bytes,'M7WY');
    if(!mods)return STATUS_INSUFFICIENT_RESOURCES;
    ULONG got=bytes, blocked=0;
    NTSTATUS st=AuxKlibQueryModuleInformation(&got,sizeof(*mods),mods);
    PVOID base=NULL;
    if(NT_SUCCESS(st)&&got<=bytes){
        for(ULONG i=0;i<got/sizeof(*mods);i++){
            const AUX_MODULE_EXTENDED_INFO *m=&mods[i];
            if(m->ImageSize==0x11000 && wkSuffix(m,"\\qcspmi8750.inf_arm64_8414bcf5db18c82c\\qcspmi8750.sys"))
                base=m->BasicInfo.ImageBase;
            if(pon && wkSuffix(m,"\\qcpmicgpio8750.sys"))blocked|=1;
            if(!pon && (wkSuffix(m,"\\Y700Bt.sys") || wkSuffix(m,"\\PianoWcnBluetooth.sys")))
                blocked|=2;
        }
    } else if(NT_SUCCESS(st)) st=STATUS_INFO_LENGTH_MISMATCH;
    ExFreePool(mods);
    wkLog(L"WkConflicts",blocked);
    WK_CHECK(st);
    if(blocked)return STATUS_DEVICE_BUSY;
    if(spmiBase)*spmiBase=base;
    return !pon||base?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;
}

typedef struct {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR rawIrq,translatedIrq;
    PHYSICAL_ADDRESS pa;
    BOOLEAN wakeHint;
} WkResources;

static NTSTATUS wkResources(WDFCMRESLIST raw,WDFCMRESLIST tr,BOOLEAN pon,WkResources *r){
    RtlZeroMemory(r,sizeof(*r));
    ULONG count=WdfCmResourceListGetCount(raw);
    if(count!=WdfCmResourceListGetCount(tr))return STATUS_DEVICE_CONFIGURATION_ERROR;
    ULONG mmio=0;
    for(ULONG i=0;i<count;i++){
        PCM_PARTIAL_RESOURCE_DESCRIPTOR a=WdfCmResourceListGetDescriptor(raw,i);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR b=WdfCmResourceListGetDescriptor(tr,i);
        if(!a||!b||a->Type!=b->Type)return STATUS_DEVICE_CONFIGURATION_ERROR;
        if(a->Type==CmResourceTypeInterrupt){
            wkLog(L"WkRawVector",a->u.Interrupt.Vector);
            wkLog(L"WkIrqFlags",((ULONG)a->Flags<<16)|b->Flags);
            if(r->rawIrq||a->u.Interrupt.Vector!=(pon?778u:493u)||
               ((a->Flags|b->Flags)&(CM_RESOURCE_INTERRUPT_LATCHED|CM_RESOURCE_INTERRUPT_MESSAGE))||
               (pon!=(a->ShareDisposition==CmResourceShareShared)))return STATUS_DEVICE_CONFIGURATION_ERROR;
            r->rawIrq=a;r->translatedIrq=b;
            r->wakeHint=!!((a->Flags|b->Flags)&CM_RESOURCE_INTERRUPT_WAKE_HINT);
        }else if(a->Type==CmResourceTypeMemory){
            if(pon||mmio++||a->u.Memory.Start.QuadPart!=0x898000||a->u.Memory.Length!=0x4000||
               b->u.Memory.Start.QuadPart!=0x898000||b->u.Memory.Length!=0x4000)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            r->pa=b->u.Memory.Start;
        }else if(a->Type!=CmResourceTypeNull&&a->Type!=CmResourceTypeDevicePrivate)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return r->rawIrq && (pon||mmio==1)?STATUS_SUCCESS:STATUS_DEVICE_CONFIGURATION_ERROR;
}

static inline NTSTATUS wkIdle(WDFDEVICE dev,ULONG mode){
    if(mode!=WkWake)return STATUS_SUCCESS;
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS s;
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS_INIT(&s,IdleCanWakeFromS0);
    s.Enabled=WdfTrue;s.DxState=PowerDeviceD3;s.IdleTimeout=2000;
    s.IdleTimeoutType=DriverManagedIdleTimeout;
    s.UserControlOfIdleSettings=IdleDoNotAllowUserControl;
    s.ExcludeD3Cold=WdfTrue;
    return WdfDeviceAssignS0IdleSettings(dev,&s);
}

static void wkIrqConfig(WDF_INTERRUPT_CONFIG *c,const WkResources *r,ULONG mode,
                        PFN_WDF_INTERRUPT_ISR isr,PFN_WDF_INTERRUPT_ENABLE en,PFN_WDF_INTERRUPT_DISABLE dis){
    WDF_INTERRUPT_CONFIG_INIT(c,isr,NULL);
    c->PassiveHandling=TRUE;c->CanWakeDevice=(mode==WkWake);
    c->InterruptRaw=r->rawIrq;c->InterruptTranslated=r->translatedIrq;
    c->EvtInterruptEnable=en;c->EvtInterruptDisable=dis;
    c->AutomaticSerialization=FALSE;
}
