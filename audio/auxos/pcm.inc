// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "period.h"
#include "timing.h"
#include "vcm.inc"
_Static_assert(SLOT_BYTES*SLOT_COUNT<=SPEAKER_BYTES,"ring bounds");
struct AuxPcm {
    AuxDma dma;
    AuxLink *link;
    ArSpeakerPlan plan;
    ArSeq seq;
    ArPump pump;
    ULONG stage;
    BOOLEAN started;
    uint32_t peak[2];
    StereoStats stats;
    AuxTiming timing;
    ULONGLONG until;
};
static BOOLEAN pcmExpired(const AuxPcm *p,ULONGLONG now){
    return p->stage!=AUX_DESKTOP&&(now>=p->until||p->pump.sent>=240);
}
static NTSTATUS pcmWrite(Stream *s,BOOLEAN prime){
    AuxPcm *p=s->pcm;
    int slot=ar_pump_free_slot(&p->pump);
    if(slot<0||slot>=(int)SLOT_COUNT)return STATUS_DATA_ERROR;
    ULONG n=(ULONG)s->current;
    unsigned frames=PERIOD_FRAMES;
    if(prime||p->stage==5||pcmExpired(p,auxMs()))frames=0;
    else if(s->eos&&n==s->lastPacket)frames=s->lastBytes/4;
    else if(s->eos&&(LONG)(n-s->lastPacket)>0)frames=0;
    Controls *c=&s->dev->controls;
    const int16_t *src=(const int16_t*)s->packets[n%s->count];
    volatile int16_t *dest=p->dma.samples+slot*(SLOT_BYTES/2);
    if(p->stage==AUX_DESKTOP){
        int32_t gains[2];
        for(unsigned i=0;i<2;i++)gains[i]=speakerGain(c->level[i],c->muted[i]);
        stereoPeriod(dest,src,frames,gains,&p->stats,p->peak);
    }else{
        unsigned side=p->stage==7;
        auxPeriod(dest,src,frames,p->stage,speakerGain(c->level[side],c->muted[side]),p->peak);
    }
    KeMemoryBarrier();
    DspMessage m={0};
    m.size=ar_pump_write(&p->pump,m.data,sizeof(m.data),(uint32_t)auxMs());
    if(!m.size)return STATUS_DATA_ERROR;
    return auxSend(p->link,&m);
}
static NTSTATUS pcmReceive(AuxPcm *p){
    AuxLink *l=p->link;
    if(!l->active||l->fault)return STATUS_DEVICE_NOT_CONNECTED;
    DspMessage m;
    ArPump *pump=&p->pump;
    for(unsigned i=0;i<RTL_NUMBER_OF(l->rx)&&auxReceive(l,&m);i++){
        ArAnswer a={0};int kind=ar_parse(m.data,m.size,&a);
        if(kind==ArBad)return STATUS_DATA_ERROR;
        if(a.dst_port!=AR_PORT_DATA||a.token-pump->token_base>=SLOT_COUNT)continue;
        if(kind!=ArWriteDone||a.src_domain!=GPR_DOMAIN_ADSP||a.dst_domain!=GPR_DOMAIN_APPS||
           a.src_port!=AR_IID_PLAY_SHMEM||a.address<pump->base||a.address-pump->base>=SLOT_BYTES*SLOT_COUNT||
           ar_pump_done(pump,&a)!=1){
            record(L"BadOrigin",a.src_port);record(L"BadKind",kind);record(L"BadStatus",a.status);
            return STATUS_IO_DEVICE_ERROR;
        }
    }
    return ar_pump_check(pump,(uint32_t)auxMs())?STATUS_IO_TIMEOUT:STATUS_SUCCESS;
}
static NTSTATUS pcmStart(Stream *s,ULONG token){
    AuxPcm *p=s->pcm;
    unsigned n;
    const ArStep *steps=ar_speaker_steps(&n);
    ar_speaker_defaults(&p->plan);
    if(n!=15||p->plan.stream_id!=0x1001||!p->dma.backed)return STATUS_INVALID_PARAMETER;
    p->plan.buffer_phys=p->dma.iova;p->plan.buffer_bytes=SPEAKER_BYTES;
    p->plan.owner=s->dev->board;
    p->plan.amps_on=p->stage==5?boardCheckMutedClock:boardPowerOn;
    p->plan.amps_off=boardPowerOff;
    ar_seq_init(&p->seq,steps,n,AR_PORT_APM,AR_PORT_PRM,token,&p->plan);
    p->started=TRUE;
    step(920);CHECK(auxGraph(p->link,&p->seq));
    if(p->seq.state!=ArSeqUp||!p->seq.handle)return STATUS_DEVICE_NOT_READY;
    record(L"ClockLocked",1);
    uint64_t address;
    if(ar_dsp_address(p->dma.iova,p->plan.stream_id,&address)||
       ar_pump_init(&p->pump,address,p->seq.handle,AR_PORT_DATA,SLOT_COUNT,SLOT_BYTES,DEPTH,500))
        return STATUS_DATA_ERROR;
    p->pump.token_base=0x4000+(s->dev->generation&255)*SLOT_COUNT;
    p->until=auxMs()+2400;
    step(921);
    for(unsigned i=0;i<DEPTH;i++)CHECK(pcmWrite(s,TRUE));
    step(922);return STATUS_SUCCESS;
}
static NTSTATUS pcmFinish(Stream *s,NTSTATUS rc){
    Device *d=s->dev;AuxPcm *p=s->pcm;ArSeq *q=&p->seq;ArPump *pump=&p->pump;
    if(q->state==ArSeqUp){
        step(930);
        ULONGLONG deadline=auxMs()+300;
        while(pump->in_flight&&NT_SUCCESS(rc)&&auxMs()<deadline){
            rc=pcmReceive(p);
            if(pump->in_flight&&NT_SUCCESS(rc))auxWaitRx(p->link,deadline);
        }
        if(pump->in_flight&&NT_SUCCESS(rc))rc=STATUS_IO_TIMEOUT;
        ar_seq_stop(q);
        NTSTATUS stopped=auxGraph(p->link,q);
        if(!NT_SUCCESS(stopped))rc=stopped;
    }
    record(L"GraphState",q->state);record(L"GraphError",q->error);record(L"StepFailed",q->failed_step);
    record(L"DspStatus",q->error_status);record(L"GraphAnswers",q->answers);
    record(L"GraphTimeouts",q->timeouts);record(L"UndosFailed",q->undo_errors);
    record(L"PeriodsSent",pump->sent);record(L"PeriodsDone",pump->returned);
    record(L"InFlight",pump->in_flight);record(L"Errors",pump->errors);record(L"Late",pump->late);
    record(L"UnmapAck",q->unmap_ack);record(L"LeftPeak",p->peak[0]);record(L"RightPeak",p->peak[1]);
    record(L"Gain34",d->info.gain[0]);record(L"Gain37",d->info.gain[1]);
    record(L"Mute0",d->controls.muted[0]);record(L"Mute1",d->controls.muted[1]);
    record(L"Level0",d->controls.level[0]);record(L"Level1",d->controls.level[1]);
    if(p->stage>=5){
        AuxTiming *t=&p->timing;
        record(L"PrimeExtra",t->padding);record(L"FirstPacketUs",t->firstUs);
        record(L"MinGapUs",t->minUs);record(L"MaxGapUs",t->maxUs);
        record(L"GapUnder3ms",t->shortGaps);record(L"GapOver15ms",t->longGaps);
        record(L"BatchReturns",t->multiReturns);record(L"NotifyErrors",t->notifyErrors);
    }
    if(p->stage==AUX_DESKTOP){
        StereoStats *st=&p->stats;
        record(L"MutedPeriods",st->mutedPeriods);record(L"MutedSignal",st->mutedSignal);
        record(L"MuteLeaks",st->leaks);record(L"SignalPeriods",st->nonzero);record(L"GainChanges",st->changes);
        record(L"MinGain",st->minGain);record(L"MaxGain",st->maxGain);
        record(L"SoftPeak",st->softPeak);record(L"LoudPeak",st->loudPeak);
    }
    BOOLEAN reusable=!p->started||(NT_SUCCESS(rc)&&ar_pcm_reusable(q,pump)&&!p->link->fault);
    rc=auxCleanup(d,p->link,rc);
    if(!reusable||!NT_SUCCESS(vcmClose(&p->dma))){
        // No unback or free following an ambiguous DSP handoff.
        d->quarantined=TRUE;WdfObjectReference(WdfObjectContextGetObject(d));
        record(L"WindowPinned",1);
        if(NT_SUCCESS(rc))rc=STATUS_DEVICE_HARDWARE_ERROR;
    }else{
        record(L"WindowIdle",1);
        if(NT_SUCCESS(rc)){
            if(p->stage==3)d->routeOK=TRUE;
            if(p->stage==4)d->mapOK=TRUE;
            if(p->stage==5){
                BoardInfo *r=&d->info;
                if(pump->returned<100||q->answers!=20||r->powered||r->error||
                   (r->status[0]&17)!=17||(r->status[1]&17)!=17||
                   r->fmt[0]!=0x24e8||r->fmt[1]!=0x28e8||p->peak[0]||p->peak[1])
                    rc=STATUS_DEVICE_DATA_ERROR;
                else if(d->verified<2)++d->verified;
            }
        }
        ExFreePool(p);
    }
    s->pcm=NULL;
    if(!NT_SUCCESS(rc))d->verified=0;
    record(L"SilentChecks",d->verified);record(L"Quarantined",d->quarantined);
    record(L"Result",rc);if(NT_SUCCESS(rc))step(945);
    return rc;
}
