/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C17 NDIS 6.30 Ethernet Miniport + \\.\Y700Wifi Control Device for Y700 TB322FU WCN7860 Wi-Fi 7 */
#include <ndis.h>
#include "bridge.h"

volatile uint32_t sm8750_rpmh_drv2_owner = 0;

static const uint8_t kStationMac[6] = { 0x02, 0x70, 0x04, 0x78, 0x60, 0x01 };

typedef struct {
    uint64_t phys;
    uint32_t len;
} RegionSpec;

static const RegionSpec kRegions[WIFI_REG_COUNT] = {
    { 0x00100000ull, 0x00080000u }, /* GCC */
    { 0x01C00000ull, 0x00003000u }, /* PARF */
    { 0x01C06000ull, 0x00002000u }, /* QMP v7 PHY */
    { 0x0C400000ull, 0x00050000u }, /* SPMI core/cnfg/obsv */
    { 0x0F110000ull, 0x00001000u }, /* TLMM GPIO 16 WLAN_EN */
    { 0x0F112000ull, 0x00001000u }, /* TLMM GPIO 18 SW_CTRL */
    { 0x0F166000ull, 0x00001000u }, /* TLMM GPIO 102 PERST# */
    { 0x0F167000ull, 0x00001000u }, /* TLMM GPIO 103 CLKREQ# */
    { 0x0F168000ull, 0x00001000u }, /* TLMM GPIO 104 WAKE# */
    { 0x0F204000ull, 0x00001000u }, /* TCSR refclk */
    { 0x15000000ull, 0x00100000u }, /* Apps SMMU-500 */
    { 0x16520000ull, 0x00010000u }, /* RPMh RSC DRV-2 */
    { 0x40000000ull, 0x00002000u }, /* DBI + ELBI + iATU */
    { 0x40100000ull, 0x00100000u }, /* PCIe0 Config window */
    { 0x40300000ull, 0x00200000u }, /* PCIe0 BAR0 MMIO window */
};

#define TX_RING_SLOTS 256u
#define TX_FRAME_MAX  1600u

typedef struct {
    uint16_t len;
    uint8_t  data[TX_FRAME_MAX];
} TxSlot;

typedef struct Y7WifiAdapter {
    NDIS_HANDLE miniportHandle;
    volatile uint8_t *reg[WIFI_REG_COUNT];
    volatile uint8_t *bar0_va;
    uint32_t bar0_len;

    WifiCore *core;

    /* NDIS state */
    uint8_t mac[6];
    ULONG packetFilter;
    volatile LONG linkUp;
    uint64_t linkBps;
    volatile LONG paused;
    uint64_t statTxOk;
    uint64_t statRxOk;
    uint64_t statTxErr;
    uint64_t statRxErr;
    uint64_t statTxBytes;
    uint64_t statRxBytes;

    /* RX NBL pool + reusable 1600B bounce MDL (single worker thread -> no contention!) */
    NDIS_HANDLE rxNblPool;
    uint8_t *rxBuf;
    PMDL rxMdl;

    /* TX ring queue (MiniportSendNetBufferLists -> worker thread) */
    KSPIN_LOCK txLock;
    TxSlot *txRing;
    uint32_t txHead;
    uint32_t txTail;

    /* Dedicated PASSIVE_LEVEL worker thread + synchronous IOCTL handoff */
    PKTHREAD workerThread;
    volatile LONG stopping;
    KEVENT wakeEvent;

    KMUTEX ioctlMutex;
    KEVENT cmdDoneEvent;
    const Y7WifiRequest *pendingReq;
    Y7WifiResponse *pendingResp;
    volatile LONG cmdPending;
} Y7WifiAdapter;

static NDIS_HANDLE gMiniportDriverHandle = NULL;
static NDIS_HANDLE gDeviceHandle = NULL;
static PDEVICE_OBJECT gControlDevice = NULL;
static Y7WifiAdapter *volatile gAdapter = NULL;
static KSPIN_LOCK gAdapterLock;

/* ---------------- OS callbacks for WifiCore ---------------- */
static uint32_t os_rd32(void *ctx, unsigned idx, uint32_t off) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)ctx;
    if (idx >= WIFI_REG_COUNT || !a->reg[idx] || off + 4u > kRegions[idx].len) return 0xffffffffu;
    return READ_REGISTER_ULONG((volatile ULONG *)(a->reg[idx] + off));
}

static void os_wr32(void *ctx, unsigned idx, uint32_t off, uint32_t val) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)ctx;
    if (idx >= WIFI_REG_COUNT || !a->reg[idx] || off + 4u > kRegions[idx].len) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(a->reg[idx] + off), val);
    KeMemoryBarrier();
}

static void os_delay_us(void *ctx, unsigned us) {
    while (us > 0) {
        ULONG step = us > 50u ? 50u : (ULONG)us;
        KeStallExecutionProcessor(step);
        us -= step;
    }
}

static void os_sleep_ms(void *ctx, unsigned ms) {
    if (!ms) return;
    LARGE_INTEGER dt;
    dt.QuadPart = -(LONGLONG)ms * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &dt);
}

static uint64_t os_now_ms(void *ctx) {
    return (uint64_t)(KeQueryInterruptTime() / 10000ULL);
}

static void *os_alloc_np(void *ctx, size_t bytes) {
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, 'wf7Y');
}

static void os_free_np(void *ctx, void *ptr) {
    if (ptr) ExFreePoolWithTag(ptr, 'wf7Y');
}

static volatile uint32_t *os_map_ro(void *ctx, uint64_t phys, uint32_t len) {
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)phys;
    return (volatile uint32_t *)MmMapIoSpaceEx(pa, len, PAGE_READONLY | PAGE_NOCACHE);
}

static void os_unmap_ro(void *ctx, volatile uint32_t *va, uint32_t len) {
    if (va) MmUnmapIoSpace((PVOID)va, len);
}

