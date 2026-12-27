/* One modern-standby receipt. The hardware, pin number and times are never
 * controlled by the receipt. QPC on this tablet is the 19.2 MHz counter. */
#pragma once
#define EPOCH_NAME L"Y700R5Epoch"
#define EPOCH_KEY L"SYSTEM\\CurrentControlSet\\Services\\" EPOCH_NAME L"\\Parameters\\Session"
#define EPOCH_VALUE L"Enter506"
#define R5_HZ 19200000LL
#define R5_MS 19200LL
#define R5_SCHEMA 0x35010506u
#define MAX_DELIVERY (10LL*R5_HZ)
#define MIN_BLANK (400LL*R5_MS)
#define BEFORE_OFF (500LL*R5_MS)
#define AFTER_OFF (1500LL*R5_MS)
#pragma pack(push,4)
typedef struct _R5_RECEIPT {
    ULONG Schema;
    ULONG Pid;
    LONGLONG Record;
    LONGLONG EventQpc;
    LONGLONG Delivered;
    LONGLONG FileTime;
} R5_RECEIPT;
#pragma pack(pop)
_Static_assert(sizeof(R5_RECEIPT)==40, "receipt ABI");

static inline int R5MakeReceipt(R5_RECEIPT *r,LONGLONG frequency,LONGLONG start,
                                LONGLONG qpc,LONGLONG utc,LONGLONG timestamp,
                                LONGLONG record,ULONG pid,ULONG id) {
    /* Event delivery can lag the DSI call. Use the original event's time.
       Decline a stale backlog or clock step, including across a restart. */
    if (id!=506 || pid!=4 || record<=0 || frequency!=R5_HZ ||
        start<=0 || qpc<=start || timestamp<=0 || utc<timestamp ||
        utc-timestamp>100000000LL) return 0;
    LONGLONG event=qpc-((utc-timestamp)*192LL)/100LL;
    if(event<=start) return 0;
    r->Schema=R5_SCHEMA;
    r->Pid=pid;
    r->Record=record;
    r->EventQpc=event;
    r->Delivered=qpc;
    r->FileTime=timestamp;
    return 1;
}

static inline int R5Eligible(const R5_RECEIPT *r,LONGLONG off,
                             LONGLONG now,LONGLONG consumed) {
    if (r->Schema!=R5_SCHEMA || r->Pid!=4 || r->Record<=0 || r->FileTime<=0 ||
        r->EventQpc<=0 || r->EventQpc<=consumed || r->Delivered<r->EventQpc ||
        r->Delivered>now || r->Delivered-r->EventQpc>MAX_DELIVERY ||
        off<=0 || now<=off || now-off<MIN_BLANK || now-r->EventQpc<MIN_BLANK)
        return 0;
    /* Both timestamps are positive. Signed subtraction cannot overflow. */
    LONGLONG delta=r->EventQpc-off;
    return delta>=-BEFORE_OFF && delta<=AFTER_OFF;
}
