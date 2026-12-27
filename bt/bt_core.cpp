/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C++17 WCN7860 Bluetooth Core: Shared WCN Rails, BT_EN, QUP2 SE6 GENI UART (3.2 Mbps), QCA Rampatch+NVM, H4 TX/RX */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {
int __cdecl _vsnprintf(char *buffer, size_t count, const char *format, va_list argptr);
void *__cdecl memcpy(void *dst, const void *src, size_t n);
}
inline void *operator new(size_t, void *p) noexcept { return p; }

#include "bridge.h"
#include "core/BtHw.h"
#include "core/BtBringup.h"
#include "core/Sm8750SpmiObserver.h"
#include "core/Sm8750Rpmh.h"
#include "core/Sm8750WcnRails.h"

using namespace sm8750bt;
using sm8750spmi::Window;

struct BtCore {
    BtOsOps os;
    uint8_t bdAddr[6];
    bool ready;
    bool stopping;

    /* SPMI & RPMh */
    sm8750spmi::Arbiter spmiArb;
    bool spmiReady;
    bool cmdDbLoaded;
    uint32_t railAddr[SM8750_WCN_RAIL_COUNT];
    volatile uint32_t wcnState;
    volatile uint32_t wcnOwner;
    uint32_t appliedPmuFields;
    Sm8750WcnRails wcn;
    sm8750bt::BtEnInfo btEn;
    bool btEnRead;
    volatile uint32_t *chnlVa;

    /* Bring-up & runtime GENI UART H4 */
    Bringup bringup;
    Hw hw;
    uint8_t nvmBuf[kNvmMaxBytes];
    uint8_t *fwCache;
    uint32_t fwCacheBytes;
    char fwCacheName[32];

    uint8_t rawRxBuf[1024];
    H4Decoder rxDec;
    uint8_t txScratch[2080];

    /* Stats & log */
    uint64_t txCmds, txAcls, rxEvents, rxAcls, txBytes, rxBytes, rxDrops;
    int32_t  bootRc;
    int32_t  bootStep;
    uint32_t logLen;
    char     log[Y7BT_LOG_CAP];
};

static void logf(BtCore *d, const char *fmt, ...) {
    if (!d || d->logLen + 2u >= Y7BT_LOG_CAP) return;
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf(d->log + d->logLen, Y7BT_LOG_CAP - d->logLen - 1u, fmt, ap);
    va_end(ap);
    if (n > 0) {
        uint32_t add = (uint32_t)n;
        if (add > Y7BT_LOG_CAP - 1u - d->logLen) add = Y7BT_LOG_CAP - 1u - d->logLen;
        d->logLen += add;
    } else if (n < 0) {
        d->logLen = Y7BT_LOG_CAP - 1u;
    }
    d->log[d->logLen] = '\0';
}

static inline uint32_t rreg(BtCore *d, unsigned idx, uint32_t off) { return d->os.rd32(d->os.ctx, idx, off); }
static inline void wreg(BtCore *d, unsigned idx, uint32_t off, uint32_t val) { d->os.wr32(d->os.ctx, idx, off, val); }

/* ---------------- SPMI Observer & Owner Channel ---------------- */
static uint32_t spmiRd(void *ctx, Window w, uint32_t off) {
    BtCore *d = static_cast<BtCore *>(ctx);
    uint32_t base = (w == Window::core) ? 0x00000u : (w == Window::cnfg) ? 0x2D000u : 0x40000u;
    return rreg(d, BT_REG_SPMI, base + off);
}
static void spmiWr(void *ctx, Window w, uint32_t off, uint32_t v) {
    BtCore *d = static_cast<BtCore *>(ctx);
    if (w == Window::obsv) wreg(d, BT_REG_SPMI, 0x40000u + off, v);
}
static void spmiDelay(void *ctx, unsigned us) { static_cast<BtCore *>(ctx)->os.delay_us(static_cast<BtCore *>(ctx)->os.ctx, us); }
static sm8750spmi::Io makeSpmiIo(BtCore *d) { return { d, spmiRd, spmiWr, spmiDelay }; }