static uint32_t os_rd_ro32(volatile uint32_t *va, uint32_t byte_off) {
    return READ_REGISTER_ULONG((volatile ULONG *)((volatile uint8_t *)va + byte_off));
}

static void os_unmap_bar0(void *ctx) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)ctx;
    if (a->bar0_va) {
        MmUnmapIoSpace((PVOID)a->bar0_va, a->bar0_len);
        a->bar0_va = NULL;
        a->bar0_len = 0;
    }
}

static int os_map_bar0(void *ctx, uint64_t phys, uint32_t len) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)ctx;
    os_unmap_bar0(a);
    if (!phys || !len || phys < 0x40300000ull || phys + len > 0x44000000ull) return -22;
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)phys;
    a->bar0_va = (volatile uint8_t *)MmMapIoSpaceEx(pa, len, PAGE_READWRITE | PAGE_NOCACHE);
    if (!a->bar0_va) return -12;
    a->bar0_len = len;
    return 0;
}

static uint32_t os_bar0_rd32(void *ctx, uint32_t off) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)ctx;
    if (!a->bar0_va || off + 4u > a->bar0_len) return 0xffffffffu;
    return READ_REGISTER_ULONG((volatile ULONG *)(a->bar0_va + off));
}

static void os_bar0_wr32(void *ctx, uint32_t off, uint32_t val) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)ctx;
    if (!a->bar0_va || off + 4u > a->bar0_len) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(a->bar0_va + off), val);
    KeMemoryBarrier();
}

static void *os_alloc_dma(void *ctx, uint32_t bytes, uint32_t align_bytes, uint64_t *phys_out, void **raw_out) {
    if (!bytes || !phys_out || !raw_out) return NULL;
    if (align_bytes < PAGE_SIZE) align_bytes = PAGE_SIZE;
    if ((align_bytes & (align_bytes - 1u)) != 0) return NULL;
    PHYSICAL_ADDRESS low, high, boundary;
    low.QuadPart = 0;
    high.QuadPart = 0x0000000FFFFFFFFFLL;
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
    if (raw_handle) MmFreeContiguousMemory(raw_handle);
}

typedef struct DmaBlocksHandle {
    uint32_t count;
    void    *va;
    PMDL     mdl;
    void    *raws[32];
} DmaBlocksHandle;

static void *os_alloc_dma_blocks(void *ctx, uint32_t num_2mb_blocks, uint64_t *block_pas_out, void **raw_out) {
    if (!num_2mb_blocks || num_2mb_blocks > 32u || !block_pas_out || !raw_out) return NULL;
    DmaBlocksHandle *h = (DmaBlocksHandle *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(DmaBlocksHandle), 'db7Y');
    if (!h) return NULL;
    RtlZeroMemory(h, sizeof(*h));

    PHYSICAL_ADDRESS low, high, boundary;
    low.QuadPart = 0;
    high.QuadPart = 0x0000000FFFFFFFFFLL;
    boundary.QuadPart = 0;
    const uint32_t kBlk = 2u << 20;

    for (uint32_t i = 0; i < num_2mb_blocks; ++i) {
        void *raw = MmAllocateContiguousMemorySpecifyCache(kBlk, low, high, boundary, MmCached);
        uint64_t pa = raw ? (uint64_t)MmGetPhysicalAddress(raw).QuadPart : 0;
        if (!raw || (pa & ((uint64_t)kBlk - 1ull)) != 0) {
            if (raw) MmFreeContiguousMemory(raw);
            raw = MmAllocateContiguousMemorySpecifyCache((SIZE_T)kBlk * 2u, low, high, boundary, MmCached);
            if (!raw) goto fail;
            uint64_t raw_pa = (uint64_t)MmGetPhysicalAddress(raw).QuadPart;
            pa = (raw_pa + (uint64_t)kBlk - 1ull) & ~((uint64_t)kBlk - 1ull);
        }
        h->raws[i] = raw;
        block_pas_out[i] = pa;
        h->count = i + 1u;
    }

    ULONG totalBytes = num_2mb_blocks * kBlk;
    h->mdl = IoAllocateMdl(NULL, totalBytes, FALSE, FALSE, NULL);
    if (!h->mdl) goto fail;
    PPFN_NUMBER pfns = MmGetMdlPfnArray(h->mdl);
    for (uint32_t i = 0; i < num_2mb_blocks; ++i) {
        PFN_NUMBER basePfn = (PFN_NUMBER)(block_pas_out[i] >> 12);
        for (uint32_t p = 0; p < 512u; ++p) pfns[i * 512u + p] = basePfn + p;
    }
    h->mdl->MdlFlags |= MDL_PAGES_LOCKED;
    h->va = MmMapLockedPagesSpecifyCache(h->mdl, KernelMode, MmCached, NULL, FALSE, NormalPagePriority);
    if (!h->va) goto fail;

    RtlZeroMemory(h->va, totalBytes);
    KeMemoryBarrier();
    *raw_out = h;
    return h->va;

fail:
    if (h->va && h->mdl) MmUnmapLockedPages(h->va, h->mdl);
    if (h->mdl) IoFreeMdl(h->mdl);
    for (uint32_t i = 0; i < h->count; ++i) {
        if (h->raws[i]) MmFreeContiguousMemory(h->raws[i]);
    }
    ExFreePoolWithTag(h, 'db7Y');
    return NULL;
}

