// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "plan.h"
#include "link.inc"
#include "desktop.inc"
int boardCheckMutedClock(void *board);
typedef struct AuxPcm AuxPcm;
typedef struct {
    AuxPcm *pcm;
    ACXSTREAM stream;
    Device *dev;
    WDFTIMER timer;
    KEVENT workerDone;
    BOOLEAN worker;
    PUCHAR packets[2];
    ULONG count,bytes,returns;
    volatile LONG current,running;
    volatile LONG64 position,stamp;
    BOOLEAN owns;
    volatile BOOLEAN eos;
    ULONG lastBytes,lastPacket;
} Stream;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Stream,streamOf)

static NTSTATUS auxGraph(AuxLink *l,ArSeq *q){
    DspMessage m={0};
    ULONGLONG cap=auxMs()+3400;
    for(unsigned round=0;round<40;round++){
        m.size=ar_seq_next(q,m.data,sizeof(m.data));
        if(q->state==ArSeqUp||q->state==ArSeqDown)return q->undo_errors?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS;
        if(q->state==ArSeqFailed)return STATUS_DEVICE_HARDWARE_ERROR;
        if(!m.size||auxMs()>=cap||!NT_SUCCESS(auxSend(l,&m))){
            ar_seq_abort(q,ArSeqErrDspDown,1);continue;
        }
        ULONGLONG deadline=auxMs()+300;
        while(q->state==ArSeqWaiting && auxMs()<deadline){
            if(!l->active||l->fault){ar_seq_abort(q,ArSeqErrDspDown,1);break;}
            if(!auxReceive(l,&m)){auxWaitRx(l,deadline);continue;}
            ar_seq_receive(q,m.data,m.size);
        }
        if(q->state==ArSeqWaiting)ar_seq_timeout(q);
    }
    return STATUS_IO_TIMEOUT;
}
static NTSTATUS auxClock(Device *d,AuxLink *l,ULONG token){
    ArSpeakerPlan plan;ar_speaker_defaults(&plan);
    ArStep list[AUX_STEPS];
    ArSeq q;
    if(auxSteps(list))return STATUS_INVALID_PARAMETER;
    ar_seq_init(&q,list,AUX_STEPS,AR_PORT_APM,AR_PORT_PRM,token,&plan);
    step(850);NTSTATUS rc=auxGraph(l,&q);
    if(q.state==ArSeqUp){
        step(855);
        if(boardCheckMutedClock(d->board))rc=STATUS_DEVICE_HARDWARE_ERROR;
        else record(L"ClockLocked",1);
        // Always put both chips back into standby before releasing clocks.
        if(boardPowerOff(d->board))rc=STATUS_DEVICE_HARDWARE_ERROR;
        ar_seq_stop(&q);
        NTSTATUS stopped=auxGraph(l,&q);
        if(!NT_SUCCESS(stopped))rc=stopped;
    }
    record(L"GraphState",q.state);record(L"GraphError",q.error);record(L"StepFailed",q.failed_step);
    record(L"DspStatus",q.error_status);record(L"GraphAnswers",q.answers);
    record(L"GraphTimeouts",q.timeouts);record(L"UndosFailed",q.undo_errors);
    if(q.timeouts||q.undo_errors||q.dsp_down)d->quarantined=TRUE;
    if(NT_SUCCESS(rc)&&q.state==ArSeqDown)step(856);
    return rc;
}
static NTSTATUS auxCleanup(Device *d,AuxLink *l,NTSTATUS rc){
    WDFDEVICE dev=(WDFDEVICE)WdfObjectContextGetObject(d);
    if(d->board){
        if(boardPowerOff(d->board)){d->quarantined=TRUE;rc=STATUS_DEVICE_HARDWARE_ERROR;}
        boardFree(d->board);d->board=NULL;
    }
    for(unsigned i=0;i<RTL_NUMBER_OF(windows);i++)if(d->mapping[i]){
        MmUnmapIoSpace((PVOID)d->mapping[i],windows[i].size);d->mapping[i]=NULL;
    }
    if(l&&l->fault)rc=STATUS_DEVICE_NOT_CONNECTED;
    if(l&&!auxClose(l)){
        // Never unload callbacks still registered with the remote transport.
        WdfObjectReference(dev);
        d->quarantined=TRUE;rc=STATUS_IO_TIMEOUT;
    }
    report(d);
    return rc;
}
#include "pcm.inc"
static NTSTATUS auxVerify(Stream *s,ULONG mode,ULONG stage){
    Device *d=s->dev;
    WDFDEVICE dev=(WDFDEVICE)WdfObjectContextGetObject(d);
    ULONG token=0x1000+(++d->generation%255)*0x200;
    record(L"Session",token);record(L"LastMode",mode);
    record(L"ClockLocked",0);record(L"SpfReady",0);record(L"ChannelClosed",0);
    record(L"BenchPackets",0);record(L"GraphAnswers",0);record(L"Stage",stage);
    NTSTATUS rc=STATUS_SUCCESS;
    AuxLink *l=NULL;
    record(L"Result",STATUS_PENDING);
    if(stage>=3){
        if(stage!=AUX_DESKTOP&&((stage>=4&&!d->routeOK)||(stage>=5&&!d->mapOK)||(stage>=6&&d->verified<2)))
            return STATUS_DEVICE_NOT_READY;
        s->pcm=ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(AuxPcm),TAG_AUDIO);
        if(!s->pcm)return STATUS_INSUFFICIENT_RESOURCES;
        s->pcm->stage=stage;
        record(L"VcmClosed",0);record(L"VcmError",0);record(L"VcmUnback",0);
        record(L"VcmIova",0);record(L"WindowIdle",0);record(L"UnmapAck",0);
        rc=vcmQuery(&s->pcm->dma,dev);
        if(!NT_SUCCESS(rc)||stage==3)goto out;
        rc=vcmMap(&s->pcm->dma);
        if(!NT_SUCCESS(rc)||stage==4)goto out;
    }
    if(stage){
        l=(AuxLink*)ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(*l),'L7AY');
        if(!l){rc=STATUS_INSUFFICIENT_RESOURCES;goto out;}
        if(s->pcm)s->pcm->link=l;
        record(L"CloseRc",0);
        rc=auxOpen(dev,l);
        if(NT_SUCCESS(rc))rc=auxReady(l,token);
        if(!NT_SUCCESS(rc)||stage==1)goto out;
    }
    // Fixed board pins only. No mapping of any SMMU, IPCC or shared DSP memory.
    step(750);
    RtlZeroMemory(&d->info,sizeof(d->info));
    for(unsigned i=0;i<RTL_NUMBER_OF(windows);i++){
        PHYSICAL_ADDRESS pa;pa.QuadPart=windows[i].base;
        d->mapping[i]=MmMapIoSpaceEx(pa,windows[i].size,PAGE_READWRITE|PAGE_NOCACHE);
        if(!d->mapping[i]){rc=STATUS_INSUFFICIENT_RESOURCES;goto out;}
    }
    d->board=boardCreate(d->mapping[0],d->mapping[1],&d->info);
    if(!d->board){rc=STATUS_INSUFFICIENT_RESOURCES;goto out;}
    if(boardOpen(d->board)){rc=STATUS_DEVICE_HARDWARE_ERROR;goto out;}
    if(stage>=5)rc=pcmStart(s,token);
    else if(stage==2)rc=auxClock(d,l,token);
    else step(752);
