/* Test-only simulated UsbHostBoot, loaded by the actual production EFI.
 * QEMU RAM holds a software ADSP. No real tablet access or firmware. */
#include <Uefi.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/DevicePath.h>
static EFI_GUID imageProtocol=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static EFI_GUID pathProtocol=EFI_DEVICE_PATH_PROTOCOL_GUID;
EFI_STATUS EFIAPI EfiMain(EFI_HANDLE self,EFI_SYSTEM_TABLE *st) {
    EFI_BOOT_SERVICES *bs=st->BootServices;
    EFI_PHYSICAL_ADDRESS addr=0x81d00000;
    EFI_STATUS rc=bs->AllocatePages(AllocateAddress,EfiReservedMemoryType,512,&addr);
    if(EFI_ERROR(rc)) return rc;
    st->ConOut->OutputString(st->ConOut,L"VM reserved SMEM\r\n");
    EFI_LOADED_IMAGE_PROTOCOL *loaded=NULL;
    EFI_DEVICE_PATH_PROTOCOL *path=NULL;
    rc=bs->HandleProtocol(self,&imageProtocol,(VOID**)&loaded);
    if(EFI_ERROR(rc)) return rc;
    rc=bs->HandleProtocol(loaded->DeviceHandle,&pathProtocol,(VOID**)&path);
    if(EFI_ERROR(rc)) return rc;
    UINT8 *base=(UINT8*)path,*node=base;
    while(node[0]!=0x7f) {
        UINTN size=node[2]+(node[3]<<8);
        if(size<4 || node-base+size>512) return EFI_COMPROMISED_DATA;
        node+=size;
    }
    UINT8 storage[768];
    UINTN offset=node-base;
    bs->CopyMem(storage,base,offset);
    node=storage+offset;
    static const CHAR16 target[]=L"\\EFI\\Boot\\WinVm.efi";
    node[0]=4;node[1]=4;node[2]=4+sizeof(target);node[3]=0;
    bs->CopyMem(node+4,(VOID*)target,sizeof(target));node+=4+sizeof(target);
    node[0]=0x7f;node[1]=0xff;node[2]=4;node[3]=0;
    EFI_HANDLE image=NULL;
    rc=bs->LoadImage(FALSE,self,(EFI_DEVICE_PATH_PROTOCOL*)storage,NULL,0,&image);
    if(EFI_ERROR(rc)) return rc;
    return bs->StartImage(image,NULL,NULL);
}
