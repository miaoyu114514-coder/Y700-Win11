"""Generate only the TrEE diagnostic. No changes to the original source or PIL."""
from pathlib import Path
from hashlib import sha256
import re

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = ROOT/'out/y700-tree'
OUT = ROOT/'out/adsp-work/TrEE-0007'
PKG = OUT/'driver'


def pinned(file, digest):
    data = file.read_bytes()
    if sha256(data).hexdigest()!=digest:
        raise ValueError(f'Input changed: {file}')
    return data.decode('utf8').replace('\r\n','\n')


def generate():
    PKG.mkdir(exist_ok=True, parents=True)
    old = pinned(BASE/'Y700TrEE.c','e512cce21e92efbd858665fedd29e66aff5716a07fa6e61057398f920db0ddf9')
    code = old

    def swap(a,b):
        nonlocal code
        if code.count(a)!=1:
            raise ValueError('Unexpected site: '+a[:60])
        code=code.replace(a,b)

    swap('    BRIDGE_SLOT      Slots[MAX_BRIDGE_SLOTS];',
         '    BRIDGE_SLOT      Slots[MAX_BRIDGE_SLOTS];\n    ULONG SmcOrder; /* under SmcMutex */')
    swap('static VOID LogFlightPost(', (HERE/'joint_trace.h').read_text('ascii')+'\nstatic VOID LogFlightPost(')
    swap('LONG seq, LONGLONG x0, ULONGLONG x1, ULONGLONG x2) {',
         'LONG seq, LONGLONG x0, ULONGLONG x1, ULONGLONG x2, const JOINT_TRACE *obs) {')
    swap('    CHAR line[128];','    CHAR line[896];')
    swap('    WriteFlightLine(line, (ULONG)(p - line));\n}\n\nstatic VOID DoSmc64',
         '''    if (obs && obs->active) p = AppendJoint(p, line+sizeof(line), seq, x0, obs);
    WriteFlightLine(line, (ULONG)(p - line));
}

static VOID DoSmc64''')
    swap('static BOOLEAN SmcQuirk(const ULONGLONG req[8], ULONGLONG out[8])',
         'static BOOLEAN SmcQuirk(const ULONGLONG req[8], ULONGLONG out[8], ULONG *interrupts)')
    swap('        x0 = (ULONGLONG)SCM_X0_INTERRUPTED;',
         '        (*interrupts)++;\n        x0 = (ULONGLONG)SCM_X0_INTERRUPTED;')
    swap('static BOOLEAN WaitForWqCtx(ULONG targetCtx)', 'static BOOLEAN WaitForWqCtx(ULONG targetCtx, JOINT_TRACE *d)')
    swap('            if (!SmcQuirk(q, r) || r[0] != 0) break;',
         '''            BOOLEAN ok = SmcQuirk(q, r, &d->pollIrq);
            d->polls++;
            d->pollX0 = r[0];
            if (!ok || r[0] != 0) {
                d->pollErrors++;
                if (!ok) d->pollLimit++;
                break;
            }
            d->seen = (ULONG)r[1];
            d->flags = (ULONG)r[2];
            d->more = (ULONG)r[3];
            if (d->seen == targetCtx) d->matches++;
            else d->misses++;''')
    swap('    for (ULONG busyTry = 0;', '''    JOINT_TRACE d = {0};
    d.active = JointTarget(fseq, tag, smcId, nargs, args);
    if (d.active) {
        d.id = smcId;
        d.target = nargs ? (ULONG)args[0] : 0;
        d.first = KeQueryInterruptTime();
    }
    for (ULONG busyTry = 0;''')
    swap('        if (nargs <= 4) {', '''        d.order = ++ext->SmcOrder;
        if (d.active) {
            d.tries = busyTry + 1;
            if (!busyTry) d.firstOrder = d.order;
            d.start = KeQueryInterruptTime();
        }
        if (nargs <= 4) {''')
    swap('LogFlightPost(ext, fseq, -5, 0, 0);','LogFlightPost(ext, fseq, -5, 0, 0, NULL);')
    swap('            if (!SmcQuirk(cur, out)) {', '''            BOOLEAN complete = SmcQuirk(cur, out, &d.irq);
            if (d.active) {
                if (!busyTry && !wqRound) d.firstRaw = out[0];
                d.raw = out[0];
                d.x1 = out[1];
                d.x2 = out[2];
                d.x3 = out[3];
                d.reason = wqRound ? "resume" : "direct";
            }
            if (!complete) {
                d.reason = "interrupt-limit";''')
    swap('            if (!WaitForWqCtx(wqCtx)) {','''            d.sleeps++;
            d.ctx = wqCtx;
            d.call = callCtx;
            if (!WaitForWqCtx(wqCtx, &d)) {
                d.reason = "wait-timeout";''')
    swap('            cur[0] = SCM_WAITQ_RESUME;', '''            if (wqRound + 1 < 64) d.resumes++;
            d.reason = "wait-round-limit";
            cur[0] = SCM_WAITQ_RESUME;''')
    swap('        KeReleaseMutex(&ext->SmcMutex, FALSE);\n\n        if (finalX0', '''        if (d.active) d.lastElapsed = KeQueryInterruptTime()-d.start;
        KeReleaseMutex(&ext->SmcMutex, FALSE);

        if (finalX0''')
    swap('            SleepMs(30);','            d.busy++;\n            SleepMs(30);')
    swap('LogFlightPost(ext, fseq, finalX0, out[1], out[2]);',
         'LogFlightPost(ext, fseq, finalX0, out[1], out[2], &d);')
    swap('    LogFlightPost(ext, fseq, SCM_X0_EBUSY, 0, 0);',
         '    d.reason = "busy-limit";\n    LogFlightPost(ext, fseq, SCM_X0_EBUSY, 0, 0, &d);')

    stop='/* ---- SM8750 TZ SHM Bridge Helpers'
    if (old[old.index('static VOID DoSmc64'):old.index('static BOOLEAN SmcQuirk')] not in code or
            code[code.index(stop):] != old[old.index(stop):] or
            code.count('WriteFlightLine(') != old.count('WriteFlightLine(')):
        raise ValueError('SMC entry, consumers or I/O count changed')
    (OUT/'Y700TrEE.c').write_text(code,encoding='utf8',newline='\n')
    for name,src in [('old',old),('new',code)]:
        def block(a,b):
            return src[src.index(a):src.index(b)]
        inc=(block('static CHAR *PutStr','static VOID WriteFlightLine')+
             block('static VOID LogFlightPre','static VOID DoSmc64')+
             block('static BOOLEAN SmcQuirk',stop))
        if 'smc #0' in inc or 'ZwWriteFile' in inc:
            raise ValueError('mock boundary')
        (OUT/(name+'.inc')).write_text(inc,encoding='utf8',newline='\n')
    inf=pinned(BASE/'pkg/Y700TrEE.inf','febf0a13005a2f702af35a271d3acd382af3ccedf9410198904a185a689ac273')
    inf=inf.replace('12/24/2026,5392.042.0.5','12/26/2026,5392.042.0.7').replace(
        'Clean SM8750 TrEE / PassThrough Driver','SM8750 TrEE (DSP and GPU diagnostics)')
    if '5392.042.0.7' not in inf or inf.count('ACPI\\')!=1:
        raise ValueError('INF target changed')
    (PKG/'Y700TrEE.inf').write_bytes(inf.encode('ascii'))
    print('Generated from pinned Y700TrEE project input. PIL unchanged.')


if __name__=='__main__':
    generate()
