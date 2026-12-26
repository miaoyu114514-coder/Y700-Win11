/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Actual battery engine and two GLINK peers. The remote is synthetic. */
#define main old_battery_test_main
#include "../../battery/tests/unit.c"
#undef main
#include "Sm8750Gpr.h"
static QcomGlink peer;
static QcomGlinkChannel *pm,*ap;
static uint8_t pstore[8*1024],astore[16*512];
static uint32_t pmReplies,apReplies;
static void message(void *ctx,QcomGlinkChannel *c,const uint8_t *data,uint32_t len){
    (void)ctx;
    if(c==pm){
        uint32_t vals[6];assert(len==sizeof(vals));memcpy(vals,data,len);
        assert(vals[0]==OWNER && vals[1]==1 && (vals[2]==USB_GET||vals[2]==BAT_GET));
        assert(vals[3]==0);vals[3]=vals[4];
        vals[4]=vals[2]==USB_GET?0:vals[3]==4?6850:vals[3]==7?4029000:vals[3]==0?DISCHARGING:1;
        vals[5]=0;assert(!qcom_glink_send(&peer,c,vals,len));pmReplies++;
    }else{
        assert(c==ap);GprPacket q;assert(!gpr_decode(data,len,&q));
        assert(q.opcode==GPR_OP_APM_GET_SPF_STATE&&q.src_domain==3&&q.dst_domain==2);
        uint8_t out[28];uint32_t ok=1;
        GprPacket r={.dst_domain=3,.src_domain=2,.src_port=1,.dst_port=q.src_port,.token=q.token,.opcode=GPR_OP_APM_SPF_STATE};
        assert(gpr_encode(out,28,&r,&ok,4)==28);
        assert(!qcom_glink_send(&peer,c,out,28));apReplies++;
    }
}
int main(void){
    setup();assert(meterPoll(&m,0)==500);
    uint32_t *v=&pool[m.layout.desc.offset/4];
    QcomGlinkFifo tx={v+3,v+2,(uint8_t*)pool+m.layout.rx.offset,m.layout.rx.bytes};
    QcomGlinkFifo rx={v+1,v,(uint8_t*)pool+m.layout.tx.offset,m.layout.tx.bytes};
    qcom_glink_init(&peer,tx,rx,NULL,NULL);
    const QcomGlinkClient client={NULL,message};
    ap=qcom_glink_channel(&peer,"adsp_apps",512,16,astore,&client,NULL,1);
    pm=qcom_glink_channel(&peer,"PMIC_RTR_ADSP_APPS",1024,8,pstore,&client,NULL,1);
    assert(meterPoll(&m,500));
    DspExchange x={0};uint32_t sent=0,got=0;
    for(unsigned t=501;t<45700;t++){
        assert(qcom_glink_poll(&peer)>=0);
        if(t>600 && !(t%3)){
            assert(m.r.valid&&m.r.soc100==6850);
            x.sent=x.rx.size=0;
            if(!x.tx.size&&sent<4096){
                GprPacket q={.dst_domain=2,.src_domain=3,.src_port=1,.dst_port=1,.token=sent+1,.opcode=GPR_OP_APM_GET_SPF_STATE};
                x.tx.size=gpr_encode(x.tx.data,ADSP_MAX,&q,NULL,0);
            }
            m.audio.request=&x;
        }else m.audio.request=NULL;
        assert(meterPoll(&m,t));
        if(m.audio.request){
            if(x.sent){sent++;x.tx.size=0;}
            if(x.rx.size){GprPacket rep;assert(!gpr_decode(x.rx.data,x.rx.size,&rep));
                assert(rep.opcode==GPR_OP_APM_SPF_STATE&&rep.token==++got);}
        }
    }
    assert(got==4096 && sent==got && got==apReplies && !x.lost && m.gl.late_opens==1);
    assert(m.r.samples==5 && pmReplies==25 && m.r.replies==25 && !m.r.timeouts && !m.r.invalid);
    puts("PASS dual GLINK peers: 4096 GPR replies, 25 battery replies, late adsp_apps OPEN, no drops");
    return 0;
}
