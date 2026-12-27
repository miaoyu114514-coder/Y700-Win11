/* Lenovo Legion Y700 Gen 4, .401 only. No driver entry point, worker,
 * callback, dispatch table, IOCTL or arbitrary hardware interface.
 * All added code is statically linked in a separately signed test copy.
 * The stock command functions retain their arguments, return value and order. */
#include <ntddk.h>
#include "Epoch.h"

extern ULONG Send401(ULONG id,ULONG mode,ULONGLONG flags,const UCHAR *cfg);
extern const UCHAR Config401[];
extern const UCHAR * const Links401[];

#define LOG(...) ((void)DbgPrintEx(DPFLTR_IHVDRIVER_ID,DPFLTR_ERROR_LEVEL,"[Y700R5] " __VA_ARGS__))
#define U32(p,n) (*(const ULONG *)((p)+(n)))
#define PTR(p,n) (*(const ULONG_PTR *)((p)+(n)))
#define PIN_ADDRESS(n) (0x0f100000LL + 4096LL*(n))
#define RESET_ADDRESS PIN_ADDRESS(98)
#define RESET_CFG 0x3c0u
#define SUPPLY_CFG 0x3c3u
#define WINDOW 8u
#define OUT_BIT 2u
#define HIGH_IO 3u
#define CLOCK() (KeQueryPerformanceCounter(NULL).QuadPart)
#define DISPLAY_IDS 2u
#define STRIDE401 0x4808u

/* Non-paged, NX. No persistent boot or panel state. */
static volatile LONG64 offStart[DISPLAY_IDS];
static volatile LONG64 usedEvent;
static volatile LONG busy;

typedef struct _VALUE506 {
    ULONG TitleIndex,Type,DataLength;
    R5_RECEIPT Receipt;
} VALUE506;
C_ASSERT(FIELD_OFFSET(VALUE506,Receipt)==FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION,Data));
C_ASSERT(sizeof(VALUE506)==52);
C_ASSERT(RESET_ADDRESS==0x0f162000LL);

