/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Ask PnP to arbitrate the exact same resources as BT00 would describe.
 * Never assume a root-enumerated device has the rights to access MMIO. */
static void step(ULONG code) {
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(name,L"ResourceStep");
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    if(NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(),KEY_SET_VALUE,WDF_NO_OBJECT_ATTRIBUTES,&key))) {
        (void)WdfRegistryAssignULong(key,&name,code);
        WdfRegistryClose(key);
    }
}
static NTSTATUS addRequirements(WDFDEVICE dev,WDFIORESREQLIST req) {
    (void)dev;
    ULONG n=WdfIoResourceRequirementsListGetCount(req);
    step(100+n);
    if(n>1) return STATUS_DEVICE_CONFIGURATION_ERROR;
    WDFIORESLIST config;
    NTSTATUS rc;
    if(n) {
        config=WdfIoResourceRequirementsListGetIoResList(req,0);
        if(!config || WdfIoResourceListGetCount(config)) return STATUS_DEVICE_CONFIGURATION_ERROR;
    } else {
        rc=WdfIoResourceListCreate(req,WDF_NO_OBJECT_ATTRIBUTES,&config);
        if(!NT_SUCCESS(rc)) return rc;
    }
    WdfIoResourceRequirementsListSetInterfaceType(req,Internal);
    for(unsigned i=0;i<RTL_NUMBER_OF(windows);i++) {
        IO_RESOURCE_DESCRIPTOR r={0};
        r.Type=CmResourceTypeMemory;
        r.Flags=CM_RESOURCE_MEMORY_READ_WRITE;
        r.ShareDisposition=CmResourceShareDeviceExclusive;
        r.u.Memory.Length=windows[i].size;
        r.u.Memory.Alignment=4096;
        r.u.Memory.MinimumAddress.QuadPart=windows[i].base;
        r.u.Memory.MaximumAddress.QuadPart=(LONGLONG)windows[i].base+windows[i].size-1;
        rc=WdfIoResourceListAppendDescriptor(config,&r);
        if(!NT_SUCCESS(rc)) return rc;
    }
    rc=n?STATUS_SUCCESS:WdfIoResourceRequirementsListAppendIoResList(req,config);
    step(NT_SUCCESS(rc)?200:201);
    return rc;
}
static NTSTATUS removeAdded(WDFDEVICE dev,WDFCMRESLIST raw,WDFCMRESLIST translated) {
    Device *d=ctxOf(dev);
    d->assigned=FALSE;
    step(300+(raw?WdfCmResourceListGetCount(raw):9)*10+(translated?WdfCmResourceListGetCount(translated):9));
    if(!raw || !translated || WdfCmResourceListGetCount(raw)!=RTL_NUMBER_OF(windows) ||
       WdfCmResourceListGetCount(translated)!=RTL_NUMBER_OF(windows)) return STATUS_DEVICE_CONFIGURATION_ERROR;
    unsigned seen=0;
    for(unsigned k=0;k<RTL_NUMBER_OF(windows);k++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r=WdfCmResourceListGetDescriptor(raw,k);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t=WdfCmResourceListGetDescriptor(translated,k);
        if(!r || !t || r->Type!=CmResourceTypeMemory || t->Type!=CmResourceTypeMemory ||
            t->ShareDisposition==CmResourceShareShared || r->u.Memory.Start.QuadPart!=t->u.Memory.Start.QuadPart ||
            r->u.Memory.Length!=t->u.Memory.Length) return STATUS_DEVICE_CONFIGURATION_ERROR;
        unsigned i=0;
        while(i<RTL_NUMBER_OF(windows) && (t->u.Memory.Start.QuadPart!=windows[i].base ||
                t->u.Memory.Length!=windows[i].size)) i++;
        if(i==RTL_NUMBER_OF(windows) || (seen&(1u<<i))) return STATUS_DEVICE_CONFIGURATION_ERROR;
        seen|=1u<<i;
        d->granted[i]=t->u.Memory.Start;
    }
    for(unsigned k=RTL_NUMBER_OF(windows);k--;) {
        WdfCmResourceListRemove(raw,k);
        WdfCmResourceListRemove(translated,k);
    }
    d->assigned=TRUE;
    step(400);
    return STATUS_SUCCESS;
}
/* Administrator opt-in, no arbitrary controls or physical addresses. */
static int allowQuery(void) {
    WDFKEY key;
    ULONG flag=0;
    DECLARE_CONST_UNICODE_STRING(name,L"EnableMeter");
    NTSTATUS rc=WdfDriverOpenParametersRegistryKey(WdfGetDriver(),KEY_QUERY_VALUE,WDF_NO_OBJECT_ATTRIBUTES,&key);
    if(!NT_SUCCESS(rc)) return 0;
    rc=WdfRegistryQueryULong(key,&name,&flag);
    WdfRegistryClose(key);
    return NT_SUCCESS(rc) && flag==1;
}
