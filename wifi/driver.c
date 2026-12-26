/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C17 KMDF 1.33 lifecycle wrapper for Y700 TB322FU WCN7860 Wi-Fi 7 (ACPI\YLEN7003) */
#include <ntddk.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".wdfctx"
#include <wdf.h>
#include "bridge.h"

volatile uint32_t sm8750_rpmh_drv2_owner = 0;

static const GUID kWifiInterfaceGuid = Y700_WIFI_GUID_INIT;

typedef struct {
    uint64_t phys;
    uint32_t len;
} RegionSpec;

static const RegionSpec kRegions[WIFI_REG_COUNT] = {
    { 0x00100000ull, 0x00080000u }, /* GCC */
    { 0x01C00000ull, 0x00003000u }, /* PARF */
    { 0x01C06000ull, 0x00002000u }, /* QMP v7 PHY */
    { 0x0C400000ull, 0x00050000u }, /* SPMI core(+0), cnfg(+0x2D000), obsv(+0x40000) */
    { 0x0F110000ull, 0x00001000u }, /* TLMM GPIO 16 WLAN_EN */
    { 0x0F112000ull, 0x00001000u }, /* TLMM GPIO 18 SW_CTRL */
    { 0x0F166000ull, 0x00001000u }, /* TLMM GPIO 102 PERST# */
    { 0x0F167000ull, 0x00001000u }, /* TLMM GPIO 103 CLKREQ# */
    { 0x0F168000ull, 0x00001000u }, /* TLMM GPIO 104 WAKE# */
    { 0x0F204000ull, 0x00001000u }, /* TCSR refclk */
    { 0x15000000ull, 0x00100000u }, /* Apps SMMU-500 */
    { 0x16520000ull, 0x00010000u }, /* RPMh RSC DRV-2 */
    { 0x40000000ull, 0x00002000u }, /* DBI (+0) + ELBI (+0xF20) + iATU (+0x1000) */
    { 0x40100000ull, 0x00100000u }, /* PCIe0 Config window */
    { 0x40300000ull, 0x00200000u }, /* PCIe0 BAR0 MMIO window */
};

typedef struct {
    volatile uint8_t *reg[WIFI_REG_COUNT];
    volatile uint8_t *bar0_va;
    uint32_t bar0_len;
    WDFWAITLOCK lock;
    BOOLEAN active;
    WifiCore *core;
} WifiBoard;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WifiBoard, wifiBoardOf)

static uint32_t os_rd32(void *ctx, unsigned idx, uint32_t off) {
    WifiBoard *b = (WifiBoard *)ctx;
    if (idx >= WIFI_REG_COUNT || !b->reg[idx] || off + 4u > kRegions[idx].len) return 0xffffffffu;
    return READ_REGISTER_ULONG((volatile ULONG *)(b->reg[idx] + off));
}

static void os_wr32(void *ctx, unsigned idx, uint32_t off, uint32_t val) {
    WifiBoard *b = (WifiBoard *)ctx;
    if (idx >= WIFI_REG_COUNT || !b->reg[idx] || off + 4u > kRegions[idx].len) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(b->reg[idx] + off), val);
    KeMemoryBarrier();
}

static void os_delay_us(void *ctx, unsigned us) {
    UNREFERENCED_PARAMETER(ctx);
    while (us > 0) {
        ULONG step = us > 50u ? 50u : (ULONG)us;
        KeStallExecutionProcessor(step);
        us -= step;
    }
}

static void os_sleep_ms(void *ctx, unsigned ms) {
    UNREFERENCED_PARAMETER(ctx);
    if (!ms) return;
    LARGE_INTEGER dt;
    dt.QuadPart = -(LONGLONG)ms * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &dt);
}

static uint64_t os_now_ms(void *ctx) {
    UNREFERENCED_PARAMETER(ctx);
    return (uint64_t)(KeQueryInterruptTime() / 10000ULL);
}

static void *os_alloc_np(void *ctx, size_t bytes) {
    UNREFERENCED_PARAMETER(ctx);
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, 'wf7Y');
}

static void os_free_np(void *ctx, void *ptr) {
    UNREFERENCED_PARAMETER(ctx);
    if (ptr) ExFreePoolWithTag(ptr, 'wf7Y');
}