static bool ensureSpmi(BtCore *d) {
    if (d->spmiReady) return true;
    d->spmiArb = sm8750spmi::spmiArbiter(makeSpmiIo(d));
    d->spmiReady = d->spmiArb.v7;
    return d->spmiReady;
}

static int spmiWriteOwnerByte(BtCore *d, int apid, uint8_t reg, uint8_t value) {
    if (apid < 0) return -19;
    if (!d->chnlVa) {
        uint64_t pa = kSpmiChnls + uint64_t(kChnlStride) * uint32_t(apid);
        d->chnlVa = d->os.map_io(d->os.ctx, pa, 0x1000u, 1);
        if (!d->chnlVa) return -12;
    }
    /* SPMI v7 owner channel extended write long (opcode 0, reg << 4, 0 = 1 byte) */
    d->os.wr_io32(d->chnlVa, kChnlWdata0, uint32_t(value));
    uint32_t cmd = (uint32_t(kOpExtWrite) << 27) | (uint32_t(reg) << 4) | 0u;
    d->os.wr_io32(d->chnlVa, kChnlCmd, cmd);
    uint32_t st = 0;
    for (unsigned i = 0; i < 1000u; ++i) {
        st = d->os.rd_io32(d->chnlVa, kChnlStatus);
        if (st & 1u) break;
        d->os.delay_us(d->os.ctx, 1);
    }
    bool ok = (st & 1u) && !(st & 0x0eu);
    logf(d, "  SPMI write BT_EN(apid=%d) reg=0x%02X val=0x%02X st=0x%08X (%s)\r\n",
         apid, reg, value, st, ok ? "OK" : "FAIL");
    return ok ? 0 : -5;
}

/* ---------------- cmd-db & RPMh DRV-2 ---------------- */
struct BtCmdDbCtx { BtCore *d; volatile uint32_t *va; };
static uint32_t btCmdDbRd(void *ctx, uint32_t off) {
    BtCmdDbCtx *c = static_cast<BtCmdDbCtx *>(ctx);
    return c->d->os.rd_io32(c->va, off);
}

static void loadCmdDb(BtCore *d) {
    if (d->cmdDbLoaded) return;
    Sm8750CmdDb *db = static_cast<Sm8750CmdDb *>(d->os.alloc_np(d->os.ctx, sizeof(Sm8750CmdDb)));
    if (!db) { logf(d, "cmd-db alloc failed\r\n"); return; }
    volatile uint32_t *va = d->os.map_io(d->os.ctx, kCmdDb, (uint32_t)kCmdDbBytes, 0);
    if (!va) { d->os.free_np(d->os.ctx, db); logf(d, "cmd-db map failed\r\n"); return; }
    BtCmdDbCtx ctx = { d, va };
    Sm8750RpmhIo dbIo = { &ctx, btCmdDbRd, nullptr, nullptr };
    int rc = Sm8750CmdDbCopy(&dbIo, db);
    d->os.unmap_io(d->os.ctx, va, (uint32_t)kCmdDbBytes);
    if (rc != Sm8750RpmhOk) {
        logf(d, "Sm8750CmdDbCopy failed rc=%d\r\n", rc);
        d->os.free_np(d->os.ctx, db);
        return;
    }
    for (unsigned i = 0; i < SM8750_WCN_VOTED_RAILS; ++i) {
        uint32_t addr = 0;
        if (Sm8750CmdDbVrm(db, sm8750_wcn_rail_table[i].cmd_db, &addr) == Sm8750RpmhOk) {
            d->railAddr[i] = addr;
        } else {
            d->railAddr[i] = 0;
        }
    }
    d->os.free_np(d->os.ctx, db);
    logf(d, "cmd-db VRM addrs: %s=0x%X %s=0x%X %s=0x%X %s=0x%X %s=0x%X %s=0x%X\r\n",
         sm8750_wcn_rail_table[0].cmd_db, d->railAddr[0],
         sm8750_wcn_rail_table[1].cmd_db, d->railAddr[1],
         sm8750_wcn_rail_table[2].cmd_db, d->railAddr[2],
         sm8750_wcn_rail_table[3].cmd_db, d->railAddr[3],
         sm8750_wcn_rail_table[4].cmd_db, d->railAddr[4],
         sm8750_wcn_rail_table[5].cmd_db, d->railAddr[5]);
    d->cmdDbLoaded = true;
}