static void os_free_dma_blocks(void *ctx, void *raw_handle) {
    DmaBlocksHandle *h = (DmaBlocksHandle *)raw_handle;
    if (!h) return;
    if (h->va && h->mdl) MmUnmapLockedPages(h->va, h->mdl);
    if (h->mdl) IoFreeMdl(h->mdl);
    for (uint32_t i = 0; i < h->count; ++i) {
        if (h->raws[i]) MmFreeContiguousMemory(h->raws[i]);
    }
    ExFreePoolWithTag(h, 'db7Y');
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
    WCHAR path[128];
    if (!build_fw_path(name, path, 128)) return 0;
    UNICODE_STRING u; RtlInitUnicodeString(&u, path);
    OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE h = NULL; IO_STATUS_BLOCK iosb;
    NTSTATUS st = ZwCreateFile(&h, FILE_GENERIC_READ, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                               FILE_SHARE_READ, FILE_OPEN,
                               FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) return 0;
    FILE_STANDARD_INFORMATION info; RtlZeroMemory(&info, sizeof(info));
    st = ZwQueryInformationFile(h, &iosb, &info, sizeof(info), FileStandardInformation);
    ZwClose(h);
    if (!NT_SUCCESS(st) || info.EndOfFile.QuadPart <= 0 || info.EndOfFile.QuadPart > 0x2000000LL) return 0;
    return (uint32_t)info.EndOfFile.QuadPart;
}

static int os_file_read(void *ctx, const char *name, uint64_t offset, void *dst, uint32_t bytes) {
    if (!dst || !bytes) return -22;
    WCHAR path[128];
    if (!build_fw_path(name, path, 128)) return -22;
    UNICODE_STRING u; RtlInitUnicodeString(&u, path);
    OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE h = NULL; IO_STATUS_BLOCK iosb;
    NTSTATUS st = ZwCreateFile(&h, FILE_GENERIC_READ, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                               FILE_SHARE_READ, FILE_OPEN,
                               FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) return -2;
    uint8_t *out = (uint8_t *)dst;
    uint32_t done = 0;
    while (done < bytes) {
        LARGE_INTEGER pos; pos.QuadPart = (LONGLONG)(offset + done);
        ULONG chunk = bytes - done;
        if (chunk > 0x100000u) chunk = 0x100000u;
        st = ZwReadFile(h, NULL, NULL, NULL, &iosb, out + done, chunk, &pos, NULL);
        if (!NT_SUCCESS(st) || iosb.Information == 0) { ZwClose(h); return -5; }
        done += (uint32_t)iosb.Information;
    }
    ZwClose(h);
    return 0;
}

/* ---------------- NDIS 6.30 Network Callbacks ---------------- */
static void os_net_rx(void *ctx, const uint8_t *frame, uint32_t len) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)ctx;
    if (!frame || len < 14u || len > TX_FRAME_MAX) return;
    if (InterlockedCompareExchange(&a->paused, 0, 0) != 0) return;
    if (!a->rxNblPool || !a->rxBuf || !a->rxMdl) return;

    RtlCopyMemory(a->rxBuf, frame, len);
    PNET_BUFFER_LIST nbl = NdisAllocateNetBufferAndNetBufferList(a->rxNblPool, 0, 0, a->rxMdl, 0, len);
    if (!nbl) { a->statRxErr++; return; }
    nbl->SourceHandle = a->miniportHandle;
    NdisMIndicateReceiveNetBufferLists(a->miniportHandle, nbl, NDIS_DEFAULT_PORT_NUMBER, 1,
                                       NDIS_RECEIVE_FLAGS_RESOURCES);
    NdisFreeNetBufferList(nbl);
    a->statRxOk++;
    a->statRxBytes += len;
}

static void os_net_link(void *ctx, int up, uint64_t link_bps) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)ctx;
    InterlockedExchange(&a->linkUp, up ? 1 : 0);
    a->linkBps = up ? (link_bps ? link_bps : 54000000ull) : 0ull;

    NDIS_LINK_STATE ls;
    RtlZeroMemory(&ls, sizeof(ls));
    ls.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    ls.Header.Revision = NDIS_LINK_STATE_REVISION_1;
    ls.Header.Size = NDIS_SIZEOF_LINK_STATE_REVISION_1;
    ls.MediaConnectState = up ? MediaConnectStateConnected : MediaConnectStateDisconnected;
    ls.MediaDuplexState = MediaDuplexStateFull;
    ls.XmitLinkSpeed = up ? a->linkBps : NDIS_LINK_SPEED_UNKNOWN;
    ls.RcvLinkSpeed  = up ? a->linkBps : NDIS_LINK_SPEED_UNKNOWN;
    ls.PauseFunctions = NdisPauseFunctionsUnsupported;

    NDIS_STATUS_INDICATION si;
    RtlZeroMemory(&si, sizeof(si));
    si.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    si.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    si.Header.Size = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
    si.SourceHandle = a->miniportHandle;
    si.StatusCode = NDIS_STATUS_LINK_STATE;
    si.StatusBuffer = &ls;
    si.StatusBufferSize = sizeof(ls);
    NdisMIndicateStatusEx(a->miniportHandle, &si);
}

static int os_net_tx_pop(void *ctx, uint8_t *dst, uint32_t cap, uint32_t *len_out) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)ctx;
    KLOCK_QUEUE_HANDLE lq;
    KeAcquireInStackQueuedSpinLock(&a->txLock, &lq);
    if (a->txHead == a->txTail) {
        KeReleaseInStackQueuedSpinLock(&lq);
        return 0;
    }
    TxSlot *slot = &a->txRing[a->txTail % TX_RING_SLOTS];
    uint32_t len = slot->len;
    if (len <= cap) RtlCopyMemory(dst, slot->data, len);
    a->txTail++;
    KeReleaseInStackQueuedSpinLock(&lq);
    if (len > cap) return 0;
    *len_out = len;
    return 1;
}

static void os_random_bytes(void *ctx, uint8_t *dst, uint32_t len) {
    static uint64_t counter = 0x9e3779b97f4a7c15ull;
    for (uint32_t i = 0; i < len; ++i) {
        LARGE_INTEGER pc = KeQueryPerformanceCounter(NULL);
        ULONGLONG it = KeQueryInterruptTime();
        uint64_t x = ((uint64_t)pc.QuadPart ^ (it * 0xbf58476d1ce4e5b9ull) ^ (++counter));
        x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ull;
        x ^= x >> 27; x *= 0x94d049bb133111ebull;
        x ^= x >> 31;
        dst[i] = (uint8_t)(x & 0xffu);
    }
}