static volatile uint32_t *os_map_ro(void *ctx, uint64_t phys, uint32_t len) {
    UNREFERENCED_PARAMETER(ctx);
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)phys;
    return (volatile uint32_t *)MmMapIoSpaceEx(pa, len, PAGE_READONLY | PAGE_NOCACHE);
}

static void os_unmap_ro(void *ctx, volatile uint32_t *va, uint32_t len) {
    UNREFERENCED_PARAMETER(ctx);
    if (va) MmUnmapIoSpace((PVOID)va, len);
}

static uint32_t os_rd_ro32(volatile uint32_t *va, uint32_t byte_off) {
    return READ_REGISTER_ULONG((volatile ULONG *)((volatile uint8_t *)va + byte_off));
}

static void os_unmap_bar0(void *ctx) {
    WifiBoard *b = (WifiBoard *)ctx;
    if (b->bar0_va) {
        MmUnmapIoSpace((PVOID)b->bar0_va, b->bar0_len);
        b->bar0_va = NULL;
        b->bar0_len = 0;
    }
}

static int os_map_bar0(void *ctx, uint64_t phys, uint32_t len) {
    WifiBoard *b = (WifiBoard *)ctx;
    os_unmap_bar0(b);
    if (!phys || !len || phys < 0x40300000ull || phys + len > 0x44000000ull) return -22;
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)phys;
    b->bar0_va = (volatile uint8_t *)MmMapIoSpaceEx(pa, len, PAGE_READWRITE | PAGE_NOCACHE);
    if (!b->bar0_va) return -12;
    b->bar0_len = len;
    return 0;
}

static uint32_t os_bar0_rd32(void *ctx, uint32_t off) {
    WifiBoard *b = (WifiBoard *)ctx;
    if (!b->bar0_va || off + 4u > b->bar0_len) return 0xffffffffu;
    return READ_REGISTER_ULONG((volatile ULONG *)(b->bar0_va + off));
}

static void os_bar0_wr32(void *ctx, uint32_t off, uint32_t val) {
    WifiBoard *b = (WifiBoard *)ctx;
    if (!b->bar0_va || off + 4u > b->bar0_len) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(b->bar0_va + off), val);
    KeMemoryBarrier();
}

static void *os_alloc_dma(void *ctx, uint32_t bytes, uint32_t align_bytes, uint64_t *phys_out, void **raw_out) {
    UNREFERENCED_PARAMETER(ctx);
    if (!bytes || !phys_out || !raw_out) return NULL;
    if (align_bytes < PAGE_SIZE) align_bytes = PAGE_SIZE;
    if ((align_bytes & (align_bytes - 1u)) != 0) return NULL;

    PHYSICAL_ADDRESS low, high, boundary;
    low.QuadPart = 0;
    high.QuadPart = 0x0000000FFFFFFFFFLL; /* 36-bit physical cap (SMMU OAS / WCN7860) */
    boundary.QuadPart = 0;

    SIZE_T extra = (align_bytes > PAGE_SIZE) ? (SIZE_T)align_bytes : 0;
    void *raw = MmAllocateContiguousMemorySpecifyCache((SIZE_T)bytes + extra, low, high, boundary, MmCached);
    if (!raw) return NULL;

    uint64_t raw_pa = (uint64_t)MmGetPhysicalAddress(raw).QuadPart;
    uint64_t aligned_pa = (raw_pa + (uint64_t)align_bytes - 1ull) & ~((uint64_t)align_bytes - 1ull);
    SIZE_T pad = (SIZE_T)(aligned_pa - raw_pa);
    uint8_t *va = (uint8_t *)raw + pad;
    RtlZeroMemory(va, bytes);
    KeMemoryBarrier();
    *phys_out = aligned_pa;
    *raw_out = raw;
    return va;
}

static void os_free_dma(void *ctx, void *raw_handle) {
    UNREFERENCED_PARAMETER(ctx);
    if (raw_handle) MmFreeContiguousMemory(raw_handle);
}

static BOOLEAN build_fw_path(const char *name, WCHAR *buf, size_t cap) {
    static const WCHAR prefix[] = L"\\??\\C:\\Y700Wifi\\fw\\";
    size_t plen = (sizeof(prefix) / sizeof(prefix[0])) - 1u;
    if (!name || !*name) return FALSE;
    size_t i = 0;
    for (; i < plen && i + 1 < cap; ++i) buf[i] = prefix[i];
    for (size_t k = 0; name[k]; ++k) {
        char c = name[k];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
            return FALSE;
        if (c == '.' && name[k + 1] == '.') return FALSE;
        if (i + 1 >= cap) return FALSE;
        buf[i++] = (WCHAR)(unsigned char)c;
    }
    buf[i] = L'\0';
    return TRUE;
}

