/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Y700ScmiPerf.sys — SM8750 CPUCP SCMI PERF CPU Frequency Control Driver (Zero background threads, hot-unloadable!)
 */
#include <ntddk.h>
#include <stdint.h>
#include "ScmiPerf.h"
#include "api.h"

static PDEVICE_OBJECT gDev = NULL;
static volatile uint8_t *gTxVa = NULL;
static volatile uint8_t *gShmVa = NULL;
static KMUTEX gLock;
static scmi::Perf gPerf;
static BOOLEAN gReady = FALSE;
static int32_t gProbeErr = -1;
static int32_t gBootRc[2] = { -1, -1 };
static uint32_t gBootBeforeKhz[2] = { 0, 0 };
static uint32_t gBootAfterKhz[2] = { 0, 0 };

static uint32_t scmiRd(void *, uint32_t off) {
    if (!gShmVa || off + 4u > scmi::kShmemBytes) return 0;
    return READ_REGISTER_ULONG((volatile ULONG *)(gShmVa + off));
}
static void scmiWr(void *, uint32_t off, uint32_t val) {
    if (!gShmVa || off + 4u > scmi::kShmemBytes) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(gShmVa + off), val);
    KeMemoryBarrier();
}
static void scmiRing(void *, uint32_t val) {
    if (!gTxVa || scmi::kDoorbell + 4u > scmi::kTxBytes) return;
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG *)(gTxVa + scmi::kDoorbell), val);
    KeMemoryBarrier();
}
static uint64_t scmiNow(void *) {
    LARGE_INTEGER c = KeQueryPerformanceCounter(NULL);
    return (uint64_t)c.QuadPart;
}
static void scmiPause(void *, uint64_t waited) {
    if (waited < 1920ULL) {
        KeStallExecutionProcessor(10);
    } else {
        LARGE_INTEGER dt; dt.QuadPart = -10000LL; /* 1 ms */
        KeDelayExecutionThread(KernelMode, FALSE, &dt);
    }
}
static bool scmiAllowed(void *) { return KeGetCurrentIrql() == PASSIVE_LEVEL; }

static void fillStatus(Y7ScmiStatus *out) {
    RtlZeroMemory(out, sizeof(*out));
    out->ready = gReady ? 1u : 0u;
    out->base_ver = gPerf.baseVersion;
    out->perf_ver = gPerf.perfVersion;
    out->num_domains = gPerf.domains;
    out->probe_err = gProbeErr;
    for (unsigned d = 0; d < 2; ++d) {
        out->boot_rc[d] = gBootRc[d];
        out->boot_before_khz[d] = gBootBeforeKhz[d];
        out->boot_after_khz[d] = gBootAfterKhz[d];
        if (!gReady) continue;
        const scmi::Domain &src = gPerf.domain[d];
        Y7ScmiDomainInfo &dst = out->dom[d];
        for (unsigned i = 0; i < 16 && src.name[i]; ++i) dst.name[i] = src.name[i];
        dst.count = src.count;
        dst.sustained_khz = src.sustainedKhz;
        for (unsigned i = 0; i < src.count && i < 32; ++i) dst.levels_khz[i] = src.levels[i].khz;
        uint32_t idx = 0, raw = 0;
        if (scmi::ok(scmi::levelGet(&gPerf, d, &idx, &raw)) && idx < src.count) {
            dst.cur_index = idx;
            dst.cur_khz = src.levels[idx].khz;
        }
        uint32_t hi = 0, lo = 0;
        if (scmi::ok(scmi::limitsGet(&gPerf, d, &hi, &lo))) {
            dst.max_limit_idx = hi;
            dst.min_limit_idx = lo;
        }
    }
}