static uint32_t rscRd(void *ctx, uint32_t off) { return rreg(static_cast<BtCore *>(ctx), BT_REG_RSC, off); }
static void rscWr(void *ctx, uint32_t off, uint32_t val) { wreg(static_cast<BtCore *>(ctx), BT_REG_RSC, off, val); }
static void rscDelay(void *ctx, unsigned us) { static_cast<BtCore *>(ctx)->os.delay_us(static_cast<BtCore *>(ctx)->os.ctx, us); }

static int wcnPmicCb(void *ctx, uint16_t ppid, uint8_t *status, uint8_t *enable, uint8_t *mode, uint16_t *mv) {
    BtCore *d = static_cast<BtCore *>(ctx);
    if (!ensureSpmi(d)) return -19;
    sm8750spmi::Io io = makeSpmiIo(d);
    sm8750spmi::Apid found = sm8750spmi::spmiFindApid(io, d->spmiArb, ppid);
    if (found.apid < 0) return -19;
    uint8_t regs[7] = {};
    if (sm8750spmi::spmiRead(io, found.apid, 0x08, status, 1) != sm8750spmi::ReadResult::ok) return -5;
    if (sm8750spmi::spmiRead(io, found.apid, 0x40, regs, 7) != sm8750spmi::ReadResult::ok) return -5;
    *mv = uint16_t(uint16_t(regs[0]) | (uint16_t(regs[1]) << 8));
    *mode = regs[5];
    *enable = regs[6];
    return 0;
}

static int wcnVrmCb(void *ctx, const char *res, const Sm8750WcnVrmCmd *cmds, unsigned count) {
    BtCore *d = static_cast<BtCore *>(ctx);
    uint32_t base = 0;
    uint16_t ppid = 0;
    for (unsigned i = 0; i < SM8750_WCN_VOTED_RAILS; ++i) {
        bool eq = true;
        for (unsigned k = 0; k < 8; ++k) {
            if (sm8750_wcn_rail_table[i].cmd_db[k] != res[k]) { eq = false; break; }
            if (!res[k]) break;
        }
        if (eq) { base = d->railAddr[i]; ppid = d->wcn.rail[i].ppid; break; }
    }
    if (!base || !count || count > 3) return -19;
    d->appliedPmuFields = 0;
    Sm8750WcnVrmCmd needed[3];
    if (ppid) {
        uint8_t st = 0, en = 0, md = 0; uint16_t mv = 0;
        if (wcnPmicCb(d, ppid, &st, &en, &md, &mv) == 0) {
            unsigned n = 0;
            for (unsigned i = 0; i < count; ++i) {
                if ((cmds[i].reg == Sm8750WcnVrmVoltage && mv < cmds[i].value) ||
                    (cmds[i].reg == Sm8750WcnVrmMode && md < cmds[i].value) ||
                    (cmds[i].reg == Sm8750WcnVrmEnable && !(en & 0x80u))) needed[n++] = cmds[i];
            }
            cmds = needed;
            count = n;
        }
    }
    if (!count) {
        logf(d, "  RPMh %s: already satisfied\r\n", res);
        return 0;
    }
    Sm8750RpmhCmd batch[3];
    for (unsigned i = 0; i < count; ++i) {
        if (cmds[i].reg == Sm8750WcnVrmEnable && cmds[i].value != 1u) return -45;
        batch[i].addr = base + cmds[i].reg;
        batch[i].data = cmds[i].value;
    }
    Sm8750RpmhIo rscIo = { d, rscRd, rscWr, rscDelay };
    Sm8750RpmhResult rr = {};
    int rc = Sm8750RpmhWriteActive(&rscIo, batch, count, (1u << count) - 1u, &rr);
    if (!rc) {
        for (unsigned i = 0; i < count; ++i) d->appliedPmuFields |= 1u << (cmds[i].reg / 4u);
    }
    logf(d, "  RPMh %s (0x%X, %u cmds): rc=%d step=%u tcs=%u\r\n", res, base, count, rc, rr.step, rr.tcs);
    return rc;
}

