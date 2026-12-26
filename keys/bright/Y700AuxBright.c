/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Y700AuxBright.sys — Standalone KMDF AW99706A Screen Brightness Driver for Lenovo Y700 Gen 4 (TB322FU)
 * under AuxiliaryOS + Qualcomm Adreno 830 WDDM 3.x (qcdxkm8750.sys).
 *
 * Subscribes to Windows 11's kernel WMI WmiMonitorBrightnessEvent & queries WmiMonitorBrightness on the
 * active internal monitor (plus GUID_DEVINTERFACE_MONITOR arrival and GUID_CONSOLE_DISPLAY_STATE wake),
 * mapping 0..100% through a perceptual gamma ~2.2 LUT (12..4095) onto AW99706A over TLMM GPIO 8/9 I2C.
 * Zero modification to DISPLAY\@@@0000, monitor.sys, or qcdxkm8750.sys.
 */
#include <ntifs.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".wdfctx"
#include <wdf.h>
#include <wmistr.h>
#ifndef WMIGUID_QUERY
#define WMIGUID_QUERY        0x0001
#endif
#ifndef WMIGUID_NOTIFICATION
#define WMIGUID_NOTIFICATION 0x0004
#endif
#include "../../drivers/common/api.h"
#include "../../drivers/backlight/i2c.h"
#include "../../drivers/backlight/lamp.h"
#include "../toggle.h"
#include "switch.h"

#define PAGE_BYTES 4096u
#define OE         0x200u
#define VOT_INTERN 0x80000000u

static const unsigned kBlPins[2] = { Y700_GPIO_BL_SDA, Y700_GPIO_BL_SCL };

/* Verified WMI & Device Interface GUIDs */
static const GUID kLightGuid = Y_LIGHT_GUID;
static const GUID kWmiBrightEvtGuid =
    { 0x123c80d2, 0x937f, 0x4cfe, { 0x80, 0xf4, 0xc4, 0x0d, 0x59, 0x6e, 0x48, 0xb7 } };
static const GUID kWmiBrightGuid =
    { 0xd43412ac, 0x67f9, 0x4fbb, { 0xa0, 0x81, 0x17, 0x52, 0xa2, 0xc3, 0x3e, 0x84 } };
static const GUID kWmiConnGuid =
    { 0x2e2d2463, 0xb537, 0x4da7, { 0x8e, 0xee, 0x51, 0x30, 0x6f, 0x1f, 0x48, 0x2f } };
static const GUID kMonitorIfaceGuid =
    { 0xe6f07b5f, 0xee97, 0x4a90, { 0xb0, 0x76, 0x33, 0xf5, 0x7b, 0xf4, 0xea, 0xa7 } };
static const GUID kConsoleDisplayStateGuid =
    { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };

static const UINT16 kPctToHw[101] = {
      12,   13,   14,   15,   16,   18,   20,   24,   28,   32,
      38,   44,   50,   58,   66,   75,   84,   95,  106,  118,
     130,  144,  158,  173,  189,  205,  223,  241,  260,  280,
     301,  322,  345,  368,  392,  417,  443,  470,  498,  526,
     556,  586,  618,  650,  683,  717,  752,  788,  824,  862,
     901,  940,  981, 1022, 1065, 1108, 1152, 1198, 1244, 1291,
    1339, 1388, 1438, 1490, 1542, 1595, 1649, 1704, 1760, 1817,
    1875, 1934, 1994, 2055, 2117, 2180, 2244, 2310, 2376, 2443,
    2511, 2580, 2651, 2722, 2794, 2868, 2942, 3018, 3094, 3172,
    3250, 3330, 3411, 3493, 3575, 3659, 3744, 3830, 3918, 4006,
    4095
};

