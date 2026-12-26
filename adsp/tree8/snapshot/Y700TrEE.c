/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Y700TrEE.sys v3 - Complete SM8750 Qualcomm TrEE / PassThrough / MemSharing / WinSecApp driver
 * for Lenovo Legion Y700 Gen 4 (TB322FU, Windows 11 ARM64 26300).
 *
 * Key v3 fixes:
 *   1. TzOsSyscall (PassThrough fn=1): outArr[0] = 0ULL on success (NOT 1ULL; SipSyscall fn=0 uses 1ULL).
 *   2. Real SM8750 TZ SHM Bridge support (0x02000C1C Enable, 0x02000C1E Create, 0x02000C1D Delete)
 *      for both MemSharing Alloc/Free (fn=0/1) and explicit ShmBridgeCreate/Delete (fn=2/3).
 *   3. Blocks Windows-only QSEOS buffer-arg SMCs (0x3200xxxx with nargs > 0, e.g. 0x32000103 & 0x3200FF02)
 *      with STATUS_NOT_FOUND so qcscm.sys immediately publishes SCMActivation and qcpil.sys uses static DTB map.
 *   4. Synchronous FILE_WRITE_THROUGH flight recorder (\??\C:\Y700AuxOS\tree_pre_smc.txt) before & after SMC.
 */

#include <ntddk.h>
#include <initguid.h>

#define IOCTL_TR_GET_INFORMATION  0x00560000u
#define IOCTL_TR_EXECUTE_FUNCTION 0x00568004u

/* SM8750 Wait-Queue & SHM Bridge SMCs */
#define SCM_WAITQ_RESUME          0x42002402ULL
#define SCM_WAITQ_GET_WQ_CTX      0xC2002403ULL
#define SCM_MP_SHM_BRIDGE_ENABLE  0x02000C1Cu
#define SCM_MP_SHM_BRIDGE_DELETE  0x02000C1Du
#define SCM_MP_SHM_BRIDGE_CREATE  0x02000C1Eu

#define SCM_X0_OK                 0LL
#define SCM_X0_INTERRUPTED        1LL
#define SCM_X0_WAITQ_SLEEP        2LL
#define SCM_X0_EBUSY             (-12LL)

/* Device Interface GUIDs */
static const GUID GUID_TREE_INTERFACE = {
    0x742e7313, 0x2543, 0x4eb8, { 0xbb, 0xeb, 0xc5, 0xb7, 0x59, 0x45, 0x06, 0x3c }
};
static const GUID GUID_PASSTHROUGH_INTERFACE = {
    0xae865c08, 0x4a07, 0x404d, { 0xbe, 0x51, 0xd9, 0xa0, 0x46, 0x5e, 0x23, 0xe5 }
};
static const GUID GUID_MEMSHARING_INTERFACE = {
    0xeb3c7242, 0x1b1a, 0x4d51, { 0xab, 0x55, 0xf2, 0x68, 0xf0, 0x18, 0xf8, 0x60 }
};
static const GUID GUID_WINSECAPP_INTERFACE = {
    0x16a1ab50, 0x7413, 0x4875, { 0x89, 0x3d, 0x2e, 0x5a, 0xa0, 0xb7, 0x98, 0x88 }
};

typedef enum _SVC_KIND {
    SVC_UNKNOWN     = 0,
    SVC_TREE        = 1,
    SVC_PASSTHROUGH = 2,
    SVC_MEMSHARING  = 3,
    SVC_WINSECAPP   = 4
} SVC_KIND;

typedef struct _TR_SERVICE_REQUEST {
    ULONG  Reserved;
    ULONG  MajorVersion;
    ULONG  MinorVersion;
    ULONG  FunctionCode;
    PVOID  InputBuffer;
    SIZE_T InputBufferSize;
    PVOID  OutputBuffer;
    SIZE_T OutputBufferSize;
} TR_SERVICE_REQUEST; /* sizeof == 0x30 (48) */

typedef struct _TR_SERVICE_REQUEST_RESPONSE {
    ULONGLONG Status;
    ULONGLONG BytesWritten;
} TR_SERVICE_REQUEST_RESPONSE; /* sizeof == 0x10 (16) */

typedef struct _QC_SIP_IN {
    ULONG     SmcId;
    ULONG     ArgInfo;
    ULONGLONG Args[10];
} QC_SIP_IN; /* sizeof == 0x58 (88) */

typedef struct _MEMSHARE_ALLOC_OUT {
    PVOID     Va;     /* +0x00 */
    ULONG     Size;   /* +0x08 */
    ULONG     Flags;  /* +0x0C */
    ULONGLONG Pa;     /* +0x10 */
} MEMSHARE_ALLOC_OUT; /* sizeof == 0x18 (24) */

typedef struct _MEMSHARE_FREE_IN {
    PVOID     Va;     /* +0x00 */
    ULONGLONG Pa;     /* +0x08 */
} MEMSHARE_FREE_IN;   /* sizeof == 0x10 (16) */