static int wcnPmicTypeCb(void *ctx, uint16_t ppid, uint8_t *type) {
    BtCore *d = static_cast<BtCore *>(ctx);
    if (!ensureSpmi(d)) return -19;
    sm8750spmi::Io io = makeSpmiIo(d);
    sm8750spmi::Apid found = sm8750spmi::spmiFindApid(io, d->spmiArb, ppid);
    if (found.apid < 0) return -19;
    return sm8750spmi::spmiRead(io, found.apid, 0x04, type, 1) == sm8750spmi::ReadResult::ok ? 0 : -5;
}

static void wcnSleepCb(void *ctx, unsigned ms) { static_cast<BtCore *>(ctx)->os.sleep_ms(static_cast<BtCore *>(ctx)->os.ctx, ms); }
static void wcnNoopLock(void *) {}

/* ---------------- BtBringup Hw Callbacks ---------------- */
static unsigned mapWin(unsigned win) {
    switch (win) {
    case kWinGcc:  return BT_REG_GCC;
    case kWinTlmm: return BT_REG_TLMM;
    case kWinSe:   return BT_REG_SE6;
    case kWinQup:  return BT_REG_QUP2;
    default:       return BT_REG_COUNT;
    }
}
static uint32_t hwRead(void *ctx, unsigned win, uint32_t off) {
    return rreg(static_cast<BtCore *>(ctx), mapWin(win), off);
}
static void hwWrite(void *ctx, unsigned win, uint32_t off, uint32_t val, const char *) {
    wreg(static_cast<BtCore *>(ctx), mapWin(win), off, val);
}
static void hwUdelay(void *ctx, unsigned us) { static_cast<BtCore *>(ctx)->os.delay_us(static_cast<BtCore *>(ctx)->os.ctx, us); }
static void hwMsleep(void *ctx, unsigned ms) { static_cast<BtCore *>(ctx)->os.sleep_ms(static_cast<BtCore *>(ctx)->os.ctx, ms); }
static uint64_t hwNowUs(void *ctx) { return static_cast<BtCore *>(ctx)->os.now_us(static_cast<BtCore *>(ctx)->os.ctx); }
static int hwVoteLock(void *, int) { return 0; }
static int hwPmuLock(void *, int) { return 0; }