static __declspec(noinline) int Status506(VALUE506 *v) {
    UNICODE_STRING key,name;
    RtlInitUnicodeString(&key,L"\\Registry\\Machine\\" EPOCH_KEY);
    RtlInitUnicodeString(&name,EPOCH_VALUE);
    OBJECT_ATTRIBUTES oa;
    HANDLE h=NULL;
    ULONG n=0;
    InitializeObjectAttributes(&oa,&key,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    NTSTATUS s=ZwOpenKey(&h,KEY_QUERY_VALUE,&oa);
    if (!NT_SUCCESS(s)) return 0;
    s=ZwQueryValueKey(h,&name,KeyValuePartialInformation,v,sizeof(*v),&n);
    ZwClose(h);
    return s==STATUS_SUCCESS && n==sizeof(*v) && v->Type==REG_BINARY &&
           v->DataLength==sizeof(v->Receipt);
}

/* Context links have just been checked by .401. Read the same per-id entry.
 * No pointer from an event or a string becomes an MMIO address. */
static int Pair401(ULONG id,const UCHAR *cfg) {
    if (id>=DISPLAY_IDS || cfg!=Config401+id*STRIDE401) return 0;
    const UCHAR *l=Links401[id];
    if (!l || U32(l,0xbc)!=2 || !PTR(l,0x18) || !PTR(l,0x20)) return 0;
    return (U32(cfg,0x34)==1904 || U32(cfg,0x34)==952) &&
           U32(cfg,0x38)==3040 && U32(cfg,0x22ac)!=0 && PTR(cfg,0x5a8)!=0;
}

static __declspec(noinline) int Supply(LONGLONG address) {
    PHYSICAL_ADDRESS a;
    a.QuadPart=address;
    volatile ULONG *p=(volatile ULONG *)MmMapIoSpaceEx(a,WINDOW,PAGE_NOCACHE|PAGE_READONLY);
    if (!p) return 0;
    int ok=READ_REGISTER_ULONG(p)==SUPPLY_CFG && READ_REGISTER_ULONG(p+1)==HIGH_IO;
    MmUnmapIoSpace((PVOID)p,WINDOW);
    return ok;
}

/* Relative high-resolution one shots never require a busy 25 ms stall.
 * Verify the lower bound on the same QPC used by WPP. No timer callbacks.
 * A hung timer or excessive interruption aborts subsequent low edges. */
static __declspec(noinline) int Hold(PEX_TIMER timer,LONGLONG start,ULONG ms) {
    LARGE_INTEGER bound;
    bound.QuadPart=-500000LL;
    (void)ExSetTimer(timer,-10000LL*ms,0,NULL);
    NTSTATUS s=KeWaitForSingleObject(timer,Executive,KernelMode,FALSE,&bound);
    LONGLONG end=CLOCK();
    return s==STATUS_SUCCESS && end>=start &&
           end-start>=ms*R5_MS && end-start<50*R5_MS;
}

static __declspec(noinline) int Drive(volatile ULONG *p,ULONG high) {
    if (READ_REGISTER_ULONG(p)!=RESET_CFG) return 0;
    ULONG io=READ_REGISTER_ULONG(p+1);
    if (io & ~HIGH_IO) return 0;
    WRITE_REGISTER_ULONG(p+1,(io & ~OUT_BIT)|(high?OUT_BIT:0u));
    /* Allow the pin input sampler to follow the output latch. */
    KeStallExecutionProcessor(4);
    return READ_REGISTER_ULONG(p+1)==(high?HIGH_IO:0u);
}

static void Recover(volatile ULONG *p) {
    /* Do not take over a pin with changed mux or ownership. */
    int restored=Drive(p,1);
    if (!restored) restored=Drive(p,1);
    LARGE_INTEGER delay;
    delay.QuadPart=-110000LL;
    (void)KeDelayExecutionThread(KernelMode,FALSE,&delay);
    LOG("abort release=%u cfg=%lx io=%lx\n",(ULONG)restored,
        READ_REGISTER_ULONG(p),READ_REGISTER_ULONG(p+1));
}

static __declspec(noinline) ULONG Pulse(void) {
    /* Read-only prerequisites. No pinctrl, regulator or backlight writes. */
    if (!Supply(PIN_ADDRESS(161))) return 161;
    if (!Supply(PIN_ADDRESS(72))) return 72;
    if (!Supply(PIN_ADDRESS(73))) return 73;
    PEX_TIMER timer=ExAllocateTimer(NULL,NULL,EX_TIMER_HIGH_RESOLUTION);
    if (!timer) return 90;
    PHYSICAL_ADDRESS a;
    a.QuadPart=RESET_ADDRESS;
    volatile ULONG *p=(volatile ULONG *)MmMapIoSpaceEx(a,WINDOW,PAGE_READWRITE|PAGE_NOCACHE);
    ULONG result=91;
    if (p) {
        result=92;
        if (READ_REGISTER_ULONG(p)==RESET_CFG && READ_REGISTER_ULONG(p+1)==HIGH_IO) {
            /* Physical RESET_N: assert 11, release 1, assert 3, release 10.
             * Measured from verified levels, not from scheduling a worker. */
            LONGLONG t0=0,t1=0,t2=0,t3=0,t4=0;
            result=1;
            if (!Drive(p,0)) goto release;
            t0=CLOCK();
            if (!Hold(timer,t0,11) || READ_REGISTER_ULONG(p+1)!=0) goto release;
            result=2;
            if (!Drive(p,1)) goto release;
            t1=CLOCK();
            if (!Hold(timer,t1,1) || READ_REGISTER_ULONG(p+1)!=HIGH_IO) goto release;
            result=3;
            if (!Drive(p,0)) goto release;
            t2=CLOCK();
            if (!Hold(timer,t2,3) || READ_REGISTER_ULONG(p+1)!=0) goto release;
            result=4;
            if (!Drive(p,1)) goto release;
            t3=CLOCK();
            if (!Hold(timer,t3,10) || READ_REGISTER_ULONG(p+1)!=HIGH_IO ||
                READ_REGISTER_ULONG(p)!=RESET_CFG) goto release;
            t4=CLOCK();
            result=0;
        release:
            if (result) Recover(p);
            LOG("gpio98 status=%lu qpc=%I64d,%I64d,%I64d,%I64d,%I64d\n",result,t0,t1,t2,t3,t4);
        }
        MmUnmapIoSpace((PVOID)p,WINDOW);
    }
    (void)ExDeleteTimer(timer,TRUE,TRUE,NULL);
    return result;
}

static __declspec(noinline) void Resume(ULONG id,const UCHAR *cfg,LONGLONG off) {
    LARGE_INTEGER hz;
    LONGLONG now=KeQueryPerformanceCounter(&hz).QuadPart;
    if (hz.QuadPart!=R5_HZ || now<=off || now-off<MIN_BLANK) {
        LOG("skip time id=%lu off=%I64d now=%I64d\n",id,off,now);
        return;
    }
    if (!Pair401(id,cfg)) {
        LOG("skip pair id=%lu size=%lux%lu dsc=%lu\n",id,U32(cfg,0x34),U32(cfg,0x38),U32(cfg,0x22ac));
        return;
    }
    VALUE506 data;
    if (!Status506(&data)) {
        LOG("skip 506 missing id=%lu off=%I64d now=%I64d\n",id,off,now);
        return;
    }
    const R5_RECEIPT *r=&data.Receipt;
    if (!R5Eligible(r,off,now,usedEvent)) {
        LOG("skip 506 timing off=%I64d event=%I64d rx=%I64d now=%I64d\n",
            off,r->EventQpc,r->Delivered,now);
        return;
    }
    /* Consume even on an error so re-entry cannot produce another low. */
    usedEvent=r->EventQpc;
    ULONG status=Pulse();
    LOG("wake id=%lu off=%I64d rec=%I64d result=%lu beforeInit=%I64d\n",
         id,off,r->Record,status,CLOCK());
}

ULONG PanelOff(ULONG id,ULONG mode,ULONGLONG flags,const UCHAR *cfg) {
    int match=(mode==1 && !flags && id<DISPLAY_IDS && cfg==Config401+id*STRIDE401);
    LONGLONG t=0;
    if (match) {
        InterlockedExchange64(&offStart[id],0);
        if (KeGetCurrentIrql()==PASSIVE_LEVEL) t=CLOCK();
    }
    ULONG status=Send401(id,mode,flags,cfg);
    if (match && !status && t>0) InterlockedExchange64(&offStart[id],t);
    LOG("off id=%lu status=%lu qpc=%I64d\n",id,status,t);
    return status;
}

ULONG PanelOn(ULONG id,ULONG mode,ULONGLONG flags,const UCHAR *cfg) {
    /* First call after boot has no timestamp. No clock, registry or hardware
     * access on that fast path. A second INIT cannot reuse the same OFF. */
    LONGLONG off=0;
    if (id<DISPLAY_IDS) off=InterlockedExchange64(&offStart[id],0);
    if (off>0 && !mode && !flags && cfg==Config401+id*STRIDE401 &&
        KeGetCurrentIrql()==PASSIVE_LEVEL && InterlockedCompareExchange(&busy,1,0)==0) {
        Resume(id,cfg,off);
        InterlockedExchange(&busy,0);
    }
    return Send401(id,mode,flags,cfg);
}
