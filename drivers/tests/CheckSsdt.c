/* Test double for UsbHostBoot.efi. Checks the actual published XSDT in QEMU. */
#include <Uefi.h>
#include <Guid/Acpi.h>
#include <IndustryStandard/Acpi65.h>
#include "ssdt.inc"
EFI_STATUS EFIAPI EfiMain(EFI_HANDLE self,EFI_SYSTEM_TABLE *st) {
    (void)self;
    EFI_GUID guid=EFI_ACPI_20_TABLE_GUID;
    BOOLEAN found=FALSE;
    for(UINTN i=0;i<st->NumberOfTableEntries;i++) {
        EFI_CONFIGURATION_TABLE *t=st->ConfigurationTable+i;
        UINTN n=0;
        while(n<16 && ((UINT8*)&guid)[n]==((UINT8*)&t->VendorGuid)[n]) ++n;
        if(n!=16) continue;
        EFI_ACPI_6_5_ROOT_SYSTEM_DESCRIPTION_POINTER *rsdp=t->VendorTable;
        EFI_ACPI_DESCRIPTION_HEADER *x=(VOID*)(UINTN)rsdp->XsdtAddress;
        if(!x || x->Signature!=SIGNATURE_32('X','S','D','T')) continue;
        for(UINTN off=sizeof(*x);off+8<=x->Length;off+=8) {
            UINT64 address;
            st->BootServices->CopyMem(&address,(UINT8*)x+off,8);
            EFI_ACPI_DESCRIPTION_HEADER *h=(VOID*)(UINTN)address;
            if(h->Length!=sizeof(ssdt)) continue;
            n=0; while(n<sizeof(ssdt) && ((UINT8*)h)[n]==ssdt[n]) ++n;
            if(n==sizeof(ssdt)) found=TRUE;
        }
    }
    st->ConOut->OutputString(st->ConOut,found ? L"Y700-QEMU-XSDT-PASS\r\n" : L"Y700-QEMU-XSDT-FAIL\r\n");
    st->RuntimeServices->ResetSystem(EfiResetShutdown,EFI_SUCCESS,0,NULL);
    return EFI_SUCCESS;
}