static int hwRailsGet(void *ctx) {
    BtCore *d = static_cast<BtCore *>(ctx);
    /*
     * Under AuxiliaryOS / Qualcomm PEP (qcpep8750.sys) + active Wi-Fi 7 (qcwlancol8480.sys),
     * PEP owns apps RSC DRV-2 (0x16520000) and all 6 WCN7860 shared rails are already powered
     * (with SMPS rails in AUTO/NPM mode). Check all 6 voted rails read-only via SPMI observer
     * first so we never collide with PEP on DRV-2 when the rails are already up!
     */
    if (ensureSpmi(d)) {
        Sm8750WcnRailsOps roOps = { d, wcnVrmCb, wcnPmicCb, wcnPmicTypeCb, wcnSleepCb, wcnNoopLock, wcnNoopLock, nullptr };
        Sm8750WcnRails probe = {};
        probe.state = &d->wcnState;
        probe.lock = &d->wcnOwner;
        probe.tag = Sm8750WcnTagBt;
        probe.ops = &roOps;
        bool allUp = true;
        for (unsigned i = 0; i < SM8750_WCN_RAIL_COUNT; ++i) {
            if (!sm8750_wcn_rail_table[i].order) continue;
            uint16_t ppid = sm8750_wcn_rail_ppid(&probe, i);
            uint8_t st = 0, en = 0, md = 0;
            uint16_t mv = 0;
            int prc = ppid ? wcnPmicCb(d, ppid, &st, &en, &md, &mv) : -19;
            logf(d, "  SPMI observe %s (ppid=0x%03X): rc=%d en=0x%02X md=%u mv=%u st=0x%02X\r\n",
                 sm8750_wcn_rail_table[i].cmd_db, ppid, prc, en, md, mv, st);
            if (prc != 0 || !(en & 0x80u) || mv < 800u) {
                allUp = false;
            }
        }
        if (allUp) {
            d->wcnState |= uint32_t(SM8750_WCN_UP | SM8750_WCN_BT);
            logf(d, "Rails: all 6 WCN7860 rails already enabled (skipping DRV-2 writes)\r\n");
            return 0;
        }
    }

#if defined(Y700_IRQ_TRANSPORT)
    // The W1 bus is used only on AuxiliaryOS with PEP. A missing shared rail
    // must stop bring-up, not fall through to an uncoordinated RPMh transfer.
    logf(d, "W1: shared WCN rails not confirmed, no DRV-2 transaction\r\n");
    return -19;
#else
    loadCmdDb(d);
    int rc = -5;
    for (int attempt = 0; attempt < 3; ++attempt) {
        Sm8750WcnRailsOps wops = { d, wcnVrmCb, wcnPmicCb, wcnPmicTypeCb, wcnSleepCb, wcnNoopLock, wcnNoopLock, nullptr };
        d->wcn = {};
        d->wcn.state = &d->wcnState;
        d->wcn.lock = &d->wcnOwner;
        d->wcn.tag = Sm8750WcnTagBt;
        d->wcn.ops = &wops;
        d->wcn.retained_vote_fields = &d->appliedPmuFields;
        rc = sm8750_wcn_rails_get(&d->wcn, SM8750_WCN_BT);
        logf(d, "Rails[%d]: sm8750_wcn_rails_get rc=%d step=%d err=%d\r\n", attempt, rc, d->wcn.step, d->wcn.error);
        if (rc == 0) break;
        d->os.sleep_ms(d->os.ctx, 250);
    }
    return rc;
#endif
}

static unsigned hwRailsPut(void *ctx, bool) {
    /* NEVER release shared WCN7860 PMU rails so Wi-Fi stays 100% undisturbed! */
    BtCore *d = static_cast<BtCore *>(ctx);
    d->wcnState &= ~uint32_t(SM8750_WCN_BT);
    return d->wcnState;
}

static int hwBtEnInfo(void *ctx, BtEnInfo *out) {
    BtCore *d = static_cast<BtCore *>(ctx);
    if (!ensureSpmi(d)) return -19;
    if (!d->btEnRead) {
        sm8750spmi::Io io = makeSpmiIo(d);
        sm8750spmi::Apid id = sm8750spmi::spmiFindApid(io, d->spmiArb, kBtEnPpid);
        d->btEn.apid = id.apid;
        d->btEn.owner = id.owner;
        if (id.apid < 0) return -19;
        uint8_t two[2] = {};
        if (sm8750spmi::spmiRead(io, id.apid, kPgType, two, 2) != sm8750spmi::ReadResult::ok) return -5;
        d->btEn.type = two[0];
        d->btEn.subtype = two[1];
        d->btEnRead = true;
        logf(d, "BT_EN (PPID 0x%03X): apid=%d owner=EE%u type=0x%02X subtype=0x%02X\r\n",
             kBtEnPpid, d->btEn.apid, d->btEn.owner, d->btEn.type, d->btEn.subtype);
    }
    *out = d->btEn;
    return 0;
}

static int hwPmicRead(void *ctx, uint8_t reg, uint8_t *val, unsigned bytes) {
    BtCore *d = static_cast<BtCore *>(ctx);
    if (!d->btEnRead || d->btEn.apid < 0) return -19;
    return sm8750spmi::spmiRead(makeSpmiIo(d), d->btEn.apid, reg, val, bytes) == sm8750spmi::ReadResult::ok ? 0 : -5;
}

