/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C17 WDM Lower Filter Driver implementing Windows Native BthX (bthxddi.h) under BthMini.sys */
#include <ntddk.h>
#include <bthxddi.h>
#include "bridge.h"

/* Unique locally administered BD_ADDR (distinct from Wi-Fi 02:70:04:78:60:01) */
static const uint8_t kBtBdAddr[6] = { 0x02, 0x70, 0x04, 0x78, 0x60, 0x02 };

typedef struct {
    uint64_t phys;
    uint32_t len;
} BtRegionSpec;

static const BtRegionSpec kRegions[BT_REG_COUNT] = {
    { 0x00100000ull, 0x00060000u }, /* GCC */
    { 0x0F100000ull, 0x0001D000u }, /* TLMM GPIO 0..28 */
    { 0x00898000ull, 0x00004000u }, /* QUP2 SE6 (UART14) */
    { 0x008C0000ull, 0x00002000u }, /* QUP2 wrapper */
    { 0x0C400000ull, 0x00050000u }, /* SPMI core/cnfg/obsv */
    { 0x16520000ull, 0x00010000u }, /* RPMh RSC DRV-2 */
};

#define BT_TX_SLOTS   64u
#define BT_TX_MAX     1056u
#define BT_RX_SLOTS   64u
#define BT_RX_MAX     1056u

typedef struct {
    uint8_t  type;
    uint16_t len;
    uint8_t  data[BT_TX_MAX];
} BtPktSlot;

typedef struct {
    LIST_ENTRY list;
    KSPIN_LOCK lock;
    IO_CSQ     csq;
} BtCsqQueue;

typedef struct Y7BtExt {
    BOOLEAN isControl;
    PDEVICE_OBJECT self;
    PDEVICE_OBJECT pdo;
    PDEVICE_OBJECT lower;
    PDEVICE_OBJECT ctrlDev;

    volatile uint8_t *reg[BT_REG_COUNT];
    BtCore *core;

    /* Dedicated HCI worker thread */
    PKTHREAD workerThread;
    volatile LONG stopping;
    volatile LONG started;
    KEVENT wakeEvent;

    /* TX ring (IOCTL_BTHX_WRITE_HCI -> worker thread) */
    KSPIN_LOCK txLock;
    BtPktSlot *txRing;
    uint32_t txHead;
    uint32_t txTail;

    /* RX pending IRP queues (Cancel-Safe!) + buffered RX rings for Event & ACL */
    BtCsqQueue evtIrpQ;
    BtCsqQueue aclIrpQ;
    KSPIN_LOCK rxLock;
    BtPktSlot *evtRxRing;
    uint32_t evtRxHead, evtRxTail;
    BtPktSlot *aclRxRing;
    uint32_t aclRxHead, aclRxTail;
    BtPktSlot *workerTmp;

    /* BthX diagnostics */
    volatile LONG cntGetVer;
    volatile LONG cntSetVer;
    volatile LONG cntQueryCaps;
} Y7BtExt;

static Y7BtExt *volatile gActiveExt = NULL;

/* ---------------- Cancel-Safe IRP Queue (IO_CSQ) Callbacks ---------------- */
static VOID csqInsertIrp(PIO_CSQ csq, PIRP irp) {
    BtCsqQueue *q = CONTAINING_RECORD(csq, BtCsqQueue, csq);
    InsertTailList(&q->list, &irp->Tail.Overlay.ListEntry);
}
static VOID csqRemoveIrp(PIO_CSQ csq, PIRP irp) {
    UNREFERENCED_PARAMETER(csq);
    RemoveEntryList(&irp->Tail.Overlay.ListEntry);
}
static PIRP csqPeekNextIrp(PIO_CSQ csq, PIRP irp, PVOID peekCtx) {
    UNREFERENCED_PARAMETER(peekCtx);
    BtCsqQueue *q = CONTAINING_RECORD(csq, BtCsqQueue, csq);
    PLIST_ENTRY next = irp ? irp->Tail.Overlay.ListEntry.Flink : q->list.Flink;
    if (next == &q->list) return NULL;
    return CONTAINING_RECORD(next, IRP, Tail.Overlay.ListEntry);
}
static VOID csqAcquireLock(PIO_CSQ csq, PKIRQL irql) {
    BtCsqQueue *q = CONTAINING_RECORD(csq, BtCsqQueue, csq);
    KeAcquireSpinLock(&q->lock, irql);
}
static VOID csqReleaseLock(PIO_CSQ csq, KIRQL irql) {
    BtCsqQueue *q = CONTAINING_RECORD(csq, BtCsqQueue, csq);
    KeReleaseSpinLock(&q->lock, irql);
}
static VOID csqCompleteCanceled(PIO_CSQ csq, PIRP irp) {
    UNREFERENCED_PARAMETER(csq);
    irp->IoStatus.Status = STATUS_CANCELLED;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
}
static void csqInit(BtCsqQueue *q) {
    InitializeListHead(&q->list);
    KeInitializeSpinLock(&q->lock);
    IoCsqInitialize(&q->csq, csqInsertIrp, csqRemoveIrp, csqPeekNextIrp,
                    csqAcquireLock, csqReleaseLock, csqCompleteCanceled);
}
static void csqFlushCancel(BtCsqQueue *q) {
    for (;;) {
        PIRP irp = IoCsqRemoveNextIrp(&q->csq, NULL);
        if (!irp) break;
        irp->IoStatus.Status = STATUS_CANCELLED;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
    }
}