typedef struct _AUX_BRIGHT_CTX {
    WDFDEVICE       Device;
    volatile ULONG *Pin[2];
    uint32_t        Saved[2][3];
    BOOLEAN         Claimed;
    BOOLEAN         Active;
    BOOLEAN         DisplayOn;
    BOOLEAN         HasSynced;
    UCHAR           CurrentPct;
    UINT16          LastHw;
    Diagnostics     Diag;
    SwitchState     blank;
    WDFTIMER        RestoreTimer;
    ULONGLONG       RestoreDue;
    unsigned        RestoreTries;
    WDFWAITLOCK     HwLock;
    WDFWORKITEM     SyncWork;
    WDFTIMER        RetryTimer;
    EX_RUNDOWN_REF  Rundown;
    PVOID           WmiEvtBlock;
    PVOID           PnpNotifyEntry;
    PVOID           PwrNotifyHandle;
    volatile LONG   Events;
    volatile LONG   RetryLeft;
} AUX_BRIGHT_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AUX_BRIGHT_CTX, AuxBrightGetCtx)

/* ---------------- AW99706A TLMM GPIO 8/9 Open-Drain I2C ---------------- */
static uint32_t PinRd(AUX_BRIGHT_CTX *b, unsigned n, unsigned reg) {
    return READ_REGISTER_ULONG(b->Pin[n] + reg);
}
static void PinWr(AUX_BRIGHT_CTX *b, unsigned n, unsigned reg, uint32_t val) {
    WRITE_REGISTER_ULONG(b->Pin[n] + reg, val);
}
static unsigned SavePins(AUX_BRIGHT_CTX *b) {
    b->Diag.levels = 0;
    for (unsigned i = 0; i < 2; i++) {
        uint32_t ctl = PinRd(b, i, 0), io = PinRd(b, i, 1);
        b->Saved[i][0] = b->Diag.ctl[i] = ctl;
        b->Saved[i][1] = io & 2u;
        b->Saved[i][2] = PinRd(b, i, 2);
        b->Diag.levels |= (io & 1u) << i;
        if (ctl == UINT32_MAX || (ctl & 0x1800u) == 0x800u) return Y_OWNED;
    }
    return Y_OK;
}
static void RestorePins(AUX_BRIGHT_CTX *b) {
    if (!b->Claimed) return;
    for (unsigned i = 2; i--; ) {
        PinWr(b, i, 0, PinRd(b, i, 0) & ~OE);
        PinWr(b, i, 1, b->Saved[i][1]);
        PinWr(b, i, 0, b->Saved[i][0]);
    }
    b->Claimed = FALSE;
}
static void DriveLine(void *ctx, unsigned pin, int releaseLine) {
    AUX_BRIGHT_CTX *b = (AUX_BRIGHT_CTX *)ctx;
    PinWr(b, pin, 0, (b->Saved[pin][0] & ~0x3ffu) | 3u | (releaseLine ? 0u : OE));
}
static int SenseLine(void *ctx, unsigned pin) {
    return (int)(PinRd((AUX_BRIGHT_CTX *)ctx, pin, 1) & 1u);
}
static void DelayUs(unsigned us) {
    KeStallExecutionProcessor(us);
}
static unsigned OperateHwLocked(AUX_BRIGHT_CTX *b, int set, unsigned target) {
    if (!b->Pin[0] || !b->Pin[1]) return Y_NOT_RUNNING;
    unsigned res = SavePins(b);
    if (res != Y_OK) return res;
    if (b->Diag.levels != 3u) return Y_BUSY;
    b->Claimed = TRUE;
    for (unsigned i = 0; i < 2; i++) {
        DriveLine(b, i, 1);
        PinWr(b, i, 1, 0);
        if ((PinRd(b, i, 0) & 0x3ffu) != 3u) {
            RestorePins(b);
            return Y_MUX;
        }
    }
    DelayUs(12);
    if (!SenseLine(b, 0) || !SenseLine(b, 1)) {
        RestorePins(b);
        return Y_BUSY;
    }
    Wire bus = { b, DriveLine, SenseLine, DelayUs };
    Lamp lamp = { &bus, read_reg, write_reg };
    if (set == 2 || set == 3) res = switchLamp(&lamp, &b->Diag, &b->blank, set == 2);
    else res = apply_level(&lamp, &b->Diag, set, target);
    RestorePins(b);
    return res;
}

