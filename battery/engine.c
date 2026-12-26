/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * TB322FU, ADSP already loaded by UsbHostBoot. APPS/ADSP SMEM only.
 * No SPMI, DSP reset, charger settings, QRTR services or interrupt mask changes.
 */
#include "engine.h"
#if defined(_M_ARM64)
#define fence() __asm__ volatile("dmb osh" ::: "memory")
#else
#define fence() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif
#define TOC (SMEM_BYTES-4096)
#define ADSP_PAIR 0x00020000u
#define NONE 0xffffffffu
#define OWNER 32778u
#define BAT_GET 0x30u
#define USB_GET 0x32u
enum { Capacity, Voltage, Status, Usb, Present, Fields };
static const uint32_t props[Fields]={4,7,0,0,2};

static uint32_t read32(Meter *m,uint32_t offset) { return m->bus.smem[offset>>2]; }
static void write32(Meter *m,uint32_t offset,uint32_t value) { m->bus.smem[offset>>2]=value; }
static void clear(void *data,size_t n) { for(size_t i=0;i<n;i++) ((uint8_t*)data)[i]=0; }
static uint32_t word(const uint8_t *p) {
    return p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static Slice *match(Layout *l,uint32_t id) {
    switch(id) {
        case 443: return &l->in;
        case 478: return &l->desc;
        case 479: return &l->tx;
        case 480: return &l->rx;
        default: return NULL;
    }
}
/* Only uncached APPS/ADSP descriptor and FIFO allocations are usable. Never walk
 * a partition for another processor, even if its TOC entry precedes ours. */
static unsigned locate(Meter *m,Layout *l) {
    clear(l,sizeof(*l));
    if(read32(m,TOC)!=0x434f5424u || read32(m,TOC+4)!=1) return NoTable;
    uint32_t count=read32(m,TOC+8);
    if(count>(4096-32)/48) return InvalidLayout;
    uint32_t owners=0;
    for(uint32_t i=0;i<count;i++) {
        uint32_t e=TOC+32+i*48, pair=read32(m,e+12);
        if(pair!=ADSP_PAIR && pair!=2) continue;
        uint32_t at=read32(m,e),size=read32(m,e+4);
        if(!at || !size) continue;
        if(l->start || ((at|size)&7) || at>=TOC || size<64 || size>TOC-at) return InvalidLayout;
        l->start=at; l->end=at+size; owners=pair;
    }
    if(!l->start) return NoPartition;
    uint32_t p=l->start;
    if(read32(m,p)!=0x54525024u || read32(m,p+4)!=owners || read32(m,p+8)!=l->end-p) return InvalidLayout;
    uint32_t end=read32(m,p+12),limit=read32(m,p+16);
    if(end<32 || end>limit || limit>l->end-p || (end&7)) return InvalidLayout;
    l->freeAt=p+end; l->limit=p+limit;
    fence();
    for(uint32_t pos=p+32;pos<l->freeAt;) {
        if(l->freeAt-pos<16) return InvalidLayout;
        uint32_t tag=read32(m,pos),len=read32(m,pos+4),pads=read32(m,pos+8);
        uint32_t header=16+(pads>>16), pad=pads&65535u;
        if((tag&65535u)!=0xa5a5 || pad>len || ((len|header)&7) ||
           header>l->freeAt-pos || len>l->freeAt-pos-header) return InvalidLayout;
        Slice *s=match(l,tag>>16);
        if(s) {
            if(s->offset || len==pad) return InvalidLayout;
            s->offset=pos+header; s->bytes=len-pad;
        }
        pos+=header+len;
    }
    if((l->desc.offset && l->desc.bytes<16) ||
       (l->tx.offset && (l->tx.bytes<256 || l->tx.bytes>65536 || (l->tx.bytes&7))) ||
       (l->rx.offset && (l->rx.bytes<256 || l->rx.bytes>65536 || (l->rx.bytes&7)))) return InvalidLayout;
    m->r.itemMask=(!!l->in.offset) | (!!l->desc.offset<<1) | (!!l->tx.offset<<2) | (!!l->rx.offset<<3);
    m->r.txBytes=l->tx.bytes; m->r.rxBytes=l->rx.bytes;
    return 0;
}
static uint32_t slave(Meter *m,const Layout *l) {
    uint32_t p=l->in.offset;
    if(!p || l->in.bytes<20 || read32(m,p)!=0x504d5324 || (read32(m,p+4)&255)!=1 || read32(m,p+8)!=2) return NONE;
    uint32_t counts=read32(m,p+12),n=counts>>16;
    if(n>(counts&65535) || n>16 || 20+n*20>l->in.bytes) return NONE;
    for(uint32_t i=0;i<n;i++) {
        uint32_t e=p+20+i*20;
        if(read32(m,e)==0x76616c73 && read32(m,e+4)==0x656b2d65 &&
           read32(m,e+8)==0x6c656e72 && !(read32(m,e+12)&255)) return read32(m,e+16);
    }
    return NONE;
}
/* Creation requires a live DSP, an existing DSP RX FIFO, the hardware lock,
 * no cached list (avoid duplicate items), and room for the entire operation. */
static void append(Meter *m,Layout *l,uint32_t id,uint32_t bytes) {
    uint32_t p=l->freeAt;
    write32(m,p,0xa5a5u|(id<<16)); write32(m,p+4,bytes);
    for(uint32_t i=8;i<16+bytes;i+=4) write32(m,p+i,0);
    l->freeAt+=16+bytes;
}
static unsigned provision(Meter *m,Layout *l) {
    if(!l->rx.offset || m->r.adspState==NONE || (m->r.adspState&3)!=2) return NeedFifo;
    if(!m->bus.take(m->bus.ctx)) return MutexBusy;
    Layout a;
    unsigned rc=locate(m,&a);
    if(!rc) {
        uint32_t need=(a.desc.offset?0:48)+(a.tx.offset?0:16400);
        if(a.start!=l->start || !a.rx.offset || (slave(m,&a)&3)!=2 ||
           a.limit!=a.end || need>a.limit-a.freeAt) rc=NeedFifo;
        else if(need) {
            if(!a.desc.offset) append(m,&a,478,32);
            if(!a.tx.offset) append(m,&a,479,16384);
            fence(); write32(m,a.start+12,a.freeAt-a.start); fence();
        }
    }
    m->bus.give(m->bus.ctx);
    if(rc) return rc;
    rc=locate(m,l);
    return rc?rc:(!l->desc.offset || !l->tx.offset || !l->rx.offset ? NeedFifo:0);
}
static void invalidate(Meter *m,unsigned reason) {
    m->r.valid=0; m->r.phase=reason;
    m->awaiting=m->scanning=0;
}
static void changed(void *ctx,QcomGlinkChannel *channel,int up) {
    (void)channel; Meter *m=ctx;
    m->r.up=(uint32_t)up;
    if(!up) invalidate(m,ChannelWait);
    m->next=m->now;
}
static void needKick(void *ctx) { ((Meter *)ctx)->kick=1; }
static void advance(Meter *m,int good,uint32_t val) {
    unsigned n=m->r.field;
    if(good) { m->mask|=1u<<n; m->sample[n]=val; }
    m->awaiting=0; m->r.field++;
    m->deadline=m->now+1200;
}
static void receive(void *ctx,QcomGlinkChannel *channel,const uint8_t *b,uint32_t n) {
    Meter *m=ctx; (void)channel;
    unsigned i=m->r.field;
    if(n<24 || !m->awaiting || i>=Fields || word(b)!=OWNER || word(b+4)!=1 ||
       word(b+8)!=(i==Usb?USB_GET:BAT_GET) || word(b+12)!=props[i]) { m->r.ignored++; return; }
    m->r.replies++; m->r.lastCode=word(b+20);
    advance(m,!m->r.lastCode,word(b+16));
}
static void commit(Meter *m) {
    uint32_t *s=m->sample;
    unsigned hasAc=m->mask&(1u<<Usb),hasPresent=m->mask&(1u<<Present);
    m->scanning=0;
    /* Required capacity, voltage and status are always from the same refresh.
     * Some firmware versions do not implement the optional USB or presence query. */
    if((m->mask&7)!=7 || s[Capacity]>10000 || s[Voltage]<2400000 || s[Voltage]>10000000 ||
       s[Status]<CHARGING || s[Status]>FULL || (hasAc && s[Usb]>1) ||
       (hasPresent && s[Present]!=1) || (!hasAc && (s[Status]==IDLE || s[Status]==FULL)) ||
       (s[Status]==CHARGING && hasAc && !s[Usb])) {
        m->r.invalid++;
        if(hasPresent && !s[Present]) invalidate(m,InvalidSample);
        else m->r.phase=InvalidSample;
        m->next=m->now+3000; return;
    }
    if(!m->r.valid && !++m->r.tag) m->r.tag=1;
    m->r.soc100=s[Capacity]; m->r.voltageUv=s[Voltage]; m->r.status=s[Status];
    m->r.online=hasAc?s[Usb]:(s[Status]==CHARGING);
    m->r.valid=1; m->r.samples++; m->r.phase=Fresh; m->lastGood=m->now;
    m->next=m->now+PERIOD_MS;
}
static void query(Meter *m) {
    if(!m->channel->up) { m->r.phase=m->gl.version_agreed?ChannelWait:Negotiating; return; }
    if(!m->scanning) {
        if(m->now<m->next) return;
        m->scanning=1; m->r.phase=Reading; m->r.field=m->mask=0;
        m->deadline=m->now+1200;
    }
    if(m->awaiting || m->r.field<Fields) {
        if(m->now>=m->deadline) { m->r.timeouts++; advance(m,0,0); }
        if(m->awaiting) return;
    }
    unsigned i=m->r.field;
    if(i==Fields) { commit(m); return; }
    uint32_t msg[6]={OWNER,1,i==Usb?USB_GET:BAT_GET,0,props[i],0};
    if(!qcom_glink_send(&m->gl,m->channel,msg,sizeof(msg))) {
        m->r.sent++; m->awaiting=1;
    }
}
static int cursors(Meter *m,Layout *l,uint32_t d[4]) {
    for(unsigned i=0;i<4;i++) {
        d[i]=read32(m,l->desc.offset+4*i);
        if((d[i]&7) || d[i]>=(i<2?l->tx.bytes:l->rx.bytes)) return 0;
    }
    fence();
    m->r.txTail=d[0]; m->r.txHead=d[1]; m->r.rxTail=d[2]; m->r.rxHead=d[3];
    return 1;
}
void meterSurvey(Meter *m) {
    Layout l;
    unsigned rc=locate(m,&l);
    if(rc) { m->r.phase=rc; return; }
    m->r.adspState=slave(m,&l);
    m->r.phase=Off;
    if(l.desc.offset) {
        m->r.txTail=read32(m,l.desc.offset); m->r.txHead=read32(m,l.desc.offset+4);
        m->r.rxTail=read32(m,l.desc.offset+8); m->r.rxHead=read32(m,l.desc.offset+12);
    }
}
static unsigned attach(Meter *m) {
    Layout *l=&m->layout;
    unsigned rc=locate(m,l);
    if(rc) return rc;
    m->r.adspState=slave(m,l);
    if(m->r.adspState!=NONE && (m->r.adspState&3)!=2) return WaitAdsp;
    if(!l->rx.offset) return NeedFifo;
    if(!l->desc.offset || !l->tx.offset) {
        rc=provision(m,l);
        if(rc) return rc;
    }
    uint32_t *d=m->cursors;
    if(!cursors(m,l,d)) return InvalidLayout;
    /* Stop for pending AP writes or a live owner. Never reset either FIFO. */
    if(d[0]!=d[1] || (d[2] && d[2]!=d[3])) return LinkBusy;
    if(!m->waiting) {
        m->oldHead=d[1]; m->oldTail=d[2]; m->waiting=1;
        return Discover;
    }
    if(d[1]!=m->oldHead || d[2]!=m->oldTail) return LinkBusy;
    if(m->r.adspState==NONE && d[2]==d[3]) return WaitAdsp;
    volatile uint8_t *base=(volatile uint8_t*)m->bus.smem;
    QcomGlinkFifo tx={d+1,d,base+l->tx.offset,l->tx.bytes},rx={d+3,d+2,base+l->rx.offset,l->rx.bytes};
    /* The generic initialization zeroes private shadow cursors only. */
    qcom_glink_init(&m->gl,tx,rx,needKick,m);
    d[1]=m->oldHead; d[2]=m->oldTail;
    const QcomGlinkClient client={changed,receive};
    m->channel=qcom_glink_channel(&m->gl,"PMIC_RTR_ADSP_APPS",1024,8,m->buffers,&client,m,0);
    if(!m->channel) return InvalidLayout;
    m->startAt=m->now; m->active=1;
    return 0;
}
void meterInit(Meter *m,Bus bus) {
    clear(m,sizeof(*m)); m->bus=bus; m->r.version=METER_VERSION;
    m->r.phase=Discover; m->r.adspState=m->r.ageMs=NONE;
}
unsigned meterPoll(Meter *m,uint64_t now) {
    m->now=now;
    if(m->r.phase==LinkLost || m->r.phase==LinkBusy || m->r.phase==InvalidLayout) return 0;
    if(!m->active) {
        unsigned rc=attach(m);
        if(rc) { m->r.phase=rc; return rc==Discover?500:3000; }
    }
    Layout *l=&m->layout; uint32_t d[4], *c=m->cursors;
    if(read32(m,TOC)!=0x434f5424 || read32(m,l->start)!=0x54525024 ||
       read32(m,l->start+8)!=l->end-l->start || read32(m,l->start+12)<l->freeAt-l->start ||
       read32(m,l->start+12)>l->end-l->start ||
       !cursors(m,l,d) || d[1]!=c[1] || d[2]!=c[2]) goto lost;
    if(m->r.adspState!=NONE && (slave(m,l)&3)!=2) goto lost;
    c[0]=d[0]; c[3]=d[3];
    /* Fall back to initiating OPEN if the peer has not already sent one. */
    if(m->gl.version_agreed && !m->channel->remote_open && m->channel->open_sent==2 &&
       now-m->startAt>1500) { m->channel->initiator=1; m->channel->open_sent=0; }
    if(qcom_glink_poll(&m->gl)<0) goto lost;
    query(m);
#ifdef Y700_AUDIO_MUX
    /* One owner publishes both channels' cursor updates together below. */
    adspStep(&m->audio,&m->gl);
#endif
    if(read32(m,l->desc.offset+4)!=d[1] || read32(m,l->desc.offset+8)!=d[2]) goto lost;
    fence();
    if(c[2]!=d[2]) write32(m,l->desc.offset+8,c[2]);
    if(c[1]!=d[1]) write32(m,l->desc.offset+4,c[1]);
    if(m->kick) { fence(); m->bus.ring(m->bus.ctx); m->kick=0; }
    m->r.messagesIn=m->gl.rx_messages; m->r.messagesOut=m->gl.tx_messages; m->r.agreed=m->gl.version_agreed;
    if(m->r.valid) {
        m->r.ageMs=(uint32_t)(now-m->lastGood);
        if(now-m->lastGood>=FRESH_MS) { invalidate(m,Stale); m->next=now+1000; }
    }
    return m->scanning || now-m->startAt<3000?20:500;
lost:
    invalidate(m,LinkLost); return 0;
}
