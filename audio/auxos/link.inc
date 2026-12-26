/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * A single, short-lived adsp_apps GLINK channel under the Qualcomm bus.
 * Callbacks never access the audio circuit, registry, or pageable code.
 */
#include "Glink.h"
typedef struct {
    WDFIOTARGET target;
    BOOLEAN targetOpen,queried;
    GLINK_API_INTERFACE api;
    glink_open_config_type config;
    glink_handle_type channel;
    KSPIN_LOCK lock;
    KEVENT closed,rxReady,txReady;
    EX_RUNDOWN_REF callbacks;
    volatile LONG active,txBusy,fault,closing;
    ULONG head,tail,txCount,rxCount,seq;
    DspMessage rx[20],tx;
    int lastRc;
} AuxLink;
static ULONGLONG auxMs(void){return KeQueryInterruptTime()/10000;}
// Events are hints. The ring, txBusy and active flags are authoritative.
// SynchronizationEvent retains an early signal until the one reader waits.
static void auxWait(KEVENT *ev,ULONGLONG deadline){
    ULONGLONG ms=auxMs();
    if(ms>=deadline)return;
    LARGE_INTEGER timeout;timeout.QuadPart=-(LONGLONG)(deadline-ms)*10000;
    (void)KeWaitForSingleObject(ev,Executive,KernelMode,FALSE,&timeout);
}
static void auxWaitRx(AuxLink *l,ULONGLONG deadline){auxWait(&l->rxReady,deadline);}
static void auxRx(void *h,const void *priv,const void *pkt,const void *buf,size_t bytes,size_t used){
    (void)pkt;(void)used;
    AuxLink *l=(AuxLink*)priv;
    if(!ExAcquireRundownProtection(&l->callbacks))return;
    KIRQL irql;
    KeAcquireSpinLock(&l->lock,&irql);
    if(!buf||bytes<GPR_HEADER_BYTES||bytes>ADSP_MAX||l->head-l->tail>=RTL_NUMBER_OF(l->rx)){
        InterlockedExchange(&l->fault,1);
    }else{
        DspMessage *m=&l->rx[l->head++%RTL_NUMBER_OF(l->rx)];
        m->size=(ULONG)bytes;RtlCopyMemory(m->data,buf,bytes);++l->rxCount;
    }
    KeReleaseSpinLock(&l->lock,irql);
    if(buf) (void)l->api.GLinkRxDone(h,buf,!l->closing);
    KeSetEvent(&l->rxReady,IO_NO_INCREMENT,FALSE);
    ExReleaseRundownProtection(&l->callbacks);
}
static void auxTxDone(void *h,const void *priv,const void *pkt,const void *buf,size_t size){
    (void)h;(void)pkt;(void)buf;(void)size;
    AuxLink *l=(AuxLink*)priv;
    if(!ExAcquireRundownProtection(&l->callbacks))return;
    InterlockedExchange(&l->txBusy,0);
    KeSetEvent(&l->txReady,IO_NO_INCREMENT,FALSE);
    ExReleaseRundownProtection(&l->callbacks);
}
static void auxState(void *h,const void *priv,uint32_t event){
    AuxLink *l=(AuxLink*)priv;
    if(!ExAcquireRundownProtection(&l->callbacks))return;
    if(event==0&&!l->closing){
        unsigned queued=0;
        for(unsigned i=0;i<RTL_NUMBER_OF(l->rx);++i)
            if(!l->api.GLinkQueueRxIntent(h,l,ADSP_MAX))++queued;
        if(!queued)InterlockedExchange(&l->fault,2);
        InterlockedExchange(&l->active,1);
    }else{
        InterlockedExchange(&l->active,0);
        if(event==1)KeSetEvent(&l->closed,IO_NO_INCREMENT,FALSE);
        else InterlockedExchange(&l->fault,3);
    }
    KeSetEvent(&l->rxReady,IO_NO_INCREMENT,FALSE);
    KeSetEvent(&l->txReady,IO_NO_INCREMENT,FALSE);
    ExReleaseRundownProtection(&l->callbacks);
}
static BOOLEAN auxRequest(void *h,const void *priv,size_t bytes){
    AuxLink *l=(AuxLink*)priv;
    if(!ExAcquireRundownProtection(&l->callbacks))return FALSE;
    BOOLEAN ok=!l->closing && bytes<=ADSP_MAX && l->api.GLinkQueueRxIntent(h,l,ADSP_MAX)==0;
    ExReleaseRundownProtection(&l->callbacks);
    return ok;
}
static void auxIntent(void *h,const void *priv,size_t bytes){(void)h;(void)priv;(void)bytes;}
static void auxSigs(void *h,const void *priv,uint32_t old,uint32_t current){
    (void)h;(void)priv;(void)old;(void)current;
}
static void auxAbortRx(void *h,const void *priv,const void *pkt){(void)h;(void)priv;(void)pkt;}
static void auxAbortTx(void *h,const void *priv,const void *pkt){
    (void)h;(void)pkt;
    AuxLink *l=(AuxLink*)priv;
    if(!ExAcquireRundownProtection(&l->callbacks))return;
    InterlockedExchange(&l->fault,4);InterlockedExchange(&l->txBusy,0);
    KeSetEvent(&l->txReady,IO_NO_INCREMENT,FALSE);
    KeSetEvent(&l->rxReady,IO_NO_INCREMENT,FALSE);
    ExReleaseRundownProtection(&l->callbacks);
}
static NTSTATUS auxOpen(WDFDEVICE dev,AuxLink *l){
    KeInitializeEvent(&l->rxReady,SynchronizationEvent,FALSE);
    KeInitializeEvent(&l->txReady,SynchronizationEvent,FALSE);
    ExInitializeRundownProtection(&l->callbacks);
    KeInitializeSpinLock(&l->lock);KeInitializeEvent(&l->closed,NotificationEvent,FALSE);
    PWSTR paths=NULL;UNICODE_STRING name;
    step(810);CHECK(IoGetDeviceInterfaces(&kGuidDevInterfaceGlink,NULL,0,&paths));
    if(!paths||!*paths){if(paths)ExFreePool(paths);return STATUS_NO_SUCH_DEVICE;}
    RtlInitUnicodeString(&name,paths);
    NTSTATUS rc=WdfIoTargetCreate(dev,WDF_NO_OBJECT_ATTRIBUTES,&l->target);
    if(NT_SUCCESS(rc)){
        WDF_IO_TARGET_OPEN_PARAMS p;WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&p,&name,STANDARD_RIGHTS_ALL);
        step(811);rc=WdfIoTargetOpen(l->target,&p);
    }
    ExFreePool(paths);
    if(!NT_SUCCESS(rc))return rc;
    l->targetOpen=TRUE;
    step(812);
    rc=WdfIoTargetQueryForInterface(l->target,&kGuidGlinkApiInterface,(PINTERFACE)&l->api,sizeof(l->api),1,NULL);
    record(L"QueryStatus",rc);
    if(!NT_SUCCESS(rc))return rc;
    l->queried=TRUE;
    unsigned size=l->api.InterfaceHeader.Size,version=l->api.InterfaceHeader.Version;
    unsigned methods=(!!l->api.GLinkOpen)|((!!l->api.GLinkClose)<<1)|((!!l->api.GLinkTx)<<2)|
        ((!!l->api.GLinkQueueRxIntent)<<3)|((!!l->api.GLinkRxDone)<<4)|
        ((!!l->api.GLinkRegisterLinkStateCb)<<5)|((!!l->api.GLinkDeregisterLinkStateCb)<<6);
    record(L"ApiBytes",size);record(L"ApiVersion",version);record(L"ApiMethods",methods);
    // Use the same fixed-size v1 request as Y700AuxBatt. The test harness
    // checks the installed qcGLINK image hash before arming. A missing size
    // or version in the reply is distinct from a failed interface query.
    step(814);
    if(methods!=0x7f||version>1||size>sizeof(l->api)||(size&&size<0x60))
        return STATUS_REVISION_MISMATCH;
    glink_open_config_type *c=&l->config;
    c->transport="SMEM";c->remote_ss="lpass";c->name="adsp_apps";c->priv=l;
    c->notify_rx=auxRx;c->notify_tx_done=auxTxDone;c->notify_state=auxState;
    c->notify_rx_intent_req=auxRequest;c->notify_rx_intent=auxIntent;c->notify_rx_sigs=auxSigs;
    c->notify_tx_abort=auxAbortTx;c->notify_rx_abort=auxAbortRx;
    step(813);l->lastRc=l->api.GLinkOpen(c,&l->channel);
    if(l->lastRc||!l->channel)return STATUS_DEVICE_NOT_CONNECTED;
    ULONGLONG deadline=auxMs()+1500;
    while(!l->active&&!l->fault&&auxMs()<deadline)auxWaitRx(l,deadline);
    if(!l->active||l->fault)return STATUS_DEVICE_NOT_READY;
    step(820);return STATUS_SUCCESS;
}
static BOOLEAN auxReceive(AuxLink *l,DspMessage *m){
    KIRQL irql;KeAcquireSpinLock(&l->lock,&irql);
    BOOLEAN got=l->tail!=l->head;
    if(got)*m=l->rx[l->tail++%RTL_NUMBER_OF(l->rx)];
    KeReleaseSpinLock(&l->lock,irql);
    return got;
}
static NTSTATUS auxSend(AuxLink *l,DspMessage *m){
    if(m->size<GPR_HEADER_BYTES||m->size>ADSP_MAX)return STATUS_INVALID_PARAMETER;
    ULONGLONG until=auxMs()+200;
    while(l->txBusy&&l->active&&!l->fault&&auxMs()<until)auxWait(&l->txReady,until);
    if(l->txBusy||!l->active||l->fault)return STATUS_DEVICE_NOT_READY;
    l->tx=*m;
    InterlockedExchange(&l->txBusy,1);
    l->lastRc=l->api.GLinkTx(l->channel,(void*)(ULONG_PTR)++l->seq,l->tx.data,l->tx.size,GLINK_TX_REQ_INTENT);
    if(l->lastRc){InterlockedExchange(&l->txBusy,0);return STATUS_IO_DEVICE_ERROR;}
    ++l->txCount;return STATUS_SUCCESS;
}
static BOOLEAN auxClose(AuxLink *l){
    BOOLEAN done=TRUE;
    if(l->channel){
        InterlockedExchange(&l->closing,1);
        LARGE_INTEGER timeout;timeout.QuadPart=-20000000;
        int rc=l->api.GLinkClose(l->channel);
        record(L"CloseRc",rc);
        done=KeWaitForSingleObject(&l->closed,Executive,KernelMode,FALSE,&timeout)==STATUS_SUCCESS;
    }
    if(done)ExWaitForRundownProtectionRelease(&l->callbacks);
    record(L"ChannelClosed",done);record(L"RouterFault",l->fault);record(L"GlinkRc",l->lastRc);
    record(L"PacketsTx",l->txCount);record(L"PacketsRx",l->rxCount);
    if(!done)return FALSE; // keep callback storage alive, never re-open
    if(l->queried && l->api.InterfaceHeader.InterfaceDereference)
        l->api.InterfaceHeader.InterfaceDereference(l->api.InterfaceHeader.Context);
    if(l->targetOpen)WdfIoTargetClose(l->target);
    if(l->target)WdfObjectDelete(l->target);
    ExFreePool(l);return TRUE;
}
static NTSTATUS auxReady(AuxLink *l,ULONG base){
    GprSpfProbe probe;gpr_spf_init(&probe,AR_PORT_APM,2);probe.token=base+0x180;
    DspMessage m={0};
    for(unsigned t=0;t<2;t++){
        m.size=gpr_spf_next(&probe,m.data);
        CHECK(auxSend(l,&m));
        ULONGLONG until=auxMs()+400;
        while(probe.state==SpfWaiting && auxMs()<until){
            if(!l->active||l->fault)return STATUS_DEVICE_NOT_CONNECTED;
            if(!auxReceive(l,&m)){auxWaitRx(l,until);continue;}
            if(gpr_spf_receive(&probe,m.data,m.size)==SpfIsReady){
                step(821);record(L"SpfReady",1);return STATUS_SUCCESS;
            }
        }
        gpr_spf_timeout(&probe);
    }
    return STATUS_DEVICE_NOT_READY;
}
