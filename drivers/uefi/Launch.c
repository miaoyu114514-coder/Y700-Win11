/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A separate launch option. No writes to files, variables, GPIO or storage. */
#include <Uefi.h>
#include <Protocol/AcpiTable.h>
#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include "ssdt.inc"
static EFI_GUID acpiGuid=EFI_ACPI_TABLE_PROTOCOL_GUID;
static EFI_GUID loadedGuid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static EFI_GUID pathGuid=EFI_DEVICE_PATH_PROTOCOL_GUID;
static CONST CHAR16 target[]=L"\\EFI\\Boot\\UsbHostBoot.efi";
static void say(EFI_SYSTEM_TABLE *st,CHAR16 *s) {
    if(st->ConOut) st->ConOut->OutputString(st->ConOut,s);
}
static EFI_STATUS child_path(EFI_BOOT_SERVICES *bs,EFI_HANDLE self,EFI_DEVICE_PATH_PROTOCOL **out) {
    EFI_LOADED_IMAGE_PROTOCOL *loaded=NULL;
    EFI_DEVICE_PATH_PROTOCOL *node=NULL;
    EFI_STATUS rc=bs->HandleProtocol(self,&loadedGuid,(VOID**)&loaded);
    if(EFI_ERROR(rc)) return rc;
    rc=bs->HandleProtocol(loaded->DeviceHandle,&pathGuid,(VOID**)&node);
    if(EFI_ERROR(rc)) return rc;
    UINT8 *part=(UINT8*)node;
    UINTN n=0;
    while(node->Type!=0x7f) {
        UINTN size=node->Length[0]+(node->Length[1]<<8);
        if(size<4 || n+size>4096) return EFI_COMPROMISED_DATA;
        n+=size; node=(EFI_DEVICE_PATH_PROTOCOL*)(part+n);
    }
    UINTN len=4+sizeof(target);
    UINT8 *buf=NULL;
    rc=bs->AllocatePool(EfiLoaderData,n+len+4,(VOID**)&buf);
    if(EFI_ERROR(rc)) return rc;
    bs->CopyMem(buf,part,n);
    buf[n]=4; buf[n+1]=4; buf[n+2]=(UINT8)len; buf[n+3]=(UINT8)(len>>8);
    bs->CopyMem(buf+n+4,(VOID*)target,sizeof(target));
    n+=len; buf[n]=0x7f; buf[n+1]=0xff; buf[n+2]=4; buf[n+3]=0;
    *out=(EFI_DEVICE_PATH_PROTOCOL*)buf;
    return EFI_SUCCESS;
}
EFI_STATUS EFIAPI EfiMain(EFI_HANDLE self,EFI_SYSTEM_TABLE *st) {
    EFI_BOOT_SERVICES *bs=st->BootServices;
    EFI_DEVICE_PATH_PROTOCOL *file=NULL;
    EFI_STATUS rc=child_path(bs,self,&file);
    if(EFI_ERROR(rc)) return rc;
    EFI_HANDLE child=NULL;
    rc=bs->LoadImage(FALSE,self,file,NULL,0,&child);
    bs->FreePool(file);
    if(EFI_ERROR(rc)) {
        say(st,L"[Y700] Cannot load \\EFI\\Boot\\UsbHostBoot.efi. No ACPI changes.\r\n");
        return rc;
    }
    EFI_ACPI_TABLE_PROTOCOL *acpi=NULL;
    UINTN key=0;
    rc=bs->LocateProtocol(&acpiGuid,NULL,(VOID**)&acpi);
    if(!EFI_ERROR(rc)) rc=acpi->InstallAcpiTable(acpi,(VOID*)ssdt,sizeof(ssdt),&key);
    BOOLEAN installed=!EFI_ERROR(rc);
    say(st,installed ? L"[Y700] SSDT OK - TP00 + BL00 + WF00\r\n" : L"[Y700] SSDT unavailable - original boot only\r\n");
    rc=bs->StartImage(child,NULL,NULL);
    if(installed) acpi->UninstallAcpiTable(acpi,key);
    return rc;
}
