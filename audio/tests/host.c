// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "AudioSequence.h"
#include "Sm8750Gpr.h"
#include "samples.h"
#include "mux.h"
static uint8_t pkt[512],rsp[512];
static int amps,starts,stops,failOn;
static int on(void *p){assert(p && !amps);amps=1;starts++;return failOn;}
static int off(void *p){assert(p&&amps);amps=0;stops++;return 0;}
static unsigned answer(GprPacket *cmd,unsigned op,uint32_t *data,unsigned bytes){
    GprPacket p={.dst_domain=3,.src_domain=2,.src_port=cmd->dst_port,.dst_port=cmd->src_port,.token=cmd->token,.opcode=op};
    return gpr_encode(rsp,sizeof(rsp),&p,data,bytes);
}
static void checkPump(uint32_t handle){
    ArPump p;uint64_t base;
    assert(!ar_dsp_address(SPEAKER_IOVA,0x1001,&base)&&base==0x140000000ull);
    assert(!ar_pump_init(&p,base,handle,AR_PORT_DATA,SLOT_COUNT,SLOT_BYTES,4,500));
    ArAnswer answers[4];
    for(unsigned j=0;j<4096;j+=4){
        for(unsigned k=0;k<4;k++){
            int slot=ar_pump_free_slot(&p);assert(slot==(int)((j+k)%16));
            unsigned n=ar_pump_write(&p,pkt,sizeof(pkt),j*10);
            GprPacket q;assert(n==68&&!gpr_decode(pkt,n,&q)&&q.opcode==AR_OP_WRITE);
            uint32_t data[4];memcpy(data,q.payload,16);
            assert(data[0]==SPEAKER_IOVA+SLOT_BYTES*(unsigned)slot&&data[1]==1&&data[2]==handle&&data[3]==SLOT_BYTES);
            data[3]=0;n=answer(&q,AR_OP_WRITE_DONE,data,16);
            assert(ar_parse(rsp,n,&answers[k])==ArWriteDone);
        }
        assert(ar_pump_free_slot(&p)<0);
        for(unsigned k=0;k<4;k++)assert(ar_pump_done(&p,&answers[k])==1);
    }
    assert(p.returned==4096&&!p.errors&&!p.in_flight);
    assert(ar_pump_done(&p,&answers[0])==-1);
    assert(ar_pump_write(&p,pkt,sizeof(pkt),0)&&!ar_pump_check(&p,500)&&ar_pump_check(&p,501)==-1);
}
static void checkSeq(int fail,int timeout,int lostUnmap){
    ArSpeakerPlan plan;ar_speaker_defaults(&plan);plan.owner=&plan;plan.amps_on=on;plan.amps_off=off;
    plan.buffer_phys=SPEAKER_IOVA;plan.buffer_bytes=SPEAKER_BYTES;
    unsigned count;const ArStep *steps=ar_speaker_steps(&count);ArSeq seq;
    assert(count==15);ar_seq_init(&seq,steps,count,1,2,0x2400,&plan);failOn=fail==14;
    unsigned down=0;
    for(unsigned loop=0;loop<48;loop++){
        unsigned n=ar_seq_next(&seq,pkt,sizeof(pkt));
        if(seq.state==ArSeqUp){assert(fail<0&&amps&&seq.handle==123);checkPump(seq.handle);ar_seq_stop(&seq);continue;}
        if(seq.state==ArSeqDown||seq.state==ArSeqFailed)break;
        assert(n&&n<=ADSP_MAX&&seq.state==ArSeqWaiting);
        GprPacket cmd;assert(!gpr_decode(pkt,n,&cmd)&&cmd.opcode==seq.pending_opcode);
        int reject=!seq.pending_undo && (int)seq.done==fail;
        if(seq.pending_undo){down++;assert(!amps);}
        if(cmd.opcode==AR_OP_MEM_UNMAP && lostUnmap){
            if(lostUnmap==1){ar_seq_timeout(&seq);continue;}
            reject=1;
        }
        if(reject&&timeout){ar_seq_timeout(&seq);continue;}
        unsigned res=GPR_OP_BASIC_RESULT,bytes=8;uint32_t d[2]={cmd.opcode,reject?17u:0};
        if(!reject&&cmd.opcode==AR_OP_MEM_MAP){res=AR_OP_MEM_MAP_DONE;d[0]=123;bytes=4;}
        if(!reject&&seq.pending_answer==ArPrmDone){res=cmd.opcode==AR_OP_PRM_REQUEST?AR_OP_PRM_REQUEST_DONE:AR_OP_PRM_RELEASE_DONE;d[0]=0;bytes=4;}
        n=answer(&cmd,res,d,bytes);assert(ar_seq_receive(&seq,rsp,n)!=ArSeqIgnored);
    }
    assert(seq.state==(fail<0?ArSeqDown:ArSeqFailed)&&!amps&&starts==stops);
    ArPump drained={0};
    if(lostUnmap){assert(seq.undo_errors&&!seq.unmap_ack&&!ar_pcm_reusable(&seq,&drained));return;}
    assert(ar_pcm_reusable(&seq,&drained)==(fail<0));
    if(fail<0){
        assert(down==6&&seq.unmap_ack);
        seq.unmap_ack=0;assert(!ar_pcm_reusable(&seq,&drained));seq.unmap_ack=1;
        drained.in_flight=1;assert(!ar_pcm_reusable(&seq,&drained));drained.in_flight=0;
        drained.sent=1;assert(!ar_pcm_reusable(&seq,&drained));drained.returned=1;
        assert(ar_pcm_reusable(&seq,&drained));
        seq.undo_errors++;assert(!ar_pcm_reusable(&seq,&drained));
    }
}
static void routing(void){
    assert(speakerGain(0,0)==32768&&speakerGain(0,1)==0&&speakerGain(-96*65536,0)==0);
    assert(speakerGain(-6*65536,0)>16300&&speakerGain(-6*65536,0)<16500);
    for(int v=-96*65536;v<0;v+=32768)assert(speakerGain(v,0)<=speakerGain(v+32768,0));
    int16_t src[960]={0},out[1920];uint32_t peak[]={0,0};
    src[0]=-32768;src[3]=32767;src[4]=1000;
    convertPeriod(out,src,2,peak);
    assert(out[0]==-4096&&out[1]==0&&out[2]==-4096&&out[3]==0);
    assert(!out[4]&&out[5]==4095&&!out[6]&&out[7]==4095);
    for(unsigned i=8;i<1920;i++)assert(!out[i]);
    assert(peak[0]==4096&&peak[1]==4095);
}
static void muxTest(void){
    QcomGlink g={0};AdspMux a={0};DspExchange x={0};uint8_t tx[256]={0},rx[256]={0},m[1024];uint32_t v[4]={0};
    qcom_glink_init(&g,(QcomGlinkFifo){v+1,v,tx,256},(QcomGlinkFifo){v+3,v+2,rx,256},NULL,NULL);
    const QcomGlinkClient c={0};QcomGlinkChannel *b=qcom_glink_channel(&g,"PMIC_RTR_ADSP_APPS",1024,1,m,&c,NULL,0);
    assert(b && b->lcid==1);g.version_agreed=1;adspStep(&a,&g);assert(!a.channel);
    a.request=&x;adspStep(&a,&g);assert(a.channel&&a.channel!=b&&a.channel->lcid==2&&!strcmp(a.channel->name,"adsp_apps"));
    for(unsigned j=0;j<17;j++){pkt[0]=j;adspReceive(&a,a.channel,pkt,24);}
    for(unsigned j=0;j<16;j++){adspStep(&a,&g);assert(x.rx.size==24&&x.rx.data[0]==j&&x.lost==1&&x.pending==15-j);}
    assert(!strcmp(b->name,"PMIC_RTR_ADSP_APPS")&&!b->up&&v[1]==0);
}
int main(void){
    routing();muxTest();checkSeq(-1,0,0);for(int i=0;i<15;i++){checkSeq(i,0,0);if(i!=14)checkSeq(i,1,0);}
    checkSeq(-1,0,1);checkSeq(-1,0,2);
    puts("PASS missing or rejected ADSP MEM_UNMAP prevents reuse");
    puts("PASS stereo, mux, 4096 returned periods, 15 rejection paths, 14 timeouts, amplifier shutdown");
}
