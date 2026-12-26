// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the production graph, packet pump, drain and release decision against a
// small ADSP peer. Inject lost/foreign responses after successful graph setup.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "auxos/period.h"
#include "auxos/timing.h"
#include "AudioSequence.h"
#include "Sm8750Gpr.h"
#include "exchange.h"
typedef int NTSTATUS,BOOLEAN,LONG;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef struct {int16_t *samples;unsigned iova,backed;} AuxDma;
typedef struct {int active,fault; DspMessage rx[20];unsigned head,tail;} AuxLink;
typedef struct {int level[2],muted[2];} Controls;
typedef struct {void *board;BoardInfo info;Controls controls;unsigned generation,verified,quarantined,routeOK,mapOK;} Device;
typedef struct AuxPcm AuxPcm;
typedef struct {int running,workerDone;Device *dev;AuxPcm *pcm;unsigned current,count,eos,lastPacket,lastBytes;int16_t *packets[2];} Stream;
enum {TRUE=1,FALSE=0,DEPTH=4,STATUS_SUCCESS=0,STATUS_IO_DEVICE_ERROR=-1,STATUS_DATA_ERROR=-2,
      STATUS_DEVICE_NOT_READY=-3,STATUS_DEVICE_HARDWARE_ERROR=-4,STATUS_INVALID_PARAMETER=-5,
      STATUS_DEVICE_DATA_ERROR=-6,STATUS_IO_TIMEOUT=-7,STATUS_DEVICE_NOT_CONNECTED=-8};