static uint32_t os_file_size(void *ctx, const char *name) {
    UNREFERENCED_PARAMETER(ctx);
    WCHAR path[128];
    if (!build_fw_path(name, path, 128)) return 0;
    UNICODE_STRING u;
    RtlInitUnicodeString(&u, path);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE h = NULL;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st = ZwCreateFile(&h, FILE_GENERIC_READ, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                               FILE_SHARE_READ, FILE_OPEN,
                               FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) return 0;
    FILE_STANDARD_INFORMATION info;
    RtlZeroMemory(&info, sizeof(info));
    st = ZwQueryInformationFile(h, &iosb, &info, sizeof(info), FileStandardInformation);
    ZwClose(h);
    if (!NT_SUCCESS(st) || info.EndOfFile.QuadPart <= 0 || info.EndOfFile.QuadPart > 0x2000000LL) return 0;
    return (uint32_t)info.EndOfFile.QuadPart;
}

static int os_file_read(void *ctx, const char *name, uint64_t offset, void *dst, uint32_t bytes) {
    UNREFERENCED_PARAMETER(ctx);
    if (!dst || !bytes) return -22;
    WCHAR path[128];
    if (!build_fw_path(name, path, 128)) return -22;
    UNICODE_STRING u;
    RtlInitUnicodeString(&u, path);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE h = NULL;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st = ZwCreateFile(&h, FILE_GENERIC_READ, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                               FILE_SHARE_READ, FILE_OPEN,
                               FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) return -2;
    uint8_t *out = (uint8_t *)dst;
    uint32_t done = 0;
    while (done < bytes) {
        LARGE_INTEGER pos;
        pos.QuadPart = (LONGLONG)(offset + done);
        ULONG chunk = bytes - done;
        if (chunk > 0x100000u) chunk = 0x100000u;
        st = ZwReadFile(h, NULL, NULL, NULL, &iosb, out + done, chunk, &pos, NULL);
        if (!NT_SUCCESS(st) || iosb.Information == 0) {
            ZwClose(h);
            return -5;
        }
        done += (uint32_t)iosb.Information;
    }
    ZwClose(h);
    return 0;
}

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD wifi_add_device;
EVT_WDF_DEVICE_PREPARE_HARDWARE wifi_prepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE wifi_release;
EVT_WDF_DEVICE_D0_ENTRY wifi_d0_entry;
EVT_WDF_DEVICE_D0_EXIT wifi_d0_exit;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL wifi_control;

NTSTATUS wifi_prepare(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST list) {
    UNREFERENCED_PARAMETER(raw);
    WifiBoard *b = wifiBoardOf(device);
    ULONG count = WdfCmResourceListGetCount(list);
    if (count != WIFI_REG_COUNT) return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (ULONG n = 0; n < count; ++n) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(list, n);
        if (!r || r->Type != CmResourceTypeMemory) return STATUS_DEVICE_CONFIGURATION_ERROR;
        uint64_t phys = (uint64_t)r->u.Memory.Start.QuadPart;
        uint32_t len = (uint32_t)r->u.Memory.Length;
        unsigned idx = 0;
        while (idx < WIFI_REG_COUNT && (kRegions[idx].phys != phys || kRegions[idx].len != len)) ++idx;
        if (idx == WIFI_REG_COUNT || b->reg[idx]) return STATUS_DEVICE_CONFIGURATION_ERROR;
        b->reg[idx] = (volatile uint8_t *)MmMapIoSpaceEx(r->u.Memory.Start, len, PAGE_READWRITE | PAGE_NOCACHE);
        if (!b->reg[idx]) return STATUS_INSUFFICIENT_RESOURCES;
    }
    WifiOsOps ops = {
        b, os_rd32, os_wr32, os_delay_us, os_sleep_ms, os_now_ms,
        os_alloc_np, os_free_np, os_map_ro, os_unmap_ro, os_rd_ro32,
        os_map_bar0, os_unmap_bar0, os_bar0_rd32, os_bar0_wr32,
        os_alloc_dma, os_free_dma, os_file_size, os_file_read
    };
    b->core = wifi_core_create(&ops);
    if (!b->core) return STATUS_INSUFFICIENT_RESOURCES;
    return STATUS_SUCCESS;
}

