"""Generate a separately built diagnostic TrEE driver from the matching project source."""
from package import ROOT, WORK, TREE, pinned, once, must

old = pinned(TREE/'Y700TrEE.c','e512cce21e92efbd858665fedd29e66aff5716a07fa6e61057398f920db0ddf9').decode('utf8').replace('\r\n','\n')
trace = (ROOT/'adsp/pas_trace.h').read_text('utf8')
def change(a,b):
    global src
    src=once(src,a,b)

src=old
change('    BRIDGE_SLOT      Slots[MAX_BRIDGE_SLOTS];',
       '    BRIDGE_SLOT      Slots[MAX_BRIDGE_SLOTS];\n    ULONG SmcOrder; /* serialized by SmcMutex */')
change('static BOOLEAN SmcQuirk(const ULONGLONG req[8], ULONGLONG out[8]) {',
       trace+'\nstatic BOOLEAN SmcQuirk(const ULONGLONG req[8], ULONGLONG out[8], PAS_OBSERVATION *obs) {')
change('        x0 = (ULONGLONG)SCM_X0_INTERRUPTED;',
       '        obs->interrupted++;\n        x0 = (ULONGLONG)SCM_X0_INTERRUPTED;')
change('static BOOLEAN WaitForWqCtx(ULONG targetCtx)', 'static BOOLEAN WaitForWqCtx(ULONG targetCtx, PAS_OBSERVATION *obs)')
change('            if (!SmcQuirk(q, r) || r[0] != 0) break;',
'''            BOOLEAN queried = SmcQuirk(q, r, obs);
            obs->polls++;
            obs->pollX0 = r[0];
            if (!queried || r[0] != 0) break;''')
change('    for (ULONG busyTry = 0;', '''    PAS_OBSERVATION obs = {0};
    obs.active = fseq > 0 && fseq <= 96 && tag == 0 &&
        ((smcId == 0x02000205u && nargs == 1 && args[0] == 1) ||
         (smcId == 0x02002001u && nargs == 0));
    for (ULONG busyTry = 0;''')
change('        if (nargs <= 4) {','''        obs.order = ++ext->SmcOrder;
        obs.tries = busyTry + 1;
        if (obs.active) obs.start = KeQueryInterruptTime();
        if (nargs <= 4) {''')
change('            if (!SmcQuirk(cur, out)) {',
'''            BOOLEAN completed = SmcQuirk(cur, out, &obs);
            obs.lastRaw = out[0];
            obs.reason = (wqRound == 0) ? "direct" : "resume";
            if (!completed) {
                obs.reason = "interrupt-limit";''')
change('            if (!WaitForWqCtx(wqCtx)) {','''            if (!WaitForWqCtx(wqCtx, &obs)) {
                obs.reason = "wait-timeout";''')
change('            cur[0] = SCM_WAITQ_RESUME;', '''            obs.resumes++;
            obs.reason = "wait-round-limit";
            cur[0] = SCM_WAITQ_RESUME;''')
change('        KeReleaseMutex(&ext->SmcMutex, FALSE);\n\n        if (finalX0',
'''        if (obs.active) obs.elapsed = KeQueryInterruptTime() - obs.start;
        KeReleaseMutex(&ext->SmcMutex, FALSE);

        if (finalX0''')
change('        LogFlightPost(ext, fseq, finalX0, out[1], out[2]);',
'''        LogFlightPost(ext, fseq, finalX0, out[1], out[2]);
        ReportPas(&obs, fseq, smcId, finalX0);''')
change('    LogFlightPost(ext, fseq, SCM_X0_EBUSY, 0, 0);',
'''    LogFlightPost(ext, fseq, SCM_X0_EBUSY, 0, 0);
    obs.reason = "busy-limit";
    ReportPas(&obs, fseq, smcId, SCM_X0_EBUSY);''')

def get_core(data, begin):
    return data[data.index(begin):data.index("/* ---- SM8750 TZ SHM Bridge Helpers")]
must(old[old.index('static VOID DoSmc64'):old.index('static BOOLEAN SmcQuirk')] in src, 'SMC entry changed')
must(old[old.index('/* ---- SM8750 TZ SHM Bridge Helpers'):] == src[src.index('/* ---- SM8750 TZ SHM Bridge Helpers'):], 'downstream changed')
(WORK/'Y700TrEE.c').write_text(src,encoding='utf-8',newline='\n')
for name,v,anchor in [('new',src,'// Diagnostic output only.'),('old',old,'static BOOLEAN SmcQuirk')]:
    snippets=[v[v.index('static CHAR *PutStr'):v.index('static VOID WriteFlightLine')],get_core(v,anchor)]
    (WORK/f'{name}.inc').write_text('\n'.join(snippets),encoding='utf8',newline='\n')
