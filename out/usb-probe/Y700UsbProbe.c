/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <ntddk.h>
#include <stdint.h>

typedef struct {
    uint32_t magic;
    uint32_t usbcmd, usbsts, portsc1, portsc2, gctl, gusb2;
    uint8_t  ack4f;
    uint8_t  ptn[16];
    uint8_t  fsa[8];
} QuickSnap;

typedef struct {
    volatile ULONG *pin[2];
    uint32_t savedCtl[2], savedIo[2], freeCtl[2];
    BOOLEAN taken;
} BbI2c;

static uint32_t pinRd(volatile ULONG *p, unsigned idx) { return READ_REGISTER_ULONG(p + idx); }
static void pinWr(volatile ULONG *p, unsigned idx, uint32_t v) { WRITE_REGISTER_ULONG(p + idx, v); KeMemoryBarrier(); }
static void drive(BbI2c *b, unsigned idx, BOOLEAN rel) { pinWr(b->pin[idx], 0, b->freeCtl[idx] | (rel ? 0u : 0x200u)); }
static BOOLEAN sense(BbI2c *b, unsigned idx) { return (pinRd(b->pin[idx], 1) & 1u) != 0; }
static BOOLEAN busAcquire(BbI2c *b, volatile ULONG *p0, volatile ULONG *p1) {
    RtlZeroMemory(b, sizeof(*b));
    if (!p0 || !p1) return FALSE;
    b->pin[0] = p0; b->pin[1] = p1;
    for (unsigned i = 0; i < 2; i++) {
        uint32_t ctl = pinRd(b->pin[i], 0), io = pinRd(b->pin[i], 1);
        b->savedCtl[i] = ctl; b->savedIo[i] = io;
        if (ctl == 0xFFFFFFFFu || (ctl & 0x1800u) == 0x800u) return FALSE;
        b->freeCtl[i] = (ctl & ~0x3FFu) | 3u | ((ctl & 0x800u) ? 0x1000u : 0u);
    }
    b->taken = TRUE;
    for (unsigned i = 0; i < 2; i++) { pinWr(b->pin[i], 1, 0); pinWr(b->pin[i], 0, b->freeCtl[i]); }
    KeStallExecutionProcessor(10);
    return sense(b, 0) && sense(b, 1);
}
static void busRelease(BbI2c *b) {
    if (!b->taken) return;
    for (unsigned i = 2; i--; ) {
        pinWr(b->pin[i], 0, b->freeCtl[i]);
        pinWr(b->pin[i], 1, b->savedIo[i] & 2u);
        pinWr(b->pin[i], 0, b->savedCtl[i]);
    }
}
static void sda(BbI2c *b, BOOLEAN rel) { drive(b, 0, rel); KeStallExecutionProcessor(4); }
static BOOLEAN scl(BbI2c *b, BOOLEAN rel) {
    drive(b, 1, rel);
    if (rel) { for (unsigned n = 0; !sense(b, 1); n++) { if (n >= 300u) return FALSE; KeStallExecutionProcessor(4); } }
    KeStallExecutionProcessor(4);
    return TRUE;
}
static BOOLEAN i2cStart(BbI2c *b) { sda(b, TRUE); if (!scl(b, TRUE) || !sense(b, 0)) return FALSE; sda(b, FALSE); return scl(b, FALSE); }
static BOOLEAN i2cStop(BbI2c *b) { scl(b, FALSE); sda(b, FALSE); BOOLEAN ok = scl(b, TRUE); sda(b, TRUE); return ok; }
static BOOLEAN sendB(BbI2c *b, uint8_t v) {
    for (unsigned m = 0x80u; m; m >>= 1) { sda(b, (v & m) != 0); if (!scl(b, TRUE)) return FALSE; scl(b, FALSE); }
    sda(b, TRUE); if (!scl(b, TRUE)) return FALSE; BOOLEAN ack = !sense(b, 0); scl(b, FALSE); return ack;
}
static BOOLEAN recvNack(BbI2c *b, uint8_t *out) {
    uint8_t v = 0; sda(b, TRUE);
    for (unsigned i = 0; i < 8; i++) { if (!scl(b, TRUE)) return FALSE; v = (uint8_t)((v << 1) | (sense(b, 0) ? 1u : 0u)); scl(b, FALSE); }
    if (!scl(b, TRUE)) return FALSE; scl(b, FALSE); *out = v; return TRUE;
}
static BOOLEAN readReg(BbI2c *b, uint8_t addr, uint8_t reg, uint8_t *val) {
    BOOLEAN ok = i2cStart(b) && sendB(b, (uint8_t)(addr << 1)) && sendB(b, reg) &&
                 i2cStart(b) && sendB(b, (uint8_t)((addr << 1) | 1u)) && recvNack(b, val);
    return i2cStop(b) && ok;
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(DriverObject);
    static QuickSnap q;
    RtlZeroMemory(&q, sizeof(q));
    q.magic = 0x51534E50u;

    PHYSICAL_ADDRESS paGcc  = { .QuadPart = 0x00139000LL };
    PHYSICAL_ADDRESS paDwc3 = { .QuadPart = 0x0A600000LL };
    PHYSICAL_ADDRESS pa52   = { .QuadPart = 0x0F134000LL };
    PHYSICAL_ADDRESS pa53   = { .QuadPart = 0x0F135000LL };
    volatile ULONG *gcc  = (volatile ULONG *)MmMapIoSpaceEx(paGcc,  0x1000,  PAGE_READWRITE | PAGE_NOCACHE);
    volatile ULONG *dwc3 = (volatile ULONG *)MmMapIoSpaceEx(paDwc3, 0x10000, PAGE_READWRITE | PAGE_NOCACHE);
    volatile ULONG *g52  = (volatile ULONG *)MmMapIoSpaceEx(pa52,   0x1000,  PAGE_READWRITE | PAGE_NOCACHE);
    volatile ULONG *g53  = (volatile ULONG *)MmMapIoSpaceEx(pa53,   0x1000,  PAGE_READWRITE | PAGE_NOCACHE);

    if (gcc && dwc3) {
        uint32_t gdsc = READ_REGISTER_ULONG((PULONG)(gcc + (0x04u / 4u)));
        uint32_t mclk = READ_REGISTER_ULONG((PULONG)(gcc + (0x18u / 4u)));
        if ((gdsc & 0x80000000u) && !(mclk & 0x80000000u)) {
            q.usbcmd  = READ_REGISTER_ULONG((PULONG)(dwc3 + (0x0030u / 4u)));
            q.usbsts  = READ_REGISTER_ULONG((PULONG)(dwc3 + (0x0034u / 4u)));
            q.portsc1 = READ_REGISTER_ULONG((PULONG)(dwc3 + (0x0430u / 4u)));
            q.portsc2 = READ_REGISTER_ULONG((PULONG)(dwc3 + (0x0440u / 4u)));
            q.gctl    = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC110u / 4u)));
            q.gusb2   = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC200u / 4u)));
        }
    }
    BbI2c bus;
    if (busAcquire(&bus, g52, g53)) {
        uint8_t v = 0;
        if (readReg(&bus, 0x4F, 0x00, &v)) {
            q.ack4f = 1;
            for (unsigned r = 0; r < 16u; r++) (void)readReg(&bus, 0x4F, (uint8_t)r, &q.ptn[r]);
        }
        for (unsigned r = 0; r < 8u; r++) (void)readReg(&bus, 0x43, (uint8_t)r, &q.fsa[r]);
        busRelease(&bus);
    }

    if (g53)  MmUnmapIoSpace((PVOID)g53,  0x1000);
    if (g52)  MmUnmapIoSpace((PVOID)g52,  0x1000);
    if (dwc3) MmUnmapIoSpace((PVOID)dwc3, 0x10000);
    if (gcc)  MmUnmapIoSpace((PVOID)gcc,  0x1000);

    HANDLE hKey = NULL;
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, RegistryPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&hKey, KEY_SET_VALUE, &oa))) {
        UNICODE_STRING valName;
        RtlInitUnicodeString(&valName, L"QuickSnap");
        (void)ZwSetValueKey(hKey, &valName, 0, REG_BINARY, &q, (ULONG)sizeof(q));
        ZwClose(hKey);
    }
    return STATUS_DEVICE_CONFIGURATION_ERROR;
}
