// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compile actual map and unmap code against an instrumented VCM provider.
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <wchar.h>
#include "auxos/period.h"
typedef int NTSTATUS;
typedef uint32_t ULONG;
typedef uint64_t ULONG64;
typedef uint8_t BOOLEAN;
typedef void *PVOID,*WDFIOTARGET;
typedef size_t SIZE_T;
typedef struct {unsigned bytes;} *PMDL;
typedef union {uint64_t QuadPart;} PHYSICAL_ADDRESS;
typedef struct {uint16_t Size,Version;void *Context;void (*ref)(void*),(*InterfaceDereference)(void*);} INTERFACE;
typedef struct {uint32_t a;uint16_t b,c;uint8_t d[8];} GUID;
#define CHECK(x) do{int rc_=(x);if(rc_)return rc_;}while(0)
enum {TRUE=1,FALSE=0,STATUS_SUCCESS=0,STATUS_IO_DEVICE_ERROR=-1,STATUS_INSUFFICIENT_RESOURCES=-2,
      STATUS_DEVICE_BUSY=-3,STATUS_INVALID_ADDRESS=-4,STATUS_DEVICE_HARDWARE_ERROR=-5,
      MmWriteCombined=2,MM_ALLOCATE_FULLY_REQUIRED=4,MM_ALLOCATE_PREFER_CONTIGUOUS=16,
      KernelMode=0,NormalPagePriority=16,MdlMappingNoExecute=64};
static struct {unsigned bytes;} buffer;
static ULONG64 samples[SPEAKER_BYTES/8];
static int mapped,backed,vote,active,reserved,associated,created,pages,fail;
static void step(unsigned x){(void)x;}
static void record(const wchar_t *k,unsigned v){(void)k;(void)v;}
static PMDL MmAllocatePagesForMdlEx(PHYSICAL_ADDRESS l,PHYSICAL_ADDRESS h,PHYSICAL_ADDRESS skip,
                                    unsigned n,int cache,int flags){
    assert(l.QuadPart==0x80000000&&h.QuadPart==0xffffffff&&!skip.QuadPart&&n==65536&&cache==2&&flags==20);
    if(fail==1)return NULL;
    assert(!pages);pages=1;buffer.bytes=n;return (PMDL)&buffer;
}
#define MmGetMdlByteCount(m) ((m)->bytes)
#define MmGetMdlByteOffset(m) 0
#define KeMemoryBarrier() ((void)0)
static void *MmMapLockedPagesSpecifyCache(PMDL m,int mode,int cache,void *va,int bug,int flags){
    assert(m&&pages&&!mode&&cache==2&&!va&&!bug&&flags==80);
    if(fail==2)return NULL;
    mapped=1;return samples;
}
static void MmUnmapLockedPages(void *s,PMDL m){assert(m&&mapped&&!backed&&!active&&s==samples);mapped=0;}
static void MmFreePagesFromMdl(PMDL m){assert(m&&!mapped&&!backed&&pages);pages=0;}
#define ExFreePool(m) ((void)(m))
#define WdfIoTargetClose(x) ((void)(x))
#define WdfObjectDelete(x) ((void)(x))
#include "vcm_under_test.inc"
static void *create(ULONG64 lo,ULONG64 n,ULONG f){
    assert(lo==0x1000000&&n==lo&&!f&&!created);
    if(fail==3)return NULL;
    created=1;return &created;
}
static void *assoc(void *v,void *b,ULONG f){
    assert(v==&created&&created&&b==&buffer&&!f&&!associated);
    if(fail==4)return NULL;
    associated=1;return &associated;
}
static int power(void *ctx,BOOLEAN on,ULONG id){
    assert(ctx==&buffer&&id==7&&vote!=on);
    vote=on;return 0;
}
static int activate(void *a){assert(vote&&a==&associated&&associated&&!active);active=1;return fail==5;}
static void *reserve(void *v,SIZE_T n,ULONG x,ULONG y){
    assert(v==&created&&active&&n==65536&&x==2&&y==0x1e1);
    if(fail==6)return NULL;
    reserved=1;return &reserved;
}
static int back(void *r,PMDL m){
    assert(r==&reserved&&reserved&&m&&mapped&&vote&&!backed&&active);
    for(unsigned i=0;i<sizeof(samples)/8;i++)assert(!samples[i]);
    backed=1;return fail==7;
}
static ULONG64 address(void *r){assert(r==&reserved&&backed&&!vote);return fail==8?1:0x1000000;}
static int unback(void *r){
    assert(r==&reserved&&backed&&active&&vote&&pages);
    if(fail==9)return -1;
    backed=0;return 0;
}
static int unreserve(void *r){assert(r==&reserved&&reserved&&!backed);reserved=0;return fail==10;}
static int deactivate(void *a){assert(vote&&a==&associated&&active&&!reserved);active=0;return fail==11;}
static int disassociate(void *a){assert(!vote&&a==&associated&&!active&&associated);associated=0;return fail==12;}
static int destroy(void *v){assert(v==&created&&created&&!associated);created=0;return fail==13;}
int main(void){
    (void)appsSmmu;(void)smmuApi;
    for(fail=0;fail<=13;fail++){
        mapped=backed=vote=active=reserved=associated=created=pages=0;
        AuxDma m={.api={.h={.Context=&buffer},.power=power,.create=create,.associate=assoc,
            .activate=activate,.reserve=reserve,.back=back,.address=address,.unback=unback,
            .unreserve=unreserve,.deactivate=deactivate,.disassociate=disassociate,.destroy=destroy}};
        m.banks.entry[0].bank=&buffer;
        samples[1]=777;
        int rc=vcmMap(&m);
        assert(!!rc==(fail>=1&&fail<=8));
        int held=vcmClose(&m);
        assert(!vote&&!!held==(fail==5||fail==7||fail>=9));
        if(held)assert(pages&&mapped);
        else assert(!backed&&!mapped&&!pages&&!created&&!reserved&&!active);
    }
    int16_t input[PERIOD_FRAMES*2],out[PERIOD_FRAMES*4];
    for(unsigned i=0;i<PERIOD_FRAMES;i++){input[i*2]=32767;input[i*2+1]=-32768;}
    for(unsigned stage=5;stage<=7;stage++){
        uint32_t peak[2]={0};
        auxPeriod(out,input,450,stage,32768,peak);
        for(unsigned i=0;i<PERIOD_FRAMES*4;i++)
            assert(out[i]==(i>=1800?0:(i&1)?(stage==7?-1280:0):(stage==6?1280:0)));
        assert(peak[0]==(stage==6?1280:0)&&peak[1]==(stage==7?1280:0));
        auxPeriod(out,NULL,0,stage,32768,peak);
        for(unsigned i=0;i<PERIOD_FRAMES*4;i++)assert(!out[i]);
    }
    int32_t gain[2]={0,32768};uint32_t levels[2]={0};StereoStats stats={0};
    stereoPeriod(out,input,480,gain,&stats,levels);
    assert(!levels[0]&&levels[1]==4096&&out[1919]==-4096);
    gain[0]=32768;gain[1]=0;levels[1]=0;
    stereoPeriod(out,input,480,gain,&stats,levels);
    assert(levels[0]==4095&&!levels[1]&&!stats.leaks);
    gain[0]=0;
    stereoPeriod(out,input,480,gain,&stats,levels);
    assert(stats.mutedSignal==1&&!stats.leaks);
    for(unsigned i=0;i<1920;i++)assert(!out[i]);
    puts("PASS AuxOS native VCM map/close, 13 failure points, zero fill, isolated L/R, peak cap and EOS");
}
