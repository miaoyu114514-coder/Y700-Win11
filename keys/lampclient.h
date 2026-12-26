// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "toggle.h"
// Open the one registered brightness device only on a button edge. Never
// hold an open file across power transitions, and never target the GPU.
static NTSTATUS switchBacklight(WDFDEVICE dev,ULONG command,Diagnostics *reply){
    static const GUID light=Y_LIGHT_GUID;
    PWSTR paths=NULL;
    CHECK(IoGetDeviceInterfaces(&light,NULL,0,&paths));
    UNICODE_STRING path;RtlInitUnicodeString(&path,paths);
    if(!paths||!*paths||paths[path.Length/sizeof(WCHAR)+1]){
        if(paths)ExFreePool(paths);
        return STATUS_NO_SUCH_DEVICE;
    }
    WDFIOTARGET target=NULL;
    NTSTATUS rc=WdfIoTargetCreate(dev,WDF_NO_OBJECT_ATTRIBUTES,&target);
    if(NT_SUCCESS(rc)){
        WDF_IO_TARGET_OPEN_PARAMS p;
        WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&p,&path,GENERIC_READ|GENERIC_WRITE);
        p.ShareAccess=FILE_SHARE_READ|FILE_SHARE_WRITE;
        rc=WdfIoTargetOpen(target,&p);
    }
    ExFreePool(paths);
    if(NT_SUCCESS(rc)){
        Request msg={Y_VERSION,command,Y_BLANK_ABI};
        WDF_MEMORY_DESCRIPTOR in,out;
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in,&msg,sizeof(msg));
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&out,reply,sizeof(*reply));
        WDF_REQUEST_SEND_OPTIONS opts;
        WDF_REQUEST_SEND_OPTIONS_INIT(&opts,WDF_REQUEST_SEND_OPTION_TIMEOUT);
        WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts,WDF_REL_TIMEOUT_IN_MS(750));
        ULONG_PTR bytes=0;
        rc=WdfIoTargetSendIoctlSynchronously(target,NULL,Y_CONTROL,&in,&out,&opts,&bytes);
        if(NT_SUCCESS(rc)&&(bytes!=sizeof(*reply)||reply->version!=Y_VERSION||reply->result!=Y_OK))
            rc=STATUS_IO_DEVICE_ERROR;
        WdfIoTargetClose(target);
    }
    if(target)WdfObjectDelete(target);
    return rc;
}