#define CHECK(x) do{int tmp_=(x);if(tmp_)return tmp_;}while(0)
#define NT_SUCCESS(x) ((x)>=0)
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
#define WdfObjectReference(x) ((void)0)
#define ExFreePool(x) ((void)0)
#define KeMemoryBarrier() ((void)0)
static unsigned now,fail,closed,quiet,powered;
static void step(unsigned n){(void)n;}
static void record(const wchar_t *k,unsigned v){(void)k;(void)v;}
static ULONGLONG auxMs(void){return now;}
static void auxWaitRx(AuxLink *l,ULONGLONG deadline){assert(l&&deadline>=now);now++;}
int boardCheckMutedClock(void *b){assert(b&&!powered);quiet++;return 0;}
int boardPowerOn(void *b){assert(b&&!quiet);powered++;return 0;}
int boardPowerOff(void *b){assert(b&&(quiet||powered));quiet=powered=0;return 0;}
static NTSTATUS auxCleanup(Device *d,AuxLink *l,NTSTATUS rc){
    assert(d&&l&&!powered&&!quiet);l->active=0;return rc;
}
static NTSTATUS vcmClose(AuxDma *m){assert(m->backed);closed++;return 0;}
static int auxReceive(AuxLink *l,DspMessage *m){
    if(l->tail==l->head)return 0;
    *m=l->rx[l->tail++%20];return 1;
}
static NTSTATUS auxSend(AuxLink *l,DspMessage *m){
    GprPacket cmd;assert(!gpr_decode(m->data,m->size,&cmd));
    GprPacket res={.dst_domain=3,.src_domain=2,.src_port=cmd.dst_port,.dst_port=cmd.src_port,
        .token=cmd.token,.opcode=GPR_OP_BASIC_RESULT};
    uint32_t d[5]={cmd.opcode,0};unsigned bytes=8;
    if(cmd.opcode==AR_OP_MEM_MAP){
        memcpy(d,cmd.payload,20);
        assert(d[2]==0x1000000&&d[3]==1&&d[4]==65536);
        res.opcode=AR_OP_MEM_MAP_DONE;d[0]=88;bytes=4;
    }else if(cmd.opcode==AR_OP_PRM_REQUEST||cmd.opcode==AR_OP_PRM_RELEASE){
        res.opcode=cmd.opcode==AR_OP_PRM_REQUEST?AR_OP_PRM_REQUEST_DONE:AR_OP_PRM_RELEASE_DONE;
        d[0]=0;bytes=4;
    }else if(cmd.opcode==AR_OP_WRITE){
        assert(quiet||powered);
        memcpy(d,cmd.payload,16);
        assert(d[0]>=0x1000000&&d[0]<=0x1010000-SLOT_BYTES&&d[1]==1&&d[2]==88&&d[3]==SLOT_BYTES);
        res.opcode=AR_OP_WRITE_DONE;d[3]=0;bytes=16;
        if(fail==1)return 0;
        if(fail==2)res.src_port++;
        if(fail==3)d[2]++;
        if(fail==4)d[3]=1;
        if(fail==5)d[0]+=4;
    }else if(cmd.opcode==AR_OP_MEM_UNMAP){
        assert(!quiet&&!powered);
        if(fail==6)return 0;
        if(fail==7)d[1]=1;
    }
    assert(l->head-l->tail<20);
    DspMessage *r=&l->rx[l->head++%20];
    r->size=gpr_encode(r->data,sizeof(r->data),&res,d,bytes);
    return 0;
}
#include "flow_under_test.inc"
static ULONGLONG KeQueryInterruptTimePrecise(ULONGLONG *q){*q=0;return 10000ull*now;}
static void auxNotify(Stream *s){
    assert(!s->workerDone);
    noteNotify(&s->pcm->timing,now*10000ull);
    if(++s->current==100)s->running=0;
}
static void desktopEnd(Device *d,int rc){(void)d;(void)rc;}
#define KeSetEvent(e,inc,wait) (*(e)=1)
#define InterlockedExchange(p,val) (*(p)=(val))
#define WdfTimerStart(x,y) ((void)0)
#include "worker_under_test.inc"
static void checkWorker(void){
    int16_t ring[SPEAKER_BYTES/2]={0},in[PERIOD_FRAMES*2]={0};
    Device d={.board=in};
    AuxLink link={.active=1};
    AuxPcm pcm={.link=&link,.stage=AUX_DESKTOP,.dma={ring,0x1000000,1}};
    Stream s={.running=1,.dev=&d,.pcm=&pcm,.count=1,.packets={in}};
    now=10;fail=0;closed=0;assert(!pcmStart(&s,0x2200));
    pcm.timing.origin=now*10000;
    pcmWorker(&s);
    assert(s.workerDone&&!s.running&&s.current==100&&pcm.timing.padding==4&&pcm.timing.multiReturns);
    assert(!closed&&s.pcm==&pcm);
    assert(!pcmFinish(&s,0)&&closed&&!s.pcm&&!d.quarantined);
    puts("PASS worker exits before close, initial burst consumed as silence, 100 ACX notifications, ring drained");
}
static void check(unsigned stage){
    int16_t ring[SPEAKER_BYTES/2]={0},in[PERIOD_FRAMES*2];
    for(unsigned i=0;i<PERIOD_FRAMES*2;i++)in[i]=2000;
    AuxLink link={.active=1};
    Device dev={.board=in,.info={.fmt={0x24e8,0x28e8},.status={0x15,0x15}}};
    AuxPcm pcm={.link=&link,.stage=stage,.dma={ring,0x1000000,1}};
    Stream s={.dev=&dev,.pcm=&pcm,.count=2,.packets={in,in}};
    now=closed=0;
    assert(!pcmStart(&s,0x2200)&&pcm.pump.in_flight==4);
    assert((stage==5?quiet:powered)==1);
    int rc=0;
    unsigned goal=stage==AUX_DESKTOP?6400:120;
    while(s.current<goal&&now<goal*10+300&&!rc){
        assert(!pcmExpired(&pcm,now));
        if(stage==AUX_DESKTOP){
            dev.controls.muted[0]=dev.controls.muted[1]=now>=2000&&now<3300;
            dev.controls.level[0]=dev.controls.level[1]=now<4000?-24*65536:-12*65536;
        }
        now+=10;rc=pcmReceive(&pcm);
        if(!rc&&s.current<pcm.pump.returned){assert(!pcmWrite(&s,0));s.current++;}
    }
    rc=pcmFinish(&s,rc);
    assert(!quiet&&!powered&&!s.pcm);
    if(fail){assert(rc&&dev.quarantined&&!closed&&!dev.verified);return;}
    assert(!rc&&closed==1&&!dev.quarantined&&dev.verified==(stage==5));
    assert(pcm.pump.sent==goal+4&&pcm.pump.returned==goal+4&&pcm.seq.answers==20&&pcm.seq.unmap_ack);
    if(stage==AUX_DESKTOP){
        assert(pcm.peak[0]==pcm.peak[1]&&pcm.peak[0]>0);
        assert(pcm.stats.mutedSignal==130&&!pcm.stats.leaks&&pcm.stats.nonzero==goal-130);
        assert(pcm.stats.softPeak>0&&pcm.stats.softPeak*3<pcm.stats.loudPeak);
    }else assert(pcm.peak[0]==(stage==6?250:0)&&pcm.peak[1]==(stage==7?250:0));
}
int main(void){
    checkWorker();
    AuxTiming t={.origin=12340};
    for(int i=0;i<4;i++)assert(primeOnly(&t,12340+i*500));
    assert(!primeOnly(&t,15340));
    noteNotify(&t,112340);assert(!primeOnly(&t,112341));
    for(int i=1;i<=5000;i++)noteNotify(&t,112340+i*100000ULL);
    assert(t.firstUs==10000&&t.minUs==10000&&t.maxUs==10000&&!t.shortGaps&&!t.longGaps);
    noteNotify(&t,t.previous+157000);noteNotify(&t,t.previous+15000);
    assert(t.shortGaps==1&&t.longGaps==1&&t.padding==4);
    puts("PASS bounded prime and timing: 5000 steady intervals, long gap, catch-up burst");
    for(fail=0;fail<=7;fail++)for(unsigned stage=5;stage<=AUX_DESKTOP;stage++)check(stage);
    puts("PASS native PCM graph and drain: silence, L/R, desktop 6404 periods, system gain/mute, 28 quarantine cases");
}
