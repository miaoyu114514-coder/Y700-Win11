/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * TB322FU / AuxiliaryOS only. Non-PnP demand-start WDM diagnostic.
 * No device, IOCTL, interrupt, timer, background worker, or D-state callback.
 * The only registry output is a single binary report in our volatile child key.
 */
#include <ntddk.h>
#include "capture.h"

C_ASSERT(sizeof(SenseReport) == 216);
C_ASSERT(sizeof(SenseFrame) == 56);
C_ASSERT(sizeof(ULONG) == 4);
DRIVER_INITIALIZE DriverEntry;
static DRIVER_UNLOAD SenseUnload;

static VOID SenseUnload(PDRIVER_OBJECT driver)
{
    UNREFERENCED_PARAMETER(driver);
    /* No state or MMIO mapping survives DriverEntry. */
}

static NTSTATUS OpenRelative(HANDLE parent, PCUNICODE_STRING name, ACCESS_MASK rights, PHANDLE dest)
{
    OBJECT_ATTRIBUTES attrs;
    InitializeObjectAttributes(&attrs, (PUNICODE_STRING)name,
                               OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, parent, NULL);
    return ZwOpenKey(dest, rights, &attrs);
}

static NTSTATUS ExactValue(HANDLE key, PCWSTR field, ULONG type, PVOID data, ULONG size)
{
    UNICODE_STRING name;
    /* Local aligned buffer, only for the three fixed-size values below. */
    union {
        ULONG64 align;
        UCHAR bytes[160];
    } buf;
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf.bytes;
    ULONG got = 0;
    RtlInitUnicodeString(&name, field);
    NTSTATUS s = ZwQueryValueKey(key, &name, KeyValuePartialInformation, info, sizeof(buf), &got);
    if (!NT_SUCCESS(s)) return s;
    if (got < FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + size ||
        info->Type != type || info->DataLength != size) return STATUS_DEVICE_CONFIGURATION_ERROR;
    RtlCopyMemory(data, info->Data, size);
    return STATUS_SUCCESS;
}

static NTSTATUS CheckModel(void)
{
    UNICODE_STRING bios;
    RtlInitUnicodeString(&bios, L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System\\BIOS");
    static const WCHAR expected[] = L"Lenovo Legion Y700 Gen 4";
    WCHAR got[RTL_NUMBER_OF(expected)];
    HANDLE key;
    NTSTATUS s = OpenRelative(NULL, &bios, KEY_QUERY_VALUE, &key);
    if (!NT_SUCCESS(s)) return s;
    s = ExactValue(key, L"SystemProductName", REG_SZ, got, sizeof(got));
    ZwClose(key);
    if (!NT_SUCCESS(s)) return s;
    return RtlCompareMemory(got, expected, sizeof(got)) == sizeof(got)
           ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    UNICODE_STRING sub;
    RtlInitUnicodeString(&sub, L"OneShot");
    UNICODE_STRING arm;
    RtlInitUnicodeString(&arm, L"Arm");
    UNICODE_STRING result;
    RtlInitUnicodeString(&result, L"Report");
    HANDLE service = NULL, key = NULL;
    SenseReport report = {0};
    ULONG start = 0;
    LONGLONG ticket = 0;
    if (!path || !path->Buffer || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    NTSTATUS s = CheckModel();
    if (!NT_SUCCESS(s)) return s;
    s = OpenRelative(NULL, path, KEY_QUERY_VALUE | KEY_ENUMERATE_SUB_KEYS, &service);
    if (!NT_SUCCESS(s)) return s;
    s = ExactValue(service, L"Start", REG_DWORD, &start, sizeof(start));
    if (NT_SUCCESS(s) && start != 3) s = STATUS_ACCESS_DENIED;
    if (NT_SUCCESS(s))
        s = OpenRelative(service, &sub, KEY_QUERY_VALUE | KEY_SET_VALUE, &key);
    ZwClose(service);
    if (!NT_SUCCESS(s)) return s;
    s = ExactValue(key, L"Arm", REG_QWORD, &ticket, sizeof(ticket));
    if (NT_SUCCESS(s)) s = ZwDeleteValueKey(key, &arm);
    if (NT_SUCCESS(s)) s = CaptureOnce(&report, ticket);
    /* A partial frame can never be published as a valid result. */
    if (s == STATUS_SUCCESS)
        s = ZwSetValueKey(key, &result, 0, REG_BINARY, &report, sizeof(report));
    ZwClose(key);
    if (s != STATUS_SUCCESS) return NT_SUCCESS(s) ? STATUS_UNSUCCESSFUL : s;
    driver->DriverUnload = SenseUnload;
    return STATUS_SUCCESS;
}