typedef struct _SHM_BRIDGE_CREATE_IN {
    ULONGLONG Pa;           /* +0x00 */
    ULONGLONG Ipa;          /* +0x08 */
    ULONG     Size;         /* +0x10 */
    ULONG     NumVmids;     /* +0x14 */
    PULONG    VmidPermList; /* +0x18: NumVmids pairs of {vmid, perm} */
    ULONG     TzPerm;       /* +0x20 */
    ULONG     Pad;          /* +0x24 */
    ULONGLONG Reserved;     /* +0x28 */
} SHM_BRIDGE_CREATE_IN;     /* sizeof == 0x30 (48) */

#define MAX_BRIDGE_SLOTS 64

typedef struct _BRIDGE_SLOT {
    PVOID     Va;
    ULONG     AllocSize;
    ULONGLONG Handle;
} BRIDGE_SLOT;

typedef struct _Y700_TREE_EXT {
    PDEVICE_OBJECT   Self;
    PDEVICE_OBJECT   Pdo;
    PDEVICE_OBJECT   Lower;
    UNICODE_STRING   SymLinkTree;
    UNICODE_STRING   SymLinkPass;
    UNICODE_STRING   SymLinkMem;
    UNICODE_STRING   SymLinkSec;
    BOOLEAN          TreeReg;
    BOOLEAN          PassReg;
    BOOLEAN          MemReg;
    BOOLEAN          SecReg;
    KMUTEX           SmcMutex;
    KMUTEX           SlotMutex;
    ULONGLONG       *ExtArgVa;
    PHYSICAL_ADDRESS ExtArgPa;
    volatile LONG    CallCount;
    volatile LONG    FlightLogCount;
    volatile LONG    NextFakeBridgeHandle;
    BRIDGE_SLOT      Slots[MAX_BRIDGE_SLOTS];
    ULONG SmcOrder; /* under SmcMutex */
} Y700_TREE_EXT;

/* ---- Tiny zero-dependency synchronous flight recorder ---- */
static CHAR *PutStr(CHAR *p, const CHAR *s) {
    while (*s) *p++ = *s++;
    return p;
}

static CHAR *PutHex64(CHAR *p, ULONGLONG v, int digits) {
    static const CHAR hex[] = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0; i--) {
        *p++ = hex[(v >> (i * 4)) & 0xFu];
    }
    return p;
}

static VOID WriteFlightLine(const CHAR *buf, ULONG len) {
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    UNICODE_STRING path;
    RtlInitUnicodeString(&path, L"\\??\\C:\\Y700AuxOS\\tree_pre_smc.txt");
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE h = NULL;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st = ZwCreateFile(
        &h,
        FILE_APPEND_DATA | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN_IF,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH,
        NULL,
        0
    );
    if (NT_SUCCESS(st) && h) {
        ZwWriteFile(h, NULL, NULL, NULL, &iosb, (PVOID)buf, len, NULL, NULL);
        ZwClose(h);
    }
}

static VOID LogFlightPre(Y700_TREE_EXT *ext, LONG seq, ULONG tag, ULONG smcId, ULONG argInfo, ULONGLONG a0, ULONGLONG a1) {
    UNREFERENCED_PARAMETER(ext);
    if (seq > 96) return;
    CHAR line[160];
    CHAR *p = line;
    p = PutStr(p, "PRE  #");
    p = PutHex64(p, (ULONGLONG)seq, 2);
    p = PutStr(p, " t=");
    p = PutHex64(p, tag, 2);
    p = PutStr(p, " smc=0x");
    p = PutHex64(p, smcId, 8);
    p = PutStr(p, " arg=0x");
    p = PutHex64(p, argInfo, 8);
    p = PutStr(p, " a0=0x");
    p = PutHex64(p, a0, 16);
    p = PutStr(p, " a1=0x");
    p = PutHex64(p, a1, 16);
    p = PutStr(p, "\r\n");
    WriteFlightLine(line, (ULONG)(p - line));
}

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

static VOID LogFlightPost(Y700_TREE_EXT *ext, LONG seq, LONGLONG x0, ULONGLONG x1, ULONGLONG x2, const JOINT_TRACE *obs) {
    UNREFERENCED_PARAMETER(ext);
    if (seq > 96) return;
    CHAR line[896];
    CHAR *p = line;
    p = PutStr(p, "POST #");
    p = PutHex64(p, (ULONGLONG)seq, 2);
    p = PutStr(p, " x0=0x");
    p = PutHex64(p, (ULONGLONG)x0, 16);
    p = PutStr(p, " x1=0x");
    p = PutHex64(p, x1, 16);
    p = PutStr(p, " x2=0x");
    p = PutHex64(p, x2, 16);
    p = PutStr(p, "\r\n");
    if (obs && obs->active) p = AppendJoint(p, line+sizeof(line), seq, x0, obs);
    WriteFlightLine(line, (ULONG)(p - line));
}

