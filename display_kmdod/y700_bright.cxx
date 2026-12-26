/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Native WDDM DXGK_BRIGHTNESS_INTERFACE (v1 + v2) for Lenovo Legion Y700 Gen 4 (TB322FU).
 * Bridges dxgkrnl / monitor.sys / Windows 11 DisplayEnhancementService directly to
 * the existing AW99706A I2C backlight driver (Y700Backlight.sys, Y_LIGHT_GUID).
 */
#include "BDD.hxx"

extern "C" {
#include "../drivers/common/api.h"
}

static const GUID kLightGuid = Y_LIGHT_GUID;
static const GUID kBrightnessGuid1 = { 0xFDE5BBA4, 0xB3F9, 0x46FB, { 0xBD, 0xAA, 0x07, 0x28, 0xCE, 0x31, 0x00, 0xB4 } };
static const GUID kBrightnessGuid2 = { 0x148A3C98, 0x0ECD, 0x465A, { 0xB6, 0x34, 0xB0, 0x5F, 0x19, 0x5F, 0x77, 0x39 } };

/* Perceptual gamma ~2.2 LUT: 0..100% -> AW99706A 12..4095 (always >= 10 safety floor). */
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

static KMUTEX g_BrightLock;
static LONG g_BrightLockInit = 0;
static UCHAR g_CurrentPct = 75;
static UINT16 g_LastHw = 0;
static BOOLEAN g_HasSynced = FALSE;

#pragma code_seg("PAGE")

VOID Y700DispLog(_In_ PCSTR Tag, _In_ ULONG A, _In_ ULONGLONG B, _In_ ULONG C, _In_ ULONG D)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Tag);
    UNREFERENCED_PARAMETER(A);
    UNREFERENCED_PARAMETER(B);
    UNREFERENCED_PARAMETER(C);
    UNREFERENCED_PARAMETER(D);
}

static VOID EnsureBrightLock(VOID)
{
    PAGED_CODE();
    if (InterlockedCompareExchange(&g_BrightLockInit, 1, 0) == 0) {
        KeInitializeMutex(&g_BrightLock, 0);
        InterlockedExchange(&g_BrightLockInit, 2);
    } else {
        while (InterlockedCompareExchange(&g_BrightLockInit, 2, 2) != 2) {
            LARGE_INTEGER tiny;
            tiny.QuadPart = -10000; /* 1 ms */
            KeDelayExecutionThread(KernelMode, FALSE, &tiny);
        }
    }
}

static VOID AcquireBrightLock(VOID)
{
    PAGED_CODE();
    EnsureBrightLock();
    KeWaitForSingleObject(&g_BrightLock, Executive, KernelMode, FALSE, NULL);
}

static VOID ReleaseBrightLock(VOID)
{
    PAGED_CODE();
    KeReleaseMutex(&g_BrightLock, FALSE);
}

static UCHAR HwToPercent(UINT16 hw)
{
    PAGED_CODE();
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

static NTSTATUS CallBacklightDriver(ULONG command, ULONG value, Diagnostics* outDiag)
{
    PAGED_CODE();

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

static VOID NTAPI Y700BrightRef(_In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
}

static VOID NTAPI Y700BrightDeref(_In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
}

static NTSTATUS NTAPI Y700GetPossibleBrightness(
    _In_ PVOID Context,
    _In_ ULONG BufferSize,
    _Out_ PUCHAR LevelCount,
    _Out_writes_bytes_to_(BufferSize, *LevelCount) PUCHAR BrightnessLevels)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Context);

    if (!LevelCount || !BrightnessLevels) {
        return STATUS_INVALID_PARAMETER;
    }
    if (BufferSize < 101) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    for (UCHAR i = 0; i <= 100; ++i) {
        BrightnessLevels[i] = i;
    }
    *LevelCount = 101;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI Y700GetBrightness(
    _In_ PVOID Context,
    _Out_ PUCHAR Brightness)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Context);

    if (!Brightness) {
        return STATUS_INVALID_PARAMETER;
    }

    AcquireBrightLock();

    Diagnostics diag;
    if (NT_SUCCESS(CallBacklightDriver(Y_PROBE, 0, &diag)) &&
        diag.level >= 10u && diag.level <= Y700_BL_MAX_LEVEL) {
        UINT16 hw = (UINT16)diag.level;
        if (!g_HasSynced || hw != g_LastHw) {
            g_LastHw = hw;
            g_CurrentPct = HwToPercent(hw);
            g_HasSynced = TRUE;
        }
    }
    *Brightness = g_CurrentPct;

    ReleaseBrightLock();
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI Y700SetBrightness(
    _In_ PVOID Context,
    _In_ UCHAR Brightness)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Context);

    UCHAR pct = (Brightness > 100u) ? 100u : Brightness;
    UINT16 targetHw = kPctToHw[pct];

    AcquireBrightLock();

    g_CurrentPct = pct;
    if (!g_HasSynced || g_LastHw != targetHw) {
        Diagnostics diag;
        if (NT_SUCCESS(CallBacklightDriver(Y_LEVEL, targetHw, &diag))) {
            g_LastHw = targetHw;
            g_HasSynced = TRUE;
        }
    }

    ReleaseBrightLock();
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI Y700GetBrightnessCaps(
    _In_ PVOID Context,
    _Out_ DXGK_BRIGHTNESS_CAPS* BrightnessCaps)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Context);

    if (!BrightnessCaps) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(BrightnessCaps, sizeof(*BrightnessCaps));
    BrightnessCaps->SmoothBrightness = 0;
    BrightnessCaps->AdaptiveBrightness = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI Y700SetBrightnessState(
    _In_ PVOID Context,
    _In_ DXGK_BRIGHTNESS_STATE* BrightnessState)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(BrightnessState);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI Y700SetBacklightOptimization(
    _In_ PVOID Context,
    _In_ DXGK_BACKLIGHT_OPTIMIZATION_LEVEL OptimizationLevel)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(OptimizationLevel);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI Y700GetBacklightReduction(
    _In_ PVOID Context,
    _Out_ DXGK_BACKLIGHT_INFO* BacklightInfo)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Context);

    if (!BacklightInfo) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(BacklightInfo, sizeof(*BacklightInfo));

    AcquireBrightLock();
    USHORT lvl = (USHORT)g_CurrentPct * 100u;
    ReleaseBrightLock();

    BacklightInfo->BacklightUsersetting = lvl;
    BacklightInfo->BacklightEffective = lvl;
    for (UINT i = 0; i < 256; ++i) {
        USHORT v = (USHORT)((i << 8) | i);
        BacklightInfo->GammaRamp.Red[i] = v;
        BacklightInfo->GammaRamp.Green[i] = v;
        BacklightInfo->GammaRamp.Blue[i] = v;
    }
    return STATUS_SUCCESS;
}

