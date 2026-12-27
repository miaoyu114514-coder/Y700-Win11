// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
static NTSTATUS enableRadioWake(WDFDEVICE child,SYSTEM_POWER_STATE state){
    Bus *b=radioOf(child)->bus;
    lockBus(b);
    // No S3, S4 or offload support. Never complete wake on a synthetic packet.
    BOOLEAN ok=state==PowerSystemWorking && b->mode==WkWake && b->child==child &&
        b->ready&&b->active&&!b->removing&&!b->poisoned&&b->gate.owned&&
        b->irqHits&&b->rxPackets&&armPipe(&b->pipe);
    if(ok){
        ++b->armCount;
        syncQueuedWake(&b->pipe,b->rx);
        if(b->pipe.pending)WdfWorkItemEnqueue(b->pump);
    }
    WdfWorkItemEnqueue(b->stats);
    unlockBus(b);
    return ok?STATUS_SUCCESS:STATUS_NOT_SUPPORTED;
}
static void disableRadioWake(WDFDEVICE child){
    Bus *b=radioOf(child)->bus;
    lockBus(b);
    if(b->child==child)cancelPipe(&b->pipe);
    unlockBus(b);
}
static NTSTATUS radioPrepare(WDFDEVICE child,WDFCMRESLIST raw,WDFCMRESLIST tr){
    (void)raw;(void)tr;
    Radio *r=radioOf(child);
    Bus *b=r->bus;
    WdfIoQueueStart(r->reads[0]);WdfIoQueueStart(r->reads[1]);
    lockBus(b);
    if(b->removing||b->child){unlockBus(b);return STATUS_DEVICE_BUSY;}
    b->child=child;
    b->readers[0]=r->reads[0];b->readers[1]=r->reads[1];
    cancelPipe(&b->pipe);
    b->pipe.online=1;b->pipe.d2=0;
    unlockBus(b);
    return STATUS_SUCCESS;
}
static NTSTATUS radioEnter(WDFDEVICE child,WDF_POWER_DEVICE_STATE from){
    Bus *b=radioOf(child)->bus;
    lockBus(b);
    if(b->removing||b->child!=child||!b->ready){unlockBus(b);return STATUS_DEVICE_NOT_READY;}
    ++b->d0;
    if(from==WdfPowerDeviceD2)++b->resumes;
    b->childD0=TRUE;enterActive(&b->pipe);
    WdfWorkItemEnqueue(b->pump);
    WdfWorkItemEnqueue(b->stats);
    unlockBus(b);
    return STATUS_SUCCESS;
}
static NTSTATUS radioLeave(WDFDEVICE child,WDF_POWER_DEVICE_STATE to){
    Bus *b=radioOf(child)->bus;
    lockBus(b);
    b->childD0=FALSE;
    b->pipe.d2=to==WdfPowerDeviceD2;
    if(b->pipe.d2){
        ++b->d2;
        syncQueuedWake(&b->pipe,b->rx);
        if(b->pipe.pending)WdfWorkItemEnqueue(b->pump);
    }else cancelPipe(&b->pipe);
    WdfWorkItemEnqueue(b->stats);
    unlockBus(b);
    return STATUS_SUCCESS;
}
static NTSTATUS radioRelease(WDFDEVICE child,WDFCMRESLIST tr){
    (void)tr;
    Radio *r=radioOf(child);Bus *b=r->bus;
    lockBus(b);
    if(b->child==child){
        b->pipe.online=0;b->childD0=FALSE;b->child=NULL;
        cancelPipe(&b->pipe);
        b->readers[0]=b->readers[1]=NULL;
        RtlZeroMemory(b->rx,sizeof(b->rx));
    }
    unlockBus(b);
    WdfIoQueuePurgeSynchronously(r->reads[0]);
    WdfIoQueuePurgeSynchronously(r->reads[1]);
    return STATUS_SUCCESS;
}
static void requestRadio(WDFQUEUE queue,WDFREQUEST request,size_t outLen,size_t inLen,ULONG code){
    Radio *r=radioOf(WdfIoQueueGetDevice(queue));
    Bus *b=r->bus;
    NTSTATUS st=STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR used=0;
    PVOID in=NULL,out=NULL;
    if(WdfRequestGetRequestorMode(request)!=KernelMode){st=STATUS_ACCESS_DENIED;goto done;}
    if(inLen){
        st=WdfRequestRetrieveInputBuffer(request,1,&in,NULL);
        if(!NT_SUCCESS(st))goto done;
    }
    if(outLen){
        st=WdfRequestRetrieveOutputBuffer(request,1,&out,NULL);
        if(!NT_SUCCESS(st))goto done;
    }
    st=STATUS_BUFFER_TOO_SMALL;
    switch(code){
    case IOCTL_BTHX_GET_VERSION:
        if(out&&outLen>=sizeof(BTHX_VERSION)){
            PBTHX_VERSION v=out;v->Version=BTHX_DDI_VERSION_1;
            st=STATUS_SUCCESS;used=sizeof(*v);
        }
        break;
    case IOCTL_BTHX_SET_VERSION:
        if(in&&inLen>=sizeof(BTHX_VERSION))
            st=((PBTHX_VERSION)in)->Version==BTHX_DDI_VERSION_1?STATUS_SUCCESS:STATUS_NOT_SUPPORTED;
        break;
    case IOCTL_BTHX_QUERY_CAPABILITIES:
        if(out&&outLen>=sizeof(BTHX_CAPABILITIES)){
            PBTHX_CAPABILITIES cap=out;
            RtlZeroMemory(cap,sizeof(*cap));
            cap->MaxAclTransferInSize=1024;
            cap->ScoSupport=ScoSupportHCIBypass;cap->MaxScoChannels=1;
            lockBus(b);
            ++b->queryCaps;
            // S0 D2 is IsDeviceIdleCapable + PDO WakeFromD2 + wait/wake.
            // IsDeviceWakeCapable denotes system Sx in the serial HCI sample.
            cap->IsDeviceIdleCapable=b->mode==WkWake&&b->gate.owned&&!b->poisoned&&b->ready;
            cap->IsDeviceWakeCapable=FALSE;
            unlockBus(b);
            used=sizeof(*cap);st=STATUS_SUCCESS;
        }
        break;
    case IOCTL_BTHX_WRITE_HCI:
        if(in&&inLen>=RX_HEADER&&out&&outLen>=sizeof(ULONG)){
            PBTHX_HCI_READ_WRITE_CONTEXT f=in;ULONG len=f->DataLen;
            if((f->Type!=HciPacketCommand&&f->Type!=HciPacketAclData)||len>inLen-RX_HEADER||
               !goodFrame((uint8_t)f->Type,f->Data,len)){st=STATUS_INVALID_PARAMETER;break;}
            lockBus(b);
            if(!b->childD0||b->paused||!b->ready||b->removing||b->poisoned){
                st=STATUS_DEVICE_NOT_READY;
            }else{
                int rc=bt_core_send_hci(b->core,(uint8_t)f->Type,f->Data,len);
                if(rc){++b->txFail;st=STATUS_IO_DEVICE_ERROR;WdfWorkItemEnqueue(b->stats);}
                else{++b->txOk;*(PULONG)out=len;used=sizeof(ULONG);st=STATUS_SUCCESS;}
                WdfWorkItemEnqueue(b->pump);
            }
            unlockBus(b);
        }
        break;
    case IOCTL_BTHX_READ_HCI:
        if(in&&inLen>=sizeof(BTHX_HCI_PACKET_TYPE)&&out&&outLen>=sizeof(BTHX_HCI_READ_WRITE_CONTEXT)){
            BTHX_HCI_PACKET_TYPE type=*(BTHX_HCI_PACKET_TYPE *)in;
            if(type!=HciPacketEvent&&type!=HciPacketAclData){st=STATUS_INVALID_PARAMETER;break;}
            lockBus(b);
            BOOLEAN live=!b->removing&&b->pipe.online&&!b->poisoned;
            unlockBus(b);
            if(!live){st=STATUS_DEVICE_NOT_READY;break;}
            st=WdfRequestForwardToIoQueue(request,r->reads[type==HciPacketAclData]);
            if(NT_SUCCESS(st)){
                WdfWorkItemEnqueue(b->pump);
                return;
            }
        }
        break;
    default:st=STATUS_INVALID_DEVICE_REQUEST;break;
    }
done:
    WdfRequestCompleteWithInformation(request,st,used);
}
static NTSTATUS radioQueues(WDFDEVICE child){
    WDF_IO_QUEUE_CONFIG config;
    Radio *r=radioOf(child);
    for(unsigned i=0;i<2;i++){
        WDF_IO_QUEUE_CONFIG_INIT(&config,WdfIoQueueDispatchManual);
        config.PowerManaged=WdfFalse;
        WK_CHECK(WdfIoQueueCreate(child,&config,WDF_NO_OBJECT_ATTRIBUTES,&r->reads[i]));
    }
    // The version exchange can precede D0. A power-managed queue here can deadlock start.
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&config,WdfIoQueueDispatchParallel);
    config.PowerManaged=WdfFalse;
    config.EvtIoDeviceControl=requestRadio;config.EvtIoInternalDeviceControl=requestRadio;
    return WdfIoQueueCreate(child,&config,WDF_NO_OBJECT_ATTRIBUTES,NULL);
}
static NTSTATUS initChild(PWDFDEVICE_INIT init){
    DECLARE_CONST_UNICODE_STRING(id,L"Y7WB\\WCN7860");
    DECLARE_CONST_UNICODE_STRING(instance,L"UART14");
    // Same in-box fallback as the Piano serial HCI PDO and the board's bth.inf.
    DECLARE_CONST_UNICODE_STRING(compatible,L"MS_BTHX_BTHMINI");
    WK_CHECK(WdfPdoInitAssignDeviceID(init,&id));
    WK_CHECK(WdfPdoInitAddCompatibleID(init,&compatible));
    WK_CHECK(WdfPdoInitAddHardwareID(init,&id));
    WK_CHECK(WdfPdoInitAssignInstanceID(init,&instance));
    WDF_PDO_EVENT_CALLBACKS p;WDF_PDO_EVENT_CALLBACKS_INIT(&p);
    p.EvtDeviceEnableWakeAtBus=enableRadioWake;
    p.EvtDeviceDisableWakeAtBus=disableRadioWake;
    WdfPdoInitSetEventCallbacks(init,&p);
    WDF_PNPPOWER_EVENT_CALLBACKS cb;WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware=radioPrepare;cb.EvtDeviceReleaseHardware=radioRelease;
    cb.EvtDeviceD0Entry=radioEnter;cb.EvtDeviceD0Exit=radioLeave;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&cb);
    return STATUS_SUCCESS;
}
static NTSTATUS addRadio(WDFDEVICE parent){
    Bus *b=busOf(parent);
    if(b->published)return STATUS_DEVICE_BUSY;
    PWDFDEVICE_INIT init=WdfPdoInitAllocate(parent);
    if(!init)return STATUS_INSUFFICIENT_RESOURCES;
    WDF_OBJECT_ATTRIBUTES a;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,Radio);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    WDFDEVICE child=NULL;
    NTSTATUS st=initChild(init);
    if(NT_SUCCESS(st))st=WdfDeviceCreate(&init,&a,&child);
    if(!NT_SUCCESS(st)){
        if(init)WdfDeviceInitFree(init);
        return st;
    }
    radioOf(child)->bus=b;
    WDF_DEVICE_POWER_CAPABILITIES power;
    WDF_DEVICE_POWER_CAPABILITIES_INIT(&power);
    WDF_TRI_STATE wake=b->mode==WkWake?WdfTrue:WdfFalse;
    power.DeviceD1=WdfFalse;power.DeviceD2=wake;
    power.WakeFromD0=power.WakeFromD1=power.WakeFromD3=WdfFalse;
    power.WakeFromD2=wake;
    power.DeviceWake=wake==WdfTrue?PowerDeviceD2:PowerDeviceUnspecified;
    power.DeviceState[PowerSystemWorking]=PowerDeviceD0;
    for(unsigned i=PowerSystemSleeping1;i<=PowerSystemShutdown;i++)power.DeviceState[i]=PowerDeviceD3;
    WdfDeviceSetPowerCapabilities(child,&power);
    st=radioQueues(child);
    if(NT_SUCCESS(st))st=WdfFdoAddStaticChild(parent,child);
    if(!NT_SUCCESS(st)){WdfObjectDelete(child);return st;}
    b->published=TRUE;
    return STATUS_SUCCESS;
}
