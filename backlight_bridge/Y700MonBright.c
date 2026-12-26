/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Y700MonBright.sys — KMDF Monitor LowerFilter for Lenovo Legion Y700 Gen 4 (TB322FU).
 *
 * Sits cleanly underneath inbox monitor.sys on DISPLAY\DEFAULT_MONITOR and answers
 * Windows 11's native IOCTL_PANEL_* / IOCTL_VIDEO_* brightness requests by forwarding
 * them to the existing AW99706A hardware driver (Y700Backlight.sys, Y_LIGHT_GUID).
 *
 * All non-brightness IOCTLs, internal IOCTLs, PnP, and Power IRPs pass straight
 * through untouched to BasicDisplay / dxgkrnl.
 */
#include <ntddk.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".wdfctx"
#include <wdf.h>
#include <ntddvdeo.h>
#include "../drivers/common/api.h"

/* Verify struct sizes match monitor.sys (ARM64 Windows 11 26100/26300) byte-for-byte. */
C_ASSERT(sizeof(PANEL_QUERY_BRIGHTNESS_CAPS) == 8);
C_ASSERT(sizeof(PANEL_QUERY_BRIGHTNESS_RANGES) == 0xD0);
C_ASSERT(sizeof(PANEL_GET_BRIGHTNESS) == 0x0C);
C_ASSERT(sizeof(PANEL_SET_BRIGHTNESS) == 0x20);
C_ASSERT(sizeof(PANEL_SET_BRIGHTNESS_STATE) == 4);
C_ASSERT(sizeof(PANEL_SET_BACKLIGHT_OPTIMIZATION) == 4);

static const GUID kLightGuid = Y_LIGHT_GUID;

/*
 * Perceptual gamma ~2.2 LUT mapping Windows brightness percentage (0..100) to
 * AW99706A 12-bit register values (12..4095). Minimum is 12 (>= 10 safety floor
 * enforced by Y700Backlight.sys) so 0% is very dim but never dark/locked out.
 */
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

typedef struct _MON_BRIGHT_CTX {
    WDFWAITLOCK Lock;
    UCHAR CurrentPct;
    UINT16 LastHw;
    BOOLEAN HasSynced;
} MON_BRIGHT_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MON_BRIGHT_CTX, MonBrightGetCtx)

static UCHAR HwToPercent(UINT16 hw)
{
    UCHAR best = 0;
    ULONG bestDiff = 0xFFFFFFFFu;
    for (UCHAR i = 0; i <= 100; ++i) {
        ULONG diff = (hw >= kPctToHw[i]) ? (ULONG)(hw - kPctToHw[i])
                                         : (ULONG)(kPctToHw[i] - hw);
        if (diff < bestDiff) {
            bestDiff = diff;
            best = i;
        }
    }
    return best;
}

static NTSTATUS CallBacklightDriver(ULONG command, ULONG value, Diagnostics *outDiag)
{
    PWSTR symLinkList = NULL;
    NTSTATUS st = IoGetDeviceInterfaces(&kLightGuid, NULL, 0, &symLinkList);
    if (!NT_SUCCESS(st) || !symLinkList) {
        return NT_SUCCESS(st) ? STATUS_DEVICE_NOT_READY : st;
    }
    if (symLinkList[0] == L'\0') {
        ExFreePool(symLinkList);
        return STATUS_DEVICE_NOT_READY;
    }

    UNICODE_STRING devName;
    RtlInitUnicodeString(&devName, symLinkList);

    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &devName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    HANDLE hFile = NULL;
    IO_STATUS_BLOCK iosb;
    RtlZeroMemory(&iosb, sizeof(iosb));

    st = ZwCreateFile(
        &hFile,
        GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
        NULL,
        0);

    ExFreePool(symLinkList);

    if (!NT_SUCCESS(st)) {
        return st;
    }

    Request req;
    req.version = Y_VERSION;
    req.command = command;
    req.value = value;

    RtlZeroMemory(outDiag, sizeof(*outDiag));
    RtlZeroMemory(&iosb, sizeof(iosb));

    st = ZwDeviceIoControlFile(
        hFile,
        NULL,
        NULL,
        NULL,
        &iosb,
        Y_CONTROL,
        &req,
        sizeof(req),
        outDiag,
        sizeof(*outDiag));

    ZwClose(hFile);

    if (!NT_SUCCESS(st)) {
        return st;
    }
    if (outDiag->result != Y_OK) {
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}

static UCHAR QueryCurrentPercent(MON_BRIGHT_CTX *ctx)
{
    WdfWaitLockAcquire(ctx->Lock, NULL);
    Diagnostics diag;
    if (NT_SUCCESS(CallBacklightDriver(Y_PROBE, 0, &diag)) &&
        diag.level >= 10u && diag.level <= Y700_BL_MAX_LEVEL) {
        UINT16 hw = (UINT16)diag.level;
        if (!ctx->HasSynced || hw != ctx->LastHw) {
            ctx->LastHw = hw;
            ctx->CurrentPct = HwToPercent(hw);
            ctx->HasSynced = TRUE;
        }
    }
    UCHAR pct = ctx->CurrentPct;
    WdfWaitLockRelease(ctx->Lock);
    return pct;
}

static VOID ApplyPercent(MON_BRIGHT_CTX *ctx, UCHAR pct)
{
    if (pct > 100u) {
        pct = 100u;
    }
    UINT16 targetHw = kPctToHw[pct];

    WdfWaitLockAcquire(ctx->Lock, NULL);
    ctx->CurrentPct = pct;
    if (!ctx->HasSynced || ctx->LastHw != targetHw) {
        Diagnostics diag;
        if (NT_SUCCESS(CallBacklightDriver(Y_LEVEL, targetHw, &diag))) {
            ctx->LastHw = targetHw;
            ctx->HasSynced = TRUE;
        }
    }
    WdfWaitLockRelease(ctx->Lock);
}

static VOID ForwardAndForget(WDFDEVICE device, WDFREQUEST request)
{
    WDF_REQUEST_SEND_OPTIONS opts;
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_SEND_AND_FORGET);

    WdfRequestFormatRequestUsingCurrentType(request);
    if (!WdfRequestSend(request, WdfDeviceGetIoTarget(device), &opts)) {
        NTSTATUS st = WdfRequestGetStatus(request);
        WdfRequestComplete(request, st);
    }
}