/* ---------------- Dedicated Single-Owner Worker Thread ---------------- */
static VOID wifiWorkerRoutine(PVOID startCtx) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)startCtx;
    while (InterlockedCompareExchange(&a->stopping, 0, 0) == 0) {
        /* 1. Service any pending synchronous IOCTL command */
        if (InterlockedExchange(&a->cmdPending, 0) != 0) {
            if (a->core && a->pendingReq && a->pendingResp) {
                wifi_core_ioctl(a->core, a->pendingReq, a->pendingResp);
            }
            KeSetEvent(&a->cmdDoneEvent, IO_NO_INCREMENT, FALSE);
        }

        /* 2. Pump Wi-Fi state machine & data path if radio is active */
        int busy = 0;
        if (a->core && wifi_core_is_running(a->core)) {
            busy = wifi_core_tick(a->core);
        }
        if (busy) continue;

        /* 3. Sleep up to 2 ms (or 20 ms when radio idle), woken immediately by TX or IOCTL */
        LARGE_INTEGER timeout;
        LONGLONG waitMs = (a->core && wifi_core_is_running(a->core)) ? 2LL : 20LL;
        timeout.QuadPart = -waitMs * 10000LL;
        KeWaitForSingleObject(&a->wakeEvent, Executive, KernelMode, FALSE, &timeout);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ---------------- Control Device IRP Handlers (\\.\Y700Wifi) ---------------- */
static NTSTATUS ctlCreateClose(PDEVICE_OBJECT dev, PIRP irp) {
    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS ctlDeviceControl(PDEVICE_OBJECT dev, PIRP irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS st = STATUS_INVALID_PARAMETER;
    ULONG_PTR info = 0;

    if (code == IOCTL_Y700_WIFI_CMD && inLen == sizeof(Y7WifiRequest) && outLen == sizeof(Y7WifiResponse)) {
        Y7WifiAdapter *a = gAdapter;
        if (!a || InterlockedCompareExchange(&a->stopping, 0, 0) != 0) {
            st = STATUS_DEVICE_NOT_READY;
        } else {
            Y7WifiRequest *in = (Y7WifiRequest *)irp->AssociatedIrp.SystemBuffer;
            Y7WifiResponse *out = (Y7WifiResponse *)irp->AssociatedIrp.SystemBuffer;
            if (in->version == Y700_WIFI_ABI_VERSION) {
                Y7WifiRequest reqCopy = *in;
                RtlZeroMemory(out, sizeof(*out));
                out->version = Y700_WIFI_ABI_VERSION;
                out->smmu_slot = 0xffffffffu;
                out->smmu_bank = 0xffffffffu;

                KeWaitForSingleObject(&a->ioctlMutex, Executive, KernelMode, FALSE, NULL);
                if (InterlockedCompareExchange(&a->stopping, 0, 0) == 0) {
                    KeClearEvent(&a->cmdDoneEvent);
                    a->pendingReq = &reqCopy;
                    a->pendingResp = out;
                    InterlockedExchange(&a->cmdPending, 1);
                    KeSetEvent(&a->wakeEvent, IO_NO_INCREMENT, FALSE);
                    KeWaitForSingleObject(&a->cmdDoneEvent, Executive, KernelMode, FALSE, NULL);
                    a->pendingReq = NULL;
                    a->pendingResp = NULL;
                    st = STATUS_SUCCESS;
                    info = sizeof(*out);
                } else {
                    st = STATUS_DEVICE_NOT_READY;
                }
                KeReleaseMutex(&a->ioctlMutex, FALSE);
            }
        }
    }

    irp->IoStatus.Status = st;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

/* ---------------- NDIS 6.30 Miniport Callbacks ---------------- */
static const NDIS_OID kSupportedOids[] = {
    OID_GEN_SUPPORTED_LIST,
    OID_GEN_HARDWARE_STATUS,
    OID_GEN_MEDIA_SUPPORTED,
    OID_GEN_MEDIA_IN_USE,
    OID_GEN_MAXIMUM_LOOKAHEAD,
    OID_GEN_MAXIMUM_FRAME_SIZE,
    OID_GEN_LINK_SPEED,
    OID_GEN_TRANSMIT_BUFFER_SPACE,
    OID_GEN_RECEIVE_BUFFER_SPACE,
    OID_GEN_TRANSMIT_BLOCK_SIZE,
    OID_GEN_RECEIVE_BLOCK_SIZE,
    OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION,
    OID_GEN_CURRENT_PACKET_FILTER,
    OID_GEN_CURRENT_LOOKAHEAD,
    OID_GEN_MAXIMUM_TOTAL_SIZE,
    OID_GEN_MAC_OPTIONS,
    OID_GEN_MEDIA_CONNECT_STATUS,
    OID_GEN_MAXIMUM_SEND_PACKETS,
    OID_GEN_XMIT_OK,
    OID_GEN_RCV_OK,
    OID_GEN_XMIT_ERROR,
    OID_GEN_RCV_ERROR,
    OID_GEN_RCV_NO_BUFFER,
    OID_GEN_STATISTICS,
    OID_GEN_INTERRUPT_MODERATION,
    OID_802_3_PERMANENT_ADDRESS,
    OID_802_3_CURRENT_ADDRESS,
    OID_802_3_MULTICAST_LIST,
    OID_802_3_MAXIMUM_LIST_SIZE,
    OID_802_3_RCV_ERROR_ALIGNMENT,
    OID_802_3_XMIT_ONE_COLLISION,
    OID_802_3_XMIT_MORE_COLLISIONS,
    OID_PNP_QUERY_POWER,
    OID_PNP_SET_POWER,
};

static NDIS_STATUS mpInitialize(NDIS_HANDLE miniportHandle, NDIS_HANDLE driverCtx,
                                PNDIS_MINIPORT_INIT_PARAMETERS initParams) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(Y7WifiAdapter), 'ad7Y');
    if (!a) return NDIS_STATUS_RESOURCES;
    RtlZeroMemory(a, sizeof(*a));
    a->miniportHandle = miniportHandle;
    RtlCopyMemory(a->mac, kStationMac, 6);
    KeInitializeSpinLock(&a->txLock);
    KeInitializeEvent(&a->wakeEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&a->cmdDoneEvent, NotificationEvent, FALSE);
    KeInitializeMutex(&a->ioctlMutex, 0);

    /* Map all 15 ACPI MMIO regions */
    PNDIS_RESOURCE_LIST resList = initParams->AllocatedResources;
    if (!resList || resList->Count != WIFI_REG_COUNT) goto fail;
    for (ULONG n = 0; n < resList->Count; ++n) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = &resList->PartialDescriptors[n];
        if (r->Type != CmResourceTypeMemory) goto fail;
        uint64_t phys = (uint64_t)r->u.Memory.Start.QuadPart;
        uint32_t len  = (uint32_t)r->u.Memory.Length;
        unsigned idx = 0;
        while (idx < WIFI_REG_COUNT && (kRegions[idx].phys != phys || kRegions[idx].len != len)) ++idx;
        if (idx == WIFI_REG_COUNT || a->reg[idx]) goto fail;
        a->reg[idx] = (volatile uint8_t *)MmMapIoSpaceEx(r->u.Memory.Start, len, PAGE_READWRITE | PAGE_NOCACHE);
        if (!a->reg[idx]) goto fail;
    }

    a->txRing = (TxSlot *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(TxSlot) * TX_RING_SLOTS, 'tx7Y');
    a->rxBuf  = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, TX_FRAME_MAX, 'rx7Y');
    if (!a->txRing || !a->rxBuf) goto fail;
    a->rxMdl = NdisAllocateMdl(miniportHandle, a->rxBuf, TX_FRAME_MAX);
    if (!a->rxMdl) goto fail;

    NET_BUFFER_LIST_POOL_PARAMETERS poolParams;
    RtlZeroMemory(&poolParams, sizeof(poolParams));
    poolParams.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    poolParams.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    poolParams.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    poolParams.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    poolParams.fAllocateNetBuffer = TRUE;
    poolParams.PoolTag = 'nb7Y';
    a->rxNblPool = NdisAllocateNetBufferListPool(miniportHandle, &poolParams);
    if (!a->rxNblPool) goto fail;

    /* Set NDIS 6.30 Registration Attributes */
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES regAttr;
    RtlZeroMemory(&regAttr, sizeof(regAttr));
    regAttr.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    regAttr.Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    regAttr.Header.Size = NDIS_SIZEOF_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    regAttr.MiniportAdapterContext = a;
    regAttr.AttributeFlags = 0;
    regAttr.CheckForHangTimeInSeconds = 0;
    regAttr.InterfaceType = NdisInterfaceInternal;
    NDIS_STATUS st = NdisMSetMiniportAttributes(miniportHandle, (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&regAttr);
    if (st != NDIS_STATUS_SUCCESS) goto fail;

    /* Set NDIS 6.30 General Attributes */
    NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES genAttr;
    RtlZeroMemory(&genAttr, sizeof(genAttr));
    genAttr.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
    genAttr.Header.Revision = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
    genAttr.Header.Size = NDIS_SIZEOF_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
    genAttr.MediaType = NdisMedium802_3;
    genAttr.PhysicalMediumType = NdisPhysicalMedium802_3;
    genAttr.MtuSize = 1500;
    genAttr.MaxXmitLinkSpeed = 866700000ull;
    genAttr.MaxRcvLinkSpeed  = 866700000ull;
    genAttr.XmitLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
    genAttr.RcvLinkSpeed  = NDIS_LINK_SPEED_UNKNOWN;
    genAttr.MediaConnectState = MediaConnectStateDisconnected;
    genAttr.MediaDuplexState = MediaDuplexStateFull;
    genAttr.LookaheadSize = 1500;
    genAttr.MacOptions = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
                         NDIS_MAC_OPTION_NO_LOOPBACK;
    genAttr.SupportedPacketFilters = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_MULTICAST |
                                     NDIS_PACKET_TYPE_ALL_MULTICAST | NDIS_PACKET_TYPE_BROADCAST |
                                     NDIS_PACKET_TYPE_PROMISCUOUS;
    genAttr.MaxMulticastListSize = 32;
    genAttr.MacAddressLength = 6;
    RtlCopyMemory(genAttr.PermanentMacAddress, a->mac, 6);
    RtlCopyMemory(genAttr.CurrentMacAddress, a->mac, 6);
    genAttr.RecvScaleCapabilities = NULL;
    genAttr.AccessType = NET_IF_ACCESS_BROADCAST;
    genAttr.DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
    genAttr.ConnectionType = NET_IF_CONNECTION_DEDICATED;
    genAttr.IfType = IF_TYPE_ETHERNET_CSMACD;
    genAttr.IfConnectorPresent = TRUE;
    genAttr.SupportedStatistics = NDIS_STATISTICS_DIRECTED_FRAMES_RCV_SUPPORTED |
                                  NDIS_STATISTICS_DIRECTED_FRAMES_XMIT_SUPPORTED |
                                  NDIS_STATISTICS_BYTES_RCV_SUPPORTED |
                                  NDIS_STATISTICS_BYTES_XMIT_SUPPORTED;
    genAttr.SupportedOidList = (PNDIS_OID)kSupportedOids;
    genAttr.SupportedOidListLength = sizeof(kSupportedOids);
    st = NdisMSetMiniportAttributes(miniportHandle, (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&genAttr);
    if (st != NDIS_STATUS_SUCCESS) goto fail;

    WifiOsOps ops = {
        a, os_rd32, os_wr32, os_delay_us, os_sleep_ms, os_now_ms,
        os_alloc_np, os_free_np, os_map_ro, os_unmap_ro, os_rd_ro32,
        os_map_bar0, os_unmap_bar0, os_bar0_rd32, os_bar0_wr32,
        os_alloc_dma, os_free_dma, os_alloc_dma_blocks, os_free_dma_blocks,
        os_file_size, os_file_read,
        os_net_rx, os_net_link, os_net_tx_pop, os_random_bytes
    };
    a->core = wifi_core_create(&ops, a->mac);
    if (!a->core) goto fail;

    HANDLE th = NULL;
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS nt = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, &oa, NULL, NULL, wifiWorkerRoutine, a);
    if (!NT_SUCCESS(nt)) goto fail;
    ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&a->workerThread, NULL);
    ZwClose(th);

    gAdapter = a;

    /* Register \\.\Y700WifiNdis inside MiniportInitializeEx so MiniportHaltEx can deregister it and unload cleanly! */
    if (!gDeviceHandle) {
        UNICODE_STRING devName, symName;
        RtlInitUnicodeString(&devName, L"\\Device\\Y700WifiNdis");
        RtlInitUnicodeString(&symName, L"\\DosDevices\\Y700WifiNdis");
        PDRIVER_DISPATCH dispatch[IRP_MJ_MAXIMUM_FUNCTION + 1];
        RtlZeroMemory(dispatch, sizeof(dispatch));
        dispatch[IRP_MJ_CREATE] = ctlCreateClose;
        dispatch[IRP_MJ_CLOSE]  = ctlCreateClose;
        dispatch[IRP_MJ_DEVICE_CONTROL] = ctlDeviceControl;

        NDIS_DEVICE_OBJECT_ATTRIBUTES devAttr;
        RtlZeroMemory(&devAttr, sizeof(devAttr));
        devAttr.Header.Type = NDIS_OBJECT_TYPE_DEVICE_OBJECT_ATTRIBUTES;
        devAttr.Header.Revision = NDIS_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
        devAttr.Header.Size = NDIS_SIZEOF_DEVICE_OBJECT_ATTRIBUTES_REVISION_1;
        devAttr.DeviceName = &devName;
        devAttr.SymbolicName = &symName;
        devAttr.MajorFunctions = dispatch;
        (void)NdisRegisterDeviceEx(gMiniportDriverHandle, &devAttr, &gControlDevice, &gDeviceHandle);
    }
    return NDIS_STATUS_SUCCESS;

