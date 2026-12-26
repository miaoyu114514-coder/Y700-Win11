/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <ntddk.h>
#include <stdint.h>

typedef struct {
    uint16_t ms;
    uint16_t pad;
    uint32_t portsc1;
} SampleRow;

typedef struct {
    uint32_t magic;
    uint32_t before[8]; /* c104, c10c, c110, c11c, c60c, d010, qs28, m31_54 */
    uint32_t after[8];
    uint32_t numTransitions;
    SampleRow rows[48];
} HostInitProbe;

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(DriverObject);
    static HostInitProbe p;
    RtlZeroMemory(&p, sizeof(p));
    p.magic = 0x55534248u; /* USBH */

    PHYSICAL_ADDRESS paGcc  = { .QuadPart = 0x00139000LL };
    PHYSICAL_ADDRESS paDwc3 = { .QuadPart = 0x0A600000LL };
    PHYSICAL_ADDRESS paQs   = { .QuadPart = 0x0A6F8800LL };
    PHYSICAL_ADDRESS paM31  = { .QuadPart = 0x088E3000LL };

    volatile ULONG *gcc  = (volatile ULONG *)MmMapIoSpaceEx(paGcc,  0x1000,  PAGE_READWRITE | PAGE_NOCACHE);
    volatile ULONG *dwc3 = (volatile ULONG *)MmMapIoSpaceEx(paDwc3, 0x10000, PAGE_READWRITE | PAGE_NOCACHE);
    volatile ULONG *qs   = (volatile ULONG *)MmMapIoSpaceEx(paQs,   0x1000,  PAGE_READWRITE | PAGE_NOCACHE);
    volatile ULONG *m31  = (volatile ULONG *)MmMapIoSpaceEx(paM31,  0x1000,  PAGE_READWRITE | PAGE_NOCACHE);

    BOOLEAN usbClkOk = FALSE;
    if (gcc) {
        uint32_t gdsc = READ_REGISTER_ULONG((PULONG)(gcc + (0x04u / 4u)));
        uint32_t mclk = READ_REGISTER_ULONG((PULONG)(gcc + (0x18u / 4u)));
        uint32_t sclk = READ_REGISTER_ULONG((PULONG)(gcc + (0x28u / 4u)));
        uint32_t uclk = READ_REGISTER_ULONG((PULONG)(gcc + (0x2Cu / 4u)));
        usbClkOk = ((gdsc & 0x80000000u) != 0) && (((mclk | sclk | uclk) & 0x80000000u) == 0);
    }

    if (usbClkOk && dwc3 && qs && m31) {
        p.before[0] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC104u / 4u)));
        p.before[1] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC10Cu / 4u)));
        p.before[2] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC110u / 4u)));
        p.before[3] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC11Cu / 4u)));
        p.before[4] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC60Cu / 4u)));
        p.before[5] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xD010u / 4u)));
        p.before[6] = READ_REGISTER_ULONG((PULONG)(qs   + (0x0028u / 4u)));
        p.before[7] = READ_REGISTER_ULONG((PULONG)(m31  + (0x0054u / 4u)));

        /* Apply exact Lenovo UsbConfigDxe Usb30InitHost (0x69f0..0x6bd0) registers */
        WRITE_REGISTER_ULONG((PULONG)(qs   + (0x0028u / 4u)), p.before[6] | 0x2u);
        WRITE_REGISTER_ULONG((PULONG)(dwc3 + (0xC110u / 4u)), ((p.before[2] & ~0x3000u) | 0x1005u));
        WRITE_REGISTER_ULONG((PULONG)(dwc3 + (0xD010u / 4u)), ((p.before[5] & ~0x00FF00FFu) | 0x00060005u));
        WRITE_REGISTER_ULONG((PULONG)(dwc3 + (0xC11Cu / 4u)), ((p.before[3] & ~0x00E00000u) | 0x81600400u));
        WRITE_REGISTER_ULONG((PULONG)(dwc3 + (0xC10Cu / 4u)), (p.before[1] | 0x04630000u));
        WRITE_REGISTER_ULONG((PULONG)(dwc3 + (0xC104u / 4u)), (p.before[0] | 0x00001E00u));
        WRITE_REGISTER_ULONG((PULONG)(dwc3 + (0xC60Cu / 4u)), (p.before[4] | 0x00010000u));
        KeMemoryBarrier();

        p.after[0] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC104u / 4u)));
        p.after[1] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC10Cu / 4u)));
        p.after[2] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC110u / 4u)));
        p.after[3] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC11Cu / 4u)));
        p.after[4] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xC60Cu / 4u)));
        p.after[5] = READ_REGISTER_ULONG((PULONG)(dwc3 + (0xD010u / 4u)));
        p.after[6] = READ_REGISTER_ULONG((PULONG)(qs   + (0x0028u / 4u)));
        p.after[7] = READ_REGISTER_ULONG((PULONG)(m31  + (0x0054u / 4u)));
    }

    uint32_t prevP1 = 0xFFFFFFFFu;
    uint32_t rowIdx = 0;
    for (unsigned step = 0; step < 110u; step++) { /* ~3.4 seconds */
        uint32_t p1 = (usbClkOk && dwc3) ? READ_REGISTER_ULONG((PULONG)(dwc3 + (0x0430u / 4u))) : 0u;
        BOOLEAN changed = ((p1 & 0x00FE1FFFu) != (prevP1 & 0x00FE1FFFu));
        if (changed) p.numTransitions++;
        if ((changed || (step % 16u == 0u)) && rowIdx < 48u) {
            p.rows[rowIdx].ms      = (uint16_t)step;
            p.rows[rowIdx].portsc1 = p1;
            rowIdx++;
        }
        prevP1 = p1;
        LARGE_INTEGER delay;
        delay.QuadPart = -200000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }

    if (m31)  MmUnmapIoSpace((PVOID)m31,  0x1000);
    if (qs)   MmUnmapIoSpace((PVOID)qs,   0x1000);
    if (dwc3) MmUnmapIoSpace((PVOID)dwc3, 0x10000);
    if (gcc)  MmUnmapIoSpace((PVOID)gcc,  0x1000);

    HANDLE hKey = NULL;
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, RegistryPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&hKey, KEY_SET_VALUE, &oa))) {
        UNICODE_STRING valName;
        RtlInitUnicodeString(&valName, L"HostProbe");
        (void)ZwSetValueKey(hKey, &valName, 0, REG_BINARY, &p, (ULONG)sizeof(p));
        ZwClose(hKey);
    }
    return STATUS_DEVICE_CONFIGURATION_ERROR;
}