/* ---------------- Kernel WMI WmiMonitorBrightness Query ---------------- */
static NTSTATUS QueryWmiSingleData(PVOID block, PUNICODE_STRING instName, PVOID outBuf, ULONG needBytes) {
    ULONG bufSize = 0;
    NTSTATUS st = IoWMIQuerySingleInstance(block, instName, &bufSize, NULL);
    if (st != STATUS_BUFFER_TOO_SMALL) {
        return NT_SUCCESS(st) ? STATUS_UNSUCCESSFUL : st;
    }
    if (bufSize < sizeof(WNODE_SINGLE_INSTANCE) || bufSize > 0x10000u) {
        return STATUS_INVALID_BUFFER_SIZE;
    }
    PUCHAR raw = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, bufSize, 'rB7Y');
    if (!raw) return STATUS_INSUFFICIENT_RESOURCES;

    st = IoWMIQuerySingleInstance(block, instName, &bufSize, raw);
    if (NT_SUCCESS(st)) {
        PWNODE_SINGLE_INSTANCE wnode = (PWNODE_SINGLE_INSTANCE)raw;
        ULONG off = wnode->DataBlockOffset;
        ULONG len = wnode->SizeDataBlock;
        if (off >= sizeof(WNODE_HEADER) && len >= needBytes && off <= bufSize && needBytes <= (bufSize - off)) {
            RtlCopyMemory(outBuf, raw + off, needBytes);
        } else {
            st = STATUS_UNSUCCESSFUL;
        }
    }
    ExFreePoolWithTag(raw, 'rB7Y');
    return st;
}

static BOOLEAN QueryInternalMonitorPercent(UCHAR *outPct) {
    PVOID connBlock = NULL;
    PVOID brtBlock  = NULL;
    PWSTR symLinks  = NULL;
    BOOLEAN foundAny = FALSE;
    UCHAR fallbackPct = 0;
    BOOLEAN foundInternal = FALSE;

    if (!NT_SUCCESS(IoWMIOpenBlock((LPGUID)&kWmiBrightGuid, WMIGUID_QUERY, &brtBlock))) {
        return FALSE;
    }
    (void)IoWMIOpenBlock((LPGUID)&kWmiConnGuid, WMIGUID_QUERY, &connBlock);

    if (NT_SUCCESS(IoGetDeviceInterfaces(&kMonitorIfaceGuid, NULL, 0, &symLinks)) && symLinks) {
        for (PWSTR cur = symLinks; *cur != L'\0'; cur += wcslen(cur) + 1) {
            UNICODE_STRING uLink;
            RtlInitUnicodeString(&uLink, cur);
            PFILE_OBJECT fObj = NULL;
            PDEVICE_OBJECT dObj = NULL;
            if (!NT_SUCCESS(IoGetDeviceObjectPointer(&uLink, FILE_READ_ATTRIBUTES, &fObj, &dObj))) {
                continue;
            }
            PDEVICE_OBJECT pdo = IoGetDeviceAttachmentBaseRef(dObj);
            UNICODE_STRING instName;
            RtlZeroMemory(&instName, sizeof(instName));
            NTSTATUS stName = IoWMIDeviceObjectToInstanceName(brtBlock, pdo, &instName);
            ObDereferenceObject(pdo);
            ObDereferenceObject(fObj);

            if (NT_SUCCESS(stName) && instName.Buffer) {
                UCHAR pct = 0xFF;
                if (NT_SUCCESS(QueryWmiSingleData(brtBlock, &instName, &pct, 1)) && pct <= 100u) {
                    ULONG vot = 0;
                    if (connBlock && NT_SUCCESS(QueryWmiSingleData(connBlock, &instName, &vot, 4)) && vot == VOT_INTERN) {
                        *outPct = pct;
                        foundInternal = TRUE;
                    } else if (!foundAny) {
                        fallbackPct = pct;
                        foundAny = TRUE;
                    }
                }
                ExFreePool(instName.Buffer);
            }
            if (foundInternal) break;
        }
        ExFreePool(symLinks);
    }

    if (connBlock) ObDereferenceObject(connBlock);
    ObDereferenceObject(brtBlock);

    if (foundInternal) return TRUE;
    if (foundAny) {
        *outPct = fallbackPct;
        return TRUE;
    }
    return FALSE;
}