/* ---------------- OS Callbacks for BtCore ---------------- */
static uint32_t os_rd32(void *ctx, unsigned idx, uint32_t off) {
    Y7BtExt *e = (Y7BtExt *)ctx;
    if (idx >= BT_REG_COUNT || !e->reg[idx] || off + 4u > kRegions[idx].len) return 0xffffffffu;
    return READ_REGISTER_ULONG((volatile ULONG *)(e->reg[idx] + off));
}
static void os_wr32(void *ctx, unsigned idx, uint32_t off, uint32_t val) {
    Y7BtExt *e = (Y7BtExt *)ctx;
    if (idx >= BT_REG_COUNT || !e->reg[idx] || off + 4u > kRegions[idx].len) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(e->reg[idx] + off), val);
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
static uint64_t os_now_us(void *ctx) {
    UNREFERENCED_PARAMETER(ctx);
    return (uint64_t)(KeQueryInterruptTime() / 10ULL);
}
static void *os_alloc_np(void *ctx, size_t bytes) {
    UNREFERENCED_PARAMETER(ctx);
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, 'bt7Y');
}
static void os_free_np(void *ctx, void *ptr) {
    UNREFERENCED_PARAMETER(ctx);
    if (ptr) ExFreePoolWithTag(ptr, 'bt7Y');
}
static volatile uint32_t *os_map_io(void *ctx, uint64_t phys, uint32_t len, int writable) {
    UNREFERENCED_PARAMETER(ctx);
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)phys;
    ULONG prot = writable ? (PAGE_READWRITE | PAGE_NOCACHE) : (PAGE_READONLY | PAGE_NOCACHE);
    return (volatile uint32_t *)MmMapIoSpaceEx(pa, len, prot);
}
static void os_unmap_io(void *ctx, volatile uint32_t *va, uint32_t len) {
    UNREFERENCED_PARAMETER(ctx);
    if (va) MmUnmapIoSpace((PVOID)va, len);
}
static uint32_t os_rd_io32(volatile uint32_t *va, uint32_t byte_off) {
    return READ_REGISTER_ULONG((volatile ULONG *)((volatile uint8_t *)va + byte_off));
}
static void os_wr_io32(volatile uint32_t *va, uint32_t byte_off, uint32_t val) {
    WRITE_REGISTER_ULONG((volatile ULONG *)((volatile uint8_t *)va + byte_off), val);
    KeMemoryBarrier();
}

static BOOLEAN build_bt_fw_path(const char *name, WCHAR *buf, size_t cap) {
    static const WCHAR prefix[] = L"\\??\\C:\\Y700Bt\\fw\\";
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
    if (!build_bt_fw_path(name, path, 128)) return 0;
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
    if (!NT_SUCCESS(st) || info.EndOfFile.QuadPart <= 0 || info.EndOfFile.QuadPart > 0x200000LL) return 0;
    return (uint32_t)info.EndOfFile.QuadPart;
}

