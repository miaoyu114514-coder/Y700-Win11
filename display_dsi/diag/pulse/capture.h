/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Y700 Gen4. The worker sleeps between observations. The timer has no callback.
 * Store the start-to-start QPC deltas AND read widths. Never interpolate a gap.
 */
#pragma once
#define PULSE_MAGIC 0x31504c59u
#define NPINS 5u
#define MAX_EDGES 512u
#define TEST_SAMPLES 4096u
#define WAKE_SAMPLES 262144u
#define TEST_MS 2000u
#define WAKE_MS 240000u
#define TICK_100NS 10000LL
#define AGE_100NS 150000000LL
#define REPORT_CHUNK 32768u
#define TLMM_WINDOW 8u
#define SESSION_TEST 1u
#define SESSION_WAKE 2u
#define END_TIME 1u
#define END_STOP 2u
#define END_LIMIT 3u
#define OBS_HZ 19200000LL

typedef struct {
    ULONG magic, session;
    LONGLONG ticket, freq, first;
    ULONG count, changes, reason, limitMs;
    ULONG intervalUs, edgeCapacity;
    UCHAR gpio[8];
} LogHeader;
typedef struct { ULONG delta, width; } Stamp;
typedef struct { ULONG cfg, io; } Pair;
typedef struct { ULONG index; Pair pins[NPINS]; } Edge;
typedef struct {
    LogHeader h;
    Edge edges[MAX_EDGES];
    Stamp times[1];
} PulseLog;
typedef struct {
    ULONG session;
    ULONG maximum;
    LONGLONG ticket;
    PulseLog *log;
    HANDLE key;
    KEVENT halt;
    volatile ULONG *page[NPINS];
} Pulse;
C_ASSERT(sizeof(LogHeader)==64);
C_ASSERT(sizeof(Stamp)==8);
C_ASSERT(sizeof(Edge)==44);
C_ASSERT(FIELD_OFFSET(PulseLog,times)==22592);

static const UCHAR pins[NPINS] = {98,161,72,73,88};

static ULONG BytesNeeded(ULONG count)
{
    return (ULONG)FIELD_OFFSET(PulseLog,times)+count*(ULONG)sizeof(Stamp);
}

static int Fresh(LONGLONG ticket)
{
    LARGE_INTEGER now;
    KeQuerySystemTimePrecise(&now);
    return ticket>0 && now.QuadPart>=ticket && now.QuadPart-ticket<=AGE_100NS;
}

static NTSTATUS AcquirePages(Pulse *c)
{
    for (ULONG i=0;i<NPINS;++i) {
        PHYSICAL_ADDRESS a;
        a.QuadPart = 0x0f100000LL + 4096LL*pins[i];
        c->page[i]=(volatile ULONG *)MmMapIoSpaceEx(a,TLMM_WINDOW,PAGE_READONLY|PAGE_NOCACHE);
        if (!c->page[i]) return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_SUCCESS;
}

static void ReleasePages(Pulse *c)
{
    for (ULONG i=0;i<NPINS;++i) {
        if (c->page[i]) {
            MmUnmapIoSpace((PVOID)c->page[i],TLMM_WINDOW);
            c->page[i]=NULL;
        }
    }
}

static NTSTATUS Observe(Pulse *c,LONGLONG now,LONGLONG previous)
{
    PulseLog *p=c->log;
    ULONG n=p->h.count;
    Pair vals[NPINS];
    if (n>=c->maximum || now<=previous || (n && now-previous>0xffffffffLL))
        return STATUS_DEVICE_DATA_ERROR;
    for (ULONG i=0;i<NPINS;++i) {
        vals[i].cfg=READ_REGISTER_ULONG(c->page[i]);
        if (vals[i].cfg==0xffffffffu) return STATUS_DEVICE_DATA_ERROR;
        vals[i].io=READ_REGISTER_ULONG(c->page[i]+1);
        if (vals[i].io==0xffffffffu) return STATUS_DEVICE_DATA_ERROR;
    }
    LONGLONG end=KeQueryPerformanceCounter(NULL).QuadPart;
    if (end<now || end-now>0xffffffffLL) return STATUS_DEVICE_DATA_ERROR;
    if (!n) p->h.first=now;
    ULONG m=p->h.changes;
    if (!m || RtlCompareMemory(p->edges[m-1].pins,vals,sizeof(vals))!=sizeof(vals)) {
        if (m>=MAX_EDGES) return STATUS_BUFFER_OVERFLOW;
        p->edges[m].index=n;
        RtlCopyMemory(p->edges[m].pins,vals,sizeof(vals));
        ++p->h.changes;
    }
    p->times[n].delta=n?(ULONG)(now-previous):0;
    p->times[n].width=(ULONG)(end-now);
    p->h.count=n+1;
    return STATUS_SUCCESS;
}

static NTSTATUS MarkReady(Pulse *c);

static NTSTATUS Collect(Pulse *c)
{
    LARGE_INTEGER hz, safety;
    PulseLog *p=c->log;
    LogHeader *h=&p->h;
    LONGLONG previous=0;
    NTSTATUS s=STATUS_SUCCESS;
    (void)KeQueryPerformanceCounter(&hz);
    if (hz.QuadPart!=OBS_HZ || !Fresh(c->ticket)) return STATUS_DEVICE_NOT_READY;
    h->magic=PULSE_MAGIC;
    h->session=c->session;
    h->ticket=c->ticket;
    h->freq=hz.QuadPart;
    h->limitMs=c->session==SESSION_TEST ? TEST_MS:WAKE_MS;
    h->intervalUs=(ULONG)(TICK_100NS/10);
    h->edgeCapacity=MAX_EDGES;
    RtlCopyMemory(h->gpio,pins,sizeof(pins));
    PEX_TIMER timer=ExAllocateTimer(NULL,NULL,EX_TIMER_HIGH_RESOLUTION);
    if (!timer) return STATUS_INSUFFICIENT_RESOURCES;
    PVOID waits[2]={&c->halt,timer};
    s=AcquirePages(c);
    if (s!=STATUS_SUCCESS || !Fresh(c->ticket)) {
        if (s==STATUS_SUCCESS) s=STATUS_ACCESS_DENIED;
        goto done;
    }
    s=Observe(c,KeQueryPerformanceCounter(NULL).QuadPart,0);
    if (s!=STATUS_SUCCESS) goto done;
    previous=h->first;
    s=MarkReady(c);
    if (s!=STATUS_SUCCESS) goto done;
    (void)ExSetTimer(timer,-TICK_100NS,TICK_100NS,NULL);
    for (;;) {
        safety.QuadPart=-20000000LL;
        NTSTATUS w=KeWaitForMultipleObjects(2,waits,WaitAny,Executive,KernelMode,FALSE,&safety,NULL);
        if (w==STATUS_WAIT_0) {
            h->reason=END_STOP;
            break;
        }
        if (w!=STATUS_WAIT_0+1) {
            s=STATUS_IO_TIMEOUT;
            break;
        }
        LONGLONG now=KeQueryPerformanceCounter(NULL).QuadPart;
        if (now<=previous) {s=STATUS_DEVICE_DATA_ERROR;break;}
        if (now-h->first >= (hz.QuadPart/1000)*h->limitMs) {
            h->reason=END_TIME;
            break;
        }
        if (h->count>=c->maximum) {
            h->reason=END_LIMIT;
            break;
        }
        s=Observe(c,now,previous);
        if (s!=STATUS_SUCCESS) break;
        previous=now;
    }
done:
    (void)ExDeleteTimer(timer,TRUE,TRUE,NULL);
    ReleasePages(c);
    return s;
}