static int hwPmicWrite(void *ctx, uint8_t reg, uint8_t val) {
    BtCore *d = static_cast<BtCore *>(ctx);
    bool allowed = (reg == kPgMode || reg == kPgVin || reg == kPgPull || reg == kPgOutSrc || reg == kPgEn);
    if (!allowed || !d->btEnRead || d->btEn.owner != 0) return -13;
    return spmiWriteOwnerByte(d, d->btEn.apid, reg, val);
}

static bool hwCancelled(void *ctx) { return static_cast<BtCore *>(ctx)->stopping; }
static void hwStep(void *ctx, int step, const char *what) {
    logf(static_cast<BtCore *>(ctx), "[step %d] %s\r\n", step, what);
}

/* ---------------- Firmware Reader (C:\Y700Bt\fw\) ---------------- */
static void fwDrop(BtCore *d) {
    if (d->fwCache) { d->os.free_np(d->os.ctx, d->fwCache); d->fwCache = nullptr; }
    d->fwCacheBytes = 0;
    d->fwCacheName[0] = '\0';
}

static int fwSizeCb(void *ctx, const char *name, uint32_t *bytes) {
    BtCore *d = static_cast<BtCore *>(ctx);
    uint32_t sz = d->os.file_size(d->os.ctx, name);
    logf(d, "FW stat %s -> %u B\r\n", name, sz);
    if (!sz) return -2;
    *bytes = sz;
    return 0;
}

static int fwReadCb(void *ctx, const char *name, uint32_t offset, uint8_t *to, uint32_t n) {
    BtCore *d = static_cast<BtCore *>(ctx);
    bool same = true;
    for (unsigned i = 0; i < sizeof(d->fwCacheName); ++i) {
        if (d->fwCacheName[i] != name[i]) { same = false; break; }
        if (!name[i]) break;
    }
    if (!same || !d->fwCache) {
        fwDrop(d);
        uint32_t sz = d->os.file_size(d->os.ctx, name);
        if (!sz || sz > kFirmwareMaxBytes) return -2;
        uint8_t *buf = static_cast<uint8_t *>(d->os.alloc_np(d->os.ctx, sz));
        if (!buf) return -12;
        if (d->os.file_read(d->os.ctx, name, 0, buf, sz) != 0) {
            d->os.free_np(d->os.ctx, buf);
            return -5;
        }
        d->fwCache = buf;
        d->fwCacheBytes = sz;
        for (unsigned i = 0; i + 1 < sizeof(d->fwCacheName) && name[i]; ++i) {
            d->fwCacheName[i] = name[i];
            d->fwCacheName[i + 1] = '\0';
        }
    }
    if (offset + n > d->fwCacheBytes) return -22;
    memcpy(to, d->fwCache + offset, n);
    return 0;
}

static Options makeBtOptions(BtCore *d) {
    Options o;
    o.level = 4;
    o.release = false;
    o.setup.operBaud = kOperBaud;
    o.setup.peri = true;
    o.setup.resetFirst = true;
    o.setup.ibs = 0;
    o.setup.deepSleep = 0;
    o.setup.address = d->bdAddr;
    return o;
}

