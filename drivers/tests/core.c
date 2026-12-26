#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../touch/contacts.h"
#include "../touch/novatek.h"
#include "../touch/hid.h"
#include "../backlight/lamp.h"
#include "../backlight/i2c.h"
static void checksum(uint8_t *f) {
    f[64]=0; for(unsigned i=0;i<64;i++) f[64]-=f[i];
}
static void pack(uint8_t *p,unsigned id,unsigned x,unsigned y,int wide) {
    p[0]=(id<<3)|1;
    if(wide) { x*=10; y*=10; p[1]=x>>8; p[2]=x; p[3]=y>>8; p[4]=y; }
    else { p[1]=x>>4; p[2]=y>>4; p[3]=((x&15)<<4)|(y&15); }
}
static void test_contacts(void) {
    Contacts cur,empty={0};
    for(int wide=0;wide<2;wide++) {
        uint8_t f[65]={0};
        for(unsigned i=0;i<10;i++) pack(f+6*i,i+1,i*200,i*300,wide);
        checksum(f); assert(decode(f,wide,0,&cur)==Y_OK && cur.mask==1023);
        Report r=make_report(&empty,&cur,65535);
        assert(r.count==10 && r.id==1 && r.scan==65535);
        for(unsigned i=0;i<10;i++) {
            assert(r.finger[i].tip && r.finger[i].id==i+1);
            assert(r.finger[i].x==200*i && r.finger[i].y==300*i);
        }
        r=make_report(&cur,&empty,0); assert(r.count==10);
        for(unsigned i=0;i<10;i++) assert(!r.finger[i].tip && r.finger[i].id==i+1 && r.finger[i].x==200*i);
        assert(!make_report(&empty,&empty,1).count);
        memset(f,0,sizeof(f)); pack(f,7,1903,3039,wide); pack(f+6,7,50,60,wide);
        pack(f+12,11,2,2,wide); pack(f+18,2,1904,2,wide); pack(f+24,3,2,3040,wide);
        f[0]++; checksum(f); assert(!decode(f,wide,1,&cur));
        assert(cur.mask==64 && cur.point[6].x==0 && cur.point[6].y==0);
        f[64]++; assert(decode(f,wide,0,&cur)==Y_BAD_FRAMES);
        memset(f,0x77,6); assert(decode(f,wide,0,&cur)==Y_RECOVERY);
    }
    /* Input reports contain 63 payload bytes, feature 2 contains one payload byte. */
    unsigned bits=0,size=0,count=0,feature=0,depth=0,top=0,stack[8][2],fingers=0;
    for(size_t i=0;i<sizeof(descriptor);) {
        unsigned tag=descriptor[i++],len=tag&3,value=0;
        if(len==3) len=4;
        for(unsigned j=0;j<len;j++) value|=descriptor[i++]<<(8*j);
        switch(tag) {
            case 0x75:size=value;break; case 0x95:count=value;break;
            case 0xa4:stack[top][0]=size;stack[top++][1]=count;break;
            case 0xb4:size=stack[--top][0];count=stack[top][1];break;
            case 0xa1:depth++;if(value==2) fingers++;break; case 0xc0:depth--;break;
            case 0x81:bits+=size*count;break; case 0xb1:feature+=size*count;break;
        }
    }
    assert(bits==8*(sizeof(Report)-1) && feature==8 && fingers==10 && !depth && !top);
    puts("PASS touch: 12/16-bit, 10 contacts, lift, flip, duplicate/invalid IDs, bounds, checksum, recovery, HID layout");
}
typedef struct { unsigned fault,words,part,bytes,reads; } Fake;
static void send_fw(void *arg,uint32_t reg,const uint8_t *p,unsigned n) {
    Fake *s=arg;
    if(reg<0x115ac0) {
        assert(s->part<4 && n && n<=1024);
        Part pt=parts[s->part]; assert(reg==pt.dst+s->bytes && p==image+pt.offset+s->bytes);
        s->bytes+=n; assert(s->bytes<=pt.length);
        if(s->bytes==pt.length) { s->part++; s->bytes=0; }
        return;
    }
    if(reg==0x1fb104) { assert(n==6 && !memcmp(p,(uint8_t[6]){0},6)); return; }
    assert(n<=4); unsigned v=0;
    for(unsigned i=0;i<n;i++) v|=(unsigned)p[i]<<(8*i);
    if(reg>=0x1fcc30 && reg<=0x1fcc48) {
        const Part *pt=&parts[(reg-0x1fcc30)/16];
        assert(v==((reg&15)==0?pt->dst:(reg&15)==4?pt->length-1:pt->crc)); s->words++;
    } else if(reg==0x1fb43e) assert(v==0x69);
    else if(reg==0x1fc825) assert(v==0x56 && s->words==6);
    else { assert(s->part==4); assert((reg==0x130960 && !v)||(reg==0x130950 && v==0xae)||(reg==0x1fb50d && v==1)); }
}
static void recv_fw(void *arg,uint32_t reg,uint8_t *p,unsigned n,int same) {
    Fake *s=arg; s->reads++; assert(s->reads<220);
    memset(p,0,n); assert((reg==0x1fb104)==same);
    switch(reg) {
        case 0x1fb104: assert(n==6); memcpy(p,"\x15\x0e\xaa\x23\x65\x03",6); if(s->fault==Y_ID) p[4]++;break;
        case 0x1fb12c: p[0]=s->fault==Y_CASCADE; break;
        case 0x1fc825: p[0]=s->fault==Y_COPY;break;
        case 0x130960: p[0]=s->fault==Y_BOOT?0:0xa1;break;
        case 0x130978: assert(n==38); p[0]=42;p[1]=s->fault==Y_INFO?0:213;p[12]=0xf1;break;
        default: assert(0);
    }
}
static int cancel_fw(void *arg) { Fake *s=arg; return s->fault==Y_CANCELLED && s->bytes>=1024; }
static void wait_us(unsigned n) { assert(n>0 && n<=500); }
static void test_boot(void) {
    unsigned cases[]={Y_OK,Y_ID,Y_CASCADE,Y_COPY,Y_BOOT,Y_INFO,Y_CANCELLED};
    for(unsigned i=0;i<sizeof(cases)/sizeof(*cases);i++) {
        Fake s={.fault=cases[i]}; Diagnostics d={0}; Transport t={&s,send_fw,recv_fw,wait_us,cancel_fw};
        assert(boot_touch(&t,&d)==cases[i]);
        if(cases[i]==Y_OK) assert(d.bytesSent==218860 && d.wide && d.firmware==42);
        if(cases[i]==Y_ID || cases[i]==Y_CASCADE) assert(!s.words && !d.bytesSent);
        if(cases[i]==Y_CANCELLED) assert(d.bytesSent==1024);
    }
    puts("PASS Novatek: trim, cascade, CRC registers, 4 SRAM partitions, timeouts, FW info, cancellation");
}
typedef struct { uint8_t reg[18]; unsigned writes,failed; } MockLamp;
static int fake_read(void *arg,uint8_t reg,uint8_t *v) {
    MockLamp *s=arg; *v=s->reg[reg]; return s->failed!=3;
}
static int fake_write(void *arg,uint8_t reg,uint8_t v) {
    MockLamp *s=arg; assert(reg==4 || reg==5); s->writes++;
    if(s->failed==2 && s->writes>=2) return 0;
    s->reg[reg]=(s->failed==1 && s->writes==2)?v^1:v; return 1;
}
static int bus_sense(void *arg,unsigned pin) { return ((int*)arg)[pin]; }
static void bus_drive(void *arg,unsigned pin,int level) { (void)arg; assert(pin<=1 && (level==0 || level==1)); }
static void test_light(void) {
    MockLamp s={.reg={[4]=0xa5,[5]=0xab,[17]=7}}; Diagnostics d={0}; Lamp a={&s,fake_read,fake_write};
    assert(!apply_level(&a,&d,0,0) && d.level==0x5ab && !s.writes);
    assert(apply_level(&a,&d,1,9)==Y_RANGE && apply_level(&a,&d,1,4096)==Y_RANGE);
    s.reg[17]=8; assert(apply_level(&a,&d,1,42)==Y_ID && !s.writes); s.reg[17]=7;
    for(unsigned level=10;level<=4095;level++) {
        assert(!apply_level(&a,&d,1,level));
        assert(s.reg[4]==(0xa0|(level>>8)) && s.reg[5]==(level&255));
    }
    s.writes=0; s.failed=1; assert(apply_level(&a,&d,1,101)==Y_ROLLBACK && s.writes==4 && d.level==4095);
    s.writes=0; s.failed=2; assert(apply_level(&a,&d,1,101)==Y_UNCERTAIN && d.level==UINT32_MAX);
    s.failed=3; assert(apply_level(&a,&d,0,0)==Y_I2C);
    s=(MockLamp){.reg={[17]=7}}; assert(apply_level(&a,&d,1,42)==Y_DARK && !s.writes);
    int lines[]={1,0}; Wire bus={lines,bus_drive,bus_sense,wait_us}; uint8_t v=0;
    assert(!read_reg(&bus,0x11,&v)); lines[1]=1; assert(!write_reg(&bus,4,1)); assert(!write_reg(&bus,0x11,1));
    puts("PASS AW99706A: ID, 4086 levels, reserved bits, rollback, uncertain state, dark, I2C timeout/NACK");
}
int main(void) { test_contacts(); test_boot(); test_light(); return 0; }