static NTSTATUS applySetReq(const Y7ScmiSetReq *req) {
    if (!gReady) return STATUS_DEVICE_NOT_READY;
    unsigned startD = (req->domain == 0xFFFFFFFFu) ? 0u : req->domain;
    unsigned endD   = (req->domain == 0xFFFFFFFFu) ? 2u : (req->domain + 1u);
    if (startD >= 2u || endD > 2u) return STATUS_INVALID_PARAMETER;
    for (unsigned d = startD; d < endD; ++d) {
        uint32_t cnt = gPerf.domain[d].count;
        if (!cnt) continue;
        uint32_t target = req->level_index;
        if (target == 0xFFFFFFFFu) target = cnt - 1u;                 /* MAX turbo */
        else if (target == 0xFFFFFFFEu) target = (cnt * 3u) / 4u;     /* Balanced ~75% */
        if (target >= cnt) target = cnt - 1u;
        scmi::Result r = scmi::levelSet(&gPerf, d, target);
        if (!scmi::ok(r)) return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS dispatchCreateClose(PDEVICE_OBJECT, PIRP irp) {
    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS dispatchIoctl(PDEVICE_OBJECT, PIRP irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    ULONG code   = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen  = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buf    = irp->AssociatedIrp.SystemBuffer;
    NTSTATUS st  = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    KeWaitForSingleObject(&gLock, Executive, KernelMode, FALSE, NULL);
    if (code == IOCTL_Y700_SCMI_STATUS) {
        if (buf && outLen >= sizeof(Y7ScmiStatus)) {
            fillStatus((Y7ScmiStatus *)buf);
            st = STATUS_SUCCESS;
            info = sizeof(Y7ScmiStatus);
        } else {
            st = STATUS_BUFFER_TOO_SMALL;
        }
    } else if (code == IOCTL_Y700_SCMI_SET) {
        if (buf && inLen >= sizeof(Y7ScmiSetReq)) {
            st = applySetReq((const Y7ScmiSetReq *)buf);
            if (NT_SUCCESS(st) && outLen >= sizeof(Y7ScmiStatus)) {
                fillStatus((Y7ScmiStatus *)buf);
                info = sizeof(Y7ScmiStatus);
            }
        } else {
            st = STATUS_INVALID_PARAMETER;
        }
    }
    KeReleaseMutex(&gLock, FALSE);

    irp->IoStatus.Status = st;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

static VOID driverUnload(PDRIVER_OBJECT) {
    UNICODE_STRING sym; RtlInitUnicodeString(&sym, L"\\DosDevices\\Y700ScmiPerf");
    IoDeleteSymbolicLink(&sym);
    if (gDev) { IoDeleteDevice(gDev); gDev = NULL; }
    if (gShmVa) { MmUnmapIoSpace((PVOID)gShmVa, scmi::kShmemBytes); gShmVa = NULL; }
    if (gTxVa)  { MmUnmapIoSpace((PVOID)gTxVa, scmi::kTxBytes); gTxVa = NULL; }
}

extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING) {
    KeInitializeMutex(&gLock, 0);
    RtlZeroMemory(&gPerf, sizeof(gPerf));

    PHYSICAL_ADDRESS paTx, paShm;
    paTx.QuadPart = (LONGLONG)scmi::kTxBase;
    paShm.QuadPart = (LONGLONG)scmi::kShmemBase;
    gTxVa  = (volatile uint8_t *)MmMapIoSpaceEx(paTx, scmi::kTxBytes, PAGE_READWRITE | PAGE_NOCACHE);
    gShmVa = (volatile uint8_t *)MmMapIoSpaceEx(paShm, scmi::kShmemBytes, PAGE_READWRITE | PAGE_NOCACHE);

    if (gTxVa && gShmVa) {
        LARGE_INTEGER freq;
        KeQueryPerformanceCounter(&freq);
        uint64_t hz = (freq.QuadPart > 0) ? (uint64_t)freq.QuadPart : 19200000ULL;
        gPerf.channel.io = { nullptr, scmiRd, scmiWr, scmiRing, scmiNow, scmiPause, scmiAllowed, hz, 30u };
        scmi::Result r = scmi::probe(&gPerf);
        gProbeErr = (int32_t)r.error;
        if (scmi::ok(r)) {
            gReady = TRUE;
            for (unsigned d = 0; d < 2; ++d) {
                uint32_t cnt = gPerf.domain[d].count;
                uint32_t idx = 0, raw = 0;
                if (cnt && scmi::ok(scmi::levelGet(&gPerf, d, &idx, &raw)) && idx < cnt) {
                    gBootBeforeKhz[d] = gPerf.domain[d].levels[idx].khz;
                }
                if (cnt) {
                    /* Unlock SM8750 Oryon cluster to full max turbo frequency! */
                    scmi::Result sr = scmi::levelSet(&gPerf, d, cnt - 1u);
                    gBootRc[d] = (int32_t)sr.error;
                    if (scmi::ok(scmi::levelGet(&gPerf, d, &idx, &raw)) && idx < cnt) {
                        gBootAfterKhz[d] = gPerf.domain[d].levels[idx].khz;
                    }
                }
            }
        }
    }

    UNICODE_STRING devName, symName;
    RtlInitUnicodeString(&devName, L"\\Device\\Y700ScmiPerf");
    RtlInitUnicodeString(&symName, L"\\DosDevices\\Y700ScmiPerf");
    NTSTATUS st = IoCreateDevice(drv, 0, &devName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &gDev);
    if (!NT_SUCCESS(st)) {
        driverUnload(drv);
        return st;
    }
    st = IoCreateSymbolicLink(&symName, &devName);
    if (!NT_SUCCESS(st)) {
        driverUnload(drv);
        return st;
    }
    drv->MajorFunction[IRP_MJ_CREATE]         = dispatchCreateClose;
    drv->MajorFunction[IRP_MJ_CLOSE]          = dispatchCreateClose;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = dispatchIoctl;
    drv->DriverUnload = driverUnload;
    return STATUS_SUCCESS;
}