NTSTATUS BASIC_DISPLAY_DRIVER::QueryInterface(_In_ PQUERY_INTERFACE pQueryInterface)
{
    PAGED_CODE();

    if (!pQueryInterface || !pQueryInterface->InterfaceType || !pQueryInterface->Interface) {
        return STATUS_INVALID_PARAMETER;
    }
    Y700DispLog("QueryIface", pQueryInterface->InterfaceType->Data1, 0, pQueryInterface->Version, pQueryInterface->Size);

    if (RtlEqualMemory(pQueryInterface->InterfaceType, &kBrightnessGuid2, sizeof(GUID))) {
        Y700DispLog("QueryBright2", pQueryInterface->Version, 0, pQueryInterface->Size, sizeof(DXGK_BRIGHTNESS_INTERFACE_2));
        if (pQueryInterface->Version != DXGK_BRIGHTNESS_INTERFACE_VERSION_2 ||
            pQueryInterface->Size < sizeof(DXGK_BRIGHTNESS_INTERFACE_2)) {
            return STATUS_NOT_SUPPORTED;
        }
        PDXGK_BRIGHTNESS_INTERFACE_2 iface = reinterpret_cast<PDXGK_BRIGHTNESS_INTERFACE_2>(pQueryInterface->Interface);
        iface->Size = sizeof(DXGK_BRIGHTNESS_INTERFACE_2);
        iface->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_2;
        iface->Context = this;
        iface->InterfaceReference = Y700BrightRef;
        iface->InterfaceDereference = Y700BrightDeref;
        iface->GetPossibleBrightness = Y700GetPossibleBrightness;
        iface->SetBrightness = Y700SetBrightness;
        iface->GetBrightness = Y700GetBrightness;
        iface->GetBrightnessCaps = Y700GetBrightnessCaps;
        iface->SetBrightnessState = Y700SetBrightnessState;
        iface->SetBacklightOptimization = Y700SetBacklightOptimization;
        iface->GetBacklightReduction = Y700GetBacklightReduction;
        return STATUS_SUCCESS;
    }

    if (RtlEqualMemory(pQueryInterface->InterfaceType, &kBrightnessGuid1, sizeof(GUID))) {
        if (pQueryInterface->Version != DXGK_BRIGHTNESS_INTERFACE_VERSION_1 ||
            pQueryInterface->Size < sizeof(DXGK_BRIGHTNESS_INTERFACE)) {
            return STATUS_NOT_SUPPORTED;
        }
        PDXGK_BRIGHTNESS_INTERFACE iface = reinterpret_cast<PDXGK_BRIGHTNESS_INTERFACE>(pQueryInterface->Interface);
        iface->Size = sizeof(DXGK_BRIGHTNESS_INTERFACE);
        iface->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_1;
        iface->Context = this;
        iface->InterfaceReference = Y700BrightRef;
        iface->InterfaceDereference = Y700BrightDeref;
        iface->GetPossibleBrightness = Y700GetPossibleBrightness;
        iface->SetBrightness = Y700SetBrightness;
        iface->GetBrightness = Y700GetBrightness;
        return STATUS_SUCCESS;
    }

    return STATUS_NOT_SUPPORTED;
}
