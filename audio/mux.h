/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include "exchange.h"
#include "../battery/vendor/QcomGlink.h"
typedef struct {
    QcomGlinkChannel *channel;
    uint8_t storage[ADSP_QUEUE*ADSP_MAX];
    DspMessage messages[ADSP_QUEUE];
    uint32_t head,tail,lost;
    DspExchange *request;
} AdspMux;
static void adspState(void *ctx,QcomGlinkChannel *ch,int up){
    (void)ch;AdspMux *a=ctx;
    if(!up){a->lost++;a->tail=a->head;}
}
static void adspReceive(void *ctx,QcomGlinkChannel *ch,const uint8_t *p,uint32_t n){
    (void)ch;AdspMux *a=ctx;
    if(n<24||n>ADSP_MAX||a->head-a->tail>=ADSP_QUEUE){a->lost++;return;}
    DspMessage *m=&a->messages[a->head++%ADSP_QUEUE];
    m->size=n;for(unsigned i=0;i<n;i++)m->data[i]=p[i];
}
static inline void adspStep(AdspMux *a,QcomGlink *g){
    DspExchange *x=a->request;
    if(!x)return;
    if(!a->channel && g->version_agreed){
        const QcomGlinkClient client={adspState,adspReceive};
        a->channel=qcom_glink_channel(g,"adsp_apps",ADSP_MAX,ADSP_QUEUE,a->storage,&client,a,1);
    }
    x->up=a->channel && a->channel->up;
    if(x->up && x->tx.size && x->tx.size<=ADSP_MAX)
        x->sent=qcom_glink_send(g,a->channel,x->tx.data,x->tx.size)==QcomGlinkOk;
    if(a->head!=a->tail)x->rx=a->messages[a->tail++%ADSP_QUEUE];
    x->pending=a->head-a->tail;
    x->lost=a->lost;
}