static int os_file_read(void *ctx, const char *name, uint32_t offset, void *dst, uint32_t bytes) {
    UNREFERENCED_PARAMETER(ctx);
    if (!dst || !bytes) return -22;
    WCHAR path[128];
    if (!build_bt_fw_path(name, path, 128)) return -22;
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
        if (chunk > 0x10000u) chunk = 0x10000u;
        st = ZwReadFile(h, NULL, NULL, NULL, &iosb, out + done, chunk, &pos, NULL);
        if (!NT_SUCCESS(st) || iosb.Information == 0) { ZwClose(h); return -5; }
        done += (uint32_t)iosb.Information;
    }
    ZwClose(h);
    return 0;
}

/* ---------------- BthX RX Delivery Helpers ---------------- */
static void completeReadIrpWithPacket(PIRP irp, uint8_t pktType, const uint8_t *data, uint32_t len) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID outBuf = irp->UserBuffer ? irp->UserBuffer : irp->AssociatedIrp.SystemBuffer;
    ULONG need = (ULONG)FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + len;
    if (!outBuf || outLen < need) {
        irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
        irp->IoStatus.Information = 0;
    } else {
        PBTHX_HCI_READ_WRITE_CONTEXT ctx = (PBTHX_HCI_READ_WRITE_CONTEXT)outBuf;
        ctx->Type = pktType;
        ctx->DataLen = len;
        RtlCopyMemory(ctx->Data, data, len);
        irp->IoStatus.Status = STATUS_SUCCESS;
        irp->IoStatus.Information = need;
    }
    IoCompleteRequest(irp, IO_NO_INCREMENT);
}

static void os_on_rx_hci(void *ctx, uint8_t pktType, const uint8_t *data, uint32_t len) {
    Y7BtExt *e = (Y7BtExt *)ctx;
    if (!data || !len || len > BT_RX_MAX) return;
    BtCsqQueue *q = (pktType == HciPacketEvent) ? &e->evtIrpQ :
                    (pktType == HciPacketAclData) ? &e->aclIrpQ : NULL;
    if (!q) return;

    /* Fast path: complete a waiting BthMini READ_HCI IRP immediately */
    PIRP irp = IoCsqRemoveNextIrp(&q->csq, NULL);
    if (irp) {
        completeReadIrpWithPacket(irp, pktType, data, len);
        return;
    }

    /* Otherwise buffer in our RX ring until BthMini posts its next READ_HCI IRP */
    KLOCK_QUEUE_HANDLE lq;
    KeAcquireInStackQueuedSpinLock(&e->rxLock, &lq);
    if (pktType == HciPacketEvent) {
        if ((e->evtRxHead - e->evtRxTail) < BT_RX_SLOTS) {
            BtPktSlot *s = &e->evtRxRing[e->evtRxHead % BT_RX_SLOTS];
            s->type = pktType; s->len = (uint16_t)len;
            RtlCopyMemory(s->data, data, len);
            e->evtRxHead++;
        }
    } else {
        if ((e->aclRxHead - e->aclRxTail) < BT_RX_SLOTS) {
            BtPktSlot *s = &e->aclRxRing[e->aclRxHead % BT_RX_SLOTS];
            s->type = pktType; s->len = (uint16_t)len;
            RtlCopyMemory(s->data, data, len);
            e->aclRxHead++;
        }
    }
    KeReleaseInStackQueuedSpinLock(&lq);
}

static void drainBufferedRx(Y7BtExt *e) {
    /* Only called from btWorkerRoutine (single consumer of rxRing -> IO_CSQ) */
    for (int kind = 0; kind < 2; ++kind) {
        BtCsqQueue *q = (kind == 0) ? &e->evtIrpQ : &e->aclIrpQ;
        for (;;) {
            BOOLEAN hasData = FALSE;
            KLOCK_QUEUE_HANDLE lq;
            KeAcquireInStackQueuedSpinLock(&e->rxLock, &lq);
            hasData = (kind == 0) ? (e->evtRxHead != e->evtRxTail) : (e->aclRxHead != e->aclRxTail);
            KeReleaseInStackQueuedSpinLock(&lq);
            if (!hasData) break;

            PIRP irp = IoCsqRemoveNextIrp(&q->csq, NULL);
            if (!irp) break;

            BOOLEAN popped = FALSE;
            KeAcquireInStackQueuedSpinLock(&e->rxLock, &lq);
            if (kind == 0 && e->evtRxHead != e->evtRxTail) {
                BtPktSlot *s = &e->evtRxRing[e->evtRxTail % BT_RX_SLOTS];
                e->workerTmp->type = s->type;
                e->workerTmp->len  = s->len;
                RtlCopyMemory(e->workerTmp->data, s->data, s->len);
                e->evtRxTail++;
                popped = TRUE;
            } else if (kind == 1 && e->aclRxHead != e->aclRxTail) {
                BtPktSlot *s = &e->aclRxRing[e->aclRxTail % BT_RX_SLOTS];
                e->workerTmp->type = s->type;
                e->workerTmp->len  = s->len;
                RtlCopyMemory(e->workerTmp->data, s->data, s->len);
                e->aclRxTail++;
                popped = TRUE;
            }
            KeReleaseInStackQueuedSpinLock(&lq);
            if (popped) {
                completeReadIrpWithPacket(irp, e->workerTmp->type, e->workerTmp->data, e->workerTmp->len);
            } else {
                /* Should never happen (single consumer), re-pend safely */
                IoMarkIrpPending(irp);
                IoCsqInsertIrp(&q->csq, irp, NULL);
                break;
            }
        }
    }
}