static VOID EvtIoDeviceControl(
    WDFQUEUE queue,
    WDFREQUEST request,
    size_t outputBufferLength,
    size_t inputBufferLength,
    ULONG ioControlCode)
{
    WDFDEVICE device = WdfIoQueueGetDevice(queue);
    MON_BRIGHT_CTX *ctx = MonBrightGetCtx(device);
    NTSTATUS st = STATUS_SUCCESS;
    size_t info = 0;

    switch (ioControlCode) {
    case IOCTL_PANEL_QUERY_BRIGHTNESS_CAPS: {
        PPANEL_QUERY_BRIGHTNESS_CAPS out = NULL;
        st = WdfRequestRetrieveOutputBuffer(request, sizeof(*out), (PVOID *)&out, NULL);
        if (NT_SUCCESS(st)) {
            RtlZeroMemory(out, sizeof(*out));
            out->Version = BRIGHTNESS_INTERFACE_VERSION_2;
            out->Value = 0;
            info = sizeof(*out);
        }
        WdfRequestCompleteWithInformation(request, st, info);
        return;
    }

    case IOCTL_PANEL_QUERY_BRIGHTNESS_RANGES: {
        PPANEL_QUERY_BRIGHTNESS_RANGES out = NULL;
        st = WdfRequestRetrieveOutputBuffer(request, sizeof(*out), (PVOID *)&out, NULL);
        if (NT_SUCCESS(st)) {
            RtlZeroMemory(out, sizeof(*out));
            out->Version = BRIGHTNESS_INTERFACE_VERSION_2;
            out->BrightnessLevel.Count = 101;
            for (UCHAR i = 0; i <= 100; ++i) {
                out->BrightnessLevel.Level[i] = i;
            }
            info = sizeof(*out);
        }
        WdfRequestCompleteWithInformation(request, st, info);
        return;
    }

    case IOCTL_PANEL_GET_BRIGHTNESS: {
        PPANEL_GET_BRIGHTNESS out = NULL;
        st = WdfRequestRetrieveOutputBuffer(request, sizeof(*out), (PVOID *)&out, NULL);
        if (NT_SUCCESS(st)) {
            RtlZeroMemory(out, sizeof(*out));
            out->Version = BRIGHTNESS_INTERFACE_VERSION_2;
            out->Level = QueryCurrentPercent(ctx);
            info = sizeof(*out);
        }
        WdfRequestCompleteWithInformation(request, st, info);
        return;
    }

    case IOCTL_PANEL_SET_BRIGHTNESS: {
        PPANEL_SET_BRIGHTNESS in = NULL;
        size_t reqMin = RTL_SIZEOF_THROUGH_FIELD(PANEL_SET_BRIGHTNESS, Level);
        st = WdfRequestRetrieveInputBuffer(request, reqMin, (PVOID *)&in, NULL);
        if (NT_SUCCESS(st)) {
            ApplyPercent(ctx, in->Level);
            info = 0;
        }
        WdfRequestCompleteWithInformation(request, st, info);
        return;
    }

    case IOCTL_PANEL_SET_BRIGHTNESS_STATE: {
        if (inputBufferLength < sizeof(PANEL_SET_BRIGHTNESS_STATE)) {
            st = STATUS_BUFFER_TOO_SMALL;
        }
        WdfRequestCompleteWithInformation(request, st, 0);
        return;
    }

    case IOCTL_PANEL_SET_BACKLIGHT_OPTIMIZATION: {
        if (inputBufferLength < sizeof(PANEL_SET_BACKLIGHT_OPTIMIZATION)) {
            st = STATUS_BUFFER_TOO_SMALL;
        }
        WdfRequestCompleteWithInformation(request, st, 0);
        return;
    }

    case IOCTL_VIDEO_QUERY_SUPPORTED_BRIGHTNESS: {
        PUCHAR out = NULL;
        if (outputBufferLength < 101) {
            WdfRequestCompleteWithInformation(request, STATUS_BUFFER_TOO_SMALL, 0);
            return;
        }
        st = WdfRequestRetrieveOutputBuffer(request, 101, (PVOID *)&out, NULL);
        if (NT_SUCCESS(st)) {
            for (UCHAR i = 0; i <= 100; ++i) {
                out[i] = i;
            }
            info = 101;
        }
        WdfRequestCompleteWithInformation(request, st, info);
        return;
    }

    case IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS: {
        PDISPLAY_BRIGHTNESS out = NULL;
        st = WdfRequestRetrieveOutputBuffer(request, sizeof(*out), (PVOID *)&out, NULL);
        if (NT_SUCCESS(st)) {
            UCHAR pct = QueryCurrentPercent(ctx);
            out->ucDisplayPolicy = DISPLAYPOLICY_BOTH;
            out->ucACBrightness = pct;
            out->ucDCBrightness = pct;
            info = sizeof(*out);
        }
        WdfRequestCompleteWithInformation(request, st, info);
        return;
    }

    case IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS: {
        PDISPLAY_BRIGHTNESS in = NULL;
        st = WdfRequestRetrieveInputBuffer(request, sizeof(*in), (PVOID *)&in, NULL);
        if (NT_SUCCESS(st)) {
            UCHAR pct = (in->ucDisplayPolicy == DISPLAYPOLICY_DC) ? in->ucDCBrightness
                                                                  : in->ucACBrightness;
            ApplyPercent(ctx, pct);
            info = 0;
        }
        WdfRequestCompleteWithInformation(request, st, info);
        return;
    }

    default:
        ForwardAndForget(device, request);
        return;
    }
}