out:
    if(s->pcm){
        if(stage>=5&&NT_SUCCESS(rc))return rc;
        return pcmFinish(s,rc);
    }
    rc=auxCleanup(d,l,rc);
    record(L"Result",rc);record(L"Quarantined",d->quarantined);
    return rc;
}
static void auxNotify(Stream *s){
    ULONG done=(ULONG)InterlockedIncrement(&s->current)-1u;
    ULONGLONG qpc=KeQueryPerformanceCounter(NULL).QuadPart;
    InterlockedExchange64(&s->stamp,qpc);InterlockedExchangeAdd64(&s->position,PERIOD_FRAMES);
    s->returns++;
    if(s->pcm){ULONGLONG counter;noteNotify(&s->pcm->timing,KeQueryInterruptTimePrecise(&counter));}
    NTSTATUS rc=AcxRtStreamNotifyPacketComplete(s->stream,done,qpc);
    if(!NT_SUCCESS(rc)&&s->pcm)s->pcm->timing.notifyErrors++;
}
// Only the non-DMA control checks use a synthetic clock.
static void tick(WDFTIMER timer){
    Stream *s=streamOf((ACXSTREAM)WdfTimerGetParentObject(timer));
    if(!s->running)return;
    auxNotify(s);
    if(s->running)WdfTimerStart(s->timer,WDF_REL_TIMEOUT_IN_MS(10));
}
// IoCreateSystemThread keeps the WDM device referenced. One consumer owns
// the ring until this function returns. No global timer-resolution request.
static void pcmWorker(void *context){
    Stream *s=context;
    AuxPcm *p=s->pcm;
    ULONG credited=0;
    while(s->running){
        NTSTATUS rc=pcmReceive(p);
        if(p->pump.returned-credited>1)p->timing.multiReturns++;
        while(NT_SUCCESS(rc)&&s->running&&credited!=p->pump.returned&&!pcmExpired(p,auxMs())){
            ULONGLONG ticks;
            BOOLEAN prime=(BOOLEAN)primeOnly(&p->timing,KeQueryInterruptTimePrecise(&ticks));
            rc=pcmWrite(s,prime);
            if(NT_SUCCESS(rc)){
                ++credited;
                if(!prime)auxNotify(s);
            }
        }
        if(!NT_SUCCESS(rc)||pcmExpired(p,auxMs())){
            rc=pcmFinish(s,rc);
            desktopEnd(s->dev,rc);
            if(!NT_SUCCESS(rc))InterlockedExchange(&s->running,0);
            else if(s->running)WdfTimerStart(s->timer,WDF_REL_TIMEOUT_IN_MS(10));
            break;
        }
        // Stop is checked at least every 25 ms even without a reply.
        if(s->running)auxWaitRx(p->link,auxMs()+25);
    }
    // Last access to the stream. The I/O manager retains the device
    // independently until this routine has returned.
    KeSetEvent(&s->workerDone,IO_NO_INCREMENT,FALSE);
}
static NTSTATUS streamPause(ACXSTREAM stream){
    Stream *s=streamOf(stream);
    InterlockedExchange(&s->running,0);
    if(s->worker){
        (void)KeWaitForSingleObject(&s->workerDone,Executive,KernelMode,FALSE,NULL);
        s->worker=FALSE;
    }
    if(s->timer)WdfTimerStop(s->timer,TRUE);
    // Drain after the PASSIVE timer has left the packet array. Do not
    // publish a clean desktop stop until both DSP and VCM returned ownership.
    NTSTATUS rc=s->pcm?pcmFinish(s,STATUS_SUCCESS):STATUS_SUCCESS;
    if(s->returns){record(L"BenchPackets",s->returns);s->returns=0;}
    desktopEnd(s->dev,rc);
    return STATUS_SUCCESS;
}
static NTSTATUS streamRelease(ACXSTREAM stream){
    Stream *s=streamOf(stream);streamPause(stream);
    if(s->owns){InterlockedExchange(&s->dev->owner,0);s->owns=FALSE;}
    s->current=0;s->position=0;s->eos=FALSE;
    return STATUS_SUCCESS;
}
static NTSTATUS streamPrepare(ACXSTREAM stream){
    Stream *s=streamOf(stream);
    if(!s->owns&&InterlockedCompareExchange(&s->dev->owner,1,0))return STATUS_DEVICE_BUSY;
    s->owns=TRUE;return STATUS_SUCCESS;
}
static NTSTATUS streamRun(ACXSTREAM stream){
    Stream *s=streamOf(stream);
    if(!s->owns||!s->timer||!s->count||s->running||s->worker)return STATUS_DEVICE_NOT_READY;
    ULONG mode=playbackMode(s->dev);
    ULONG stage=0;
    if(!mode){
        CHECK(desktopBegin(s->dev));
        stage=mode=AUX_DESKTOP;
    }else{
        WDFKEY key;
        DECLARE_CONST_UNICODE_STRING(stageName,L"CheckStage");
        CHECK(gateKey(FALSE,&key));
        NTSTATUS rc=WdfRegistryQueryULong(key,&stageName,&stage);
        WdfRegistryClose(key);
        if(!NT_SUCCESS(rc)||!((stage==0&&mode==ModeBench)||(stage>=1&&stage<=5&&mode==ModeCheck)||
           ((stage==6||stage==7)&&mode==stage)))return STATUS_INVALID_DEVICE_STATE;
    }
    s->returns=0;
    NTSTATUS open=auxVerify(s,mode,stage);
    if(!NT_SUCCESS(open)){desktopEnd(s->dev,open);return open;}
    s->stamp=KeQueryPerformanceCounter(NULL).QuadPart;
    InterlockedExchange(&s->running,1);
    if(s->pcm){
        ULONGLONG counter;
        s->pcm->timing.origin=KeQueryInterruptTimePrecise(&counter);
        WDFDEVICE dev=(WDFDEVICE)WdfObjectContextGetObject(s->dev);
        OBJECT_ATTRIBUTES oa;
        InitializeObjectAttributes(&oa,NULL,OBJ_KERNEL_HANDLE,NULL,NULL);
        KeInitializeEvent(&s->workerDone,NotificationEvent,FALSE);
        HANDLE thread=NULL;
        NTSTATUS rc=IoCreateSystemThread(WdfDeviceWdmGetDeviceObject(dev),&thread,SYNCHRONIZE,&oa,
                                         NULL,NULL,pcmWorker,s);
        if(!NT_SUCCESS(rc)){
            InterlockedExchange(&s->running,0);
            NTSTATUS stopped=pcmFinish(s,STATUS_SUCCESS);
            desktopEnd(s->dev,stopped);
            return rc;
        }
        s->worker=TRUE;
        (void)ZwClose(thread);
    }else WdfTimerStart(s->timer,WDF_REL_TIMEOUT_IN_MS(10));
    return STATUS_SUCCESS;
}