/* ---------------- Dedicated HCI TX/RX Worker Thread ---------------- */
static VOID btWorkerRoutine(PVOID startCtx) {
    Y7BtExt *e = (Y7BtExt *)startCtx;
    while (InterlockedCompareExchange(&e->stopping, 0, 0) == 0) {
        int busy = 0;

        /* 0. Deliver any previously buffered RX packets to newly posted BthMini READ_HCI IRPs */
        drainBufferedRx(e);

        /* 1. Drain any pending TX HCI commands/ACL frames from BthMini */
        for (unsigned n = 0; n < 16u; ++n) {
            BOOLEAN haveTx = FALSE;
            KLOCK_QUEUE_HANDLE lq;
            KeAcquireInStackQueuedSpinLock(&e->txLock, &lq);
            if (e->txHead != e->txTail) {
                BtPktSlot *s = &e->txRing[e->txTail % BT_TX_SLOTS];
                e->workerTmp->type = s->type;
                e->workerTmp->len  = s->len;
                RtlCopyMemory(e->workerTmp->data, s->data, s->len);
                e->txTail++;
                haveTx = TRUE;
            }
            KeReleaseInStackQueuedSpinLock(&lq);
            if (!haveTx) break;
            if (e->core) (void)bt_core_send_hci(e->core, e->workerTmp->type, e->workerTmp->data, e->workerTmp->len);
            busy = 1;
        }

        /* 2. Drain GENI UART14 RX FIFO & dispatch complete H4 frames to BthMini */
        if (e->core) {
            for (unsigned r = 0; r < 16u; ++r) {
                if (!bt_core_poll_rx(e->core)) break;
                busy = 1;
            }
        }
        drainBufferedRx(e);

        if (busy) continue;

        /* 3. Sleep up to 1 ms (GENI UART hardware RFR flow control prevents any FIFO overrun) */
        LARGE_INTEGER timeout;
        timeout.QuadPart = -10000LL; /* 1 ms */
        KeWaitForSingleObject(&e->wakeEvent, Executive, KernelMode, FALSE, &timeout);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ---------------- BthX IOCTL Dispatch (BthMini <-> Y700Bt) ---------------- */
static NTSTATUS handleBthxIoctl(Y7BtExt *e, PIRP irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    ULONG code   = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen  = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID inBuf  = sp->Parameters.DeviceIoControl.Type3InputBuffer ?
                   sp->Parameters.DeviceIoControl.Type3InputBuffer : irp->AssociatedIrp.SystemBuffer;
    PVOID outBuf = irp->UserBuffer ? irp->UserBuffer : irp->AssociatedIrp.SystemBuffer;

    switch (code) {
    case IOCTL_BTHX_GET_VERSION: {
        InterlockedIncrement(&e->cntGetVer);
        if (!outBuf || outLen < sizeof(BTHX_VERSION)) {
            irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
            irp->IoStatus.Information = 0;
        } else {
            BTHX_VERSION v = { BTHX_DDI_VERSION_1 };
            RtlCopyMemory(outBuf, &v, sizeof(v));
            irp->IoStatus.Status = STATUS_SUCCESS;
            irp->IoStatus.Information = sizeof(v);
        }
        NTSTATUS st = irp->IoStatus.Status;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return st;
    }
    case IOCTL_BTHX_SET_VERSION: {
        InterlockedIncrement(&e->cntSetVer);
        if (!inBuf || inLen < sizeof(BTHX_VERSION)) {
            irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        } else {
            BTHX_VERSION v = *(PBTHX_VERSION)inBuf;
            irp->IoStatus.Status = (v.Version == BTHX_DDI_VERSION_1) ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
        }
        irp->IoStatus.Information = 0;
        NTSTATUS st = irp->IoStatus.Status;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return st;
    }
    case IOCTL_BTHX_QUERY_CAPABILITIES: {
        InterlockedIncrement(&e->cntQueryCaps);
        if (!outBuf || outLen < sizeof(BTHX_CAPABILITIES)) {
            irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
            irp->IoStatus.Information = 0;
        } else {
            PBTHX_CAPABILITIES c = (PBTHX_CAPABILITIES)outBuf;
            RtlZeroMemory(c, sizeof(*c));
            c->MaxAclTransferInSize = 1024u;
            c->ScoSupport           = ScoSupportHCIBypass;
            c->MaxScoChannels       = 1u;
            c->IsDeviceIdleCapable  = FALSE;
            c->IsDeviceWakeCapable  = FALSE;
            irp->IoStatus.Status = STATUS_SUCCESS;
            irp->IoStatus.Information = sizeof(*c);
        }
        NTSTATUS st = irp->IoStatus.Status;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return st;
    }
    case IOCTL_BTHX_WRITE_HCI: {
        if (InterlockedCompareExchange(&e->stopping, 0, 0) != 0) {
            irp->IoStatus.Status = STATUS_DEVICE_NOT_READY;
            irp->IoStatus.Information = 0;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return STATUS_DEVICE_NOT_READY;
        }
        if (!inBuf || inLen < (ULONG)FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + 1u ||
            !outBuf || outLen < sizeof(ULONG)) {
            irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
            irp->IoStatus.Information = 0;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return STATUS_INVALID_PARAMETER;
        }
        PBTHX_HCI_READ_WRITE_CONTEXT ctx = (PBTHX_HCI_READ_WRITE_CONTEXT)inBuf;
        if ((ctx->Type != HciPacketCommand && ctx->Type != HciPacketAclData) ||
            ctx->DataLen == 0 || ctx->DataLen > BT_TX_MAX ||
            inLen < (ULONG)FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + ctx->DataLen) {
            irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
            irp->IoStatus.Information = 0;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return STATUS_INVALID_PARAMETER;
        }
        NTSTATUS st = STATUS_SUCCESS;
        KLOCK_QUEUE_HANDLE lq;
        KeAcquireInStackQueuedSpinLock(&e->txLock, &lq);
        if ((e->txHead - e->txTail) < BT_TX_SLOTS) {
            BtPktSlot *s = &e->txRing[e->txHead % BT_TX_SLOTS];
            s->type = ctx->Type;
            s->len  = (uint16_t)ctx->DataLen;
            RtlCopyMemory(s->data, ctx->Data, ctx->DataLen);
            e->txHead++;
        } else {
            st = STATUS_INSUFFICIENT_RESOURCES;
        }
        KeReleaseInStackQueuedSpinLock(&lq);
        if (NT_SUCCESS(st)) {
            KeSetEvent(&e->wakeEvent, IO_NO_INCREMENT, FALSE);
            *(ULONG *)outBuf = ctx->DataLen;
            irp->IoStatus.Status = STATUS_SUCCESS;
            irp->IoStatus.Information = sizeof(ULONG);
        } else {
            irp->IoStatus.Status = st;
            irp->IoStatus.Information = 0;
        }
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return st;
    }
    case IOCTL_BTHX_READ_HCI: {
        if (InterlockedCompareExchange(&e->stopping, 0, 0) != 0) {
            irp->IoStatus.Status = STATUS_CANCELLED;
            irp->IoStatus.Information = 0;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return STATUS_CANCELLED;
        }
        if (!inBuf || inLen < sizeof(BTHX_HCI_PACKET_TYPE) ||
            !outBuf || outLen < sizeof(BTHX_HCI_READ_WRITE_CONTEXT)) {
            irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
            irp->IoStatus.Information = 0;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return STATUS_INVALID_PARAMETER;
        }
        BTHX_HCI_PACKET_TYPE pktType = *(BTHX_HCI_PACKET_TYPE *)inBuf;
        if (pktType != HciPacketEvent && pktType != HciPacketAclData) {
            irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
            irp->IoStatus.Information = 0;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return STATUS_INVALID_PARAMETER;
        }

        /* Pend into the Cancel-Safe IRP Queue and wake worker thread immediately to match any buffered RX! */
        IoMarkIrpPending(irp);
        IoCsqInsertIrp((pktType == HciPacketEvent) ? &e->evtIrpQ.csq : &e->aclIrpQ.csq, irp, NULL);
        KeSetEvent(&e->wakeEvent, IO_NO_INCREMENT, FALSE);
        return STATUS_PENDING;
    }
    default:
        IoSkipCurrentIrpStackLocation(irp);
        return IoCallDriver(e->lower, irp);
    }
}

/* ---------------- Control Device (\\.\Y700BtDiag) ---------------- */
static void createControlDev(PDRIVER_OBJECT drv, Y7BtExt *e) {
    if (e->ctrlDev) return;
    UNICODE_STRING devName, symName;
    RtlInitUnicodeString(&devName, L"\\Device\\Y700BtDiag");
    RtlInitUnicodeString(&symName, L"\\DosDevices\\Y700BtDiag");
    PDEVICE_OBJECT cdev = NULL;
    if (!NT_SUCCESS(IoCreateDevice(drv, sizeof(Y7BtExt), &devName, FILE_DEVICE_UNKNOWN,
                                   FILE_DEVICE_SECURE_OPEN, FALSE, &cdev)))
        return;
    Y7BtExt *ce = (Y7BtExt *)cdev->DeviceExtension;
    RtlZeroMemory(ce, sizeof(*ce));
    ce->isControl = TRUE;
    ce->self = cdev;
    cdev->Flags |= DO_BUFFERED_IO;
    cdev->Flags &= ~DO_DEVICE_INITIALIZING;
    if (!NT_SUCCESS(IoCreateSymbolicLink(&symName, &devName))) {
        IoDeleteDevice(cdev);
        return;
    }
    e->ctrlDev = cdev;
}

static void destroyControlDev(Y7BtExt *e) {
    if (!e->ctrlDev) return;
    UNICODE_STRING symName;
    RtlInitUnicodeString(&symName, L"\\DosDevices\\Y700BtDiag");
    IoDeleteSymbolicLink(&symName);
    IoDeleteDevice(e->ctrlDev);
    e->ctrlDev = NULL;
}

static void dumpBootLogToDisk(BtCore *core) {
    if (!core) return;
    Y7BtStatus *st = (Y7BtStatus *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(Y7BtStatus), 'lg7B');
    if (!st) return;
    RtlZeroMemory(st, sizeof(*st));
    bt_core_get_status(core, st);
    UNICODE_STRING u; RtlInitUnicodeString(&u, L"\\??\\C:\\Y700Bt\\boot.log");
    OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE h = NULL; IO_STATUS_BLOCK iosb;
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_GENERIC_WRITE, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                                FILE_SHARE_READ, FILE_OVERWRITE_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        ULONG len = st->log_len <= Y7BT_LOG_CAP ? st->log_len : Y7BT_LOG_CAP;
        if (len) ZwWriteFile(h, NULL, NULL, NULL, &iosb, st->log, len, NULL, NULL);
        ZwClose(h);
    }
    ExFreePoolWithTag(st, 'lg7B');
}

/* ---------------- Hardware Start / Stop ---------------- */
static NTSTATUS startHardware(Y7BtExt *e) {
    if (InterlockedCompareExchange(&e->started, 1, 0) != 0) return STATUS_SUCCESS;
    InterlockedExchange(&e->stopping, 0);

    for (unsigned i = 0; i < BT_REG_COUNT; ++i) {
        PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)kRegions[i].phys;
        e->reg[i] = (volatile uint8_t *)MmMapIoSpaceEx(pa, kRegions[i].len, PAGE_READWRITE | PAGE_NOCACHE);
        if (!e->reg[i]) goto fail;
    }

    e->txRing    = (BtPktSlot *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(BtPktSlot) * BT_TX_SLOTS, 'tx7B');
    e->evtRxRing = (BtPktSlot *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(BtPktSlot) * BT_RX_SLOTS, 'er7B');
    e->aclRxRing = (BtPktSlot *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(BtPktSlot) * BT_RX_SLOTS, 'ar7B');
    e->workerTmp = (BtPktSlot *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(BtPktSlot), 'wt7B');
    if (!e->txRing || !e->evtRxRing || !e->aclRxRing || !e->workerTmp) goto fail;

    BtOsOps ops = {
        e, os_rd32, os_wr32, os_delay_us, os_sleep_ms, os_now_us,
        os_alloc_np, os_free_np, os_map_io, os_unmap_io, os_rd_io32, os_wr_io32,
        os_file_size, os_file_read, os_on_rx_hci
    };
    e->core = bt_core_create(&ops, kBtBdAddr);
    if (!e->core) goto fail;

    /* Boot WCN7860 Bluetooth hardware BEFORE returning from START_DEVICE to BthMini.sys! */
    int rc = bt_core_start(e->core);
    dumpBootLogToDisk(e->core);
    gActiveExt = e;
    createControlDev(e->self->DriverObject, e);
    if (rc != 0) {
        return STATUS_DEVICE_NOT_READY;
    }

    HANDLE th = NULL;
    OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS nt = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, &oa, NULL, NULL, btWorkerRoutine, e);
    if (!NT_SUCCESS(nt)) goto fail;
    ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&e->workerThread, NULL);
    ZwClose(th);
    return STATUS_SUCCESS;