fail:
    if (a->core) wifi_core_destroy(a->core);
    if (a->rxNblPool) NdisFreeNetBufferListPool(a->rxNblPool);
    if (a->rxMdl) NdisFreeMdl(a->rxMdl);
    if (a->rxBuf) ExFreePoolWithTag(a->rxBuf, 'rx7Y');
    if (a->txRing) ExFreePoolWithTag(a->txRing, 'tx7Y');
    os_unmap_bar0(a);
    for (unsigned i = 0; i < WIFI_REG_COUNT; ++i) {
        if (a->reg[i]) MmUnmapIoSpace((PVOID)a->reg[i], kRegions[i].len);
    }
    ExFreePoolWithTag(a, 'ad7Y');
    return NDIS_STATUS_FAILURE;
}

static VOID mpHalt(NDIS_HANDLE adapterCtx, NDIS_HALT_ACTION action) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)adapterCtx;
    if (!a) return;
    if (gAdapter == a) gAdapter = NULL;

    if (gDeviceHandle) {
        NdisDeregisterDeviceEx(gDeviceHandle);
        gDeviceHandle = NULL;
        gControlDevice = NULL;
    }

    KeWaitForSingleObject(&a->ioctlMutex, Executive, KernelMode, FALSE, NULL);
    InterlockedExchange(&a->stopping, 1);
    KeSetEvent(&a->wakeEvent, IO_NO_INCREMENT, FALSE);
    KeReleaseMutex(&a->ioctlMutex, FALSE);

    if (a->workerThread) {
        KeWaitForSingleObject(a->workerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(a->workerThread);
        a->workerThread = NULL;
    }
    if (a->core) { wifi_core_destroy(a->core); a->core = NULL; }
    if (a->rxNblPool) { NdisFreeNetBufferListPool(a->rxNblPool); a->rxNblPool = NULL; }
    if (a->rxMdl) { NdisFreeMdl(a->rxMdl); a->rxMdl = NULL; }
    if (a->rxBuf) { ExFreePoolWithTag(a->rxBuf, 'rx7Y'); a->rxBuf = NULL; }
    if (a->txRing) { ExFreePoolWithTag(a->txRing, 'tx7Y'); a->txRing = NULL; }
    os_unmap_bar0(a);
    for (unsigned i = 0; i < WIFI_REG_COUNT; ++i) {
        if (a->reg[i]) { MmUnmapIoSpace((PVOID)a->reg[i], kRegions[i].len); a->reg[i] = NULL; }
    }
    ExFreePoolWithTag(a, 'ad7Y');
}

