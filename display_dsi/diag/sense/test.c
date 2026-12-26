/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Exercise the real entry point with three mock registry keys and read-only mmap.
 */
#include "Y700PanelSense.c"
static const LONGLONG expectedPa[] = {0xf162000,0xf1a1000,0xf148000,0xf149000,0xf158000};
static const ULONG expectedPins[] = {98,161,72,73,88};
static const WCHAR board[] = L"Lenovo Legion Y700 Gen 4";
static char svc, shot, bios;
static struct {
    int irql, start, wrong, malformed, armed, invalid, open, deleted, result;
    int failMap, failOpen, calls, invalidRead, failDelay, failExport;
    unsigned maps, releases, reads, delays;
    LONGLONG ticket, now, qpc;
    ULONG *page[5];
    SenseReport report;
} state;

static int same(PCWSTR a, PCWSTR b)
{
    while (*a && *a == *b) {++a; ++b;}
    return *a == *b;
}
static NTSTATUS ZwOpenKey(PHANDLE dest, ACCESS_MASK rights, OBJECT_ATTRIBUTES *o)
{
    if (++state.calls == state.failOpen) return STATUS_ACCESS_DENIED;
    if (o->parent == &svc) {
        assert(same(o->name,L"OneShot") && rights == 3);
        *dest=&shot;
    } else if (same(o->name,L"TestService")) {
        assert(!o->parent && rights==9);
        *dest=&svc;
    } else {
        assert(!o->parent && same(o->name,L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System\\BIOS") && rights==1);
        *dest=&bios;
    }
    ++state.open;
    return 0;
}
static void ZwClose(HANDLE key)
{
    assert(key && state.open>0);
    --state.open;
}
static NTSTATUS ZwQueryValueKey(HANDLE k, PUNICODE_STRING n, int cl, PVOID buf, ULONG size, ULONG *got)
{
    PKEY_VALUE_PARTIAL_INFORMATION v=buf;
    assert(size>=sizeof(board)+12 && cl==2);
    if (k==&bios) {
        assert(same(n->Buffer,L"SystemProductName"));
        v->Type=REG_SZ;v->DataLength=sizeof(board);
        memcpy(v->Data,board,sizeof(board));
        if (state.wrong) v->Data[0]^=1;
    } else if (k==&svc) {
        assert(same(n->Buffer,L"Start"));
        v->Type=REG_DWORD;v->DataLength=4;
        memcpy(v->Data,&state.start,4);
    } else {
        assert(k==&shot && same(n->Buffer,L"Arm"));
        if (!state.armed) return STATUS_ACCESS_DENIED;
        v->Type=state.malformed?REG_DWORD:REG_QWORD;v->DataLength=8;
        memcpy(v->Data,&state.ticket,8);
    }
    *got=12+v->DataLength;
    return 0;
}
static NTSTATUS ZwDeleteValueKey(HANDLE k,PUNICODE_STRING n)
{
    assert(k==&shot && same(n->Buffer,L"Arm") && state.armed);
    if (state.invalid) return STATUS_ACCESS_DENIED;
    ++state.deleted; state.armed=0; return 0;
}
static NTSTATUS ZwSetValueKey(HANDLE k,PUNICODE_STRING n,int ttl,int type,PVOID data,ULONG len)
{
    assert(k==&shot && same(n->Buffer,L"Report") && !ttl && type==3 && len==216);
    assert(state.maps==5 && state.releases==5 && state.reads==30 && !state.armed);
    if (state.failExport) return STATUS_ACCESS_DENIED;
    memcpy(&state.report,data,len);
    ++state.result; return 0;
}
static int KeGetCurrentIrql(void) {return state.irql;}
static void KeQuerySystemTimePrecise(LARGE_INTEGER *v) {v->QuadPart=state.now;}
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *hz)
{
    if(hz) hz->QuadPart=19200000;
    return (LARGE_INTEGER){++state.qpc};
}
static NTSTATUS KeDelayExecutionThread(int mode,int alert,LARGE_INTEGER *span)
{
    assert(!mode && !alert && span->QuadPart==-100000);
    if (++state.delays==(unsigned)state.failDelay) return STATUS_DEVICE_NOT_READY;
    state.now-=span->QuadPart;
    return 0;
}
static void *MmMapIoSpaceEx(PHYSICAL_ADDRESS pa,size_t bytes,ULONG prot)
{
    unsigned i=state.maps;
    assert(state.deleted==1 && !state.armed && !state.reads && bytes==8 && prot==0x202);
    assert(i<5 && pa.QuadPart==expectedPa[i]);
    if(i==(unsigned)state.failMap) return NULL;
    ULONG *p=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(p!=MAP_FAILED);
    p[0]=0x200+i; p[1]=3;
    assert(!mprotect(p,4096,PROT_READ));
    state.page[i]=p; ++state.maps;
    return p;
}
static ULONG READ_REGISTER_ULONG(volatile ULONG *reg)
{
    unsigned order=state.reads++;
    assert(order<30 && reg==state.page[(order/2)%5]+order%2);
    return order==(unsigned)state.invalidRead?0xffffffffu:*reg;
}
static void MmUnmapIoSpace(PVOID base,size_t bytes)
{
    assert(bytes==8 && state.releases<state.maps && state.page[state.releases]==base);
    ++state.releases;
    assert(!munmap(base,4096));
}
static void init(void)
{
    memset(&state,0,sizeof(state));state.armed=1;state.ticket=500000000;
    state.now=state.ticket;state.start=3;state.failMap=-1;state.invalidRead=-1;
}
static int invoke(void)
{
    DRIVER_OBJECT drv={0}; UNICODE_STRING path={L"TestService"};
    int ok=DriverEntry(&drv,&path)==0;
    assert((drv.DriverUnload!=NULL)==ok);
    if(ok)drv.DriverUnload(&drv);
    assert(!state.open && state.maps==state.releases);
    return ok;
}
static unsigned cases;
static void reject(void) {assert(!invoke() && !state.result);++cases;}
int main(void)
{
    assert(sizeof(WCHAR)==2);
    init();state.irql=1;reject();
    init();state.wrong=1;reject();
    init();state.armed=0;reject();
    init();state.malformed=1;reject();
    init();state.invalid=1;reject();
    init();state.ticket=0;reject();
    init();state.ticket++;reject();
    init();state.now+=150000001;reject();
    for(int i=0;i<=4;++i) if(i!=3){init();state.start=i;reject();}
    for(int i=1;i<=3;++i){init();state.failOpen=i;reject();}
    for(int i=0;i<5;++i){init();state.failMap=i;reject();assert(!state.reads);}
    for(int i=0;i<30;++i){init();state.invalidRead=i;reject();assert(state.reads==(unsigned)i+1);}
    for(int i=1;i<3;++i){init();state.failDelay=i;reject();}
    init();state.now+=149950000;reject();assert(state.reads==10);
    init();state.failExport=1;reject();
    init();assert(invoke() && state.result==1 && state.report.count==3 && state.delays==2);
    for(unsigned j=0;j<3;++j)for(unsigned i=0;i<5;++i){
        assert(state.report.pin[i]==expectedPins[i]);
        assert(state.report.frame[j].pins[i].cfg==0x200+i && state.report.frame[j].pins[i].inOut==3);
    }
    assert(!invoke() && state.reads==30 && state.result==1);
    printf("PASS %u negative cases, valid capture, replay rejected, all mappings released\n",cases);
    return 0;
}
