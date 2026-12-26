// Diagnostic output only. Do not modify the request, status, wait or retry decisions.
typedef struct {
    ULONG order, tries, resumes, polls, interrupted;
    ULONGLONG start, elapsed, pollX0, lastRaw;
    const CHAR *reason;
    BOOLEAN active;
} PAS_OBSERVATION;

static VOID ReportPas(const PAS_OBSERVATION *d, LONG seq, ULONG smc, LONGLONG delivered) {
    if (!d->active) return;
    // Same append-only recorder as PRE/POST. No log I/O while holding SmcMutex.
    CHAR line[352];
    CHAR *p = PutStr(line, "PAS1 #");
    p = PutHex64(p, (ULONG)seq, 2);
    p = PutStr(p, " smc="); p = PutHex64(p, smc, 8);
    p = PutStr(p, " order="); p = PutHex64(p, d->order, 8);
    p = PutStr(p, " result="); p = PutStr(p, d->reason);
    p = PutStr(p, " raw="); p = PutHex64(p, d->lastRaw, 16);
    p = PutStr(p, " delivered="); p = PutHex64(p, (ULONGLONG)delivered, 16);
    p = PutStr(p, " tries="); p = PutHex64(p, d->tries, 4);
    p = PutStr(p, " irq="); p = PutHex64(p, d->interrupted, 8);
    p = PutStr(p, " resumes="); p = PutHex64(p, d->resumes, 8);
    p = PutStr(p, " polls="); p = PutHex64(p, d->polls, 8);
    p = PutStr(p, " poll_x0="); p = PutHex64(p, d->pollX0, 16);
    p = PutStr(p, " start100ns="); p = PutHex64(p, d->start, 16);
    p = PutStr(p, " elapsed100ns="); p = PutHex64(p, d->elapsed, 16);
    p = PutStr(p, "\r\n");
    WriteFlightLine(line, (ULONG)(p - line));
}