NTSTATUS wifi_release(WDFDEVICE device, WDFCMRESLIST list) {
    UNREFERENCED_PARAMETER(list);
    WifiBoard *b = wifiBoardOf(device);
    if (b->core) {
        wifi_core_destroy(b->core);
        b->core = NULL;
    }
    os_unmap_bar0(b);
    for (unsigned i = 0; i < WIFI_REG_COUNT; ++i) {
        if (b->reg[i]) {
            MmUnmapIoSpace((PVOID)b->reg[i], kRegions[i].len);
            b->reg[i] = NULL;
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS wifi_d0_entry(WDFDEVICE device, WDF_POWER_DEVICE_STATE prev) {
    UNREFERENCED_PARAMETER(prev);
    wifiBoardOf(device)->active = TRUE;
    return STATUS_SUCCESS;
}

NTSTATUS wifi_d0_exit(WDFDEVICE device, WDF_POWER_DEVICE_STATE next) {
    UNREFERENCED_PARAMETER(next);
    WifiBoard *b = wifiBoardOf(device);
    WdfWaitLockAcquire(b->lock, NULL);
    b->active = FALSE;
    if (b->core) wifi_core_shutdown(b->core);
    WdfWaitLockRelease(b->lock);
    return STATUS_SUCCESS;
}

void wifi_control(WDFQUEUE q, WDFREQUEST r, size_t outSize, size_t inSize, ULONG code) {
    Y7WifiRequest *in = NULL;
    Y7WifiResponse *out = NULL;
    WifiBoard *b = wifiBoardOf(WdfIoQueueGetDevice(q));
    if (code != IOCTL_Y700_WIFI_CMD || inSize != sizeof(Y7WifiRequest) || outSize != sizeof(Y7WifiResponse) ||
        !NT_SUCCESS(WdfRequestRetrieveInputBuffer(r, sizeof(Y7WifiRequest), (PVOID *)&in, NULL)) ||
        !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(r, sizeof(Y7WifiResponse), (PVOID *)&out, NULL)) ||
        in->version != Y700_WIFI_ABI_VERSION) {
        WdfRequestComplete(r, STATUS_INVALID_PARAMETER);
        return;
    }
    Y7WifiRequest req = *in;
    RtlZeroMemory(out, sizeof(*out));
    out->version = Y700_WIFI_ABI_VERSION;
    out->smmu_slot = 0xffffffffu;
    out->smmu_bank = 0xffffffffu;

    WdfWaitLockAcquire(b->lock, NULL);
    if (!b->active || !b->core) {
        WdfWaitLockRelease(b->lock);
        WdfRequestComplete(r, STATUS_DEVICE_NOT_READY);
        return;
    }
    wifi_core_ioctl(b->core, &req, out);
    WdfWaitLockRelease(b->lock);
    WdfRequestCompleteWithInformation(r, STATUS_SUCCESS, sizeof(*out));
}

NTSTATUS wifi_add_device(WDFDRIVER driver, PWDFDEVICE_INIT init) {
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS cb;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware = wifi_prepare;
    cb.EvtDeviceReleaseHardware = wifi_release;
    cb.EvtDeviceD0Entry = wifi_d0_entry;
    cb.EvtDeviceD0Exit = wifi_d0_exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &cb);
    WdfDeviceInitSetDeviceType(init, FILE_DEVICE_UNKNOWN);
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, TRUE);

    WDF_OBJECT_ATTRIBUTES a;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, WifiBoard);
    a.ExecutionLevel = WdfExecutionLevelPassive;
    WDFDEVICE device = NULL;
    NTSTATUS st = WdfDeviceCreate(&init, &a, &device);
    if (!NT_SUCCESS(st)) return st;

    WifiBoard *b = wifiBoardOf(device);
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = device;
    st = WdfWaitLockCreate(&a, &b->lock);
    if (!NT_SUCCESS(st)) return st;

    WDF_IO_QUEUE_CONFIG queue;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchSequential);
    queue.EvtIoDeviceControl = wifi_control;
    st = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) return st;

    return WdfDeviceCreateDeviceInterface(device, &kWifiInterfaceGuid, NULL);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT obj, PUNICODE_STRING key) {
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, wifi_add_device);
    return WdfDriverCreate(obj, key, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