fail:
    InterlockedExchange(&e->started, 0);
    return STATUS_INSUFFICIENT_RESOURCES;
}

static void stopHardware(Y7BtExt *e) {
    InterlockedExchange(&e->stopping, 1);
    KeSetEvent(&e->wakeEvent, IO_NO_INCREMENT, FALSE);
    csqFlushCancel(&e->evtIrpQ);
    csqFlushCancel(&e->aclIrpQ);

    if (e->workerThread) {
        KeWaitForSingleObject(e->workerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(e->workerThread);
        e->workerThread = NULL;
    }
    if (gActiveExt == e) gActiveExt = NULL;
    destroyControlDev(e);

    if (e->core) { bt_core_destroy(e->core); e->core = NULL; }
    if (e->txRing)    { ExFreePoolWithTag(e->txRing, 'tx7B'); e->txRing = NULL; }
    if (e->evtRxRing) { ExFreePoolWithTag(e->evtRxRing, 'er7B'); e->evtRxRing = NULL; }
    if (e->aclRxRing) { ExFreePoolWithTag(e->aclRxRing, 'ar7B'); e->aclRxRing = NULL; }
    if (e->workerTmp) { ExFreePoolWithTag(e->workerTmp, 'wt7B'); e->workerTmp = NULL; }
    for (unsigned i = 0; i < BT_REG_COUNT; ++i) {
        if (e->reg[i]) { MmUnmapIoSpace((PVOID)e->reg[i], kRegions[i].len); e->reg[i] = NULL; }
    }
    InterlockedExchange(&e->started, 0);
}

/* ---------------- WDM Dispatch Routines ---------------- */
static NTSTATUS syncComplete(PDEVICE_OBJECT dev, PIRP irp, PVOID ctx) {
    UNREFERENCED_PARAMETER(dev); UNREFERENCED_PARAMETER(irp);
    KeSetEvent((PKEVENT)ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS dispatchPnp(PDEVICE_OBJECT dev, PIRP irp) {
    Y7BtExt *e = (Y7BtExt *)dev->DeviceExtension;
    if (e->isControl) {
        irp->IoStatus.Status = STATUS_SUCCESS;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    UCHAR minor = sp->MinorFunction;

    if (minor == IRP_MN_START_DEVICE) {
        KEVENT ev; KeInitializeEvent(&ev, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(irp);
        IoSetCompletionRoutine(irp, syncComplete, &ev, TRUE, TRUE, TRUE);
        NTSTATUS st = IoCallDriver(e->lower, irp);
        if (st == STATUS_PENDING) {
            KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
            st = irp->IoStatus.Status;
        }
        if (NT_SUCCESS(st)) {
            st = startHardware(e);
            irp->IoStatus.Status = st;
        }
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return st;
    }
    if (minor == IRP_MN_STOP_DEVICE || minor == IRP_MN_SURPRISE_REMOVAL) {
        stopHardware(e);
    } else if (minor == IRP_MN_REMOVE_DEVICE) {
        stopHardware(e);
        IoSkipCurrentIrpStackLocation(irp);
        NTSTATUS st = IoCallDriver(e->lower, irp);
        IoDetachDevice(e->lower);
        IoDeleteDevice(dev);
        return st;
    }

    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(e->lower, irp);
}

static NTSTATUS dispatchPower(PDEVICE_OBJECT dev, PIRP irp) {
    Y7BtExt *e = (Y7BtExt *)dev->DeviceExtension;
    PoStartNextPowerIrp(irp);
    if (e->isControl) {
        irp->IoStatus.Status = STATUS_SUCCESS;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }
    IoSkipCurrentIrpStackLocation(irp);
    return PoCallDriver(e->lower, irp);
}

static NTSTATUS dispatchCreateClose(PDEVICE_OBJECT dev, PIRP irp) {
    Y7BtExt *e = (Y7BtExt *)dev->DeviceExtension;
    if (e->isControl) {
        irp->IoStatus.Status = STATUS_SUCCESS;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }
    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(e->lower, irp);
}

static NTSTATUS dispatchIoctl(PDEVICE_OBJECT dev, PIRP irp) {
    Y7BtExt *e = (Y7BtExt *)dev->DeviceExtension;
    if (e->isControl) {
        PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
        NTSTATUS st = STATUS_INVALID_PARAMETER;
        ULONG_PTR info = 0;
        if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_Y700_BT_STATUS &&
            sp->Parameters.DeviceIoControl.OutputBufferLength == sizeof(Y7BtStatus)) {
            Y7BtStatus *out = (Y7BtStatus *)irp->AssociatedIrp.SystemBuffer;
            RtlZeroMemory(out, sizeof(*out));
            Y7BtExt *ae = gActiveExt;
            if (ae && ae->core) {
                bt_core_get_status(ae->core, out);
                out->bthx_get_ver    = (uint32_t)ae->cntGetVer;
                out->bthx_set_ver    = (uint32_t)ae->cntSetVer;
                out->bthx_query_caps = (uint32_t)ae->cntQueryCaps;
            }
            st = STATUS_SUCCESS;
            info = sizeof(*out);
        }
        irp->IoStatus.Status = st;
        irp->IoStatus.Information = info;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return st;
    }
    return handleBthxIoctl(e, irp);
}

static NTSTATUS dispatchPassthrough(PDEVICE_OBJECT dev, PIRP irp) {
    Y7BtExt *e = (Y7BtExt *)dev->DeviceExtension;
    if (e->isControl) {
        irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_NOT_SUPPORTED;
    }
    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(e->lower, irp);
}

static NTSTATUS addDevice(PDRIVER_OBJECT drv, PDEVICE_OBJECT pdo) {
    PDEVICE_OBJECT fdo = NULL;
    NTSTATUS st = IoCreateDevice(drv, sizeof(Y7BtExt), NULL, FILE_DEVICE_BLUETOOTH,
                                 FILE_DEVICE_SECURE_OPEN, FALSE, &fdo);
    if (!NT_SUCCESS(st)) return st;
    Y7BtExt *e = (Y7BtExt *)fdo->DeviceExtension;
    RtlZeroMemory(e, sizeof(*e));
    e->isControl = FALSE;
    e->self = fdo;
    e->pdo = pdo;
    KeInitializeSpinLock(&e->txLock);
    KeInitializeSpinLock(&e->rxLock);
    KeInitializeEvent(&e->wakeEvent, SynchronizationEvent, FALSE);
    csqInit(&e->evtIrpQ);
    csqInit(&e->aclIrpQ);

    e->lower = IoAttachDeviceToDeviceStack(fdo, pdo);
    if (!e->lower) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }
    fdo->Flags |= (e->lower->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE));
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID driverUnload(PDRIVER_OBJECT drv) {
    UNREFERENCED_PARAMETER(drv);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING regPath) {
    UNREFERENCED_PARAMETER(regPath);
    for (unsigned i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; ++i) drv->MajorFunction[i] = dispatchPassthrough;
    drv->MajorFunction[IRP_MJ_PNP]                     = dispatchPnp;
    drv->MajorFunction[IRP_MJ_POWER]                   = dispatchPower;
    drv->MajorFunction[IRP_MJ_CREATE]                  = dispatchCreateClose;
    drv->MajorFunction[IRP_MJ_CLOSE]                   = dispatchCreateClose;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL]          = dispatchIoctl;
    drv->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = dispatchIoctl;
    drv->DriverExtension->AddDevice = addDevice;
    drv->DriverUnload = driverUnload;
    return STATUS_SUCCESS;
}