static VOID mpShutdown(NDIS_HANDLE adapterCtx, NDIS_SHUTDOWN_ACTION action) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)adapterCtx;
    if (a && a->core) wifi_core_shutdown(a->core);
}

static NDIS_STATUS mpPause(NDIS_HANDLE adapterCtx, PNDIS_MINIPORT_PAUSE_PARAMETERS params) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)adapterCtx;
    InterlockedExchange(&a->paused, 1);
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS mpRestart(NDIS_HANDLE adapterCtx, PNDIS_MINIPORT_RESTART_PARAMETERS params) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)adapterCtx;
    InterlockedExchange(&a->paused, 0);
    return NDIS_STATUS_SUCCESS;
}

static VOID mpSendNbls(NDIS_HANDLE adapterCtx, PNET_BUFFER_LIST nblList, NDIS_PORT_NUMBER port, ULONG sendFlags) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)adapterCtx;
    BOOLEAN link = InterlockedCompareExchange(&a->linkUp, 0, 0) != 0;
    BOOLEAN paused = InterlockedCompareExchange(&a->paused, 0, 0) != 0;
    BOOLEAN queuedAny = FALSE;

    for (PNET_BUFFER_LIST nbl = nblList; nbl; nbl = NET_BUFFER_LIST_NEXT_NBL(nbl)) {
        if (!link || paused) {
            NET_BUFFER_LIST_STATUS(nbl) = NDIS_STATUS_PAUSED;
            continue;
        }
        NDIS_STATUS st = NDIS_STATUS_SUCCESS;
        for (PNET_BUFFER nb = NET_BUFFER_LIST_FIRST_NB(nbl); nb; nb = NET_BUFFER_NEXT_NB(nb)) {
            ULONG len = NET_BUFFER_DATA_LENGTH(nb);
            if (len < 14u || len > TX_FRAME_MAX) { a->statTxErr++; continue; }

            KLOCK_QUEUE_HANDLE lq;
            KeAcquireInStackQueuedSpinLock(&a->txLock, &lq);
            if ((a->txHead - a->txTail) >= TX_RING_SLOTS) {
                KeReleaseInStackQueuedSpinLock(&lq);
                a->statTxErr++;
                continue;
            }
            TxSlot *slot = &a->txRing[a->txHead % TX_RING_SLOTS];
            PVOID flat = NdisGetDataBuffer(nb, len, slot->data, 1, 0);
            if (flat) {
                if (flat != slot->data) RtlCopyMemory(slot->data, flat, len);
                slot->len = (uint16_t)len;
                a->txHead++;
                a->statTxOk++;
                a->statTxBytes += len;
                queuedAny = TRUE;
            } else {
                a->statTxErr++;
            }
            KeReleaseInStackQueuedSpinLock(&lq);
        }
        NET_BUFFER_LIST_STATUS(nbl) = st;
    }

    if (queuedAny) KeSetEvent(&a->wakeEvent, IO_NO_INCREMENT, FALSE);
    ULONG completeFlags = NDIS_TEST_SEND_AT_DISPATCH_LEVEL(sendFlags) ? NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0;
    NdisMSendNetBufferListsComplete(a->miniportHandle, nblList, completeFlags);
}

