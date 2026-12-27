/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Run the actual driver on read-only simulated pin pages and a fake QPC.
 * Nonthreaded harness covers early unload and completion before unload.
 */
#include <stdlib.h>
#include <sys/mman.h>
#include "Y700PanelPulse.c"
static const LONGLONG pa[NPINS]={0xf162000,0xf1a1000,0xf148000,0xf149000,0xf158000};
static char bios,svc,key,thr;
static Timer timer;
static struct {
    int session,start,armed,wrong,malformed,wrongIrql,failOpen,openCalls,failDelete,failAllocate,failThread;
    int failTimer,failMap,badRead,failStore,expired,failWait,wrongClock,manual,early,glitch,inject,skip;
    unsigned opens,maps,reads,unmaps,allocated,waits,nchunks,bytes,done,ready,started,exited,joined;
    int result;
    ULONG *page[5];
    LONGLONG ticket,qpc,step;
    KSTART_ROUTINE *entry;
    PVOID arg;
    _Alignas(8) UCHAR report[2200000];
} t;

static int eq(PCWSTR a,PCWSTR b){while(*a && *a==*b){++a;++b;}return *a==*b;}
static NTSTATUS ZwOpenKey(PHANDLE out,ACCESS_MASK rights,OBJECT_ATTRIBUTES *o)
{
    if(++t.openCalls==t.failOpen)return STATUS_ACCESS_DENIED;
    if(!o->parent && eq(o->name,L"TestService")){assert(rights==9);*out=&svc;}
    else if(!o->parent){
        assert(eq(o->name,L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System\\BIOS")&&rights==1);
        *out=&bios;
    }else{
        assert(o->parent==&svc && rights==3);
        if(eq(o->name,L"Wake")){if(t.session==1)return STATUS_OBJECT_NAME_NOT_FOUND;}
        else assert(eq(o->name,L"SelfTest") && t.session==1);
        *out=&key;
    }
    ++t.opens;return 0;
}
static void ZwClose(HANDLE h)
{
    assert(h && t.opens>0);
    if(h==&thr)assert(t.joined);
    --t.opens;
}
static NTSTATUS ZwQueryValueKey(HANDLE h,PUNICODE_STRING name,int type,PVOID b,ULONG size,ULONG *got)
{
    KEY_VALUE_PARTIAL_INFORMATION *v=b;
    static const WCHAR model[]=L"Lenovo Legion Y700 Gen 4";
    assert(size>=sizeof(model)+12 && type==2);
    if(h==&bios){
        assert(eq(name->Buffer,L"SystemProductName"));
        v->DataLength=sizeof(model);v->Type=REG_SZ;memcpy(v->Data,model,sizeof(model));
        if(t.wrong)v->Data[0]^=1;
    }else if(h==&svc){
        assert(eq(name->Buffer,L"Start"));v->Type=REG_DWORD;v->DataLength=4;memcpy(v->Data,&t.start,4);
    }else{
        assert(h==&key && eq(name->Buffer,L"Arm"));
        if(!t.armed)return STATUS_ACCESS_DENIED;
        v->Type=t.malformed?REG_DWORD:REG_QWORD;v->DataLength=8;memcpy(v->Data,&t.ticket,8);
    }
    *got=v->DataLength+12;return 0;
}
static NTSTATUS ZwDeleteValueKey(HANDLE h,PUNICODE_STRING n)
{
    assert(h==&key && t.armed && eq(n->Buffer,L"Arm"));
    if(t.failDelete)return STATUS_ACCESS_DENIED;
    t.armed=0;return 0;
}
static NTSTATUS ZwSetValueKey(HANDLE h,PUNICODE_STRING n,int zero,int ty,PVOID b,ULONG len)
{
    assert(h==&key && !zero && !t.armed);
    if(eq(n->Buffer,L"Ready")){
        assert(ty==REG_QWORD && len==8 && *(LONGLONG*)b==t.ticket && t.reads==10);
        if(t.failStore==1)return STATUS_ACCESS_DENIED;
        ++t.ready;
    }else{
        assert(t.maps==t.unmaps && !timer.set);
        if(eq(n->Buffer,L"Length")){
            assert(len==4 && ty==REG_DWORD && *(ULONG*)b==t.bytes);
            if(t.failStore==3)return STATUS_ACCESS_DENIED;
        }else if(eq(n->Buffer,L"Done")){
            assert(!t.allocated && ty==REG_DWORD && len==4);
            ++t.done;t.result=*(int*)b;
        }else{
            assert(ty==REG_BINARY && len<=REPORT_CHUNK && len && t.bytes+len<=sizeof(t.report));
            WCHAR expected[]=L"Data00";
            expected[4]+=t.nchunks/10;expected[5]+=t.nchunks%10;
            assert(eq(n->Buffer,expected));
            if(t.failStore==2)return STATUS_ACCESS_DENIED;
            memcpy(t.report+t.bytes,b,len);t.bytes+=len;++t.nchunks;
        }
    }
    return 0;
}
static int KeGetCurrentIrql(void){return t.wrongIrql;}
static void KeQuerySystemTimePrecise(LARGE_INTEGER *v)
{
    v->QuadPart=500000000LL+(t.expired && t.maps?AGE_100NS+1:0);
}
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *hz)
{
    if(hz)hz->QuadPart=t.wrongClock?10:OBS_HZ;
    return (LARGE_INTEGER){t.qpc};
}
static void *MmMapIoSpaceEx(PHYSICAL_ADDRESS a,size_t n,ULONG prot)
{
    unsigned i=t.maps;
    assert(i<5 && a.QuadPart==pa[i] && n==8 && prot==0x202 && !t.armed && t.started && !t.reads);
    if(i==(unsigned)t.failMap)return NULL;
    ULONG *p=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(p!=MAP_FAILED);
    p[0]=i?0x3c3:0x3c0;p[1]=3;
    assert(mprotect(p,4096,PROT_READ)==0);
    t.page[i]=p;++t.maps;
    return p;
}
static void MmUnmapIoSpace(PVOID p,size_t n)
{
    assert(t.unmaps<t.maps && t.page[t.unmaps]==p && n==8);
    ++t.unmaps;assert(!munmap(p,4096));
}
static ULONG READ_REGISTER_ULONG(volatile ULONG *r)
{
    unsigned i=t.reads++;
    assert(r==t.page[(i/2)%5]+i%2 && !t.unmaps);
    t.qpc+=10;
    if(i==(unsigned)t.badRead)return 0xffffffffu;
    if(i%10==1){
        if(t.glitch)return (t.waits%2)?0:3;
        if(t.inject && ((t.waits>=20 && t.waits<31)||(t.waits>=32 && t.waits<35)))return 0;
    }
    return *r;
}
static PVOID ExAllocatePool2(ULONG flags, ULONG size, ULONG tag)
{
    assert(flags==POOL_FLAG_NON_PAGED && size<=sizeof(t.report) && tag==TAG && !t.armed);
    if(t.failAllocate)return NULL;
    ++t.allocated;return calloc(1,size);
}
static void ExFreePoolWithTag(PVOID p,ULONG tag){assert(t.allocated==1 && tag==TAG);--t.allocated;free(p);}
static PEX_TIMER ExAllocateTimer(PVOID cb,PVOID c,ULONG mode)
{
    assert(!cb && !c && mode==EX_TIMER_HIGH_RESOLUTION);return t.failTimer?NULL:&timer;
}
static int ExSetTimer(PEX_TIMER p,LONGLONG due,LONGLONG period,PVOID arg)
{
    assert(p==&timer && !arg && due==-10000 && period==10000 && !timer.set);
    timer.set=1;return 0;
}
static int ExDeleteTimer(PEX_TIMER p,int cancel,int wait,PVOID arg)
{
    assert(p==&timer && cancel && wait && !arg);timer.set=0;return 1;
}
static NTSTATUS KeWaitForMultipleObjects(ULONG count,PVOID *list,int how,int why,int mode,int alert,LARGE_INTEGER *to,PVOID wb)
{
    assert(count==2 && list[0]==&ctx.halt && list[1]==&timer && timer.set && how==WaitAny);
    assert(why==Executive && mode==KernelMode && !alert && to->QuadPart==-20000000LL && !wb);
    if(ctx.halt.signaled || (t.manual && t.waits==180))return STATUS_WAIT_0;
    if(t.failWait)return STATUS_TIMEOUT;
    ++t.waits;t.qpc+=t.step-100;
    if(t.skip && t.waits==10)t.qpc+=OBS_HZ;
    return STATUS_WAIT_0+1;
}
static void KeSetEvent(KEVENT *event,int inc,int wait){assert(!inc && !wait);event->signaled=1;}
static void KeInitializeEvent(KEVENT *e,int typ,int init){assert(typ==NotificationEvent && !init);e->signaled=0;}
static NTSTATUS PsCreateSystemThread(PHANDLE h,ULONG access,OBJECT_ATTRIBUTES *attr,PVOID parent,PVOID id,KSTART_ROUTINE *entry,PVOID arg)
{
    assert(access==SYNCHRONIZE && !attr->parent && !parent && !id);
    if(t.failThread)return STATUS_ACCESS_DENIED;
    t.entry=entry;t.arg=arg;*h=&thr;++t.opens;t.started=1;
    return 0;
}
static void PsTerminateSystemThread(NTSTATUS status){assert(!status);++t.exited;}
static NTSTATUS ZwWaitForSingleObject(HANDLE h,int alert,PVOID timeout)
{
    assert(h==&thr && !alert && !timeout);
    if(!t.exited)t.entry(t.arg);
    assert(t.exited==1);t.joined=1;return 0;
}
static void reset(void)
{
    memset(&t,0,sizeof(t));memset(&ctx,0,sizeof(ctx));worker=NULL;
    t.session=1;t.armed=1;t.start=3;t.ticket=500000000;t.failMap=-1;t.badRead=-1;
    t.qpc=100000000000LL;t.step=19200;
}
static int invoke(void)
{
    DRIVER_OBJECT d={0};UNICODE_STRING name={L"TestService"};
    int ok=DriverEntry(&d,&name)==0;
    if(ok){
        assert(d.DriverUnload && t.started);
        if(!t.early)t.entry(t.arg);
        d.DriverUnload(&d);
        assert(t.joined && t.done==1 && !worker);
        ok=t.result==0;
    }else assert(!d.DriverUnload && !t.maps);
    assert(t.opens==0 && !t.allocated && t.maps==t.unmaps && !timer.set);
    return ok;
}
static int rejected;
static void reject(void){assert(!invoke());++rejected;}
static void save(const char *name)
{
    FILE *f=fopen(name,"wb");assert(f && fwrite(t.report,1,t.bytes,f)==t.bytes);assert(!fclose(f));
}
int main(int argc,char **argv)
{
    assert(argc==3 && sizeof(WCHAR)==2);
    reset();t.wrong=1;reject();
    reset();t.wrongIrql=1;reject();
    reset();t.ticket++;reject();
    reset();t.ticket=0;reject();
    reset();t.ticket-=AGE_100NS+1;reject();
    reset();t.malformed=1;reject();
    reset();t.armed=0;reject();
    reset();t.failThread=1;reject();
    reset();t.failAllocate=1;reject();
    reset();t.expired=1;reject();assert(!t.reads);
    reset();t.wrongClock=1;reject();
    reset();t.failDelete=1;reject();
    reset();t.failTimer=1;reject();
    reset();t.failWait=1;reject();
    reset();t.glitch=1;reject();
    reset();t.step=0;reject();
    for(int i=0;i<5;++i)if(i!=3){reset();t.start=i;reject();}
    for(int i=1;i<=4;++i){reset();t.failOpen=i;reject();}
    for(int i=0;i<5;++i){reset();t.failMap=i;reject();assert(!t.reads);}
    for(int i=0;i<30;++i){reset();t.badRead=i;reject();assert(t.reads==(unsigned)i+1);}
    for(int i=1;i<=3;++i){reset();t.failStore=i;reject();}
    PulseLog *p=(PulseLog*)t.report;
    reset();assert(invoke() && p->h.count==2000 && p->h.changes==1 && p->h.reason==END_TIME);
    reset();t.session=2;t.inject=1;t.manual=1;assert(invoke());
    assert(p->h.count==181 && p->h.changes==5 && p->h.reason==END_STOP);
    assert(p->edges[1].index==20 && p->edges[2].index==31 && p->edges[3].index==32 && p->edges[4].index==35);
    save(argv[1]);
    reset();t.skip=1;assert(invoke());assert(p->times[10].delta==19219200);save(argv[2]);
    reset();t.early=1;assert(invoke() && p->h.reason==END_STOP && p->h.count==1);
    reset();t.session=2;assert(invoke() && p->h.count==240000 && p->h.reason==END_TIME && t.nchunks>50);
    reset();t.step=500;assert(invoke() && p->h.reason==END_LIMIT && p->h.count==TEST_SAMPLES);
    printf("PASS %d rejected cases, 11/1/3 ms pulse, gap, manual stop, 240 s expiry, bounded log, joined unload\n",rejected);
    return 0;
}