/* Internal monitor PDO query sent by monitor.sys (0x1400130d8):
 * METHOD_NEITHER, outLen = 0x28, outBuf[+0x14] = VideoOutputTechnology.
 */
#define IOCTL_MONITOR_QUERY_PDO_INFO 0x00232407u
#define Y_VOT_OTHER                  0xFFFFFFFFu
#define Y_VOT_INTERNAL               0x80000000u

static VOID EvtIoInternalDeviceControl(
    WDFQUEUE queue,
    WDFREQUEST request,
    size_t outputBufferLength,
    size_t inputBufferLength,
    ULONG ioControlCode)
{
    UNREFERENCED_PARAMETER(inputBufferLength);
    WDFDEVICE device = WdfIoQueueGetDevice(queue);

    if (ioControlCode == IOCTL_MONITOR_QUERY_PDO_INFO && outputBufferLength >= 0x18) {
        WDF_REQUEST_SEND_OPTIONS opts;
        WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_SYNCHRONOUS);
        WdfRequestFormatRequestUsingCurrentType(request);
        if (WdfRequestSend(request, WdfDeviceGetIoTarget(device), &opts)) {
            NTSTATUS st = WdfRequestGetStatus(request);
            ULONG_PTR info = WdfRequestGetInformation(request);
            if (NT_SUCCESS(st)) {
                PIRP irp = WdfRequestWdmGetIrp(request);
                PULONG outWords = (PULONG)irp->UserBuffer;
                if (outWords && outWords[5] == Y_VOT_OTHER) {
                    outWords[5] = Y_VOT_INTERNAL;
                }
            }
            WdfRequestCompleteWithInformation(request, st, info);
            return;
        }
        WdfRequestComplete(request, WdfRequestGetStatus(request));
        return;
    }

    ForwardAndForget(device, request);
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT deviceInit)
{
    UNREFERENCED_PARAMETER(driver);

    WdfFdoInitSetFilter(deviceInit);

    WDF_OBJECT_ATTRIBUTES devAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, MON_BRIGHT_CTX);

    WDFDEVICE device = NULL;
    NTSTATUS st = WdfDeviceCreate(&deviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    MON_BRIGHT_CTX *ctx = MonBrightGetCtx(device);
    ctx->CurrentPct = 73;
    ctx->LastHw = 0;
    ctx->HasSynced = FALSE;

    WDF_OBJECT_ATTRIBUTES lockAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
    lockAttrs.ParentObject = device;
    st = WdfWaitLockCreate(&lockAttrs, &ctx->Lock);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    WDF_IO_QUEUE_CONFIG queueCfg;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueCfg, WdfIoQueueDispatchParallel);
    queueCfg.EvtIoDeviceControl = EvtIoDeviceControl;
    queueCfg.EvtIoInternalDeviceControl = EvtIoInternalDeviceControl;

    WDF_OBJECT_ATTRIBUTES queueAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&queueAttrs);
    queueAttrs.ExecutionLevel = WdfExecutionLevelPassive;

    st = WdfIoQueueCreate(device, &queueCfg, &queueAttrs, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    return STATUS_SUCCESS;
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(PDRIVER_OBJECT driverObject, PUNICODE_STRING registryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(driverObject, registryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