extern "C" {

#if defined(Y700_IRQ_TRANSPORT)
// The S0 path retains the receiver. Check GCC first after the power boundary.
// Never read a collapsed wrapper, or cancel/restart a receiver holding the
// packet which triggered this transition.
int bt_core_retention(BtCore *core) {
    if (!core || !core->ready) return kBtArgument;
    for (unsigned attempt=0; attempt<200; ++attempt) {
        uint32_t vote=rreg(core,BT_REG_GCC,kGccQup2Vote);
        bool on=vote!=UINT32_MAX && (vote&kVoteBits)==kVoteBits;
        for (unsigned i=0; i<kBranchCount && on; ++i) {
            uint32_t cbcr=rreg(core,BT_REG_GCC,kBranches[i].cbcr);
            on=cbcr!=UINT32_MAX && branchRuns(kBranches[i],cbcr,vote,true);
        }
        if (on) {
            uint32_t rev=rreg(core,BT_REG_SE6,geni::kFwRevision);
            if (rev==UINT32_MAX || geni::decodeFwRevision(rev).protocol!=geni::kProtoUart)
                return kBtProtocol;
            uint32_t status=rreg(core,BT_REG_SE6,geni::kGeniStatus);
            if (status==UINT32_MAX || !(status&geni::kSCmdActive)) return kBtFifo;
            return 0;
        }
        core->os.delay_us(core->os.ctx,10);
    }
    return kBtBranch;
}

void bt_core_abandon(BtCore *core) {
    if (!core) return;
    // Irrecoverable loss of ownership. Free software state on destroy, with
    // no more writes to UART, shared clocks, PMIC or TLMM in the stop path.
    core->stopping=true;
    core->ready=false;
    core->bringup.up=false;
    core->bringup.uart.clocked=false;
    core->bringup.power.high=false;
}
#endif

BtCore *bt_core_create(const BtOsOps *ops, const uint8_t bd_addr[6]) {
    if (!ops || !ops->alloc_np) return nullptr;
    void *mem = ops->alloc_np(ops->ctx, sizeof(BtCore));
    if (!mem) return nullptr;
    uint8_t *p = static_cast<uint8_t *>(mem);
    for (size_t i = 0; i < sizeof(BtCore); ++i) p[i] = 0;
    BtCore *c = ::new (mem) BtCore();
    c->os = *ops;
    for (unsigned i = 0; i < 6; ++i) c->bdAddr[i] = bd_addr[i];
    c->hw = { c, hwRead, hwWrite, hwUdelay, hwMsleep, hwNowUs, hwVoteLock, hwPmuLock,
              hwRailsGet, hwRailsPut, hwBtEnInfo, hwPmicRead, hwPmicWrite, hwCancelled, hwStep };
    return c;
}

void bt_core_destroy(BtCore *core) {
    if (!core) return;
    bt_core_stop(core);
    if (core->chnlVa) { core->os.unmap_io(core->os.ctx, core->chnlVa, 0x1000u); core->chnlVa = nullptr; }
    BtOsOps os = core->os;
    core->~BtCore();
    os.free_np(os.ctx, core);
}

int bt_core_start(BtCore *core) {
    if (!core) return -22;
    if (core->ready) return 0;
    core->stopping = false;
    core->logLen = 0;
    core->log[0] = '\0';
    core->rxDec.reset();

    uint64_t t0 = core->os.now_us(core->os.ctx);
    Options opt = makeBtOptions(core);
    FwIo fio = { core, fwSizeCb, fwReadCb };
    int rc = bringUp(core->bringup, core->hw, opt, fio, core->nvmBuf, sizeof(core->nvmBuf));
    fwDrop(core);

    core->bootRc = rc;
    core->bootStep = core->bringup.step;
    if (rc != kBtOk) {
        logf(core, "BT BRING-UP FAILED rc=%d (%s) step=%d setupErr=%d (%s)\r\n",
             rc, bringupErrorName(rc), core->bringup.step,
             core->bringup.setup.error, setupErrorName(core->bringup.setup.error));
        core->ready = false;
        return rc;
    }

    /* Switch GENI UART RX into raw byte capture for our runtime H4Decoder (handles BOTH Event & ACL!) */
    core->bringup.port.raw = core->rawRxBuf;
    core->bringup.port.rawCap = sizeof(core->rawRxBuf);
    core->bringup.port.rawHave = 0;
    core->rxDec.reset();
    core->ready = true;

    const SetupResult &sr = core->bringup.setup;
    logf(core, "BT READY in %llu ms! SoC=0x%08X ROM=0x%04X Board=0x%04X Baud=%u\r\n",
         (unsigned long long)((core->os.now_us(core->os.ctx) - t0) / 1000ull),
         sr.version.soc, sr.version.rom, sr.boardId, core->bringup.port.baud);
    logf(core, "  Rampatch=%s NVM=%s Build=\"%s\"\r\n", sr.rampatch, sr.nvm, sr.build);
    logf(core, "  HCI=0x%02X LMP=0x%02X Mfr=0x%04X BD_ADDR=%02X:%02X:%02X:%02X:%02X:%02X\r\n",
         sr.local.hci, sr.local.lmp, sr.local.manufacturer,
         core->bdAddr[0], core->bdAddr[1], core->bdAddr[2],
         core->bdAddr[3], core->bdAddr[4], core->bdAddr[5]);
    return 0;
}

void bt_core_stop(BtCore *core) {
    if (!core) return;
    core->stopping = true;
    core->ready = false;
    fwDrop(core);
    if (core->bringup.up || core->bringup.uart.clocked || core->bringup.power.high) {
        Options opt = makeBtOptions(core);
        safeOff(core->bringup, core->hw, opt);
    }
    core->bringup.port.raw = nullptr;
    core->bringup.port.rawHave = 0;
}

// The same serialized transport owner calls both TX and RX. portSend can poll the
// RX FIFO while waiting for TX room or completion, including on a TX timeout.
// Feed those bytes to the persistent H4 decoder before reusing the raw buffer.
static size_t consumeRaw(BtCore *core) {
    Port &p = core->bringup.port;
    const size_t count = p.rawHave;
    if (!count) return 0;
    core->rxBytes += count;
    core->rxDec.feed(core->rawRxBuf, count, [core](uint8_t type, const uint8_t *pkt, size_t len) {
        if (!pkt || !len) return; /* ignore IBS bytes */
        if (type == kH4Event) core->rxEvents++;
        else if (type == kH4Acl) core->rxAcls++;
        else { core->rxDrops++; return; }
        if (core->os.on_rx_hci) core->os.on_rx_hci(core->os.ctx, type, pkt, (uint32_t)len);
    });
    p.rawHave = 0;
    return count;
}

int bt_core_send_hci(BtCore *core, uint8_t pkt_type, const uint8_t *data, uint32_t len) {
    if (!core || !core->ready || !data || !len || len >= sizeof(core->txScratch)) return -22;
    core->txScratch[0] = pkt_type;
    memcpy(core->txScratch + 1u, data, len);
    int rc = portSend(core->bringup.port, core->txScratch, size_t(len) + 1u, 1000u);
    (void)consumeRaw(core);
    if (rc == 0) {
        core->txBytes += uint64_t(len) + 1u;
        if (pkt_type == kH4Command) core->txCmds++;
        else if (pkt_type == kH4Acl) core->txAcls++;
    }
    return rc;
}

int bt_core_poll_rx(BtCore *core) {
    if (!core || !core->ready) return 0;
    Port &p = core->bringup.port;
    const size_t saved = consumeRaw(core);
    (void)portPoll(p);
    return (saved + consumeRaw(core)) != 0;
}

void bt_core_get_status(BtCore *core, Y7BtStatus *out) {
    if (!core || !out) return;
    out->version   = Y700_BT_ABI_VERSION;
    out->boot_rc   = core->bootRc;
    out->boot_step = core->bootStep;
    out->ready     = core->ready ? 1u : 0u;
    out->baud      = core->bringup.port.baud;
    out->soc_ver   = core->bringup.setup.version.soc;
    out->rom_ver   = core->bringup.setup.version.rom;
    out->board_id  = core->bringup.setup.boardId;
    for (unsigned i = 0; i < 6; ++i) out->bd_addr[i] = core->bdAddr[i];
    for (unsigned i = 0; i < 63 && core->bringup.setup.build[i]; ++i) {
        out->build_info[i] = core->bringup.setup.build[i];
        out->build_info[i + 1] = '\0';
    }
    out->tx_cmds   = core->txCmds;
    out->tx_acls   = core->txAcls;
    out->rx_events = core->rxEvents;
    out->rx_acls   = core->rxAcls;
    out->tx_bytes  = core->txBytes;
    out->rx_bytes  = core->rxBytes;
    out->rx_drops  = core->rxDrops;
    out->log_len   = core->logLen;
    if (core->logLen) memcpy(out->log, core->log, core->logLen);
}

} /* extern "C" */
