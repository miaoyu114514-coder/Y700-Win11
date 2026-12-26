/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * One short screen-on snapshot. No inputs can select a register or a pin.
 * The same routine runs against instrumented, read-only host pages in test.c.
 */
#pragma once

#define SENSE_PINS 5u
#define SENSE_FRAMES 3u
#define SENSE_BYTES 8u
#define SENSE_TTL_100NS 150000000LL
#define SENSE_MAGIC 0x31535059u
#define SENSE_BASE 0x0f100000LL
#define SENSE_STRIDE 0x1000LL
static const ULONG kPins[SENSE_PINS] = {98, 161, 72, 73, 88};

typedef struct {
    ULONG cfg;
    ULONG inOut;
} PinWords;

typedef struct {
    LONGLONG start;
    PinWords pins[SENSE_PINS];
    LONGLONG end;
} SenseFrame;

typedef struct {
    ULONG magic;
    ULONG bytes;
    LONGLONG ticket;
    LONGLONG hz;
    ULONG pin[SENSE_PINS];
    ULONG count;
    SenseFrame frame[SENSE_FRAMES];
} SenseReport;

static int TicketValid(LONGLONG stamp, LONGLONG now)
{
    return stamp > 0 && now >= stamp && now - stamp <= SENSE_TTL_100NS;
}

static NTSTATUS CaptureOnce(SenseReport *report, LONGLONG ticket)
{
    volatile ULONG *pages[SENSE_PINS] = {0};
    LARGE_INTEGER freq, now, delay;
    NTSTATUS status = STATUS_SUCCESS;
    KeQuerySystemTimePrecise(&now);
    if (!TicketValid(ticket, now.QuadPart)) return STATUS_ACCESS_DENIED;
    (void)KeQueryPerformanceCounter(&freq);
    if (freq.QuadPart <= 0) return STATUS_DEVICE_NOT_READY;
    report->magic = SENSE_MAGIC;
    report->bytes = sizeof(*report);
    report->ticket = ticket;
    report->hz = freq.QuadPart;
    report->count = SENSE_FRAMES;
    for (ULONG i = 0; i < SENSE_PINS; ++i) {
        PHYSICAL_ADDRESS addr;
        report->pin[i] = kPins[i];
        addr.QuadPart = SENSE_BASE + kPins[i] * SENSE_STRIDE;
        pages[i] = (volatile ULONG *)MmMapIoSpaceEx(addr, SENSE_BYTES, PAGE_READONLY | PAGE_NOCACHE);
        if (!pages[i]) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto done;
        }
    }
    for (ULONG j = 0; j < SENSE_FRAMES; ++j) {
        SenseFrame *frame = &report->frame[j];
        if (j != 0) {
            delay.QuadPart = -100000LL; /* request 10 ms between observations */
            status = KeDelayExecutionThread(KernelMode, FALSE, &delay);
            if (status != STATUS_SUCCESS) goto done;
        }
        KeQuerySystemTimePrecise(&now);
        if (!TicketValid(ticket, now.QuadPart)) {
            status = STATUS_ACCESS_DENIED;
            goto done;
        }
        frame->start = KeQueryPerformanceCounter(NULL).QuadPart;
        for (ULONG i = 0; i < SENSE_PINS; ++i) {
            ULONG cfg = READ_REGISTER_ULONG(pages[i]);
            if (cfg == 0xffffffffu) {
                status = STATUS_DEVICE_DATA_ERROR;
                goto done;
            }
            ULONG io = READ_REGISTER_ULONG(pages[i] + 1);
            if (io == 0xffffffffu) {
                status = STATUS_DEVICE_DATA_ERROR;
                goto done;
            }
            frame->pins[i].cfg = cfg;
            frame->pins[i].inOut = io;
        }
        frame->end = KeQueryPerformanceCounter(NULL).QuadPart;
    }
done:
    for (ULONG i = 0; i < SENSE_PINS; ++i) {
        if (pages[i]) MmUnmapIoSpace((PVOID)pages[i], SENSE_BYTES);
    }
    return status;
}
