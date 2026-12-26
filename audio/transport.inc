// SPDX-License-Identifier: BSD-2-Clause-Patent
// Called only from the stream's passive callbacks or its passive one-shot timer.
typedef struct {
    ACXSTREAM stream;
    Device *dev;
    WDFTIMER timer;
    PDEVICE_OBJECT router, memory;
    PFILE_OBJECT routerFile, memoryFile;
    DspExchange x;
    PcmRequest window;
    ArSpeakerPlan plan;
    ArSeq seq;
    ArPump pump;
    ULONG count,bytes,seqBase,dropped,returns; uint32_t peak[2];
    PUCHAR packets[2];
    volatile LONG current, running;
    volatile LONG64 position,stamp;
    BOOLEAN owns, mapped, opened; volatile BOOLEAN eos; ULONG lastBytes,lastPacket;
#ifdef TEST_MUTED
    BOOLEAN bench;
#endif
    ULONG mode;
    NTSTATUS fault;
} Stream;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Stream,streamOf)
static ULONGLONG nowMs(void){return KeQueryInterruptTime()/10000;}
static void pauseMs(ULONG ms){LARGE_INTEGER t;t.QuadPart=-10000ll*ms;KeDelayExecutionThread(KernelMode,FALSE,&t);}
static NTSTATUS sendKernel(PDEVICE_OBJECT obj,PFILE_OBJECT file,ULONG code,void *buf,ULONG len,BOOLEAN internal){
    KEVENT event;IO_STATUS_BLOCK ios={0};
    KeInitializeEvent(&event,NotificationEvent,FALSE);
    PIRP irp=IoBuildDeviceIoControlRequest(code,obj,buf,len,buf,len,internal,&event,&ios);
    if(!irp)return STATUS_INSUFFICIENT_RESOURCES;
    // Both control devices were opened by connect(). Keep their file objects
    // referenced through synchronous completion, including the NDIS dispatch.
    IoGetNextIrpStackLocation(irp)->FileObject=file;
    NTSTATUS rc=IoCallDriver(obj,irp);
    if(rc==STATUS_PENDING){KeWaitForSingleObject(&event,Executive,KernelMode,FALSE,NULL);rc=ios.Status;}
    if(NT_SUCCESS(rc)&&ios.Information!=len)return STATUS_INFO_LENGTH_MISMATCH;
    return rc;
}
static NTSTATUS exchange(Stream *s){
    DspExchange *x=&s->x;
    x->version=ADSP_REV;x->rx.size=x->sent=x->pending=0;
    CHECK(sendKernel(s->router,s->routerFile,ADSP_EXCHANGE,x,sizeof(*x),TRUE));
    if(x->version!=ADSP_REV||x->rx.size>ADSP_MAX)return STATUS_DATA_ERROR;
    if(x->sent)x->tx.size=0;
    return STATUS_SUCCESS;
}
static NTSTATUS window(Stream *s,ULONG op){
    PcmRequest *p=&s->window;
    p->rev=PCM_REV;p->action=op;
    CHECK(sendKernel(s->memory,s->memoryFile,PCM_IO,p,sizeof(*p),FALSE));
    if(p->rev!=PCM_REV||p->action!=op||p->fsr)return STATUS_DEVICE_HARDWARE_ERROR;
    if((op==PcmAllocate && !p->lease)||(op==PcmRelease && p->lease))return STATUS_DATA_ERROR;
    s->dev->info.bank=p->bank;s->dev->info.matches=p->matches;s->dev->info.fsr=p->fsr;
    return STATUS_SUCCESS;
}
static NTSTATUS connect(Stream *s){
    PWSTR paths=NULL;UNICODE_STRING name;
    CHECK(IoGetDeviceInterfaces(&meterId,NULL,0,&paths));
    step(811);
    NTSTATUS status=STATUS_NO_SUCH_DEVICE;
    if(paths && *paths){
        RtlInitUnicodeString(&name,paths);
        status=IoGetDeviceObjectPointer(&name,FILE_READ_DATA,&s->routerFile,&s->router);
    }
    if(paths)ExFreePool(paths);
    if(!NT_SUCCESS(status))return status;
    step(812);
    RtlInitUnicodeString(&name,L"\\Device\\Y700WifiNdis");
    CHECK(IoGetDeviceObjectPointer(&name,FILE_READ_DATA,&s->memoryFile,&s->memory));
    step(813);
    return window(s,PcmSurvey);
}
static void disconnect(Stream *s){
    if(s->memoryFile){ObDereferenceObject(s->memoryFile);s->memoryFile=NULL;s->memory=NULL;}
    if(s->routerFile){ObDereferenceObject(s->routerFile);s->routerFile=NULL;s->router=NULL;}
}
static NTSTATUS ready(Stream *s){
    DspExchange *x=&s->x;RtlZeroMemory(x,sizeof(*x));
    ULONGLONG deadline=nowMs()+2200;
    for(;;){
        CHECK(exchange(s));
        if(x->up)break;
        if(nowMs()>=deadline)return STATUS_IO_TIMEOUT;
        pauseMs(2);
    }
    s->dropped=x->lost;
    step(821);
    GprSpfProbe spf;gpr_spf_init(&spf,AR_PORT_APM,3);spf.token=s->seqBase+0x180;
    while(spf.state!=SpfGaveUp){
        x->tx.size=gpr_spf_next(&spf,x->tx.data);deadline=nowMs()+400;
        while(spf.state==SpfWaiting && nowMs()<deadline){
            CHECK(exchange(s));
            if(!x->up||x->lost!=s->dropped)return STATUS_DEVICE_NOT_CONNECTED;
            if(x->rx.size && gpr_spf_receive(&spf,x->rx.data,x->rx.size)==SpfIsReady)return STATUS_SUCCESS;
            if(!x->pending)pauseMs(1);
        }
        gpr_spf_timeout(&spf);pauseMs(5);
    }
    return STATUS_DEVICE_NOT_READY;
}
static NTSTATUS graph(Stream *s){
    ArSeq *q=&s->seq;DspExchange *x=&s->x;
    x->tx.size=0;ULONGLONG deadline=0,limit=nowMs()+4200;
    for(;;){
        if(q->state!=ArSeqWaiting){
            x->tx.size=ar_seq_next(q,x->tx.data,sizeof(x->tx.data));
            deadline=nowMs()+350;
        }
        if(q->state==ArSeqUp || q->state==ArSeqDown)return q->undo_errors?STATUS_IO_DEVICE_ERROR:STATUS_SUCCESS;
        if(q->state==ArSeqFailed)return STATUS_DEVICE_HARDWARE_ERROR;
        if(nowMs()>=limit){ar_seq_abort(q,ArSeqErrTimeout,1);continue;}
        if(nowMs()>=deadline){ar_seq_timeout(q);continue;}
        NTSTATUS rc=exchange(s);
        if(!NT_SUCCESS(rc)||!x->up||x->lost!=s->dropped){ar_seq_abort(q,ArSeqErrDspDown,1);continue;}
        if(x->rx.size)ar_seq_receive(q,x->rx.data,x->rx.size);
        if(q->state==ArSeqWaiting&&!x->pending)pauseMs(1);
    }
}
static void statistics(Stream *s){
    report(s->dev);
    record(L"Result",s->fault);record(L"GraphState",s->seq.state);record(L"GraphError",s->seq.error);
    record(L"StepFailed",s->seq.failed_step);record(L"DspStatus",s->seq.error_status);
    record(L"UndosFailed",s->seq.undo_errors);record(L"PeriodsSent",s->pump.sent);
    record(L"PeriodsDone",s->pump.returned);record(L"Errors",s->pump.errors);record(L"Late",s->pump.late);
    record(L"LeftPeak",s->peak[0]);record(L"RightPeak",s->peak[1]);record(L"Session",s->seqBase);
    record(L"RouterUp",s->x.up);record(L"RouterLost",s->x.lost);record(L"RouterPhase",s->x.phase);
    record(L"GraphTimeouts",s->seq.timeouts);
    record(L"LastMode",s->mode);record(L"UnmapAck",s->seq.unmap_ack);
    record(L"WindowReuses",s->window.reuses);
    record(L"SilentChecks",s->dev->verified);
    record(L"WindowPinned",s->dev->quarantined);
}
static NTSTATUS graphOpen(Stream *s){
    unsigned n;
    s->seqBase=0x1000+(++s->dev->generation%255)*0x200;
    RtlZeroMemory(&s->pump,sizeof(s->pump));RtlZeroMemory(&s->seq,sizeof(s->seq));
    s->peak[0]=s->peak[1]=0;
    RtlZeroMemory(&s->window,sizeof(s->window));
    record(L"WindowIdle",0);
    step(810);CHECK(connect(s));step(820);CHECK(ready(s));step(830);
    NTSTATUS alloc=window(s,PcmAllocate);
    if(!NT_SUCCESS(alloc)){s->dev->quarantined=TRUE;return alloc;}
    s->mapped=TRUE;step(840);
    if(boardOpen(s->dev->board))return STATUS_DEVICE_HARDWARE_ERROR;
    step(850);ar_speaker_defaults(&s->plan);
    s->plan.buffer_phys=SPEAKER_IOVA;s->plan.buffer_bytes=SPEAKER_BYTES;
    s->plan.owner=s->dev->board;s->plan.amps_on=boardPowerOn;s->plan.amps_off=boardPowerOff;
    const ArStep *steps=ar_speaker_steps(&n);
    ar_seq_init(&s->seq,steps,n,AR_PORT_APM,AR_PORT_PRM,s->seqBase,&s->plan);
    s->opened=TRUE;CHECK(graph(s));step(860);
    uint64_t address;
    if(ar_dsp_address(SPEAKER_IOVA,s->plan.stream_id,&address)||ar_pump_init(&s->pump,address,s->seq.handle,AR_PORT_DATA,SLOT_COUNT,SLOT_BYTES,DEPTH,500))return STATUS_DATA_ERROR;
    s->pump.token_base=0x4000+(s->dev->generation&255)*SLOT_COUNT;
    return STATUS_SUCCESS;
}
static NTSTATUS pumpExchange(Stream *s){
    DspExchange *x=&s->x;
    CHECK(exchange(s));
    if(!x->up||x->lost!=s->dropped)return STATUS_DEVICE_NOT_CONNECTED;
    if(x->rx.size){
        ArAnswer a;int kind=ar_parse(x->rx.data,x->rx.size,&a);
        if(kind==ArBad)return STATUS_DATA_ERROR;
        if(a.dst_port==AR_PORT_DATA&&a.token>=s->pump.token_base&&a.token-s->pump.token_base<SLOT_COUNT){
            if(kind!=ArWriteDone||a.src_domain!=GPR_DOMAIN_ADSP||a.dst_domain!=GPR_DOMAIN_APPS||
               a.address<s->pump.base||a.address-s->pump.base>=SLOT_BYTES*SLOT_COUNT||ar_pump_done(&s->pump,&a)!=1)return STATUS_IO_DEVICE_ERROR;
        }
    }
    return ar_pump_check(&s->pump,(uint32_t)nowMs())?STATUS_IO_TIMEOUT:STATUS_SUCCESS;
}
static void graphClose(Stream *s){
    if(s->opened){
        if(s->seq.state==ArSeqUp){
            ULONGLONG deadline=nowMs()+160;
            while(s->pump.in_flight&&!s->fault&&nowMs()<deadline){
                s->fault=pumpExchange(s);if(!s->x.pending)pauseMs(1);
            }
            if(s->pump.in_flight&&!s->fault)s->fault=STATUS_IO_TIMEOUT;
            ar_seq_stop(&s->seq);
            NTSTATUS rc=graph(s);if(!s->fault)s->fault=rc;
        }
        boardClose(s->dev->board);s->opened=FALSE;
    }
    if(s->mapped){
        // Release only the stream lease. A lost reply, undrained period or
        // stale owner must not recycle DMA memory, even on another stream.
        BOOLEAN safe=!s->fault && ar_pcm_reusable(&s->seq,&s->pump);
        NTSTATUS rc=window(s,safe?PcmRelease:PcmAbandon);
        if(!safe||!NT_SUCCESS(rc)){
            s->dev->quarantined=TRUE;
            if(!s->fault)s->fault=NT_SUCCESS(rc)?STATUS_DEVICE_HARDWARE_ERROR:rc;
        }else{
            BoardInfo *r=&s->dev->info;
            if(s->mode==ModeCheck && s->pump.returned>=60 && !r->error && !r->powered &&
               (r->status[0]&0x211)==0x211 && (r->status[1]&0x211)==0x211 &&
               r->fmt[0]==0x24e8 && r->fmt[1]==0x28e8){
                if(!s->window.reuses)s->dev->verified=1;
                else if(s->dev->verified<2)++s->dev->verified;
            }
            record(L"WindowIdle",1);
        }
        s->mapped=FALSE;
    }
    if(s->fault)s->dev->verified=0;
    disconnect(s);statistics(s);
}

