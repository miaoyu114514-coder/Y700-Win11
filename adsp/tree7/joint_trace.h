/* Input/output observation only. Caller owns this request-local storage. */
typedef struct {
    BOOLEAN active;
    const CHAR *reason;
    ULONG id, target, firstOrder, order, tries, busy, irq, pollIrq, polls;
    ULONG sleeps, resumes, misses, pollErrors, matches, pollLimit;
    ULONG ctx, call, seen, flags, more;
    ULONGLONG first, start, lastElapsed, firstRaw, raw, x1, x2, x3, pollX0;
} JOINT_TRACE;

static BOOLEAN JointTarget(LONG seq, ULONG tag, ULONG id, ULONG n, const ULONGLONG *args) {
    if (seq <= 0 || seq > 96 || tag != 0) return FALSE;
    if (id == 0x02002001u) return n == 0; /* preserve the .6 timing control */
    if (!n) return FALSE;
    if (id == 0x02002801u) return n == 1 && args[0] == 11;
    if (id != 0x02000201u && id != 0x02000202u && id != 0x02000205u) return FALSE;
    return args[0] == 1 || args[0] == 18 || args[0] == 36 ||
           args[0] == 37 || args[0] == 13;
}

/* Only called after releasing SmcMutex. POST and PAS1 share one existing append.
 * Leave a full POST on any formatting overrun. Every field is fixed-width except
 * result, which is selected only from static strings in ExecuteSmcWithWaitq. */
static CHAR *AppendJoint(CHAR *p, CHAR *end, LONG seq, LONGLONG rc, const JOINT_TRACE *d) {
    CHAR *post = p;
#define JT_TEXT(s) do { if ((end-p) < (int)sizeof(s)) return post; p=PutStr(p,s); } while(0)
#define JT_NUM(s,v,n) do { JT_TEXT(" " s "="); if ((end-p)<(n)) return post; p=PutHex64(p,(ULONGLONG)(v),n); } while(0)
    JT_TEXT("PAS1 #");
    if (end-p < 2) return post;
    p = PutHex64(p,(ULONG)seq,2);
    JT_NUM("smc",d->id,8);
    JT_NUM("target",d->target,8);
    JT_NUM("first_order",d->firstOrder,8);
    JT_NUM("order",d->order,8);
    JT_TEXT(" result=");
    for (const CHAR *s=d->reason; *s; s++) {
        if (p >= end) return post;
        *p++ = *s;
    }
    JT_NUM("first_raw",d->firstRaw,16);
    JT_NUM("raw",d->raw,16);
    JT_NUM("x1",d->x1,16);
    JT_NUM("x2",d->x2,16);
    JT_NUM("x3",d->x3,16);
    JT_NUM("delivered",rc,16);
    JT_NUM("tries",d->tries,4);
    JT_NUM("retries",d->tries-1,4);
    JT_NUM("busy",d->busy,4);
    JT_NUM("irq",d->irq,8);
    JT_NUM("poll_irq",d->pollIrq,8);
    JT_NUM("sleeps",d->sleeps,8);
    JT_NUM("resumes",d->resumes,8);
    JT_NUM("wq",d->ctx,8);
    JT_NUM("call",d->call,8);
    JT_NUM("polls",d->polls,8);
    JT_NUM("poll_x0",d->pollX0,16);
    JT_NUM("seen",d->seen,8);
    JT_NUM("flags",d->flags,8);
    JT_NUM("more",d->more,8);
    JT_NUM("match",d->matches,8);
    JT_NUM("miss",d->misses,8);
    JT_NUM("poll_err",d->pollErrors,8);
    JT_NUM("poll_limit",d->pollLimit,8);
    JT_NUM("first100ns",d->first,16);
    JT_NUM("start100ns",d->start,16);
    JT_NUM("elapsed100ns",d->lastElapsed,16);
    JT_NUM("total100ns",KeQueryInterruptTime()-d->first,16);
    JT_TEXT("\r\n");
#undef JT_NUM
#undef JT_TEXT
    return p;
}
