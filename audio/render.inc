/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "samples.h"
#ifdef AUX_NATIVE
#include "auxos/stream.inc"
#else
#include "transport.inc"
static NTSTATUS writePeriod(Stream *s,BOOLEAN silence){
    int slot=ar_pump_free_slot(&s->pump);
    if(slot<0||s->x.tx.size)return STATUS_DEVICE_BUSY;
    s->window.slot=(ULONG)slot;
    ULONG which=(ULONG)s->current%s->count;
    unsigned frames=PERIOD_FRAMES;
    if(silence||s->mode==ModeCheck)frames=0;
    else if(s->eos && (ULONG)s->current==s->lastPacket)frames=s->lastBytes/4;
    else if(s->eos && (LONG)((ULONG)s->current-s->lastPacket)>0)frames=0;
    convertPeriod(s->window.samples,(int16_t*)s->packets[which],frames,s->peak);
    Controls *c=&s->dev->controls;
    for(unsigned i=0;i<2;i++){
        int32_t gain=speakerGain(c->level[i],c->muted[i]);
        for(unsigned j=i;j<SLOT_BYTES/2;j+=2)s->window.samples[j]=(int16_t)((s->window.samples[j]*gain)/32768);
    }
    CHECK(window(s,PcmTransfer));
    s->x.tx.size=ar_pump_write(&s->pump,s->x.tx.data,sizeof(s->x.tx.data),(uint32_t)nowMs());
    if(!s->x.tx.size)return STATUS_DATA_ERROR;
    return pumpExchange(s);
}
static void tick(WDFTIMER timer){
    Stream *s=streamOf((ACXSTREAM)WdfTimerGetParentObject(timer));
    if(!s->running)return;
#ifdef TEST_MUTED
    if(s->bench){
        ULONG i=(ULONG)s->current%s->count;
        convertPeriod(s->window.samples,(int16_t*)s->packets[i],PERIOD_FRAMES,s->peak);
        ULONG done=(ULONG)InterlockedIncrement(&s->current)-1u;
        ULONGLONG qpc=KeQueryPerformanceCounter(NULL).QuadPart;
        InterlockedExchange64(&s->stamp,qpc);InterlockedExchangeAdd64(&s->position,PERIOD_FRAMES);
        s->returns++;
        (void)AcxRtStreamNotifyPacketComplete(s->stream,done,qpc);
        if(s->running)WdfTimerStart(s->timer,WDF_REL_TIMEOUT_IN_MS(10));
        return;
    }
#endif
    NTSTATUS rc=pumpExchange(s);
    for(unsigned i=0;i<DEPTH && NT_SUCCESS(rc) && !s->x.tx.size && s->returns<s->pump.returned && s->running;i++){
        rc=writePeriod(s,FALSE);
        if(!NT_SUCCESS(rc))break;
        s->returns++;
        ULONG done=(ULONG)InterlockedIncrement(&s->current)-1u;
        ULONGLONG qpc=KeQueryPerformanceCounter(NULL).QuadPart;
        InterlockedExchange64(&s->stamp,qpc);InterlockedExchangeAdd64(&s->position,PERIOD_FRAMES);
        (void)AcxRtStreamNotifyPacketComplete(s->stream,done,qpc);
    }
    if(!NT_SUCCESS(rc)){
        s->fault=rc;InterlockedExchange(&s->running,0);
        graphClose(s);return;
    }
    if(s->running)WdfTimerStart(s->timer,WDF_REL_TIMEOUT_IN_MS(1));
}
static NTSTATUS streamPause(ACXSTREAM stream){
    Stream *s=streamOf(stream);
    InterlockedExchange(&s->running,0);
    if(s->timer)WdfTimerStop(s->timer,TRUE);
#ifdef TEST_MUTED
    if(s->bench){s->bench=FALSE;record(L"BenchPackets",s->returns);step(755);}
#endif
    if(s->opened||s->memoryFile||s->routerFile)graphClose(s);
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
    if(!s->owns && InterlockedCompareExchange(&s->dev->owner,1,0))return STATUS_DEVICE_BUSY;
    s->owns=TRUE;record(L"StreamPrepared",1);return STATUS_SUCCESS;
}
static NTSTATUS streamRun(ACXSTREAM stream){
    Stream *s=streamOf(stream);
    record(L"RunReached",1);
    if(!s->owns||!s->timer||!s->count||s->running)return STATUS_DEVICE_NOT_READY;
    s->mode=playbackMode(s->dev);
#ifdef TEST_MUTED
    if(s->mode==ModeBench){
        step(750);
        if(boardOpen(s->dev->board)){report(s->dev);return STATUS_DEVICE_HARDWARE_ERROR;}
        int rc=boardPowerOff(s->dev->board);boardClose(s->dev->board);report(s->dev);
        if(rc)return STATUS_DEVICE_HARDWARE_ERROR;
        s->returns=0;s->bench=TRUE;step(751);InterlockedExchange(&s->running,1);
        WdfTimerStart(s->timer,WDF_REL_TIMEOUT_IN_MS(10));return STATUS_SUCCESS;
    }
#endif
    if(s->mode!=ModeCheck && s->mode!=ModeListen)return STATUS_DEVICE_NOT_READY;
    if(s->mode==ModeListen && s->dev->verified<2)return STATUS_DEVICE_NOT_READY;
    s->fault=0;s->returns=0;
    NTSTATUS rc=graphOpen(s);
    ULONGLONG until=nowMs()+450;
    for(unsigned k=0;k<DEPTH&&NT_SUCCESS(rc);k++){
        rc=writePeriod(s,TRUE);
        while(NT_SUCCESS(rc)&&s->x.tx.size){
            if(nowMs()>=until){rc=STATUS_IO_TIMEOUT;break;}
            pauseMs(1);rc=pumpExchange(s);
        }
    }
    if(!NT_SUCCESS(rc)){s->fault=rc;graphClose(s);return rc;}
    s->stamp=KeQueryPerformanceCounter(NULL).QuadPart;
    InterlockedExchange(&s->running,1);WdfTimerStart(s->timer,WDF_REL_TIMEOUT_IN_MS(1));
    return STATUS_SUCCESS;
}
#endif
static VOID freePackets(ACXSTREAM stream,PACX_RTPACKET p,ULONG n){
    Stream *s=streamOf(stream);streamPause(stream);
    for(ULONG i=0;i<n;i++){
        PMDL m=p[i].RtPacketBuffer.u.MdlType.Mdl;
        if(m){void *buffer=MmGetMdlVirtualAddress(m);IoFreeMdl(m);ExFreePool(buffer);}
    }
    ExFreePool(p);s->count=0;RtlZeroMemory(s->packets,sizeof(s->packets));
}
static NTSTATUS allocate(ACXSTREAM stream,ULONG n,ULONG bytes,PACX_RTPACKET *out){
    Stream *s=streamOf(stream);*out=NULL;
    record(L"PacketSize",bytes);record(L"PacketCount",n);
    if(n<1||n>2||bytes!=PACKET_BYTES||s->count)return STATUS_INVALID_PARAMETER;
    PACX_RTPACKET p=ExAllocatePool2(POOL_FLAG_NON_PAGED,n*sizeof(*p),TAG_AUDIO);
    if(!p)return STATUS_INSUFFICIENT_RESOURCES;
    for(ULONG i=0;i<n;i++){
        ACX_RTPACKET_INIT(&p[i]);
        PUCHAR buffer=ExAllocatePool2(POOL_FLAG_NON_PAGED,PAGE_SIZE,TAG_AUDIO);
        PMDL mdl=buffer?IoAllocateMdl(buffer,PAGE_SIZE,FALSE,FALSE,NULL):NULL;
        if(!mdl){if(buffer)ExFreePool(buffer);freePackets(stream,p,i);return STATUS_INSUFFICIENT_RESOURCES;}
        MmBuildMdlForNonPagedPool(mdl);
        WDF_MEMORY_DESCRIPTOR_INIT_MDL(&p[i].RtPacketBuffer,mdl,PAGE_SIZE);
        p[i].RtPacketSize=bytes;p[i].RtPacketOffset=i?0:PAGE_SIZE-bytes;
        s->packets[i]=buffer+p[i].RtPacketOffset;
    }
    *out=p;s->count=n;s->bytes=bytes;record(L"PacketsReady",1);return STATUS_SUCCESS;
}
static NTSTATUS latency(ACXSTREAM stream,ULONG *fifo,ULONG *delay){
    (void)stream;*fifo=128;*delay=0;return STATUS_SUCCESS;
}
static NTSTATUS currentPacket(ACXSTREAM stream,PULONG packet){
    *packet=(ULONG)streamOf(stream)->current;return STATUS_SUCCESS;
}
static NTSTATUS position(ACXSTREAM stream,PULONGLONG blocks,PULONGLONG qpc){
    Stream *s=streamOf(stream);*blocks=s->position;*qpc=s->stamp;return STATUS_SUCCESS;
}
static NTSTATUS setPacket(ACXSTREAM stream,ULONG number,ULONG flags,ULONG eosBytes){
    Stream *s=streamOf(stream);LONG delta=(LONG)(number-(ULONG)s->current);
    if(delta<0)return STATUS_DATA_LATE_ERROR;
    if((ULONG)delta>=s->count)return STATUS_DATA_OVERRUN;
    if(flags&KSSTREAM_HEADER_OPTIONSF_ENDOFSTREAM){
        if(eosBytes>s->bytes||eosBytes%4)return STATUS_INVALID_PARAMETER;
        s->lastPacket=number;s->lastBytes=eosBytes;KeMemoryBarrier();s->eos=TRUE;
    }
    return STATUS_SUCCESS;
}
static NTSTATUS createStream(WDFDEVICE dev,ACXCIRCUIT circuit,ACXPIN pin,PACXSTREAM_INIT init,
                             ACXDATAFORMAT fmt,const GUID *mode,ACXOBJECTBAG args){
    (void)mode;(void)args;
    if(AcxPinGetType(pin)!=AcxPinTypeSink||AcxDataFormatGetSampleRate(fmt)!=48000||
       AcxDataFormatGetChannelsCount(fmt)!=2||AcxDataFormatGetBitsPerSample(fmt)!=16)return STATUS_NO_MATCH;
    ACX_STREAM_CALLBACKS cb;ACX_STREAM_CALLBACKS_INIT(&cb);
    cb.EvtAcxStreamPrepareHardware=streamPrepare;cb.EvtAcxStreamReleaseHardware=streamRelease;
    cb.EvtAcxStreamRun=streamRun;cb.EvtAcxStreamPause=streamPause;
    CHECK(AcxStreamInitAssignAcxStreamCallbacks(init,&cb));
    ACX_RT_STREAM_CALLBACKS rt;ACX_RT_STREAM_CALLBACKS_INIT(&rt);
    rt.EvtAcxStreamGetHwLatency=latency;rt.EvtAcxStreamAllocateRtPackets=allocate;rt.EvtAcxStreamFreeRtPackets=freePackets;
    rt.EvtAcxStreamSetRenderPacket=setPacket;rt.EvtAcxStreamGetCurrentPacket=currentPacket;rt.EvtAcxStreamGetPresentationPosition=position;
    CHECK(AcxStreamInitAssignAcxRtStreamCallbacks(init,&rt));
    AcxStreamInitSetAcxRtStreamSupportsNotifications(init);
    ACXSTREAM stream;WDF_OBJECT_ATTRIBUTES a;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,Stream);
    CHECK(AcxRtStreamCreate(dev,circuit,&a,&init,&stream));
    Stream *s=streamOf(stream);s->stream=stream;s->dev=ctxOf(dev);s->stamp=KeQueryPerformanceCounter(NULL).QuadPart;
    WDF_TIMER_CONFIG timer;WDF_TIMER_CONFIG_INIT(&timer,tick);timer.AutomaticSerialization=FALSE;
    timer.UseHighResolutionTimer=TRUE;
    WDF_OBJECT_ATTRIBUTES_INIT(&a);a.ParentObject=stream;a.ExecutionLevel=WdfExecutionLevelPassive;
    NTSTATUS st=WdfTimerCreate(&timer,&a,&s->timer);record(L"TimerStatus",st);return st;
}
static NTSTATUS upCircuit(WDFDEVICE dev,ACXCIRCUIT c,WDF_POWER_DEVICE_STATE state){(void)dev;(void)c;(void)state;return STATUS_SUCCESS;}
static NTSTATUS downCircuit(WDFDEVICE dev,ACXCIRCUIT c,WDF_POWER_DEVICE_STATE state){(void)dev;(void)c;(void)state;return STATUS_SUCCESS;}
static NTSTATUS makeCircuit(WDFDEVICE dev){
    DECLARE_CONST_UNICODE_STRING(name,L"Y700Speaker0");
    Device *d=ctxOf(dev);
    PACXCIRCUIT_INIT init=AcxCircuitInitAllocate(dev);
    if(!init)return STATUS_INSUFFICIENT_RESOURCES;
    AcxCircuitInitSetComponentId(init,&componentId);AcxCircuitInitSetCircuitType(init,AcxCircuitTypeRender);
    ACX_CIRCUIT_PNPPOWER_CALLBACKS pc;ACX_CIRCUIT_PNPPOWER_CALLBACKS_INIT(&pc);
    pc.EvtAcxCircuitPowerUp=upCircuit;pc.EvtAcxCircuitPowerDown=downCircuit;
    AcxCircuitInitSetAcxCircuitPnpPowerCallbacks(init,&pc);
    step(15);NTSTATUS rc=AcxCircuitInitAssignName(init,&name);
    if(NT_SUCCESS(rc)){step(16);rc=AcxCircuitInitAssignAcxCreateStreamCallback(init,createStream);}
    WDF_OBJECT_ATTRIBUTES ca;WDF_OBJECT_ATTRIBUTES_INIT(&ca);
    if(NT_SUCCESS(rc)){step(17);rc=AcxCircuitCreate(dev,&ca,&init,&d->circuit);}
    if(!NT_SUCCESS(rc)){if(init)AcxCircuitInitFree(init);return rc;}
    ACXCIRCUIT c=d->circuit;CHECK(makeControls(c,&d->controls));
    WDF_OBJECT_ATTRIBUTES a;WDF_OBJECT_ATTRIBUTES_INIT(&a);a.ParentObject=c;
    ACXPIN pins[2];ACX_PIN_CONFIG pin;ACX_PIN_CONFIG_INIT(&pin);
    pin.Type=AcxPinTypeSink;pin.Communication=AcxPinCommunicationSink;pin.Category=&KSCATEGORY_AUDIO;
    step(18);CHECK(AcxPinCreate(c,&a,&pin,&pins[0]));
    ACX_PIN_CONFIG_INIT(&pin);pin.Type=AcxPinTypeSource;pin.Communication=AcxPinCommunicationNone;pin.Category=&KSNODETYPE_SPEAKER;
    step(19);CHECK(AcxPinCreate(c,&a,&pin,&pins[1]));
    ACX_JACK_CONFIG jc;ACX_JACK_CONFIG_INIT(&jc);
    jc.Description.ChannelMapping=SPEAKER_FRONT_LEFT|SPEAKER_FRONT_RIGHT;
    jc.Description.ConnectionType=AcxConnTypeAtapiInternal;jc.Description.GeoLocation=AcxGeoLocFront;
    jc.Description.GenLocation=AcxGenLocPrimaryBox;jc.Description.PortConnection=AcxPortConnIntegratedDevice;
    a.ParentObject=pins[1];ACXJACK jack;step(20);CHECK(AcxJackCreate(pins[1],&a,&jc,&jack));
    step(21);CHECK(AcxPinAddJacks(pins[1],&jack,1));
    KSDATAFORMAT_WAVEFORMATEXTENSIBLE fmt={0};
    fmt.DataFormat.FormatSize=sizeof(fmt);fmt.DataFormat.SampleSize=4;
    fmt.DataFormat.MajorFormat=KSDATAFORMAT_TYPE_AUDIO;fmt.DataFormat.SubFormat=KSDATAFORMAT_SUBTYPE_PCM;
    fmt.DataFormat.Specifier=KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
    WAVEFORMATEXTENSIBLE *w=&fmt.WaveFormatExt;
    w->Format=(WAVEFORMATEX){WAVE_FORMAT_EXTENSIBLE,2,48000,192000,4,16,22};
    w->Samples.wValidBitsPerSample=16;w->dwChannelMask=3;w->SubFormat=KSDATAFORMAT_SUBTYPE_PCM;
    ACX_DATAFORMAT_CONFIG fc;ACX_DATAFORMAT_CONFIG_INIT_KS(&fc,&fmt);
    a.ParentObject=c;ACXDATAFORMAT f;step(22);CHECK(AcxDataFormatCreate(dev,&a,&fc,&f));
    ACXDATAFORMATLIST list=AcxPinGetRawDataFormatList(pins[0]);if(!list)return STATUS_INSUFFICIENT_RESOURCES;
    step(23);CHECK(AcxDataFormatListAddDataFormat(list,f));
    step(24);return AcxCircuitAddPins(c,pins,2);
}