// Called only with HwLock held. Recovery does not depend on the key driver.
static unsigned RestoreLocked(AUX_BRIGHT_CTX *ctx) {
    if(!ctx->blank.blank)return Y_OK;
    unsigned res=OperateHwLocked(ctx,3,0);
    if(!ctx->blank.blank){
        ctx->LastHw=(UINT16)ctx->blank.saved;
        ctx->HasSynced=TRUE;
        ctx->RestoreDue=0;
    }else if(ctx->RestoreTries<6){
        ctx->RestoreTries++;
        ctx->RestoreDue=KeQueryInterruptTime()/10000+300;
        WdfTimerStart(ctx->RestoreTimer,WDF_REL_TIMEOUT_IN_MS(310));
    }
    return res;
}
static VOID RestoreTimeout(WDFTIMER timer){
    AUX_BRIGHT_CTX *ctx=AuxBrightGetCtx((WDFDEVICE)WdfTimerGetParentObject(timer));
    WdfWaitLockAcquire(ctx->HwLock,NULL);
    if(ctx->Active&&ctx->blank.blank&&ctx->RestoreDue&&KeQueryInterruptTime()/10000>=ctx->RestoreDue)
        ctx->Diag.result=RestoreLocked(ctx);
    WdfWaitLockRelease(ctx->HwLock);
}
static void SyncHardwareNow(AUX_BRIGHT_CTX *ctx) {
    if (!ctx->Active || !ctx->DisplayOn) return;
    UCHAR pct = 0;
    if (!QueryInternalMonitorPercent(&pct)) {
        if (InterlockedDecrement(&ctx->RetryLeft) >= 0) {
            WdfTimerStart(ctx->RetryTimer, WDF_REL_TIMEOUT_IN_MS(500));
        }
        return;
    }
    UINT16 targetHw = kPctToHw[pct];

    WdfWaitLockAcquire(ctx->HwLock, NULL);
    if(ctx->blank.blank&&ctx->Active&&ctx->CurrentPct!=pct)(void)RestoreLocked(ctx);
    ctx->CurrentPct = pct;
    if (ctx->Active && ctx->DisplayOn && !ctx->blank.blank && (!ctx->HasSynced || ctx->LastHw != targetHw)) {
        ctx->Diag.version = Y_VERSION;
        unsigned res = OperateHwLocked(ctx, 1, targetHw);
        ctx->Diag.result = res;
        if (res == Y_OK) {
            ctx->LastHw = targetHw;
            ctx->HasSynced = TRUE;
            ctx->Diag.good++;
        } else {
            ctx->Diag.bad++;
            if (InterlockedDecrement(&ctx->RetryLeft) >= 0) {
                WdfTimerStart(ctx->RetryTimer, WDF_REL_TIMEOUT_IN_MS(200));
            }
        }
    }
    WdfWaitLockRelease(ctx->HwLock);
}

static VOID EvtSyncWorkItem(WDFWORKITEM workItem) {
    AUX_BRIGHT_CTX *ctx = AuxBrightGetCtx(WdfWorkItemGetParentObject(workItem));
    SyncHardwareNow(ctx);
}

static VOID EvtRetryTimer(WDFTIMER timer) {
    AUX_BRIGHT_CTX *ctx = AuxBrightGetCtx(WdfTimerGetParentObject(timer));
    if (ExAcquireRundownProtection(&ctx->Rundown)) {
        WdfWorkItemEnqueue(ctx->SyncWork);
        ExReleaseRundownProtection(&ctx->Rundown);
    }
}

static VOID OnWmiBrightnessEvent(PVOID Wnode, PVOID Context) {
    UNREFERENCED_PARAMETER(Wnode);
    AUX_BRIGHT_CTX *ctx = (AUX_BRIGHT_CTX *)Context;
    if (!ExAcquireRundownProtection(&ctx->Rundown)) return;
    InterlockedIncrement(&ctx->Events);
    InterlockedExchange(&ctx->RetryLeft, 4);
    WdfWorkItemEnqueue(ctx->SyncWork);
    ExReleaseRundownProtection(&ctx->Rundown);
}

