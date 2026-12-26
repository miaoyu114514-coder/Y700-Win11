// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "auxos/plan.h"
#include "Sm8750Gpr.h"
#include "exchange.h"
static void check(int fail,int timeout){
    ArSpeakerPlan plan;ar_speaker_defaults(&plan);
    ArStep list[AUX_STEPS];assert(!auxSteps(list));
    ArSeq q;ar_seq_init(&q,list,AUX_STEPS,1,2,0x2800,&plan);
    int stopped=0;
    for(int k=0;k<48;k++){
        DspMessage m={0};
        m.size=ar_seq_next(&q,m.data,sizeof(m.data));
        if(q.state==ArSeqUp){
            assert(fail<0 && !q.handle && !stopped);
            stopped=1;ar_seq_stop(&q);continue;
        }
        if(q.state==ArSeqDown || q.state==ArSeqFailed)break;
        GprPacket cmd;assert(m.size>0 && m.size<=512 && !gpr_decode(m.data,m.size,&cmd));
        assert(cmd.opcode==AR_OP_GRAPH_OPEN||cmd.opcode==AR_OP_GRAPH_CLOSE||
            cmd.opcode==AR_OP_GRAPH_PREPARE||cmd.opcode==AR_OP_GRAPH_START||
            cmd.opcode==AR_OP_GRAPH_STOP||cmd.opcode==AR_OP_SET_CFG||
            cmd.opcode==AR_OP_PRM_REQUEST||cmd.opcode==AR_OP_PRM_RELEASE);
        int error=!q.pending_undo && (int)q.done==fail;
        if(error&&timeout){ar_seq_timeout(&q);continue;}
        GprPacket resp={.src_domain=2,.dst_domain=3,.src_port=cmd.dst_port,.dst_port=cmd.src_port,
            .token=cmd.token,.opcode=GPR_OP_BASIC_RESULT};
        uint32_t d[]={cmd.opcode,error?1u:0u};unsigned n=8;
        if(q.pending_answer==ArPrmDone&&!error){
            resp.opcode=q.pending_undo?AR_OP_PRM_RELEASE_DONE:AR_OP_PRM_REQUEST_DONE;
            d[0]=0;n=4;
        }
        m.size=gpr_encode(m.data,sizeof(m.data),&resp,d,n);
        assert(ar_seq_receive(&q,m.data,m.size)!=ArSeqIgnored);
    }
    assert(!q.handle && !q.locals && !q.undo_errors);
    if(fail<0)assert(q.state==ArSeqDown && stopped && q.answers==18);
    else assert(q.state==ArSeqFailed&&q.failed_step==fail);
}
int main(void){
    check(-1,0);
    for(int i=0;i<AUX_STEPS;i++){check(i,0);check(i,1);}
    puts("PASS AuxOS control graph: 13 setup + 5 teardown replies, 26 failure paths, no DSP memory commands, no unmute");
}
