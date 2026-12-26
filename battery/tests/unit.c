/* Host-side tests. All memory is synthetic. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../engine.c"
static Meter m;
static uint32_t pool[SMEM_BYTES/4];
static unsigned held,kicks,takes,busy;
static int lock(void *c) { (void)c; takes++; assert(!held); return busy?0:(held=1); }
static void unlock(void *c) { (void)c; assert(held); held=0; }
static void send(void *c) { (void)c; assert(!held); kicks++; }
static void put(uint32_t pos,uint32_t value) { pool[pos/4]=value; }
static void reset(void) {
    memset(pool,0,sizeof(pool));
    held=kicks=takes=busy=0;
    meterInit(&m,(Bus){pool,NULL,lock,unlock,send});
}
static void setup(void) {
    reset();
    put(TOC,0x434f5424); put(TOC+4,1); put(TOC+8,1);
    put(TOC+32,4096); put(TOC+36,65536); put(TOC+44,0x20000);
    put(4096,0x54525024); put(4100,0x20000); put(4104,65536);
    put(4108,32+16+344+16+4096); put(4112,65536);
    uint32_t e=4096+32;
    put(e,443u<<16|0xa5a5); put(e+4,344); e+=16;
    put(e,0x504d5324); put(e+4,1); put(e+8,2); put(e+12,0x10010);
    memcpy((uint8_t*)pool+e+20,"slave-kernel",12); put(e+36,2);
    e+=344; put(e,480u<<16|0xa5a5); put(e+4,4096);
}
static void layoutTests(void) {
    reset(); meterPoll(&m,0); assert(m.r.phase==NoTable && !kicks && !takes);
    setup(); put(TOC+44,0x30000); meterPoll(&m,0); assert(m.r.phase==NoPartition && !takes);
    setup(); put(TOC+32,0xfffffff8); meterPoll(&m,0); assert(m.r.phase==InvalidLayout && !takes);
    setup(); put(4108,0x10008); meterPoll(&m,0); assert(m.r.phase==InvalidLayout && !takes);
    setup(); put(4128,1); meterPoll(&m,0); assert(m.r.phase==InvalidLayout && !takes);
    setup(); put(4132,0xfffffff8); meterPoll(&m,0); assert(m.r.phase==InvalidLayout && !takes);
    setup(); put(4144+36,1); meterPoll(&m,0); assert(m.r.phase==WaitAdsp && !takes);
    setup(); put(4112,0x7000); meterPoll(&m,0); assert(m.r.phase==NeedFifo && takes && !held);
    setup(); busy=1; meterPoll(&m,0); assert(m.r.phase==MutexBusy && !kicks);
    busy=0; meterPoll(&m,3000);
    assert(m.r.phase==Discover && !held && m.r.itemMask==15 && !kicks);
    uint32_t desc=m.layout.desc.offset;
    put(desc,8); meterPoll(&m,3500); assert(m.r.phase==LinkBusy && !kicks);
    setup(); meterPoll(&m,0); meterPoll(&m,500);
    assert(kicks==1 && m.r.phase==Negotiating);
    put(m.layout.desc.offset+4,16); meterPoll(&m,520);
    assert(m.r.phase==LinkLost && kicks==1 && !m.r.valid);
    setup(); meterPoll(&m,0); put(m.layout.desc.offset+12,1);
    meterPoll(&m,500); assert(m.r.phase==InvalidLayout && !kicks);
    setup(); meterPoll(&m,0); meterPoll(&m,500);
    m.r.valid=1; m.r.tag=1; m.lastGood=500;
    meterPoll(&m,500+FRESH_MS-1); assert(m.r.valid);
    meterPoll(&m,500+FRESH_MS); assert(!m.r.valid && m.r.phase==Stale);
}
static void sample(uint32_t capacity,uint32_t uv,uint32_t status,uint32_t ac,uint32_t present,uint32_t mask) {
    uint32_t a[5]={capacity,uv,status,ac,present};
    memcpy(m.sample,a,sizeof(a));m.mask=mask;commit(&m);
}
static void samples(void) {
    reset();
    for(unsigned i=0;i<=10000;i++) {
        sample(i,4050000,DISCHARGING,0,1,31);
        assert(m.r.valid && m.r.tag==1 && m.r.soc100==i && powerFlags(&m.r)==2);
    }
    sample(7400,4180000,CHARGING,1,1,31); assert(powerFlags(&m.r)==5);
    sample(9999,4200000,IDLE,1,1,31); assert(powerFlags(&m.r)==1);
    sample(10000,4210000,FULL,1,1,31); assert(powerFlags(&m.r)==1);
    sample(10001,4200000,FULL,1,1,31); assert(m.r.invalid==1 && m.r.soc100==10000);
    sample(500,4200000,CHARGING,0,1,31); assert(m.r.invalid==2);
    sample(500,0,DISCHARGING,0,1,31); assert(m.r.invalid==3);
    sample(0,4100000,DISCHARGING,0,0,31); assert(!m.r.valid);
    sample(0,4100000,DISCHARGING,0,1,30); assert(!m.r.valid);
    sample(4800,4100000,DISCHARGING,0,1,31); assert(m.r.valid && m.r.tag==2);
    uint32_t msg[6]={OWNER,1,BAT_GET,4,5321,0};
    m.r.field=0; m.awaiting=1;
    receive(&m,NULL,(uint8_t*)msg,23); msg[0]++;
    receive(&m,NULL,(uint8_t*)msg,24); msg[0]--;msg[3]=7;
    receive(&m,NULL,(uint8_t*)msg,24);
    assert(m.r.ignored==3 && m.r.field==0);
    msg[3]=4;receive(&m,NULL,(uint8_t*)msg,24);
    assert(m.r.field==1 && !m.awaiting && m.sample[0]==5321);
    changed(&m,NULL,0); assert(!m.r.valid);
}
int main(void) {
    layoutTests(); samples();
    puts("PASS: SMEM bounds/ownership, lock, link loss, expiry, 10001 SOC values, status and invalid replies");
    return 0;
}