static NTSTATUS OnMonitorInterfaceChange(PVOID NotificationStructure, PVOID Context) {
    UNREFERENCED_PARAMETER(NotificationStructure);
    AUX_BRIGHT_CTX *ctx = (AUX_BRIGHT_CTX *)Context;
    if (ExAcquireRundownProtection(&ctx->Rundown)) {
        InterlockedExchange(&ctx->RetryLeft, 8);
        WdfWorkItemEnqueue(ctx->SyncWork);
        ExReleaseRundownProtection(&ctx->Rundown);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS OnDisplayStatePowerCallback(
    LPCGUID SettingGuid,
    PVOID Value,
    ULONG ValueLength,
    PVOID Context)
{
    if (!SettingGuid || !Value || ValueLength < sizeof(ULONG) || !Context) {
        return STATUS_SUCCESS;
    }
    if (!IsEqualGUID(SettingGuid, &kConsoleDisplayStateGuid)) {
        return STATUS_SUCCESS;
    }
    AUX_BRIGHT_CTX *ctx = (AUX_BRIGHT_CTX *)Context;
    if (!ExAcquireRundownProtection(&ctx->Rundown)) {
        return STATUS_SUCCESS;
    }
    ULONG state = *(const ULONG *)Value; /* 0 = off, 1 = on, 2 = dimmed */
    WdfWaitLockAcquire(ctx->HwLock, NULL);
    ctx->DisplayOn = (state != 0);
    ctx->HasSynced = FALSE; /* Always re-apply to AW99706A on wake */
    WdfWaitLockRelease(ctx->HwLock);

    if (state != 0) {
        InterlockedExchange(&ctx->RetryLeft, 10);
        WdfWorkItemEnqueue(ctx->SyncWork);
        WdfTimerStart(ctx->RetryTimer, WDF_REL_TIMEOUT_IN_MS(80));
    }
    ExReleaseRundownProtection(&ctx->Rundown);
    return STATUS_SUCCESS;
}

/* ---------------- Y_LIGHT_GUID Diagnostic / Direct Control IOCTL ---------------- */
static VOID EvtIoDeviceControl(
    WDFQUEUE queue,
    WDFREQUEST request,
    size_t outSize,
    size_t inSize,
    ULONG code)
{
    Request *in = NULL;
    Diagnostics *out = NULL;
    AUX_BRIGHT_CTX *ctx = AuxBrightGetCtx(WdfIoQueueGetDevice(queue));
    if (code != Y_CONTROL || inSize != sizeof(Request) || outSize != sizeof(Diagnostics) ||
        !NT_SUCCESS(WdfRequestRetrieveInputBuffer(request, sizeof(Request), (PVOID *)&in, NULL)) ||
        !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(request, sizeof(Diagnostics), (PVOID *)&out, NULL)) ||
        in->version != Y_VERSION) {
        WdfRequestComplete(request, STATUS_INVALID_PARAMETER);
        return;
    }
    Request req = *in;
    WdfWaitLockAcquire(ctx->HwLock, NULL);
    NTSTATUS st = STATUS_SUCCESS;
    if (!ctx->Active) {
        st = STATUS_DEVICE_NOT_READY;
    } else if (req.command == Y_STATUS) {
        ctx->Diag.version = Y_VERSION;
        ctx->Diag.running = ctx->DisplayOn ? 1u : 0u;
    } else if (req.value==Y_BLANK_ABI && (req.command==Y_BLANK_TOGGLE||req.command==Y_BLANK_SAFE||
               req.command==Y_BLANK_RESTORE) && WdfRequestGetRequestorMode(request)==KernelMode) {
        ctx->Diag.version=Y_VERSION;
        ctx->RestoreTries=0;
        if(ctx->blank.blank||req.command==Y_BLANK_RESTORE){
            ctx->Diag.result=RestoreLocked(ctx);
        }else if(!ctx->DisplayOn){
            ctx->Diag.result=Y_NOT_RUNNING;
        }else{
            ctx->Diag.result=OperateHwLocked(ctx,2,0);
            if(ctx->blank.blank){
                ctx->RestoreDue=0;
                if(req.command==Y_BLANK_SAFE||ctx->Diag.result!=Y_OK){
                    ctx->RestoreDue=KeQueryInterruptTime()/10000+8000;
                    WdfTimerStart(ctx->RestoreTimer,WDF_REL_TIMEOUT_IN_MS(8020));
                }
            }
        }
        ctx->Diag.flip=ctx->blank.blank;
    } else if (req.command == Y_PROBE || req.command == Y_LEVEL) {
        if(req.command==Y_LEVEL&&ctx->blank.blank&&req.value>=10&&req.value<=Y700_BL_MAX_LEVEL)
            (void)RestoreLocked(ctx);
        ctx->Diag.version = Y_VERSION;
        ctx->Diag.result = OperateHwLocked(ctx, req.command == Y_LEVEL, req.value);
        if (req.command == Y_LEVEL && ctx->Diag.result == Y_OK) {
            ctx->LastHw = (UINT16)req.value;
            ctx->HasSynced = TRUE;
        }
    } else {
        st = STATUS_INVALID_DEVICE_REQUEST;
    }
    ctx->Diag.contacts = ctx->CurrentPct;
    ctx->Diag.reports  = (uint32_t)InterlockedCompareExchange(&ctx->Events, 0, 0);
    if (NT_SUCCESS(st)) *out = ctx->Diag;
    WdfWaitLockRelease(ctx->HwLock);
    WdfRequestCompleteWithInformation(request, st, NT_SUCCESS(st) ? sizeof(*out) : 0);
}

/* ---------------- KMDF PnP & Power Lifecycle ---------------- */
static NTSTATUS EvtPrepareHardware(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated) {
    UNREFERENCED_PARAMETER(raw);
    UNREFERENCED_PARAMETER(translated);
    AUX_BRIGHT_CTX *ctx = AuxBrightGetCtx(device);
    for (unsigned i = 0; i < 2; i++) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = (LONGLONG)(Y700_TLMM_BASE + (uint64_t)PAGE_BYTES * kBlPins[i]);
        ctx->Pin[i] = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
        if (!ctx->Pin[i]) {
            if (i == 1 && ctx->Pin[0]) {
                MmUnmapIoSpace((PVOID)ctx->Pin[0], PAGE_BYTES);
                ctx->Pin[0] = NULL;
            }
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtReleaseHardware(WDFDEVICE device, WDFCMRESLIST translated) {
    UNREFERENCED_PARAMETER(translated);
    AUX_BRIGHT_CTX *ctx = AuxBrightGetCtx(device);
    for (unsigned i = 0; i < 2; i++) {
        if (ctx->Pin[i]) {
            MmUnmapIoSpace((PVOID)ctx->Pin[i], PAGE_BYTES);
            ctx->Pin[i] = NULL;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Entry(WDFDEVICE device, WDF_POWER_DEVICE_STATE prevState) {
    UNREFERENCED_PARAMETER(prevState);
    AUX_BRIGHT_CTX *ctx = AuxBrightGetCtx(device);
    ExReInitializeRundownProtection(&ctx->Rundown);
    ctx->Active = TRUE;
    ctx->DisplayOn = TRUE;
    ctx->HasSynced = FALSE;
    InterlockedExchange(&ctx->RetryLeft, 12);

    if (NT_SUCCESS(IoWMIOpenBlock((LPGUID)&kWmiBrightEvtGuid, WMIGUID_NOTIFICATION, &ctx->WmiEvtBlock))) {
        if (!NT_SUCCESS(IoWMISetNotificationCallback(ctx->WmiEvtBlock, OnWmiBrightnessEvent, ctx))) {
            ObDereferenceObject(ctx->WmiEvtBlock);
            ctx->WmiEvtBlock = NULL;
        }
    }

    (void)IoRegisterPlugPlayNotification(
        EventCategoryDeviceInterfaceChange,
        PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
        (PVOID)&kMonitorIfaceGuid,
        WdfDriverWdmGetDriverObject(WdfDeviceGetDriver(device)),
        OnMonitorInterfaceChange,
        ctx,
        &ctx->PnpNotifyEntry);

    (void)PoRegisterPowerSettingCallback(
        WdfDeviceWdmGetDeviceObject(device),
        &kConsoleDisplayStateGuid,
        OnDisplayStatePowerCallback,
        ctx,
        &ctx->PwrNotifyHandle);

    WdfWorkItemEnqueue(ctx->SyncWork);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Exit(WDFDEVICE device, WDF_POWER_DEVICE_STATE targetState) {
    UNREFERENCED_PARAMETER(targetState);
    AUX_BRIGHT_CTX *ctx = AuxBrightGetCtx(device);

    WdfWaitLockAcquire(ctx->HwLock, NULL);
    if(ctx->blank.blank)(void)RestoreLocked(ctx);
    ctx->Active = FALSE;
    RestorePins(ctx);
    WdfWaitLockRelease(ctx->HwLock);

    WdfTimerStop(ctx->RestoreTimer, TRUE);
    WdfTimerStop(ctx->RetryTimer, TRUE);

    if (ctx->PwrNotifyHandle) {
        (void)PoUnregisterPowerSettingCallback(ctx->PwrNotifyHandle);
        ctx->PwrNotifyHandle = NULL;
    }
    if (ctx->PnpNotifyEntry) {
        (void)IoUnregisterPlugPlayNotificationEx(ctx->PnpNotifyEntry);
        ctx->PnpNotifyEntry = NULL;
    }
    if (ctx->WmiEvtBlock) {
        ObDereferenceObject(ctx->WmiEvtBlock);
        ctx->WmiEvtBlock = NULL;
    }

    ExWaitForRundownProtectionRelease(&ctx->Rundown);
    WdfWorkItemFlush(ctx->SyncWork);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT init) {
    UNREFERENCED_PARAMETER(driver);

    WDF_PNPPOWER_EVENT_CALLBACKS pnpCb;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCb);
    pnpCb.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnpCb.EvtDeviceReleaseHardware = EvtReleaseHardware;
    pnpCb.EvtDeviceD0Entry         = EvtD0Entry;
    pnpCb.EvtDeviceD0Exit          = EvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnpCb);

    WdfDeviceInitSetDeviceType(init, FILE_DEVICE_UNKNOWN);
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, TRUE);

    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, AUX_BRIGHT_CTX);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;

    WDFDEVICE device = NULL;
    NTSTATUS st = WdfDeviceCreate(&init, &attrs, &device);
    if (!NT_SUCCESS(st)) return st;

    AUX_BRIGHT_CTX *ctx = AuxBrightGetCtx(device);
    ctx->Device = device;
    ctx->CurrentPct = 55;
    ctx->Diag.version = Y_VERSION;
    ExInitializeRundownProtection(&ctx->Rundown);

    WDF_OBJECT_ATTRIBUTES lockAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
    lockAttrs.ParentObject = device;
    st = WdfWaitLockCreate(&lockAttrs, &ctx->HwLock);
    if (!NT_SUCCESS(st)) return st;

    WDF_WORKITEM_CONFIG wiCfg;
    WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtSyncWorkItem);
    WDF_OBJECT_ATTRIBUTES wiAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
    wiAttrs.ParentObject = device;
    st = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->SyncWork);
    if (!NT_SUCCESS(st)) return st;

    WDF_TIMER_CONFIG tmCfg;
    WDF_TIMER_CONFIG_INIT(&tmCfg, EvtRetryTimer);
    tmCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES tmAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&tmAttrs);
    tmAttrs.ParentObject = device;
    tmAttrs.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfTimerCreate(&tmCfg, &tmAttrs, &ctx->RetryTimer);
    if (!NT_SUCCESS(st)) return st;

    WDF_TIMER_CONFIG_INIT(&tmCfg,RestoreTimeout);
    tmCfg.AutomaticSerialization=FALSE;
    st=WdfTimerCreate(&tmCfg,&tmAttrs,&ctx->RestoreTimer);
    if(!NT_SUCCESS(st))return st;

    WDF_IO_QUEUE_CONFIG qCfg;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchSequential);
    qCfg.EvtIoDeviceControl = EvtIoDeviceControl;
    st = WdfIoQueueCreate(device, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) return st;

    return WdfDeviceCreateDeviceInterface(device, &kLightGuid, NULL);
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(PDRIVER_OBJECT driverObj, PUNICODE_STRING regPath) {
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(driverObj, regPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
