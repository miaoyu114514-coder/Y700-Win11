# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build WF00 beside the existing Wi-Fi package, without modifying its sources."""
from pathlib import Path
import sys
root=Path(__file__).resolve().parents[1]
out=root/(sys.argv[1] if len(sys.argv)>1 else 'out/audio-work')
s=(root/'wifi/ndis_driver.c').read_text()
def change(a,b):
    global s
    if s.count(a)!=1: raise ValueError('Wi-Fi source changed: '+a)
    s=s.replace(a,b)
change('#include "bridge.h"','''#include "bridge.h"
#include "pcm.h"
static EX_RUNDOWN_REF pcmGuard;
''')
change('    KMUTEX ioctlMutex;', '    void *pcm;\n    KMUTEX ioctlMutex;')
change('    gAdapter = a;', '    ExInitializeRundownProtection(&pcmGuard);\n    gAdapter = a;')
change('    if (gAdapter == a) gAdapter = NULL;', '''    ExWaitForRundownProtectionRelease(&pcmGuard);
    if (gAdapter == a) gAdapter = NULL;''')
change('    if (a->core) { wifi_core_destroy(a->core); a->core = NULL; }','''    pcmHalt(&a->pcm);
    if (a->core) { wifi_core_destroy(a->core); a->core = NULL; }''')
change('    if (code == IOCTL_Y700_WIFI_CMD &&', '''    if (code == PCM_IO && inLen == sizeof(PcmRequest) && outLen == sizeof(PcmRequest) &&
        irp->RequestorMode == KernelMode && KeGetCurrentIrql() == PASSIVE_LEVEL && irp->AssociatedIrp.SystemBuffer &&
        ExAcquireRundownProtection(&pcmGuard)) {
        Y7WifiAdapter *a = gAdapter;
        st = STATUS_DEVICE_NOT_READY;
        if (a && !a->stopping) {
            LARGE_INTEGER timeout; timeout.QuadPart = -1000000;
            if (KeWaitForSingleObject(&a->ioctlMutex, Executive, KernelMode, FALSE, &timeout) == STATUS_SUCCESS) {
                PcmRequest *req = (PcmRequest *)irp->AssociatedIrp.SystemBuffer;
                if (!a->stopping && !pcmHandle(&a->pcm, a->reg[WIFI_REG_SMMU], req)) {
                    st = STATUS_SUCCESS;
                    info = sizeof(*req);
                }
                KeReleaseMutex(&a->ioctlMutex, FALSE);
            }
        }
        ExReleaseRundownProtection(&pcmGuard);
    } else if (code == IOCTL_Y700_WIFI_CMD &&''')
(out/'wifi_audio.c').write_text(s)