static VOID DoSmc64(ULONGLONG r[8]) {
    register ULONGLONG x0 __asm__("x0") = r[0];
    register ULONGLONG x1 __asm__("x1") = r[1];
    register ULONGLONG x2 __asm__("x2") = r[2];
    register ULONGLONG x3 __asm__("x3") = r[3];
    register ULONGLONG x4 __asm__("x4") = r[4];
    register ULONGLONG x5 __asm__("x5") = r[5];
    register ULONGLONG x6 __asm__("x6") = r[6];
    register ULONGLONG x7 __asm__("x7") = r[7];
    __asm__ volatile("smc #0"
        : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
        :
        : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    r[0] = x0; r[1] = x1; r[2] = x2; r[3] = x3;
    r[4] = x4; r[5] = x5; r[6] = x6; r[7] = x7;
}

static VOID SleepMs(ULONG ms) {
    LARGE_INTEGER d;
    d.QuadPart = -((LONGLONG)ms * 10000LL);
    KeDelayExecutionThread(KernelMode, FALSE, &d);
}

static BOOLEAN SmcQuirk(const ULONGLONG req[8], ULONGLONG out[8], ULONG *interrupts) {
    ULONGLONG x0 = req[0];
    ULONGLONG x6 = req[6];
    for (ULONG iter = 0; iter < 10000; iter++) {
        for (int i = 0; i < 8; i++) out[i] = req[i];
        out[0] = x0;
        out[6] = x6;
        DoSmc64(out);
        if ((LONGLONG)out[0] != SCM_X0_INTERRUPTED) {
            return TRUE;
        }
        (*interrupts)++;
        x0 = (ULONGLONG)SCM_X0_INTERRUPTED;
        x6 = out[6];
    }
    return FALSE;
}

static BOOLEAN WaitForWqCtx(ULONG targetCtx, JOINT_TRACE *d) {
    ULONGLONG q[8] = { SCM_WAITQ_GET_WQ_CTX, 0, 0, 0, 0, 0, 0, 0 };
    ULONGLONG r[8];
    for (ULONG ms = 0; ms < 2000; ms++) {
        for (ULONG round = 0; round < 16; round++) {
            BOOLEAN ok = SmcQuirk(q, r, &d->pollIrq);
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
            else d->misses++;
            ULONG ctx = (ULONG)r[1];
            ULONG more = (ULONG)r[3];
            if (ctx == targetCtx) return TRUE;
            if (!more) break;
        }
        SleepMs(1);
    }
    return FALSE;
}

static LONGLONG ExecuteSmcWithWaitq(
    Y700_TREE_EXT *ext,
    ULONG tag,
    ULONG smcId,
    ULONG argInfo,
    const ULONGLONG args[10],
    ULONGLONG resOut[4]
) {
    ULONG nargs = argInfo & 0xFu;
    if (nargs > 10) return -2;

    LONG fseq = InterlockedIncrement(&ext->FlightLogCount);
    LogFlightPre(ext, fseq, tag, smcId, argInfo, (nargs > 0) ? args[0] : 0, (nargs > 1) ? args[1] : 0);

    ULONGLONG fid = (ULONGLONG)(smcId | 0x40000000u);
    ULONGLONG baseReq[8] = { fid, (ULONGLONG)argInfo, 0, 0, 0, 0, 0, 0 };

    JOINT_TRACE d = {0};
    d.active = JointTarget(fseq, tag, smcId, nargs, args);
    if (d.active) {
        d.id = smcId;
        d.target = nargs ? (ULONG)args[0] : 0;
        d.first = KeQueryInterruptTime();
    }
    for (ULONG busyTry = 0; busyTry < 20; busyTry++) {
        KeWaitForSingleObject(&ext->SmcMutex, Executive, KernelMode, FALSE, NULL);

        d.order = ++ext->SmcOrder;
        if (d.active) {
            d.tries = busyTry + 1;
            if (!busyTry) d.firstOrder = d.order;
            d.start = KeQueryInterruptTime();
        }
        if (nargs <= 4) {
            baseReq[2] = (nargs > 0) ? args[0] : 0;
            baseReq[3] = (nargs > 1) ? args[1] : 0;
            baseReq[4] = (nargs > 2) ? args[2] : 0;
            baseReq[5] = (nargs > 3) ? args[3] : 0;
        } else {
            baseReq[2] = args[0];
            baseReq[3] = args[1];
            baseReq[4] = args[2];
            if (!ext->ExtArgVa) {
                KeReleaseMutex(&ext->SmcMutex, FALSE);
                LogFlightPost(ext, fseq, -5, 0, 0, NULL);
                return -5;
            }
            RtlZeroMemory(ext->ExtArgVa, 64);
            for (ULONG i = 3; i < nargs; i++) {
                ext->ExtArgVa[i - 3] = args[i];
            }
            __asm__ volatile("dsb sy" ::: "memory");
            baseReq[5] = (ULONGLONG)ext->ExtArgPa.QuadPart;
        }

        ULONGLONG cur[8], out[8];
        for (int i = 0; i < 8; i++) cur[i] = baseReq[i];

        LONGLONG finalX0 = -1;
        for (ULONG wqRound = 0; wqRound < 64; wqRound++) {
            BOOLEAN complete = SmcQuirk(cur, out, &d.irq);
            if (d.active) {
                if (!busyTry && !wqRound) d.firstRaw = out[0];
                d.raw = out[0];
                d.x1 = out[1];
                d.x2 = out[2];
                d.x3 = out[3];
                d.reason = wqRound ? "resume" : "direct";
            }
            if (!complete) {
                d.reason = "interrupt-limit";
                finalX0 = -1;
                break;
            }
            finalX0 = (LONGLONG)out[0];
            if (finalX0 != SCM_X0_WAITQ_SLEEP) {
                break;
            }
            ULONG wqCtx   = (ULONG)out[1];
            ULONG callCtx = (ULONG)out[2];
            DbgPrint("[Y700TrEE] WAITQ_SLEEP fid=0x%08X wqCtx=%u callCtx=%u\n", (ULONG)fid, wqCtx, callCtx);
            d.sleeps++;
            d.ctx = wqCtx;
            d.call = callCtx;
            if (!WaitForWqCtx(wqCtx, &d)) {
                d.reason = "wait-timeout";
                DbgPrint("[Y700TrEE] WAITQ timeout fid=0x%08X\n", (ULONG)fid);
                finalX0 = -1;
                break;
            }
            RtlZeroMemory(cur, sizeof(cur));
            if (wqRound + 1 < 64) d.resumes++;
            d.reason = "wait-round-limit";
            cur[0] = SCM_WAITQ_RESUME;
            cur[1] = 1ULL;
            cur[2] = (ULONGLONG)callCtx;
        }

        if (d.active) d.lastElapsed = KeQueryInterruptTime()-d.start;
        KeReleaseMutex(&ext->SmcMutex, FALSE);

        if (finalX0 == SCM_X0_EBUSY) {
            d.busy++;
            SleepMs(30);
            continue;
        }
        resOut[0] = out[0];
        resOut[1] = out[1];
        resOut[2] = out[2];
        resOut[3] = out[3];
        LogFlightPost(ext, fseq, finalX0, out[1], out[2], &d);
        return finalX0;
    }

    resOut[0] = (ULONGLONG)SCM_X0_EBUSY;
    resOut[1] = resOut[2] = resOut[3] = 0;
    d.reason = "busy-limit";
    LogFlightPost(ext, fseq, SCM_X0_EBUSY, 0, 0, &d);
    return SCM_X0_EBUSY;
}

/* ---- SM8750 TZ SHM Bridge Helpers (matches QcTrEE.sys 0x14002dc30 & Linux qcom_tzmem) ---- */
static ULONGLONG CreateShmBridge(
    Y700_TREE_EXT *ext,
    ULONGLONG pa,
    ULONGLONG ipa,
    ULONGLONG size,
    ULONG numVmids,
    const ULONG *vmidPermPairs,
    ULONG tzPerm
) {
    if (ipa == 0) ipa = pa;
    if ((pa & 0xFFFull) == 0 && (ipa & 0xFFFull) == 0 && (size & 0xFFFull) == 0 &&
        numVmids >= 1 && numVmids <= 4 && vmidPermPairs != NULL) {
        ULONGLONG sizeAndFlags = size;
        ULONGLONG otherVmids = 0;
        ULONGLONG nsPerms = 0;
        BOOLEAN hasHlos = FALSE;

        for (ULONG i = 0; i < numVmids; i++) {
            ULONG vmid = vmidPermPairs[i * 2];
            ULONG perm = vmidPermPairs[i * 2 + 1] & 0x7u;
            if (vmid == 3u) {
                sizeAndFlags |= ((ULONGLONG)perm << 2) | 2ULL;
                hasHlos = TRUE;
            } else {
                otherVmids = (otherVmids << 16) | (ULONGLONG)(vmid & 0xFFFFu);
                nsPerms = (nsPerms << 3) | (ULONGLONG)perm;
            }
        }
        ULONG numOther = hasHlos ? (numVmids - 1u) : numVmids;
        sizeAndFlags |= ((ULONGLONG)numOther << 9);

        ULONGLONG smcArgs[10] = { 0 };
        smcArgs[0] = pa | nsPerms;
        smcArgs[1] = ipa | (ULONGLONG)(tzPerm & 0x7u);
        smcArgs[2] = sizeAndFlags;
        smcArgs[3] = otherVmids;

        ULONGLONG res[4] = { 0 };
        LONGLONG x0 = ExecuteSmcWithWaitq(ext, 0xB1, SCM_MP_SHM_BRIDGE_CREATE, 4u, smcArgs, res);
        if (x0 == 0 && res[1] == 0 && res[2] != 0) {
            DbgPrint("[Y700TrEE] ShmBridgeCreate(pa=0x%llX sz=0x%llX) -> REAL handle=0x%llX\n", pa, size, res[2]);
            return res[2];
        }
        DbgPrint("[Y700TrEE] ShmBridgeCreate(pa=0x%llX sz=0x%llX) TZ ret x0=%lld x1=0x%llX x2=0x%llX (using fallback handle)\n",
            pa, size, x0, res[1], res[2]);
    }

    LONG fake = InterlockedIncrement(&ext->NextFakeBridgeHandle);
    return 0x80000000ULL | (ULONGLONG)(ULONG)fake;
}

static VOID DeleteShmBridge(Y700_TREE_EXT *ext, ULONGLONG handle) {
    if (handle == 0 || (handle & 0x80000000ULL) != 0) return;
    ULONGLONG smcArgs[10] = { handle, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    ULONGLONG res[4] = { 0 };
    LONGLONG x0 = ExecuteSmcWithWaitq(ext, 0xB2, SCM_MP_SHM_BRIDGE_DELETE, 1u, smcArgs, res);
    DbgPrint("[Y700TrEE] ShmBridgeDelete(h=0x%llX) -> x0=%lld\n", handle, x0);
}

static NTSTATUS ForwardSyncCompletion(PDEVICE_OBJECT DevObj, PIRP Irp, PVOID Context) {
    UNREFERENCED_PARAMETER(DevObj);
    if (Irp->PendingReturned && Context) {
        KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS ForwardIrpSync(PDEVICE_OBJECT Lower, PIRP Irp) {
    KEVENT ev;
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, ForwardSyncCompletion, &ev, TRUE, TRUE, TRUE);
    NTSTATUS st = IoCallDriver(Lower, Irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
        st = Irp->IoStatus.Status;
    }
    return st;
}

static BOOLEAN NameContains(const UNICODE_STRING *u, const WCHAR *needle) {
    if (!u || !u->Buffer || u->Length == 0) return FALSE;
    USHORT nChars = u->Length / sizeof(WCHAR);
    USHORT mChars = 0;
    while (needle[mChars]) mChars++;
    if (mChars == 0 || mChars > nChars) return FALSE;
    for (USHORT i = 0; i <= nChars - mChars; i++) {
        BOOLEAN eq = TRUE;
        for (USHORT j = 0; j < mChars; j++) {
            WCHAR a = u->Buffer[i + j];
            WCHAR b = needle[j];
            if (a >= L'A' && a <= L'Z') a = (WCHAR)(a + 32);
            if (b >= L'A' && b <= L'Z') b = (WCHAR)(b + 32);
            if (a != b) { eq = FALSE; break; }
        }
        if (eq) return TRUE;
    }
    return FALSE;
}

static NTSTATUS DispatchCreate(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    SVC_KIND kind = SVC_PASSTHROUGH;
    if (sp->FileObject) {
        const UNICODE_STRING *fn = &sp->FileObject->FileName;
        if (NameContains(fn, L"memsharing"))       kind = SVC_MEMSHARING;
        else if (NameContains(fn, L"winsecapp"))   kind = SVC_WINSECAPP;
        else if (NameContains(fn, L"passthrough")) kind = SVC_PASSTHROUGH;
        else if (NameContains(fn, L"tree"))        kind = SVC_TREE;
        sp->FileObject->FsContext = (PVOID)(ULONG_PTR)kind;
        DbgPrint("[Y700TrEE] Create FileName='%wZ' -> kind=%u\n", fn, (ULONG)kind);
    }
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS DispatchClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS HandleMemSharing(Y700_TREE_EXT *ext, const TR_SERVICE_REQUEST *req, ULONGLONG *bytesWritten) {
    ULONG fn = req->FunctionCode & 0x7FFFu;
    *bytesWritten = 0;

    if (fn == 0 && req->InputBufferSize == 4 && req->OutputBufferSize == sizeof(MEMSHARE_ALLOC_OUT) &&
        req->InputBuffer && req->OutputBuffer) {
        ULONG reqSize = *(const ULONG *)req->InputBuffer;
        ULONG allocSize = (reqSize + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
        if (allocSize == 0) allocSize = PAGE_SIZE;

        PHYSICAL_ADDRESS low = { 0 }, high = { 0 }, boundary = { 0 };
        high.QuadPart = 0xFFFFFFFFULL;
        PVOID va = MmAllocateContiguousMemorySpecifyCache(allocSize, low, high, boundary, MmNonCached);
        if (!va) {
            DbgPrint("[Y700TrEE] MemShare Alloc(%u) FAILED\n", reqSize);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(va, allocSize);
        PHYSICAL_ADDRESS pa = MmGetPhysicalAddress(va);
        ULONGLONG pa64 = (ULONGLONG)pa.QuadPart;

        const ULONG hlosRw[2] = { 3u, 6u };
        ULONGLONG bh = CreateShmBridge(ext, pa64, pa64, (ULONGLONG)allocSize, 1u, hlosRw, 6u);

        KeWaitForSingleObject(&ext->SlotMutex, Executive, KernelMode, FALSE, NULL);
        for (ULONG i = 0; i < MAX_BRIDGE_SLOTS; i++) {
            if (ext->Slots[i].Va == NULL) {
                ext->Slots[i].Va = va;
                ext->Slots[i].AllocSize = allocSize;
                ext->Slots[i].Handle = bh;
                break;
            }
        }
        KeReleaseMutex(&ext->SlotMutex, FALSE);

        MEMSHARE_ALLOC_OUT *out = (MEMSHARE_ALLOC_OUT *)req->OutputBuffer;
        out->Va    = va;
        out->Size  = reqSize;
        out->Flags = 0;
        out->Pa    = pa64;
        *bytesWritten = sizeof(MEMSHARE_ALLOC_OUT);
        DbgPrint("[Y700TrEE] MemShare Alloc(%u -> 0x%X) -> VA=%p PA=0x%llX bh=0x%llX\n",
            reqSize, allocSize, va, pa64, bh);
        return STATUS_SUCCESS;
    }

    if (fn == 1 && req->InputBufferSize == sizeof(MEMSHARE_FREE_IN) && req->OutputBufferSize == 4 &&
        req->InputBuffer && req->OutputBuffer) {
        const MEMSHARE_FREE_IN *in = (const MEMSHARE_FREE_IN *)req->InputBuffer;
        if (in->Va) {
            ULONGLONG bh = 0;
            KeWaitForSingleObject(&ext->SlotMutex, Executive, KernelMode, FALSE, NULL);
            for (ULONG i = 0; i < MAX_BRIDGE_SLOTS; i++) {
                if (ext->Slots[i].Va == in->Va) {
                    bh = ext->Slots[i].Handle;
                    ext->Slots[i].Va = NULL;
                    ext->Slots[i].AllocSize = 0;
                    ext->Slots[i].Handle = 0;
                    break;
                }
            }
            KeReleaseMutex(&ext->SlotMutex, FALSE);
            DeleteShmBridge(ext, bh);
            MmFreeContiguousMemory(in->Va);
        }
        *(ULONG *)req->OutputBuffer = 0;
        *bytesWritten = 4;
        DbgPrint("[Y700TrEE] MemShare Free(VA=%p)\n", in->Va);
        return STATUS_SUCCESS;
    }

    if (fn == 2 && req->InputBufferSize == sizeof(SHM_BRIDGE_CREATE_IN) && req->OutputBufferSize == 0x10 &&
        req->InputBuffer && req->OutputBuffer) {
        const SHM_BRIDGE_CREATE_IN *in = (const SHM_BRIDGE_CREATE_IN *)req->InputBuffer;
        ULONGLONG bh = CreateShmBridge(ext, in->Pa, in->Ipa, (ULONGLONG)in->Size, in->NumVmids, in->VmidPermList, in->TzPerm);
        ULONGLONG *out = (ULONGLONG *)req->OutputBuffer;
        out[0] = 0ULL;
        out[1] = bh;
        *bytesWritten = 0x10;
        return STATUS_SUCCESS;
    }

    if (fn == 3 && req->InputBufferSize == 8 && req->OutputBufferSize == 4 &&
        req->InputBuffer && req->OutputBuffer) {
        ULONGLONG bh = *(const ULONGLONG *)req->InputBuffer;
        DeleteShmBridge(ext, bh);
        *(ULONG *)req->OutputBuffer = 0;
        *bytesWritten = 4;
        return STATUS_SUCCESS;
    }

    DbgPrint("[Y700TrEE] MemShare unexpected fn=%u in=%llu out=%llu\n",
        fn, (ULONGLONG)req->InputBufferSize, (ULONGLONG)req->OutputBufferSize);
    return STATUS_INVALID_PARAMETER;
}

static NTSTATUS DispatchDeviceControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    Y700_TREE_EXT *ext = (Y700_TREE_EXT *)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG ioctl = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    SVC_KIND kind = sp->FileObject ? (SVC_KIND)(ULONG_PTR)sp->FileObject->FsContext : SVC_PASSTHROUGH;

    if (ioctl == IOCTL_TR_GET_INFORMATION) {
        if (outLen < 12 || !Irp->AssociatedIrp.SystemBuffer) {
            Irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
            Irp->IoStatus.Information = 0;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_BUFFER_TOO_SMALL;
        }
        ULONG *info = (ULONG *)Irp->AssociatedIrp.SystemBuffer;
        info[0] = 1; /* Version = 1 */
        info[1] = 1; /* MajorVersion = 1 */
        info[2] = 0; /* MinorVersion = 0 */
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = 12;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    if (ioctl != IOCTL_TR_EXECUTE_FUNCTION) {
        DbgPrint("[Y700TrEE] Unknown IOCTL 0x%08X kind=%u in=%u out=%u\n", ioctl, (ULONG)kind, inLen, outLen);
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    if (inLen < sizeof(TR_SERVICE_REQUEST) || outLen < sizeof(TR_SERVICE_REQUEST_RESPONSE) || !Irp->AssociatedIrp.SystemBuffer) {
        Irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_PARAMETER;
    }

    TR_SERVICE_REQUEST req;
    RtlCopyMemory(&req, Irp->AssociatedIrp.SystemBuffer, sizeof(req));
    ULONG fn = req.FunctionCode & 0x7FFFu;

    NTSTATUS st = STATUS_INVALID_PARAMETER;
    ULONGLONG bytesWritten = 0;

    if (kind == SVC_MEMSHARING) {
        st = HandleMemSharing(ext, &req, &bytesWritten);
    } else if (kind == SVC_WINSECAPP) {
        DbgPrint("[Y700TrEE] WinSecApp call fn=%u in=%llu out=%llu -> STATUS_NOT_SUPPORTED\n",
            fn, (ULONGLONG)req.InputBufferSize, (ULONGLONG)req.OutputBufferSize);
        st = STATUS_NOT_SUPPORTED;
        bytesWritten = 0;
    } else if ((fn == 0 && req.InputBufferSize == sizeof(QC_SIP_IN) && req.OutputBufferSize == 0x20) ||
               (fn == 1 && req.InputBufferSize == sizeof(QC_SIP_IN) && req.OutputBufferSize == 0x18)) {
        if (req.InputBuffer && req.OutputBuffer) {
            QC_SIP_IN sip;
            RtlCopyMemory(&sip, req.InputBuffer, sizeof(sip));

            ULONGLONG *outArr = (ULONGLONG *)req.OutputBuffer;
            RtlZeroMemory(outArr, req.OutputBufferSize);

            /*
             * Guard Windows-only QSEOS buffer SMCs (0x3200xxxx with nargs > 0, e.g. 0x32000103 AppLookup
             * & 0x3200FF02 PIL RelocTable) on Y700 Android TrustZone. Zero-arg queries (0x3200010B, 0x3200010F)
             * are allowed and proven safe. Both qcscm.sys (0x140008574) and qcpil.sys (0x14004fb6c) cleanly
             * treat failure here as non-fatal and proceed immediately to publish SCMActivation & PIL!
             */
            if ((sip.SmcId & 0xFF000000u) == 0x32000000u && (sip.ArgInfo & 0xFu) != 0u) {
                DbgPrint("[Y700TrEE] Guarded Win-QSEOS buf SMC fn=%u smc=0x%08X arginfo=0x%X -> STATUS_NOT_FOUND\n",
                    fn, sip.SmcId, sip.ArgInfo);
                outArr[0] = (ULONGLONG)(LONGLONG)-2;
                st = STATUS_NOT_FOUND;
                bytesWritten = 0;
            } else {
                ULONGLONG smcRes[4] = { 0, 0, 0, 0 };
                LONGLONG x0 = ExecuteSmcWithWaitq(ext, fn, sip.SmcId, sip.ArgInfo, sip.Args, smcRes);

                LONG idx = InterlockedIncrement(&ext->CallCount);
                if (idx <= 120 || x0 != 0) {
                    DbgPrint("[Y700TrEE] #%ld fn=%u smc=0x%08X arginfo=0x%X a0=0x%llX a1=0x%llX -> x0=%lld x1=0x%llX x2=0x%llX\n",
                        idx, fn, sip.SmcId, sip.ArgInfo, sip.Args[0], sip.Args[1], x0, smcRes[1], smcRes[2]);
                }

                if (x0 == 0) {
                    if (fn == 0) {
                        /* SipSyscall: outArr[0] == 1ULL indicates SMC success */
                        outArr[0] = 1ULL;
                        outArr[1] = smcRes[1];
                        outArr[2] = smcRes[2];
                        outArr[3] = smcRes[3];
                    } else {
                        /* TzOsSyscall: qcscm.sys checks cbnz outArr[0], fail -> MUST be 0ULL! */
                        outArr[0] = 0ULL;
                        outArr[1] = smcRes[1];
                        outArr[2] = smcRes[2];
                    }
                    st = STATUS_SUCCESS;
                    bytesWritten = req.OutputBufferSize;
                } else {
                    outArr[0] = ((LONG)x0 == -2) ? smcRes[1] : (ULONGLONG)x0;
                    st = ((LONG)x0 < 0) ? (NTSTATUS)(LONG)x0 : STATUS_UNSUCCESSFUL;
                    bytesWritten = 0;
                }
            }
        }
    } else {
        DbgPrint("[Y700TrEE] Unexpected kind=%u fn=%u inSz=%llu outSz=%llu\n",
            (ULONG)kind, fn, (ULONGLONG)req.InputBufferSize, (ULONGLONG)req.OutputBufferSize);
        st = STATUS_INVALID_PARAMETER;
    }

    TR_SERVICE_REQUEST_RESPONSE *resp = (TR_SERVICE_REQUEST_RESPONSE *)Irp->AssociatedIrp.SystemBuffer;
    resp->Status = (ULONGLONG)(ULONG)st;
    resp->BytesWritten = bytesWritten;

    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = sizeof(TR_SERVICE_REQUEST_RESPONSE);
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

static NTSTATUS DispatchPnp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    Y700_TREE_EXT *ext = (Y700_TREE_EXT *)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    UCHAR minor = sp->MinorFunction;

    if (minor == IRP_MN_START_DEVICE) {
        NTSTATUS st = ForwardIrpSync(ext->Lower, Irp);
        if (NT_SUCCESS(st)) {
            /* Ensure TZ SHM Bridge is enabled (harmless if UEFI/XBL already enabled it) */
            ULONGLONG zeroArgs[10] = { 0 };
            ULONGLONG enRes[4] = { 0 };
            LONGLONG enX0 = ExecuteSmcWithWaitq(ext, 0xB0, SCM_MP_SHM_BRIDGE_ENABLE, 0u, zeroArgs, enRes);
            DbgPrint("[Y700TrEE] v3 SHM_BRIDGE_ENABLE(0x02000C1C) -> x0=%lld x1=0x%llX\n", enX0, enRes[1]);

            if (ext->TreeReg) IoSetDeviceInterfaceState(&ext->SymLinkTree, TRUE);
            if (ext->PassReg) IoSetDeviceInterfaceState(&ext->SymLinkPass, TRUE);
            if (ext->MemReg)  IoSetDeviceInterfaceState(&ext->SymLinkMem,  TRUE);
            if (ext->SecReg)  IoSetDeviceInterfaceState(&ext->SymLinkSec,  TRUE);
            DbgPrint("[Y700TrEE] v3 StartDevice OK! Enabled TrEE + PassThrough + MemSharing + WinSecApp!\n");
        }
        Irp->IoStatus.Status = st;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return st;
    }

    if (minor == IRP_MN_REMOVE_DEVICE) {
        if (ext->SecReg)  { IoSetDeviceInterfaceState(&ext->SymLinkSec,  FALSE); RtlFreeUnicodeString(&ext->SymLinkSec);  ext->SecReg  = FALSE; }
        if (ext->MemReg)  { IoSetDeviceInterfaceState(&ext->SymLinkMem,  FALSE); RtlFreeUnicodeString(&ext->SymLinkMem);  ext->MemReg  = FALSE; }
        if (ext->PassReg) { IoSetDeviceInterfaceState(&ext->SymLinkPass, FALSE); RtlFreeUnicodeString(&ext->SymLinkPass); ext->PassReg = FALSE; }
        if (ext->TreeReg) { IoSetDeviceInterfaceState(&ext->SymLinkTree, FALSE); RtlFreeUnicodeString(&ext->SymLinkTree); ext->TreeReg = FALSE; }
        if (ext->ExtArgVa) { MmFreeContiguousMemory(ext->ExtArgVa); ext->ExtArgVa = NULL; }
        IoSkipCurrentIrpStackLocation(Irp);
        NTSTATUS st = IoCallDriver(ext->Lower, Irp);
        IoDetachDevice(ext->Lower);
        IoDeleteDevice(DevObj);
        return st;
    }

    if (minor == IRP_MN_QUERY_REMOVE_DEVICE ||
        minor == IRP_MN_CANCEL_REMOVE_DEVICE ||
        minor == IRP_MN_QUERY_STOP_DEVICE ||
        minor == IRP_MN_CANCEL_STOP_DEVICE ||
        minor == IRP_MN_STOP_DEVICE ||
        minor == IRP_MN_SURPRISE_REMOVAL) {
        Irp->IoStatus.Status = STATUS_SUCCESS;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(ext->Lower, Irp);
}

static NTSTATUS DispatchPower(PDEVICE_OBJECT DevObj, PIRP Irp) {
    Y700_TREE_EXT *ext = (Y700_TREE_EXT *)DevObj->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(ext->Lower, Irp);
}

static NTSTATUS DispatchSysCtl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    Y700_TREE_EXT *ext = (Y700_TREE_EXT *)DevObj->DeviceExtension;
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(ext->Lower, Irp);
}

static NTSTATUS AddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo) {
    PDEVICE_OBJECT fdo = NULL;
    NTSTATUS st = IoCreateDevice(
        DriverObject,
        sizeof(Y700_TREE_EXT),
        NULL,
        FILE_DEVICE_UNKNOWN,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,
        &fdo
    );
    if (!NT_SUCCESS(st)) return st;

    Y700_TREE_EXT *ext = (Y700_TREE_EXT *)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(*ext));
    ext->Self = fdo;
    ext->Pdo  = Pdo;
    KeInitializeMutex(&ext->SmcMutex, 0);
    KeInitializeMutex(&ext->SlotMutex, 0);

    PHYSICAL_ADDRESS low = { 0 }, high = { 0 }, boundary = { 0 };
    high.QuadPart = 0xFFFFFFFFULL;
    ext->ExtArgVa = (ULONGLONG *)MmAllocateContiguousMemorySpecifyCache(
        PAGE_SIZE, low, high, boundary, MmNonCached);
    if (ext->ExtArgVa) {
        RtlZeroMemory(ext->ExtArgVa, PAGE_SIZE);
        ext->ExtArgPa = MmGetPhysicalAddress(ext->ExtArgVa);
    }

    ext->Lower = IoAttachDeviceToDeviceStack(fdo, Pdo);
    if (!ext->Lower) {
        if (ext->ExtArgVa) MmFreeContiguousMemory(ext->ExtArgVa);
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }

    UNICODE_STRING refTree, refPass, refMem, refSec;
    RtlInitUnicodeString(&refTree, L"TrEE");
    RtlInitUnicodeString(&refPass, L"PassThrough");
    RtlInitUnicodeString(&refMem,  L"MemSharing");
    RtlInitUnicodeString(&refSec,  L"WinSecApp");

    if (NT_SUCCESS(IoRegisterDeviceInterface(Pdo, &GUID_TREE_INTERFACE,        &refTree, &ext->SymLinkTree))) ext->TreeReg = TRUE;
    if (NT_SUCCESS(IoRegisterDeviceInterface(Pdo, &GUID_PASSTHROUGH_INTERFACE, &refPass, &ext->SymLinkPass))) ext->PassReg = TRUE;
    if (NT_SUCCESS(IoRegisterDeviceInterface(Pdo, &GUID_MEMSHARING_INTERFACE,  &refMem,  &ext->SymLinkMem)))  ext->MemReg  = TRUE;
    if (NT_SUCCESS(IoRegisterDeviceInterface(Pdo, &GUID_WINSECAPP_INTERFACE,   &refSec,  &ext->SymLinkSec)))  ext->SecReg  = TRUE;

    fdo->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;

    DbgPrint("[Y700TrEE] v3 AddDevice OK (Tree=%u Pass=%u Mem=%u Sec=%u)\n",
        ext->TreeReg, ext->PassReg, ext->MemReg, ext->SecReg);
    return STATUS_SUCCESS;
}

static VOID DriverUnload(PDRIVER_OBJECT DriverObject) {
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverUnload = DriverUnload;
    DriverObject->DriverExtension->AddDevice = AddDevice;

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = DispatchCreate;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = DispatchClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]        = DispatchClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DispatchDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP]            = DispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER]          = DispatchPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = DispatchSysCtl;

    DbgPrint("[Y700TrEE] v3 DriverEntry OK\n");
    return STATUS_SUCCESS;
}