static VOID mpReturnNbls(NDIS_HANDLE adapterCtx, PNET_BUFFER_LIST nblList, ULONG returnFlags) {
    /* All indications use NDIS_RECEIVE_FLAGS_RESOURCES (synchronous), so nothing arrives here. */
}

static VOID mpCancelSend(NDIS_HANDLE adapterCtx, PVOID cancelId) {}
static VOID mpCancelOid(NDIS_HANDLE adapterCtx, PVOID requestId) {}
static BOOLEAN mpCheckForHang(NDIS_HANDLE adapterCtx) { return FALSE; }
static NDIS_STATUS mpReset(NDIS_HANDLE adapterCtx, PBOOLEAN addressingReset) { *addressingReset = FALSE; return NDIS_STATUS_SUCCESS; }
static VOID mpDevicePnp(NDIS_HANDLE adapterCtx, PNET_DEVICE_PNP_EVENT pnpEvent) {}

static NDIS_STATUS mpOidRequest(NDIS_HANDLE adapterCtx, PNDIS_OID_REQUEST req) {
    Y7WifiAdapter *a = (Y7WifiAdapter *)adapterCtx;
    if (req->RequestType == NdisRequestSetInformation) {
        NDIS_OID oid = req->DATA.SET_INFORMATION.Oid;
        ULONG len = req->DATA.SET_INFORMATION.InformationBufferLength;
        PVOID buf = req->DATA.SET_INFORMATION.InformationBuffer;
        req->DATA.SET_INFORMATION.BytesRead = len;
        switch (oid) {
        case OID_GEN_CURRENT_PACKET_FILTER:
            if (len >= sizeof(ULONG)) a->packetFilter = *(ULONG *)buf;
            return NDIS_STATUS_SUCCESS;
        case OID_GEN_CURRENT_LOOKAHEAD:
        case OID_802_3_MULTICAST_LIST:
        case OID_PNP_SET_POWER:
            return NDIS_STATUS_SUCCESS;
        default:
            return NDIS_STATUS_NOT_SUPPORTED;
        }
    }
    if (req->RequestType != NdisRequestQueryInformation && req->RequestType != NdisRequestQueryStatistics) {
        return NDIS_STATUS_NOT_SUPPORTED;
    }

    NDIS_OID oid = req->DATA.QUERY_INFORMATION.Oid;
    PVOID buf = req->DATA.QUERY_INFORMATION.InformationBuffer;
    ULONG bufLen = req->DATA.QUERY_INFORMATION.InformationBufferLength;
    ULONG ulVal = 0;
    uint64_t u64Val = 0;
    const void *src = &ulVal;
    ULONG srcLen = sizeof(ULONG);
    static const char kVendorDesc[] = "Y700 TB322FU WCN7860 Wi-Fi 7";
    NDIS_STATISTICS_INFO stats;
    NDIS_INTERRUPT_MODERATION_PARAMETERS imod;

    switch (oid) {
    case OID_GEN_SUPPORTED_LIST:
        src = kSupportedOids; srcLen = sizeof(kSupportedOids); break;
    case OID_GEN_HARDWARE_STATUS:
        ulVal = NdisHardwareStatusReady; break;
    case OID_GEN_MEDIA_SUPPORTED:
    case OID_GEN_MEDIA_IN_USE:
        ulVal = NdisMedium802_3; break;
    case OID_GEN_MAXIMUM_LOOKAHEAD:
    case OID_GEN_CURRENT_LOOKAHEAD:
    case OID_GEN_MAXIMUM_FRAME_SIZE:
    case OID_GEN_TRANSMIT_BLOCK_SIZE:
    case OID_GEN_RECEIVE_BLOCK_SIZE:
        ulVal = 1500; break;
    case OID_GEN_MAXIMUM_TOTAL_SIZE:
        ulVal = 1514; break;
    case OID_GEN_TRANSMIT_BUFFER_SPACE:
    case OID_GEN_RECEIVE_BUFFER_SPACE:
        ulVal = 1514 * 64; break;
    case OID_GEN_LINK_SPEED:
        ulVal = a->linkUp ? (ULONG)(a->linkBps / 100ull) : 540000u; break;
    case OID_GEN_VENDOR_ID:
        ulVal = 0x0017CB00u; break;
    case OID_GEN_VENDOR_DESCRIPTION:
        src = kVendorDesc; srcLen = sizeof(kVendorDesc); break;
    case OID_GEN_CURRENT_PACKET_FILTER:
        ulVal = a->packetFilter; break;
    case OID_GEN_MAC_OPTIONS:
        ulVal = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | NDIS_MAC_OPTION_TRANSFERS_NOT_PEND | NDIS_MAC_OPTION_NO_LOOPBACK; break;
    case OID_GEN_MEDIA_CONNECT_STATUS:
        ulVal = a->linkUp ? NdisMediaStateConnected : NdisMediaStateDisconnected; break;
    case OID_GEN_MAXIMUM_SEND_PACKETS:
        ulVal = 64; break;
    case OID_GEN_XMIT_OK:
        u64Val = a->statTxOk; src = &u64Val; srcLen = sizeof(u64Val); break;
    case OID_GEN_RCV_OK:
        u64Val = a->statRxOk; src = &u64Val; srcLen = sizeof(u64Val); break;
    case OID_GEN_XMIT_ERROR:
        u64Val = a->statTxErr; src = &u64Val; srcLen = sizeof(u64Val); break;
    case OID_GEN_RCV_ERROR:
        u64Val = a->statRxErr; src = &u64Val; srcLen = sizeof(u64Val); break;
    case OID_GEN_RCV_NO_BUFFER:
    case OID_802_3_RCV_ERROR_ALIGNMENT:
    case OID_802_3_XMIT_ONE_COLLISION:
    case OID_802_3_XMIT_MORE_COLLISIONS:
        ulVal = 0; break;
    case OID_GEN_STATISTICS:
        RtlZeroMemory(&stats, sizeof(stats));
        stats.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
        stats.Header.Revision = NDIS_STATISTICS_INFO_REVISION_1;
        stats.Header.Size = NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
        stats.SupportedStatistics = NDIS_STATISTICS_DIRECTED_FRAMES_RCV_SUPPORTED |
                                    NDIS_STATISTICS_DIRECTED_FRAMES_XMIT_SUPPORTED |
                                    NDIS_STATISTICS_BYTES_RCV_SUPPORTED |
                                    NDIS_STATISTICS_BYTES_XMIT_SUPPORTED;
        stats.ifHCInOctets = a->statRxBytes;
        stats.ifHCInUcastPkts = a->statRxOk;
        stats.ifHCOutOctets = a->statTxBytes;
        stats.ifHCOutUcastPkts = a->statTxOk;
        src = &stats; srcLen = sizeof(stats); break;
    case OID_GEN_INTERRUPT_MODERATION:
        RtlZeroMemory(&imod, sizeof(imod));
        imod.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
        imod.Header.Revision = NDIS_INTERRUPT_MODERATION_PARAMETERS_REVISION_1;
        imod.Header.Size = NDIS_SIZEOF_INTERRUPT_MODERATION_PARAMETERS_REVISION_1;
        imod.InterruptModeration = NdisInterruptModerationNotSupported;
        src = &imod; srcLen = sizeof(imod); break;
    case OID_802_3_PERMANENT_ADDRESS:
    case OID_802_3_CURRENT_ADDRESS:
        src = a->mac; srcLen = 6; break;
    case OID_802_3_MAXIMUM_LIST_SIZE:
        ulVal = 32; break;
    case OID_PNP_QUERY_POWER:
        return NDIS_STATUS_SUCCESS;
    default:
        return NDIS_STATUS_NOT_SUPPORTED;
    }

    if (bufLen < srcLen) {
        req->DATA.QUERY_INFORMATION.BytesNeeded = srcLen;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }
    RtlCopyMemory(buf, src, srcLen);
    req->DATA.QUERY_INFORMATION.BytesWritten = srcLen;
    return NDIS_STATUS_SUCCESS;
}

static VOID mpUnload(PDRIVER_OBJECT driverObj) {
    if (gDeviceHandle) {
        NdisDeregisterDeviceEx(gDeviceHandle);
        gDeviceHandle = NULL;
        gControlDevice = NULL;
    }
    if (gMiniportDriverHandle) {
        NdisMDeregisterMiniportDriver(gMiniportDriverHandle);
        gMiniportDriverHandle = NULL;
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driverObj, PUNICODE_STRING regPath) {
    KeInitializeSpinLock(&gAdapterLock);

    NDIS_MINIPORT_DRIVER_CHARACTERISTICS mp;
    RtlZeroMemory(&mp, sizeof(mp));
    mp.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    mp.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    mp.Header.Size = NDIS_SIZEOF_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    mp.MajorNdisVersion = 6;
    mp.MinorNdisVersion = 30;
    mp.MajorDriverVersion = 0;
    mp.MinorDriverVersion = 3;
    mp.InitializeHandlerEx = mpInitialize;
    mp.HaltHandlerEx = mpHalt;
    mp.UnloadHandler = mpUnload;
    mp.PauseHandler = mpPause;
    mp.RestartHandler = mpRestart;
    mp.OidRequestHandler = mpOidRequest;
    mp.SendNetBufferListsHandler = mpSendNbls;
    mp.ReturnNetBufferListsHandler = mpReturnNbls;
    mp.CancelSendHandler = mpCancelSend;
    mp.CheckForHangHandlerEx = mpCheckForHang;
    mp.ResetHandlerEx = mpReset;
    mp.DevicePnPEventNotifyHandler = mpDevicePnp;
    mp.ShutdownHandlerEx = mpShutdown;
    mp.CancelOidRequestHandler = mpCancelOid;

    NDIS_STATUS st = NdisMRegisterMiniportDriver(driverObj, regPath, NULL, &mp, &gMiniportDriverHandle);
    if (st != NDIS_STATUS_SUCCESS) return st;
    return STATUS_SUCCESS;
}
