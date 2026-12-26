/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C++17 WCN7860 Wi-Fi 7 Core: Levels 1-8 (PMU, PCIe0, SMMU, MHI, QMI, CE/HTT/HTC/WMI, STA, WPA2-PSK, 802.3 DP) */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {
int __cdecl _vsnprintf(char *buffer, size_t count, const char *format, va_list argptr);
void *__cdecl memcpy(void *dst, const void *src, size_t n);
}

#include "bridge.h"
#include "core/WifiHw.h"
#include "core/WifiPhySeq.h"
#include "core/WifiSurvey.h"
#include "core/WifiBringup.h"
#include "core/Sm8750SmmuStream.h"
#include "core/Sm8750WcnRails.h"
#include "core/Sm8750Rpmh.h"
#include "core/WifiSmmuWindow.h"
#include "core/WifiSha256.h"
#include "core/WifiMhi.h"
#include "core/WifiPbl.h"
#include "core/WifiRddm.h"
#include "core/WifiChannels.h"
#include "core/WifiQrtr.h"
#include "core/WifiQmi.h"
#include "core/WifiWlfw.h"
#include "core/WifiCe.h"
#include "core/WifiHtt.h"
#include "core/WifiHtc.h"
#include "core/WifiWmi.h"
#include "core/WifiLink.h"
#include "core/WifiProfile.h"
#include "core/WifiSta.h"
#include "core/WifiDp.h"
#include "core/WifiNet.h"
#include "wpa2.h"

using namespace sm8750wifi;
using sm8750smmu::SmmuPlan;
using sm8750smmu::applySmmuStream;
using sm8750smmu::planSmmuStream;

static const unsigned kTlmmGpios[5] = { 16, 18, 102, 103, 104 };

struct PendingKey {
    bool valid = false;
    bool group = false;
    uint8_t index = 0;
    uint8_t cipher = 4;
    uint8_t key[32] = {};
    uint8_t keyLen = 0;
    uint64_t rsc = 0;
};

struct WifiCore {
    WifiOsOps os;
    uint8_t stationMac[6];
    bool powered;
    bool linkUp;
    bool nocVoted;
    bool cmdDbLoaded;
    bool mhiUp;
    bool fwReady;
    bool level6Up;
    bool chipDead;
    uint32_t targetGen;

    uint32_t railAddr[kRailCount];
    uint16_t railPpid[kRailCount];
    uint32_t nocAddr;
    int nocRc;
    BcmAux nocAux;

    volatile uint32_t wcnState;
    volatile uint32_t wcnOwner;
    uint32_t appliedPmuFields;

    uint32_t smmuSlot;
    uint32_t smmuBank;
    uint32_t smmuPages;

    /* 64 MiB coherent DMA arena + 8 KiB SMMU stage-1 page table */
    void *dmaRaw;
    uint8_t *dmaVa;
    uint64_t dmaPa;
    uint32_t dmaBytes;
    void *iovaTblRaw;
    uint64_t *iovaTblVa;
    uint64_t iovaTblPa;
    iova::Window iovaWin;
    iova::Plan iovaPlan;
    bool iovaReady;
    Arena arena;

    /* Stage 1-2 state */
    Survey survey;
    PmicSurvey pmic;
    PowerState power;
    LinkState link;
    MhiBoot boot;
    MhiContexts contexts;
    Rddm rddm;
    MsiSetup msi;
    uint8_t *msiSinkVa;
    uint64_t msiSinkBus;
    Ipcr ipcr;
    bool ipcrPlanned;
    QcomQrtr router;
    WlfwClient wlfw;
    uint32_t wlfwInstance;
    uint32_t qrtrUnrouted;
    uint32_t m0Events;
    uint32_t m1Answers;

    /* Stage 2-3 state: CE + HTT + DP + WMI Link + STA + WPA2 */
    Ce ce;
    HttRx htt;
    bool httPlanned;
    Dp dp;
    bool dpPlanned;
    uint32_t rxSelections;
    bool rxSelectionDone;
    Link wlink;
    ScanEntry scanEntries[kScanEntriesMax];

    /* Level 7-8 STA & WPA2 */
    bool staPlanned;
    StaDma staFrames[kAssocFrameBuffers];
    StaDma staReoq[2];
    uint32_t joinCount;
    Sta sta;
    bool staRunning;
    bool dpTxConfigured;
    bool ndisLinkNotified;

    Wpa2Handshake wpa2;
    uint8_t pendingPmk[32];
    bool pendingHasPmk;
    uint8_t earlyM1[512];
    uint32_t earlyM1Len;

    /* Key install pipeline (PTK first -> wait complete -> GTK -> wait complete -> AUTHORIZE) */
    PendingKey ptkPending;
    PendingKey gtkPending;
    bool keyInFlight;
    bool keyInFlightGroup;
    uint64_t keySentAt;
    bool keyCompleteSeen;
    uint32_t keyCompleteStatus;
    bool ptkInstalled;
    bool gtkInstalled;
    bool needAuthorize;
    bool handshakeFailed;
    uint8_t wmiScratch[512];
    uint8_t txScratch[1600];
    uint8_t eapolScratch[512];

    Y7WifiResponse *resp;
};

static void logf(WifiCore *d, const char *fmt, ...) {
    if (!d || !d->resp) return;
    Y7WifiResponse *r = d->resp;
    if (r->log_len + 2u >= Y7WIFI_LOG_CAP) return;
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf(r->log + r->log_len, Y7WIFI_LOG_CAP - r->log_len - 1u, fmt, ap);
    va_end(ap);
    if (n > 0) {
        uint32_t add = (uint32_t)n;
        if (add > Y7WIFI_LOG_CAP - 1u - r->log_len) add = Y7WIFI_LOG_CAP - 1u - r->log_len;
        r->log_len += add;
    } else if (n < 0) {
        r->log_len = Y7WIFI_LOG_CAP - 1u;
    }
    r->log[r->log_len] = '\0';
}

static inline uint32_t rreg(WifiCore *d, unsigned idx, uint32_t off) { return d->os.rd32(d->os.ctx, idx, off); }
static inline void wreg(WifiCore *d, unsigned idx, uint32_t off, uint32_t val) { d->os.wr32(d->os.ctx, idx, off, val); }
static inline uint64_t getNowMs(WifiCore *d) { return d->os.now_ms(d->os.ctx); }
static inline void sleepMs(WifiCore *d, unsigned ms) { d->os.sleep_ms(d->os.ctx, ms); }

static int tlmmRegionFor(uint32_t off) {
    unsigned gpio = off >> 12;
    for (unsigned i = 0; i < 5; ++i) if (kTlmmGpios[i] == gpio) return (int)(WIFI_REG_GPIO16 + i);
    return -1;
}

static uint32_t barRd(void *ctx, uint32_t off) { return static_cast<WifiCore *>(ctx)->os.bar0_rd32(static_cast<WifiCore *>(ctx)->os.ctx, off); }
static void barWr(void *ctx, uint32_t off, uint32_t val) {
    WifiCore *d = static_cast<WifiCore *>(ctx);
    dmaWmb();
    d->os.bar0_wr32(d->os.ctx, off, val);
}
static uint32_t chipRead(void *ctx, uint32_t addr) {
    if (addr < kChipWindowStart) return barRd(ctx, addr);
    barWr(ctx, kChipWindowReg, kChipWindowEnable | ((addr >> kChipWindowShift) & kChipWindowMask));
    (void)barRd(ctx, kChipWindowReg);
    return barRd(ctx, kChipWindowStart + (addr & kChipWindowRange));
}
static void chipWrite(void *ctx, uint32_t addr, uint32_t val) {
    if (addr < kChipWindowStart) { barWr(ctx, addr, val); return; }
    barWr(ctx, kChipWindowReg, kChipWindowEnable | ((addr >> kChipWindowShift) & kChipWindowMask));
    (void)barRd(ctx, kChipWindowReg);
    barWr(ctx, kChipWindowStart + (addr & kChipWindowRange), val);
}
static MhiIo makeMhiIo(WifiCore *d) { return { d, barRd, barWr }; }
static ChipIo makeChipIo(WifiCore *d) { return { d, chipRead, chipWrite }; }

/* ---------------- SPMI & RPMh ---------------- */
static uint32_t spmiRd(void *ctx, sm8750spmi::Window w, uint32_t off) {
    WifiCore *d = static_cast<WifiCore *>(ctx);
    uint32_t base = (w == sm8750spmi::Window::core) ? 0x00000u : (w == sm8750spmi::Window::cnfg) ? 0x2D000u : 0x40000u;
    return rreg(d, WIFI_REG_SPMI, base + off);
}
static void spmiWr(void *ctx, sm8750spmi::Window w, uint32_t off, uint32_t v) {
    WifiCore *d = static_cast<WifiCore *>(ctx);
    if (w == sm8750spmi::Window::obsv) wreg(d, WIFI_REG_SPMI, 0x40000u + off, v);
}
static void spmiDelay(void *ctx, unsigned us) { static_cast<WifiCore *>(ctx)->os.delay_us(static_cast<WifiCore *>(ctx)->os.ctx, us); }
static sm8750spmi::Io makeSpmiIo(WifiCore *d) { return { d, spmiRd, spmiWr, spmiDelay }; }

static uint32_t rscRd(void *ctx, uint32_t off) { return rreg(static_cast<WifiCore *>(ctx), WIFI_REG_RSC, off); }
static void rscWr(void *ctx, uint32_t off, uint32_t v) { wreg(static_cast<WifiCore *>(ctx), WIFI_REG_RSC, off, v); }
static void rscDelay(void *ctx, unsigned us) {
    WifiCore *d = static_cast<WifiCore *>(ctx);
    if (us >= 1000u) d->os.sleep_ms(d->os.ctx, us / 1000u);
    if (us % 1000u) d->os.delay_us(d->os.ctx, us % 1000u);
}
static Sm8750RpmhIo makeRscIo(WifiCore *d) { return { d, rscRd, rscWr, rscDelay }; }

struct CmdDbCtx { WifiCore *d; volatile uint32_t *va; };
static uint32_t cmdDbRd(void *ctx, uint32_t off) { CmdDbCtx *c = static_cast<CmdDbCtx *>(ctx); return c->d->os.rd_ro32(c->va, off); }

static bool loadCmdDb(WifiCore *d) {
    if (d->cmdDbLoaded) return true;
    Sm8750CmdDb *db = static_cast<Sm8750CmdDb *>(d->os.alloc_np(d->os.ctx, sizeof(Sm8750CmdDb)));
    if (!db) return false;
    volatile uint32_t *va = d->os.map_ro(d->os.ctx, kCmdDb, kCmdDbBytes);
    if (!va) { d->os.free_np(d->os.ctx, db); return false; }
    CmdDbCtx ctx = { d, va };
    Sm8750RpmhIo dbIo = { &ctx, cmdDbRd, nullptr, nullptr };
    int rc = Sm8750CmdDbCopy(&dbIo, db);
    d->os.unmap_ro(d->os.ctx, va, kCmdDbBytes);
    if (rc != Sm8750RpmhOk) { d->os.free_np(d->os.ctx, db); return false; }
    for (unsigned i = 0; i < kRailCount; ++i) {
        uint32_t addr = 0;
        d->railAddr[i] = (cmdDbFind(db->snapshot, db->bytes, kRails[i].cmdDb, &addr) == 0) ? addr : 0;
    }
    d->nocAddr = 0;
    d->nocRc = cmdDbBcm(db->snapshot, db->bytes, kNocBcmName, &d->nocAddr, d->nocAux);
    d->os.free_np(d->os.ctx, db);
    d->cmdDbLoaded = true;
    return true;
}

static uint32_t hwRead(void *ctx, unsigned win, uint32_t off) {
    WifiCore *d = static_cast<WifiCore *>(ctx);
    switch (win) {
    case kWinGcc:  return rreg(d, WIFI_REG_GCC, off);
    case kWinTlmm: { int idx = tlmmRegionFor(off); return idx >= 0 ? rreg(d, (unsigned)idx, off & 0xfffu) : 0xffffffffu; }
    case kWinTcsr: return rreg(d, WIFI_REG_TCSR, off);
    case kWinParf: return rreg(d, WIFI_REG_PARF, off);
    case kWinPhy:  return rreg(d, WIFI_REG_PHY, off);
    case kWinDbi:  return rreg(d, WIFI_REG_DBI_ATU, off);
    case kWinAtu:  return rreg(d, WIFI_REG_DBI_ATU, 0x1000u + off);
    case kWinCfg:  return rreg(d, WIFI_REG_CFG, off);
    default:       return 0xffffffffu;
    }
}
static void hwWrite(void *ctx, unsigned win, uint32_t off, uint32_t value, const char *) {
    WifiCore *d = static_cast<WifiCore *>(ctx);
    switch (win) {
    case kWinGcc:  wreg(d, WIFI_REG_GCC, off, value); break;
    case kWinTlmm: { int idx = tlmmRegionFor(off); if (idx >= 0) wreg(d, (unsigned)idx, off & 0xfffu, value); break; }
    case kWinTcsr: wreg(d, WIFI_REG_TCSR, off, value); break;
    case kWinParf: wreg(d, WIFI_REG_PARF, off, value); break;
    case kWinPhy:  wreg(d, WIFI_REG_PHY, off, value); break;
    case kWinDbi:  wreg(d, WIFI_REG_DBI_ATU, off, value); break;
    case kWinAtu:  wreg(d, WIFI_REG_DBI_ATU, 0x1000u + off, value); break;
    case kWinCfg:  wreg(d, WIFI_REG_CFG, off, value); break;
    default:       break;
    }
}
static void hwUdelay(void *ctx, unsigned us) { static_cast<WifiCore *>(ctx)->os.delay_us(static_cast<WifiCore *>(ctx)->os.ctx, us); }
static void hwMsleep(void *ctx, unsigned ms) { static_cast<WifiCore *>(ctx)->os.sleep_ms(static_cast<WifiCore *>(ctx)->os.ctx, ms); }
static uint64_t hwNow(void *ctx) { return static_cast<WifiCore *>(ctx)->os.now_ms(static_cast<WifiCore *>(ctx)->os.ctx); }
static int hwVoteLock(void *, int) { return 0; }
static void hwStep(void *ctx, int step, const char *what) { logf(static_cast<WifiCore *>(ctx), "[step %d] %s\r\n", step, what); }

static int hwPmic(void *ctx, uint16_t ppid, uint8_t *status, uint8_t *enable, uint8_t *mode, uint16_t *mv) {
    WifiCore *d = static_cast<WifiCore *>(ctx);
    sm8750spmi::Io io = makeSpmiIo(d);
    if (!d->pmic.arbiter.v7) d->pmic.arbiter = sm8750spmi::spmiArbiter(io);
    if (!d->pmic.arbiter.v7) return -19;
    sm8750spmi::Apid ap = sm8750spmi::spmiFindApid(io, d->pmic.arbiter, ppid);
    if (ap.apid < 0) return -19;
    uint8_t st = 0, regs[7] = {};
    if (sm8750spmi::spmiRead(io, ap.apid, 0x08, &st, 1) != sm8750spmi::ReadResult::ok) return -5;
    if (sm8750spmi::spmiRead(io, ap.apid, 0x40, regs, 7) != sm8750spmi::ReadResult::ok) return -5;
    if (status) *status = st;
    if (mv) *mv = (uint16_t)((uint16_t)regs[0] | ((uint16_t)regs[1] << 8));
    if (mode) *mode = regs[5];
    if (enable) *enable = regs[6];
    return 0;
}

static int rpmhSendBatch(WifiCore *d, const char *name, uint32_t base, const VrmCmd *cmds, unsigned count,
                         uint16_t ppid, uint32_t *applied) {
    if (!base || !cmds || !count || count > 3) return -22;
    VrmCmd needed[3];
    if (applied) {
        *applied = 0;
        uint8_t st = 0, en = 0, md = 0; uint16_t mv = 0;
        int prc = hwPmic(d, ppid, &st, &en, &md, &mv);
        if (prc) return prc;
        unsigned n = 0;
        for (unsigned i = 0; i < count; ++i) {
            if ((cmds[i].reg == kVrmVoltage && mv < cmds[i].value) ||
                (cmds[i].reg == kVrmMode && md < cmds[i].value) ||
                (cmds[i].reg == kVrmEnable && !(en & 0x80u))) needed[n++] = cmds[i];
        }
        cmds = needed; count = n;
    }
    if (!count) return 0;
    Sm8750RpmhCmd batch[3];
    for (unsigned i = 0; i < count; ++i) { batch[i].addr = base + cmds[i].reg; batch[i].data = cmds[i].value; }
    Sm8750RpmhIo rscIo = makeRscIo(d);
    Sm8750RpmhResult res;
    int rc = Sm8750RpmhWriteActive(&rscIo, batch, count, (1u << count) - 1u, &res);
    if (rc) logf(d, "  RPMh %s failed rc=%d step=%u\r\n", name, rc, res.step);
    if (!rc && applied) for (unsigned i = 0; i < count; ++i) *applied |= 1u << (cmds[i].reg / 4u);
    return rc;
}

static int hwVrm(void *ctx, const char *resource, const VrmCmd *cmds, unsigned count, uint32_t *address) {
    WifiCore *d = static_cast<WifiCore *>(ctx);
    uint32_t base = 0; uint16_t ppid = 0;
    for (unsigned i = 0; i < kRailCount; ++i) {
        const char *a = kRails[i].cmdDb, *b = resource;
        unsigned k = 0;
        while (k < 8 && a[k] && a[k] == b[k]) ++k;
        if (k == 8 || a[k] == b[k]) { base = d->railAddr[i]; ppid = d->railPpid[i]; break; }
    }
    if (address) *address = base;
    if (!base) return -19;
    for (unsigned i = 0; i < count; ++i) if (cmds[i].reg == kVrmEnable && cmds[i].value != 1) return -45;
    return rpmhSendBatch(d, resource, base, cmds, count, ppid, &d->appliedPmuFields);
}

static void nocVote(WifiCore *d, bool on) {
    if (!on && !d->nocVoted) return;
    if (!d->nocAddr || (d->nocRc && d->nocRc != -4)) return;
    uint64_t kbps = on ? (uint64_t)kPcieLanes * pcieLaneKbps(d->targetGen) : 0;
    uint32_t peak = on ? bcmVote(kbps, d->nocAux.unit, d->nocAux.width, kNocBusWidth) : 0;
    if (on && !peak) peak = 1;
    VrmCmd cmd = { 0, bcmCommand(0, peak) };
    if (rpmhSendBatch(d, kNocBcmName, d->nocAddr, &cmd, 1, 0, nullptr) == 0) d->nocVoted = on;
}
static void hwBusRelease(void *ctx) { nocVote(static_cast<WifiCore *>(ctx), false); }
static Hw makeHw(WifiCore *d) { return { d, hwRead, hwWrite, hwUdelay, hwMsleep, hwNow, hwVoteLock, hwVrm, hwPmic, hwStep, hwBusRelease }; }
static int wcnVrmCb(void *ctx, const char *resource, const Sm8750WcnVrmCmd *cmds, unsigned count) {
    VrmCmd c[3];
    if (!cmds || !count || count > 3) return -22;
    for (unsigned i = 0; i < count; ++i) { c[i].reg = cmds[i].reg; c[i].value = cmds[i].value; }
    return hwVrm(ctx, resource, c, count, nullptr);
}
static void wcnSleepCb(void *ctx, uint32_t ms) { sleepMs(static_cast<WifiCore *>(ctx), ms); }
static void wcnNoopLock(void *) {}

/* ---------------- Level 1 Survey ---------------- */
static void runSurvey(WifiCore *d, bool verbose) {
    loadCmdDb(d);
    sm8750spmi::Io spmiIo = makeSpmiIo(d);
    renew(d->pmic);
    surveyPmic(spmiIo, d->pmic);
    for (unsigned i = 0; i < kRailCount; ++i) {
        const PmicPeripheral *reg = d->pmic.rails[i].reg();
        d->railPpid[i] = reg ? reg->ppid : 0;
    }
    renew(d->survey);
    auto loadPa = [d](uint64_t pa) -> uint32_t {
        if (pa >= kGcc && pa < kGcc + 0x80000ull) return rreg(d, WIFI_REG_GCC, (uint32_t)(pa - kGcc));
        if (pa >= 0x0F204000ull && pa < 0x0F205000ull) return rreg(d, WIFI_REG_TCSR, (uint32_t)(pa - 0x0F204000ull));
        if (pa >= kTlmm && pa < kTlmm + 0x100000ull) {
            int idx = tlmmRegionFor((uint32_t)(pa - kTlmm));
            return idx >= 0 ? rreg(d, (unsigned)idx, (uint32_t)(pa & 0xfffu)) : 0xffffffffu;
        }
        if (pa >= kParf && pa < kParf + kParfBytes) return rreg(d, WIFI_REG_PARF, (uint32_t)(pa - kParf));
        if (pa >= kDbi && pa < kDbi + 0x2000ull) return rreg(d, WIFI_REG_DBI_ATU, (uint32_t)(pa - kDbi));
        if (pa >= kPhy && pa < kPhy + kPhyBytes) return rreg(d, WIFI_REG_PHY, (uint32_t)(pa - kPhy));
        return 0xffffffffu;
    };
    survey(d->survey, loadPa, false);
    if (!verbose) return;
    logf(d, "=== LEVEL 1 SURVEY === cmd-db=%s SPMI=%08X\r\n", d->cmdDbLoaded ? "OK" : "FAIL", d->pmic.arbiter.version);
    for (unsigned i = 0; i < kRailCount; ++i) {
        const PmicPeripheral *p = d->pmic.rails[i].reg();
        if (p && p->read) logf(d, "  %-9s (%-5s) %4umV mode=%02X en=%02X\r\n", kRails[i].supply, kRails[i].cmdDb, p->millivolts(), p->regs40[5], p->regs40[6]);
    }
}

static bool setupSmmuBypass(WifiCore *d, uint16_t stream) {
    auto smmuRd = [d](uint32_t off) { return rreg(d, WIFI_REG_SMMU, off); };
    auto smmuWr = [d](uint32_t off, uint32_t v) { wreg(d, WIFI_REG_SMMU, off, v); };
    SmmuPlan p = planSmmuStream(stream, kSmmuBytes, smmuRd);
    if (p.error) return false;
    uint64_t deadline = getNowMs(d) + 100u;
    const char *err = applySmmuStream(p, stream, smmuRd, smmuWr, [d, deadline]() { return getNowMs(d) >= deadline; });
    if (err) return false;
    if (stream == kStreamEndpoint) { d->smmuSlot = p.slot; d->smmuBank = p.bank; d->smmuPages = p.pages; }
    return true;
}

static void probeBar0Mhi(WifiCore *d, Y7WifiResponse *r) {
    if (!d->linkUp || !d->link.barAddress || !d->link.barBytes) return;
    r->mhi_reglen = barRd(d, kMhiRegLen);
    r->bhi_off    = barRd(d, kMhiBhiOff);
    r->bhie_off   = barRd(d, kMhiBhieOff);
    r->mhi_status = barRd(d, kMhiStatus);
    if (r->bhi_off && r->bhi_off + 0x40u <= d->link.barBytes) r->bhi_execenv = barRd(d, r->bhi_off + kBhiExecEnv);
}

/* ---------------- Level 2 + 3 ---------------- */
static int runUp(WifiCore *d, Y7WifiResponse *r, uint32_t gen, uint32_t stopStep) {
    if (d->linkUp) return 0;
    d->targetGen = (gen >= 1 && gen <= kMaxGen) ? gen : kDefaultGen;
    runSurvey(d, false);
    if (!d->cmdDbLoaded) { r->rc = kErrNoRpmh; r->step = -kStepRailsRead; return r->rc; }

    Sm8750WcnRailsOps wops = { d, wcnVrmCb, hwPmic, nullptr, wcnSleepCb, wcnNoopLock, wcnNoopLock, nullptr };
    Sm8750WcnRails wcn = {};
    wcn.state = &d->wcnState; wcn.lock = &d->wcnOwner; wcn.tag = Sm8750WcnTagWifi;
    wcn.ops = &wops; wcn.retained_vote_fields = &d->appliedPmuFields;
    for (unsigned i = 0; i < kRailCount; ++i) wcn.ppid[i] = d->railPpid[i];
    int rc = sm8750_wcn_rails_get(&wcn, SM8750_WCN_WLAN);
    if (rc) { r->rc = rc; r->step = wcn.step; return rc; }

    Hw hw = makeHw(d);
    Options opt; opt.level = 3; opt.gen = d->targetGen; opt.physeq = 1; opt.rcg = 1; opt.stopAfter = (int)stopStep;
    renew(d->power);
    for (unsigned i = 0; i < kRailCount; ++i) { d->power.rails[i].ppid = d->railPpid[i]; d->power.rails[i].address = d->railAddr[i]; }
    rc = powerUp(d->power, hw, opt);
    if (rc) { sm8750_wcn_rails_put(&wcn, SM8750_WCN_WLAN); r->rc = rc; r->step = d->power.step; return rc; }
    d->powered = true;
    nocVote(d, true);

    renew(d->link);
    rc = linkUp(d->link, d->power, hw, opt);
    const LinkState &l = d->link;
    logf(d, "L2/L3: %s Gen%u x%u (%ums) | %08X | BAR0=0x%llX (%u KiB)\r\n",
         ltssmName(l.debug0), (l.linkStatus >> 16) & 0xfu, (l.linkStatus >> 20) & 0x3fu, l.linkMs,
         l.endpointId, (unsigned long long)l.barAddress, l.barBytes / 1024u);
    if (rc) { pciePowerDown(hw); d->powered = false; r->rc = rc; r->step = l.step; return rc; }
    if (!setupSmmuBypass(d, kStreamEndpoint)) { safeOff(hw, d->power, opt); pciePowerDown(hw); d->powered = false; r->rc = kErrSid; return r->rc; }
    (void)setupSmmuBypass(d, kStreamRoot);
    int mrc = d->os.map_bar0(d->os.ctx, l.barAddress, l.barBytes);
    if (mrc) { r->rc = mrc; return mrc; }
    d->linkUp = true;
    return 0;
}

/* ---------------- Coherent 64 MiB DMA Arena + SMMU 32-bit Window ---------------- */
static void freeDmaWindow(WifiCore *d) {
    if (d->iovaReady && d->iovaPlan.cb) {
        /* Release SMMU context bank so repeated up/down never leaks banks */
        wreg(d, WIFI_REG_SMMU, iova::s2crOffset(d->iovaPlan.slot), 0);
        wreg(d, WIFI_REG_SMMU, d->iovaPlan.cb + iova::kCbSctlr, 0);
        mb();
    }
    if (d->iovaTblRaw) { d->os.free_dma(d->os.ctx, d->iovaTblRaw); d->iovaTblRaw = nullptr; d->iovaTblVa = nullptr; d->iovaTblPa = 0; }
    if (d->dmaRaw) {
        if (d->os.free_dma_blocks) d->os.free_dma_blocks(d->os.ctx, d->dmaRaw);
        else d->os.free_dma(d->os.ctx, d->dmaRaw);
        d->dmaRaw = nullptr; d->dmaVa = nullptr; d->dmaPa = 0; d->dmaBytes = 0;
    }
    d->iovaReady = false;
    renew(d->arena);
}

static bool setupCoherentIovaWindow(WifiCore *d) {
    if (d->iovaReady && d->dmaVa) { arenaInit(d->arena, d->dmaVa, kIovaWindowBase, d->dmaBytes); return true; }
    freeDmaWindow(d);
    const uint32_t kBlocks = 32u; /* 32 x 2 MiB = 64 MiB */
    uint64_t blockPas[32] = {};
    void *raw = nullptr;
    void *va = d->os.alloc_dma_blocks(d->os.ctx, kBlocks, blockPas, &raw);
    if (!va) { logf(d, "DMA 32x2MiB block alloc failed\r\n"); return false; }
    d->dmaRaw = raw; d->dmaVa = static_cast<uint8_t *>(va); d->dmaPa = blockPas[0]; d->dmaBytes = kBlocks * kIovaBlockBytes;

    uint64_t tblPa = 0; void *tblRaw = nullptr;
    void *tblVa = d->os.alloc_dma(d->os.ctx, (uint32_t)iova::kTableBytes, 4096u, &tblPa, &tblRaw);
    if (!tblVa) { freeDmaWindow(d); return false; }
    d->iovaTblRaw = tblRaw; d->iovaTblVa = static_cast<uint64_t *>(tblVa); d->iovaTblPa = tblPa;

    uint64_t *l1 = d->iovaTblVa;
    uint64_t *l2 = d->iovaTblVa + 512;
    for (unsigned i = 0; i < iova::kL1Entries; ++i) l1[i] = 0;
    for (unsigned i = 0; i < iova::kL2Entries; ++i) l2[i] = 0;
    l1[0] = iova::tableDesc(tblPa + 4096u);
    const uint32_t first = kIovaWindowBase >> 21;
    for (uint32_t i = 0; i < kBlocks; ++i) l2[first + i] = iova::blockDesc(blockPas[i], true);
    d->iovaWin.tablePa = tblPa; d->iovaWin.l1 = l1; d->iovaWin.l2 = l2;
    d->iovaWin.base = kIovaWindowBase; d->iovaWin.bytes = d->dmaBytes; d->iovaWin.blocks = kBlocks; d->iovaWin.arenaPa = blockPas[0];
    mb();

    auto smmuRd = [d](uint32_t off) { return rreg(d, WIFI_REG_SMMU, off); };
    auto smmuWr = [d](uint32_t off, uint32_t v) { wreg(d, WIFI_REG_SMMU, off, v); };
    d->iovaPlan = iova::plan(kStreamEndpoint, kSmmuBytes, smmuRd);
    if (d->iovaPlan.error) { freeDmaWindow(d); return false; }
    uint64_t dl = getNowMs(d) + 100u;
    if (iova::apply(d->iovaPlan, kStreamEndpoint, tblPa, smmuRd, smmuWr, [d, dl]() { return getNowMs(d) >= dl; }, true)) {
        freeDmaWindow(d); return false;
    }
    d->smmuSlot = d->iovaPlan.slot; d->smmuBank = d->iovaPlan.bank; d->iovaReady = true;
    arenaInit(d->arena, d->dmaVa, kIovaWindowBase, d->dmaBytes);
    logf(d, "DMA+SMMU: %u MiB (%u x 2MiB blocks, PA0=0x%llX) -> IOVA 0x%08X (slot=%u bank=%u)\r\n",
         d->dmaBytes >> 20, kBlocks, (unsigned long long)blockPas[0], kIovaWindowBase, d->smmuSlot, d->smmuBank);
    return true;
}

/* ---------------- Level 4: MHI ---------------- */
static int runLevel4(WifiCore *d, Y7WifiResponse *r) {
    if (d->mhiUp) return 0;
    if (!setupCoherentIovaWindow(d)) { r->rc = -12; r->step = -400; return -12; }
    MhiIo mhiIo = makeMhiIo(d); ChipIo chipIo = makeChipIo(d);
    uint32_t barBytes = d->link.barBytes > kBar0BytesExpected ? kBar0BytesExpected : d->link.barBytes;
    if (!mhiOpen(d->boot, mhiIo, barBytes)) { r->rc = -5; r->step = -401; return -5; }

    uint32_t amssBytes = d->os.file_size(d->os.ctx, kAmssName);
    if (!amssBytes) { logf(d, "L4: missing %s\r\n", kAmssName); r->rc = -2; r->step = -402; return -2; }
    uint8_t magic[kElfMagicBytes] = {};
    bool haveMagic = amssBytes > kMhiSblBytes && d->os.file_read(d->os.ctx, kAmssName, kMhiSblBytes, magic, 4) == 0;
    FwLayout layout;
    if (!firmwareLayoutFromMagic(haveMagic ? magic : nullptr, amssBytes, kMhiSblBytes, layout)) { r->rc = -2; return -2; }
    uint32_t segCount = (layout.imageBytes + kMhiSegBytes - 1u) / kMhiSegBytes;
    if (segCount > kMhiMaxSegments) { r->rc = -2; return -2; }

    uint64_t sblBus = 0;
    uint8_t *sblVa = arenaAlloc(d->arena, kMhiSblBytes, &sblBus);
    if (!sblVa || d->os.file_read(d->os.ctx, kAmssName, layout.sblOffset, sblVa, layout.sblBytes) != 0) { r->rc = -5; return -5; }
    uint64_t segBus[kMhiMaxSegments] = {};
    for (uint32_t i = 0; i < segCount; ++i) {
        uint8_t *sva = arenaAlloc(d->arena, kMhiSegBytes, &segBus[i]);
        uint32_t done = i * kMhiSegBytes;
        uint32_t chunk = (layout.imageBytes - done < kMhiSegBytes) ? (layout.imageBytes - done) : kMhiSegBytes;
        if (!sva || d->os.file_read(d->os.ctx, kAmssName, layout.imageOffset + done, sva, chunk) != 0) { r->rc = -5; return -5; }
    }
    uint64_t tableBus = 0;
    BhieEntry *table = reinterpret_cast<BhieEntry *>(arenaAlloc(d->arena, 4096u, &tableBus));
    uint32_t tableEntries = table ? bhieTable(table, 4096u / sizeof(BhieEntry), segBus, layout.imageBytes, kMhiSegBytes) : 0;
    if (!tableEntries) { r->rc = -12; return -12; }

    uint64_t ctxBus = 0;
    uint8_t *ctxVa = arenaAlloc(d->arena, kMhiContextBytes, &ctxBus);
    if (!ctxVa || !mhiContextsPlan(d->contexts, ctxVa, ctxBus, kMhiContextBytes)) { r->rc = -12; return -12; }

    ChipReset cr;
    chipPowerOnReset(chipIo, [d](unsigned ms) { sleepMs(d, ms); }, d->boot.bhi, cr);
    (void)mhiClearRxVectors(d->boot);
    if (rddmPlan(d->rddm, d->arena, kRddmBytes, kRddmSegBytes)) rddmArm(d->rddm, mhiIo, d->boot.bhie, (uint32_t)getNowMs(d) | 1u);

    d->msiSinkVa = arenaAlloc(d->arena, 4096u, &d->msiSinkBus);
    if (d->msiSinkVa) {
        for (uint32_t i = 0; i < 4096u; i += 4) *reinterpret_cast<volatile uint32_t *>(d->msiSinkVa + i) = 0xa5a5a5a5u;
        mb();
        auto cfgRd = [d](uint32_t off) { return rreg(d, WIFI_REG_CFG, off); };
        auto cfgWr = [d](uint32_t off, uint32_t v) { wreg(d, WIFI_REG_CFG, off, v); };
        (void)msiEnable(d->msi, cfgRd, cfgWr, d->link.endpointMsiCap, d->msiSinkBus, 0x4d53u);
    }
    d->ipcrPlanned = ipcrPlan(d->ipcr, d->arena, d->contexts);
    mb();

    uint32_t phase = mhiBegin(d->boot, 0, sblBus, layout.sblBytes, tableBus,
                              tableEntries * (uint32_t)sizeof(BhieEntry), (uint32_t)getNowMs(d) | 1u);
    uint64_t started = getNowMs(d), since = started;
    uint32_t last = phase;
    while (phase != kMhiDone && phase != kMhiFailed) {
        if (phase == kMhiNeedContexts) { mb(); mhiContextsProgram(d->contexts, mhiIo, d->boot.reglen); phase = mhiContextsDone(d->boot); }
        else {
            phase = mhiStep(d->boot);
            if (phase != kMhiNeedContexts && phase != kMhiDone && phase != kMhiFailed) mhiEventAck(d->contexts, mhiIo, d->boot.reglen);
        }
        uint64_t now = getNowMs(d);
        if (phase != last) { last = phase; since = now; continue; }
        if (now - since > 20000u) { phase = mhiTimedOut(d->boot); break; }
        sleepMs(d, 5);
    }
    if (phase != kMhiDone) { logf(d, "L4 FAILED phase=%s err=%s\r\n", mhiPhaseName(d->boot.failedPhase), mhiFailName(d->boot.error)); r->rc = -4; return -4; }
    (void)mhiDevWake(mhiIo, d->boot.reglen, true);
    if (mhiHealth(mhiIo, d->boot.bhi).dead()) { r->rc = -4; return -4; }
    d->mhiUp = true; d->chipDead = false;
    logf(d, "L4: AMSS Mission Mode in %llu ms\r\n", (unsigned long long)(getNowMs(d) - started));
    return 0;
}

/* ---------------- Level 5: QRTR + QMI WLFW ---------------- */
static bool wlfwFind(WifiCore *d, uint32_t *node, uint32_t *port) {
    if (!qcom_qrtr_find_service(&d->router, kWlfwService, kWlfwInstanceWord, node, port)) { d->wlfwInstance = kWlfwInstanceWord; return true; }
    for (uint32_t i = 0; i < d->router.remote_count; ++i) {
        if (d->router.remote[i].service == kWlfwService) {
            d->wlfwInstance = d->router.remote[i].instance;
            if (node) *node = d->router.remote[i].node;
            if (port) *port = d->router.remote[i].port;
            return true;
        }
    }
    return false;
}
static int qrtrSendCb(void *ctx, const uint8_t *packet, uint32_t length) {
    WifiCore *d = static_cast<WifiCore *>(ctx); MhiIo mhiIo = makeMhiIo(d);
    for (unsigned i = 0; i < kIpcrOutBuffers; ++i) if (d->ipcr.tx[i].va == packet) return ipcrSubmitTx(d->ipcr, mhiIo, i, length) ? 0 : -1;
    int idx = ipcrClaimTx(d->ipcr);
    if (idx < 0 || length > d->ipcr.tx[idx].bytes) return -1;
    memcpy(d->ipcr.tx[idx].va, packet, length);
    return ipcrSubmitTx(d->ipcr, mhiIo, (unsigned)idx, length) ? 0 : -1;
}
static void qrtrRecvCb(void *ctx, QcomQrtr *, uint32_t, uint32_t, uint32_t, const uint8_t *data, uint32_t len) { wlfwReceive(static_cast<WifiCore *>(ctx)->wlfw, data, len); }
static uint8_t *wlfwClaimCb(void *ctx, uint32_t *cap) {
    WifiCore *d = static_cast<WifiCore *>(ctx); int idx = ipcrClaimTx(d->ipcr);
    if (idx < 0) return nullptr;
    *cap = d->ipcr.tx[idx].bytes - QCOM_QRTR_HEADER;
    return d->ipcr.tx[idx].va + QCOM_QRTR_HEADER;
}
static int wlfwSendCb(void *ctx, uint8_t *buf, uint32_t len) {
    WifiCore *d = static_cast<WifiCore *>(ctx); uint8_t *base = buf - QCOM_QRTR_HEADER;
    uint32_t node = 0, port = 0;
    if (!wlfwFind(d, &node, &port)) return -1;
    for (unsigned i = 0; i < kIpcrOutBuffers; ++i)
        if (d->ipcr.tx[i].va == base) return qcom_qrtr_send_buffer(&d->router, base, d->ipcr.tx[i].bytes, kQrtrClientPort, node, port, len);
    return -1;
}
static uint32_t wlfwFileSizeCb(void *ctx, const char *name) { return static_cast<WifiCore *>(ctx)->os.file_size(static_cast<WifiCore *>(ctx)->os.ctx, name); }
static int wlfwFileReadCb(void *ctx, const char *name, uint64_t off, void *to, uint32_t bytes) { return static_cast<WifiCore *>(ctx)->os.file_read(static_cast<WifiCore *>(ctx)->os.ctx, name, off, to, bytes); }
static uint64_t wlfwMemCb(void *ctx, uint32_t bytes, uint8_t **va) {
    uint64_t bus = 0; uint8_t *p = arenaAlloc(static_cast<WifiCore *>(ctx)->arena, bytes, &bus);
    if (!p) return 0;
    if (va) *va = p;
    return bus;
}

static unsigned pumpMhiQrtr(WifiCore *d, bool &stop) {
    MhiIo mhiIo = makeMhiIo(d); bool fatal = false;
    unsigned seen = ipcrPoll(d->ipcr, d->contexts, mhiIo, [&](uint32_t kind, uint32_t, uint32_t code, uint32_t len, uint8_t *va) {
        if (kind == kIpcrPacket) { if (qcom_qrtr_receive(&d->router, va, len)) ++d->qrtrUnrouted; }
        else if (kind == kIpcrState) {
            if (code == kStateM0) { ++d->m0Events; ipcrRingAll(d->ipcr, d->contexts, mhiIo); }
            else if (code == kStateM1) { ++d->m1Answers; mhiSetState(mhiIo, kStateM2); mhiDevWake(mhiIo, d->boot.reglen, false); mhiDevWake(mhiIo, d->boot.reglen, true); }
            else if (code == kStateSysErr) fatal = true;
        } else if (kind == kIpcrEe && code == kEeRddm) fatal = true;
    });
    if (seen) ipcrPostRx(d->ipcr, mhiIo);
    qcom_qrtr_poll(&d->router);
    if (mhiHealth(mhiIo, d->boot.bhi).dead()) fatal = true;
    if (fatal) d->chipDead = true;
    stop = fatal;
    return seen;
}

static bool startIpcrChannel(WifiCore *d, uint32_t ch) {
    MhiIo mhiIo = makeMhiIo(d);
    if (!ipcrStart(d->ipcr, mhiIo, ch)) return false;
    uint64_t began = getNowMs(d), dl = began + kMhiCommandTimeoutMs; unsigned rerings = 0;
    while (getNowMs(d) < dl) {
        bool stop = false; pumpMhiQrtr(d, stop); if (stop) return false;
        if ((ch == kChanIpcrOut && d->ipcr.started[0]) || (ch == kChanIpcrIn && d->ipcr.started[1])) return true;
        if (d->ipcr.commandErrors) return false;
        uint64_t at = getNowMs(d) - began;
        if ((rerings == 0 && at >= 250u) || (rerings == 1 && at >= 1000u)) { ++rerings; (void)ipcrRingAll(d->ipcr, d->contexts, mhiIo); }
        sleepMs(d, 2);
    }
    return false;
}

static int runLevel5(WifiCore *d, Y7WifiResponse *r) {
    if (d->fwReady) return 0;
    MhiIo mhiIo = makeMhiIo(d);
    if (!d->ipcrPlanned && !(d->ipcrPlanned = ipcrPlan(d->ipcr, d->arena, d->contexts))) { r->rc = -12; return -12; }
    if (!ipcrOpen(d->ipcr, mhiIo, d->boot.reglen)) { r->rc = -5; return -5; }
    if (!startIpcrChannel(d, kChanIpcrOut) || !startIpcrChannel(d, kChanIpcrIn)) { r->rc = -5; return -5; }
    ipcrPostRx(d->ipcr, mhiIo);

    qcom_qrtr_init(&d->router, kQrtrLocalNode, qrtrSendCb, d);
    if (qcom_qrtr_add_client(&d->router, kQrtrClientPort, qrtrRecvCb, d)) { r->rc = -5; return -5; }
    uint64_t helloFrom = getNowMs(d); bool died = false;
    while (!d->router.hello_received && getNowMs(d) - helloFrom < 500u) {
        bool stop = false; pumpMhiQrtr(d, stop); if (stop) { died = true; break; }
        sleepMs(d, 2);
    }
    if (!d->router.hello_sent && !died) qcom_qrtr_start(&d->router);
    uint32_t node = 0, port = 0; uint64_t dl = getNowMs(d) + kWlfwTimeoutMs;
    while (!died && getNowMs(d) < dl) {
        bool stop = false; pumpMhiQrtr(d, stop); if (stop) { died = true; break; }
        if (wlfwFind(d, &node, &port)) break;
        sleepMs(d, 5);
    }
    if (died || !d->router.hello_received || !wlfwFind(d, &node, &port)) { r->rc = -5; return -5; }

    WlfwIo wio = {};
    wio.ctx = d; wio.claim = wlfwClaimCb; wio.send = wlfwSendCb;
    wio.file_size = wlfwFileSizeCb; wio.file_read = wlfwFileReadCb; wio.memory = wlfwMemCb;
    uint64_t started = getNowMs(d);
    if (!wlfwStart(d->wlfw, wio, true, false)) { r->rc = -5; return -5; }
    int last = d->wlfw.step; unsigned heard = 0; dl = getNowMs(d) + kWlfwTimeoutMs;
    while (d->wlfw.step != kWlfwStepDone && d->wlfw.step != kWlfwStepStopped) {
        bool stop = false; pumpMhiQrtr(d, stop);
        if (stop) { wlfwTimedOut(d->wlfw); break; }
        unsigned nowH = d->wlfw.responses + d->wlfw.indications;
        if (d->wlfw.step != last || nowH != heard) { last = d->wlfw.step; heard = nowH; dl = getNowMs(d) + kWlfwTimeoutMs; continue; }
        if (getNowMs(d) > dl) { wlfwTimedOut(d->wlfw); break; }
        sleepMs(d, 2);
    }
    if (d->wlfw.step != kWlfwStepDone) { logf(d, "L5 FAILED step=%d err=%s\r\n", d->wlfw.failedStep, wlfwErrorName(d->wlfw.error)); r->rc = -5; return -5; }
    d->fwReady = true;
    logf(d, "L5: WLFW ready in %llu ms (fw=%#X, mem=%u KiB)\r\n", (unsigned long long)(getNowMs(d) - started), d->wlfw.fwVersion, d->wlfw.regionGiven / 1024u);
    return 0;
}

/* ---------------- Level 6 + Level 8 DP Ring Setup ---------------- */
static void logScanResults(WifiCore *d, Y7WifiResponse *r) {
    const ScanList &list = d->wlink.scan;
    r->scan_count = list.count;
    logf(d, "=== SCAN: %u networks (%u beacons) ===\r\n", list.count, list.beacons);
    for (uint32_t i = 0; i < list.count; ++i) {
        const ScanEntry &e = list.entries[i];
        char bssid[24] = {}; scanFormatBssid(e, true, bssid, sizeof(bssid));
        logf(d, "  [%2u] %-30s | %s | ch=%3u (%4uMHz) | %4ddBm%s\r\n",
             i, e.ssidLength ? e.ssid : "<hidden>", bssid, e.channel, e.freq, (int)e.rssi,
             e.rsnElementLength ? " [WPA2+]" : " [OPEN]");
    }
}

static bool staAndKeyHook(void *ctx, uint32_t id, const uint8_t *payload, uint32_t length, uint64_t now) {
    WifiCore *d = static_cast<WifiCore *>(ctx);
    if (id == uint32_t(kWmiEvtVdevInstallKeyComplete)) {
        KeyComplete kc;
        if (assocParseKeyComplete(kc, payload, length)) {
            d->keyCompleteSeen = true;
            d->keyCompleteStatus = kc.status;
            return true;
        }
    }
    if (d->staRunning && staOnEvent(d->sta, id, payload, length, now)) return true;
    return false;
}

static int runLevel6Scan(WifiCore *d, Y7WifiResponse *r) {
    if (d->level6Up) return 0;
    MhiIo mhiIo = makeMhiIo(d); ChipIo chipIo = makeChipIo(d);

    if (!cePlan(d->ce, d->arena, kCePipeMaskWithHtt)) { logf(d, "L6: cePlan failed\r\n"); r->rc = -12; return -12; }
    /* CRITICAL: rbmSw1 = true so RX buffers return to software ring 1 (required by WCN7860 data path!) */
    d->httPlanned = httPlan(d->htt, d->arena, true);
    if (d->httPlanned) httFill(d->htt);

    /* Program Level 8 DP rings BEFORE CE (exact kL8AtLevel6 placement) */
    d->dpPlanned = d->httPlanned && dpPlan(d->dp, d->arena, &d->htt);
    if (d->dpPlanned) {
        dpProgramBlocks(d->dp, chipIo, kDpBlocks - 1u, [](uint32_t) {});
        logf(d, "L6+L8: DP rings programmed (%u writes, arena %u/%u KiB)\r\n",
             d->dp.writes, d->arena.used / 1024u, d->arena.bytes / 1024u);
    } else {
        logf(d, "L6+L8: DP ring plan FAILED (arena %u/%u KiB)\r\n", d->arena.used / 1024u, d->arena.bytes / 1024u);
        r->rc = -12; return -12;
    }

    /* Pre-allocate STA management frames + 2 reorder queue blocks out of the same coherent arena */
    bool staOk = true;
    for (unsigned i = 0; i < kAssocFrameBuffers && staOk; ++i) {
        d->staFrames[i].va = arenaAlloc(d->arena, kAssocFrameBytes, &d->staFrames[i].bus);
        d->staFrames[i].bytes = kAssocFrameBytes;
        staOk = d->staFrames[i].va != nullptr;
    }
    for (unsigned i = 0; i < 2 && staOk; ++i) {
        d->staReoq[i].va = arenaAlloc(d->arena, stadetail::kStaReoqBytes, &d->staReoq[i].bus);
        d->staReoq[i].bytes = stadetail::kStaReoqBytes;
        staOk = d->staReoq[i].va != nullptr;
    }
    d->staPlanned = staOk;
    if (!staOk) { logf(d, "L6: STA DMA alloc failed\r\n"); r->rc = -12; return -12; }

    ceProgram(d->ce, chipIo);
    for (unsigned i = 0; i < kCeHostPipeCount; ++i) (void)cePostRx(d->ce, chipIo, i);

    LinkOptions opts;
    opts.timeoutMs = kWmiTimeoutMs;
    opts.scanWaitMs = kScanWaitMsDefault;
    opts.with5GHz = true;
    opts.passive = true;
    opts.pre = kPreDefault | kPreRbmSw1;
    opts.htt = &d->htt;
    opts.handOff = true;
    opts.ownMacSet = true;
    for (unsigned i = 0; i < 6; ++i) opts.ownMac[i] = d->stationMac[i];
    opts.country[0] = 'C'; opts.country[1] = 'N'; opts.country[2] = '\0';

    renew(d->wlink);
    d->wlink.scan.entries = d->scanEntries;
    d->wlink.scan.capacity = kScanEntriesMax;

    uint64_t started = getNowMs(d);
    linkBegin(d->wlink, d->ce, chipIo, opts, started);
    uint64_t overall = started + 45000u;
    int step = d->wlink.step;
    while (step != kLinkDone && step != kLinkStopped && step != kLinkHandOff) {
        step = linkRun(d->wlink, getNowMs(d));
        if (d->dpPlanned && d->dp.programmed) dpPoll(d->dp, chipIo, [](uint32_t, const uint8_t *, uint32_t, uint32_t) {});
        if (mhiHealth(mhiIo, d->boot.bhi).dead()) { d->chipDead = true; break; }
        if (getNowMs(d) > overall) break;
        if (step != kLinkDone && step != kLinkStopped && step != kLinkHandOff) sleepMs(d, 2);
    }
    if (step != kLinkHandOff && step != kLinkDone) {
        logf(d, "L6 FAILED step=%d (%s) err=%s\r\n", d->wlink.failedStep, linkStepName(d->wlink.failedStep), linkErrorName(d->wlink.error));
        r->rc = -6; r->step = -d->wlink.failedStep; return -6;
    }

    d->wlink.hook = staAndKeyHook;
    d->wlink.hookCtx = d;
    d->rxSelections = 0;
    d->rxSelectionDone = false;
    d->level6Up = true;
    logf(d, "L6: ready in %llu ms (reg=%s, %u networks, mac=%02X:%02X:%02X:%02X:%02X:%02X)\r\n",
         (unsigned long long)(getNowMs(d) - started), d->wlink.reg.alpha2[0] ? d->wlink.reg.alpha2 : "?",
         d->wlink.scan.count,
         d->wlink.vdevMac[0], d->wlink.vdevMac[1], d->wlink.vdevMac[2],
         d->wlink.vdevMac[3], d->wlink.vdevMac[4], d->wlink.vdevMac[5]);
    return 0;
}

/* ---------------- Stage 3: Key Install + EAPOL-Key + Continuous Data-Path Tick ---------------- */
static void sendEapolFrame(WifiCore *d, const uint8_t *pdu, uint32_t pduLen) {
    if (!d->dp.txReady || !pdu || pduLen + 14u > sizeof(d->txScratch)) return;
    uint8_t *f = d->txScratch;
    for (unsigned i = 0; i < 6; ++i) { f[i] = d->sta.bssid[i]; f[6 + i] = d->wlink.vdevMac[i]; }
    f[12] = 0x88; f[13] = 0x8e;
    for (uint32_t i = 0; i < pduLen; ++i) f[14 + i] = pdu[i];
    ChipIo chipIo = makeChipIo(d);
    if (d->dp.freeTx == kDpTxBuffers) dpReapTx(d->dp, chipIo);
    if (dpStageTx(d->dp, f, 14u + pduLen, 0)) dpFlushTx(d->dp, chipIo);
}

static void handleKeyPipeline(WifiCore *d, uint64_t now) {
    if (!d->dpTxConfigured || d->sta.outLength) return;

    if (d->keyInFlight) {
        if (d->keyCompleteSeen || now > d->keySentAt + 2000u) {
            bool ok = d->keyCompleteSeen && d->keyCompleteStatus == 0;
            bool grp = d->keyInFlightGroup;
            d->keyInFlight = false;
            d->keyCompleteSeen = false;
            logf(d, "L8: %s key %s (st=%u)\r\n", grp ? "GTK" : "PTK", ok ? "INSTALLED" : "FAILED", d->keyCompleteStatus);
            if (!ok) { d->handshakeFailed = true; return; }
            if (grp) d->gtkInstalled = true;
            else {
                d->ptkInstalled = true;
                if (staPmfActive(d->sta)) d->sta.pmf.txProtected = true;
            }
        }
        return;
    }

    auto sendOneKey = [&](PendingKey &pk) -> bool {
        KeyInstall k;
        k.vdevId = d->wlink.options.vdevId;
        k.index = pk.index;
        k.group = pk.group;
        k.cipher = (pk.cipher == kRsnCipherTkip) ? kWmiCipherTkip : kWmiCipherCcmp;
        for (unsigned i = 0; i < 6; ++i) k.peer[i] = d->sta.bssid[i];
        uint8_t keyBytes[32] = {};
        for (unsigned i = 0; i < pk.keyLen && i < 32; ++i) keyBytes[i] = pk.key[i];
        /* Swap TKIP Michael TX/RX halves for station role */
        if (k.cipher == kWmiCipherTkip && pk.keyLen == 32) {
            for (unsigned i = 0; i < 8; ++i) {
                keyBytes[16 + i] = pk.key[24 + i];
                keyBytes[24 + i] = pk.key[16 + i];
            }
        }
        k.key = keyBytes;
        k.keyBytes = pk.keyLen;
        k.rsc = pk.rsc & 0xffffffffffffull;
        WmiWriter w;
        uint32_t n = assocBuildInstallKey(w, d->wmiScratch, sizeof(d->wmiScratch), k);
        int rc = n ? linkSendWmi(d->wlink, d->wmiScratch, n) : -1;
        wpa2detail::wipe(d->wmiScratch, sizeof(d->wmiScratch));
        wpa2detail::wipe(keyBytes, sizeof(keyBytes));
        if (rc == 1) {
            d->keyInFlight = true;
            d->keyInFlightGroup = pk.group;
            d->keySentAt = now;
            d->keyCompleteSeen = false;
            pk.valid = false;
            wpa2detail::wipe(pk.key, sizeof(pk.key));
            return true;
        }
        return false;
    };

    /* Pairwise key MUST be installed before Group key */
    if (d->ptkPending.valid) { (void)sendOneKey(d->ptkPending); return; }
    if (d->gtkPending.valid && d->ptkInstalled) { (void)sendOneKey(d->gtkPending); return; }

    if (d->needAuthorize && d->ptkInstalled && d->gtkInstalled && !d->sta.authorized) {
        WmiWriter w;
        uint32_t n = assocBuildPeerSetParam(w, d->wmiScratch, sizeof(d->wmiScratch),
                                            d->wlink.options.vdevId, d->sta.bssid, kWmiPeerParamAuthorize, 1);
        int rc = n ? linkSendWmi(d->wlink, d->wmiScratch, n) : -1;
        if (rc == 1) {
            d->sta.authorized = true;
            d->needAuthorize = false;
            logf(d, "L8: PEER AUTHORIZED! Opening Windows NDIS 6.30 Ethernet link!\r\n");
        }
    }
}

static void dumpRddmOnCrash(WifiCore *d) {
    MhiIo mhiIo = makeMhiIo(d);
    MhiHealth h = mhiHealth(mhiIo, d->boot.bhi);
    uint32_t gfsr = rreg(d, WIFI_REG_SMMU, 0x048);
    uint32_t gfsynr1 = rreg(d, WIFI_REG_SMMU, 0x054);
    uint32_t gfarLo = rreg(d, WIFI_REG_SMMU, 0x040), gfarHi = rreg(d, WIFI_REG_SMMU, 0x044);
    uint32_t cb = d->iovaPlan.cb;
    uint32_t cbFsr = cb ? rreg(d, WIFI_REG_SMMU, cb + iova::kCbFsr) : 0;
    uint32_t cbFarLo = cb ? rreg(d, WIFI_REG_SMMU, cb + 0x060) : 0;
    uint32_t cbFarHi = cb ? rreg(d, WIFI_REG_SMMU, cb + 0x064) : 0;
    uint32_t cbFsynr0 = cb ? rreg(d, WIFI_REG_SMMU, cb + 0x068) : 0;
    uint32_t epSt = rreg(d, WIFI_REG_CFG, 0x04);
    logf(d, "CRASH: MHI st=%08X ee=%u | epSt=%08X | SMMU gfsr=%08X syn1=%08X gfar=%08X:%08X | CB(%u) fsr=%08X far=%08X:%08X syn0=%08X\r\n",
         h.status, h.ee, epSt, gfsr, gfsynr1, gfarHi, gfarLo, d->smmuBank, cbFsr, cbFarHi, cbFarLo, cbFsynr0);
    logf(d, "CRASH DP: rx=%u tx=%u comp=%u ack=%u nack=%u fwRel=%u src=%u rsn=%u exc=%u rel=%u | cookieCfg=%08X/%08X\r\n",
         d->dp.st.rxFrames, d->dp.st.txFrames, d->dp.st.txCompletions,
         d->dp.st.txAcked, d->dp.st.txNotAcked, d->dp.st.txFwReleased,
         d->dp.st.lastTxSource, d->dp.st.lastTxReason, d->dp.st.excEntries, d->dp.st.relEntries,
         d->dp.reoCookieCfg, d->dp.wbmCookieConvert);
    ChipIo chipIo = makeChipIo(d);
    const uint32_t *t0 = reinterpret_cast<const uint32_t *>(d->dp.tcl.va);
    logf(d, "CRASH TCL: bus=0x%llX tx0=0x%llX comp=0x%llX ours=%u theirs=%u compTheirs=%u meta=0x%X srch=%u cache=%u bankReg=%08X\r\n",
         (unsigned long long)d->dp.tcl.bus, (unsigned long long)d->dp.tx[0].bus, (unsigned long long)d->dp.txComp.bus,
         d->dp.tcl.ours, d->dp.tcl.theirs ? *d->dp.tcl.theirs : 0xDEADu,
         d->dp.txComp.theirs ? *d->dp.txComp.theirs : 0xDEADu,
         d->dp.tclMetadata, d->dp.searchIndex, d->dp.cacheSet, chipRead(d, kDpTclBankConfig));
    if (t0) logf(d, "CRASH TCL0: %08X %08X %08X %08X %08X %08X %08X %08X\r\n",
                 t0[0], t0[1], t0[2], t0[3], t0[4], t0[5], t0[6], t0[7]);
    if (!d->rddm.segments || !d->boot.bhie) return;
    uint64_t start = getNowMs(d);
    uint32_t poll = kRddmWaiting;
    bool rearmed = false;
    while (getNowMs(d) - start < 4000u) {
        poll = rddmPoll(d->rddm, mhiIo, d->boot.bhie);
        if (poll != kRddmWaiting) break;
        if (!rearmed && getNowMs(d) - start >= 1200u) {
            rddmArm(d->rddm, mhiIo, d->boot.bhie, d->rddm.seq + 0x101u);
            rearmed = true;
        }
        sleepMs(d, 10);
    }
    logf(d, "CRASH: RDDM poll=%u st=%08X in %llu ms\r\n", poll, d->rddm.status, (unsigned long long)(getNowMs(d) - start));
    uint8_t *scratch = static_cast<uint8_t *>(d->os.alloc_np(d->os.ctx, kRddmScratchBytes));
    RddmReport *rep = static_cast<RddmReport *>(d->os.alloc_np(d->os.ctx, sizeof(RddmReport)));
    if (scratch && rep) {
        uint32_t serial = barRd(d, d->boot.bhi + kBhiSerialNumber);
        rddmDecode(d->rddm, scratch, [](uint8_t *to, const uint8_t *from, uint32_t n) { memcpy(to, from, n); }, serial, *rep);
        logf(d, "CRASH: RDDM segs=%u/%u end=+0x%llX hdr=%u files=%u\r\n",
             rep->segmentsWithData, d->rddm.segments, (unsigned long long)rep->dataEnd, (unsigned)rep->header, rep->files);
        if (rep->reason[0]) logf(d, "CRASH SFR: %s\r\n", rep->reason);
        auto readQ6Str = [&](uint64_t q6Addr, char *out, uint32_t cap) -> bool {
            for (uint32_t i = 0; i < rep->files; ++i) {
                const RddmFile &f = rep->file[i];
                if (f.inDump && q6Addr >= f.base && q6Addr < f.base + f.size) {
                    uint64_t off = f.offset + (q6Addr - f.base);
                    uint32_t n = rddmRead(d->rddm, off, scratch, cap - 1u, [](uint8_t *to, const uint8_t *from, uint32_t k) { memcpy(to, from, k); });
                    uint32_t j = 0;
                    for (; j < n && scratch[j] >= 0x20 && scratch[j] < 0x7f; ++j) out[j] = (char)scratch[j];
                    out[j] = '\0';
                    return j > 0;
                }
            }
            return false;
        };
        for (uint32_t i = 0; i < rep->files && i < 4; ++i) {
            logf(d, "  RDDM[%u]: %s base=0x%llX %lluB @+0x%llX\r\n", i, rep->file[i].name,
                 (unsigned long long)rep->file[i].base, (unsigned long long)rep->file[i].size, (unsigned long long)rep->file[i].offset);
        }
        /* Resolve Q6 assert pointers from "Asserted in:0xAAA:0xBBB, line#NNN" */
        uint64_t scanEnd = rep->dataEnd < 512u * 1024u ? rep->dataEnd : 512u * 1024u;
        char run[128]; uint32_t rlen = 0;
        bool resolved = false;
        for (uint64_t off = rep->headerBytes; off < scanEnd && !resolved; off += kRddmScratchBytes) {
            uint32_t n = rddmRead(d->rddm, off, scratch, kRddmScratchBytes, [](uint8_t *to, const uint8_t *from, uint32_t k) { memcpy(to, from, k); });
            for (uint32_t k = 0; k < n && !resolved; ++k) {
                uint8_t c = scratch[k];
                if (c >= 0x20 && c < 0x7f) { if (rlen + 1 < sizeof(run)) run[rlen++] = (char)c; }
                else {
                    if (rlen >= 16) {
                        run[rlen] = '\0';
                        if (rddmdetail::contains(run, "Asserted in:0x")) {
                            logf(d, "  ASSERT_RAW: %s\r\n", run);
                            /* Parse two hex addresses after "Asserted in:0x" */
                            auto parseHex = [](const char *p, const char **end) -> uint64_t {
                                uint64_t v = 0;
                                if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
                                while (*p) {
                                    uint8_t ch = (uint8_t)*p;
                                    uint32_t dgt;
                                    if (ch >= '0' && ch <= '9') dgt = ch - '0';
                                    else if (ch >= 'a' && ch <= 'f') dgt = ch - 'a' + 10;
                                    else if (ch >= 'A' && ch <= 'F') dgt = ch - 'A' + 10;
                                    else break;
                                    v = (v << 4) | dgt;
                                    ++p;
                                }
                                if (end) *end = p;
                                return v;
                            };
                            const char *p = run;
                            while (*p && !(p[0] == '0' && p[1] == 'x')) ++p;
                            const char *e1 = nullptr;
                            uint64_t a1 = parseHex(p, &e1);
                            uint64_t a2 = (e1 && *e1 == ':') ? parseHex(e1 + 1, nullptr) : 0;
                            char s1[128] = {}, s2[128] = {};
                            if (a1 && readQ6Str(a1, s1, sizeof(s1))) logf(d, "  ASSERT_FILE(0x%llX): %s\r\n", (unsigned long long)a1, s1);
                            if (a2 && readQ6Str(a2, s2, sizeof(s2))) logf(d, "  ASSERT_FUNC(0x%llX): %s\r\n", (unsigned long long)a2, s2);
                            resolved = true;
                        }
                    }
                    rlen = 0;
                }
            }
        }
    }
    if (rep) d->os.free_np(d->os.ctx, rep);
    if (scratch) d->os.free_np(d->os.ctx, scratch);
}

static void processEapolPdu(WifiCore *d, const uint8_t *pdu, uint32_t pduLen) {
    uint8_t snonce[32];
    d->os.random_bytes(d->os.ctx, snonce, 32);
    uint32_t outLen = 0;
    Wpa2KeyResult kr;
    int act = wpa2OnEapol(d->wpa2, pdu, pduLen, snonce, d->eapolScratch, sizeof(d->eapolScratch), &outLen, kr);
    if (act == kWpa2SendOnly) {
        logf(d, "L8: EAPOL M1 (%uB) -> sending M2 (%uB, txReady=%u)\r\n", pduLen, outLen, (unsigned)d->dp.txReady);
        sendEapolFrame(d, d->eapolScratch, outLen);
    } else if (act == kWpa2InstallAndAuth) {
        logf(d, "L8: EAPOL M3 (%uB) verified -> sending M4 (%uB), installing PTK+GTK (idx=%u len=%u)\r\n",
             pduLen, outLen, kr.gtkIndex, kr.gtkLen);
        sendEapolFrame(d, d->eapolScratch, outLen);
        d->ptkPending = PendingKey{};
        d->ptkPending.valid = true; d->ptkPending.group = false; d->ptkPending.index = 0;
        d->ptkPending.cipher = kr.pairwiseCipher; d->ptkPending.keyLen = 16;
        for (unsigned i = 0; i < 16; ++i) d->ptkPending.key[i] = kr.tk[i];

        d->gtkPending = PendingKey{};
        d->gtkPending.valid = true; d->gtkPending.group = true; d->gtkPending.index = kr.gtkIndex;
        d->gtkPending.cipher = kr.groupCipher; d->gtkPending.keyLen = kr.gtkLen; d->gtkPending.rsc = kr.gtkRsc;
        for (unsigned i = 0; i < kr.gtkLen && i < 32; ++i) d->gtkPending.key[i] = kr.gtk[i];

        if (kr.installIgtk && staPmfActive(d->sta)) (void)staPmfArm(d->sta, kr.igtkIndex, kr.igtk, kr.igtkIpn);
        d->needAuthorize = true;
    } else if (act == kWpa2GroupRekey) {
        sendEapolFrame(d, d->eapolScratch, outLen);
        if (kr.installGtk) {
            d->gtkPending = PendingKey{};
            d->gtkPending.valid = true; d->gtkPending.group = true; d->gtkPending.index = kr.gtkIndex;
            d->gtkPending.cipher = kr.groupCipher; d->gtkPending.keyLen = kr.gtkLen; d->gtkPending.rsc = kr.gtkRsc;
            for (unsigned i = 0; i < kr.gtkLen && i < 32; ++i) d->gtkPending.key[i] = kr.gtk[i];
        }
        if (kr.installIgtk && staPmfActive(d->sta)) (void)staPmfArm(d->sta, kr.igtkIndex, kr.igtk, kr.igtkIpn);
    } else if (act == kWpa2Error) {
        logf(d, "L8: EAPOL-Key handshake ERROR (wrong passphrase or MIC mismatch!)\r\n");
        d->handshakeFailed = true;
    }
}

static void onRxFrame(WifiCore *d, uint32_t kind, const uint8_t *frame, uint32_t length) {
    if (kind == kDpRxEapol) {
        if (length <= 14u) return;
        const uint8_t *pdu = frame + 14u;
        uint32_t pduLen = length - 14u;
        if (!d->dpTxConfigured) {
            if (pduLen <= sizeof(d->earlyM1)) {
                for (uint32_t i = 0; i < pduLen; ++i) d->earlyM1[i] = pdu[i];
                d->earlyM1Len = pduLen;
                logf(d, "L8: buffered early EAPOL (%uB) until VDEV UP\r\n", pduLen);
            }
            return;
        }
        processEapolPdu(d, pdu, pduLen);
        return;
    }

    /* Normal 802.3 Ethernet frame -> Windows NDIS 6.30! */
    if (d->sta.authorized && d->ndisLinkNotified && d->os.net_rx) {
        d->os.net_rx(d->os.ctx, frame, length);
    }
}

static int wifiCoreTickInternal(WifiCore *d) {
    if (!d->level6Up || d->chipDead) return 0;
    uint64_t now = getNowMs(d);
    ChipIo chipIo = makeChipIo(d);
    MhiIo mhiIo = makeMhiIo(d);
    int busy = 0;

    /* 1. Send HTT RX ring selection for both radio rings once at hand-off */
    if (!d->rxSelectionDone) {
        while (d->rxSelections < kRxRadios) {
            uint8_t m[kHttRxSelectionWords * 4];
            uint32_t n = httBuildRxSelection(m, sizeof(m), d->rxSelections);
            int rc = n ? linkSendHtt(d->wlink, m, n) : -1;
            if (rc != 1) break;
            ++d->rxSelections;
        }
        if (d->rxSelections >= kRxRadios) d->rxSelectionDone = true;
    }

    /* 2. Pump WMI/HTC/HTT events */
    (void)linkRun(d->wlink, now);

    /* 3. Pump 802.11 STA state machine */
    if (d->staRunning) {
        (void)staRun(d->sta, now);
        if (d->sta.outLength) {
            int rc = linkSendWmi(d->wlink, d->sta.out, d->sta.outLength);
            if (rc == 1) { staSent(d->sta, now); busy = 1; }
        }
        /* Setup DP TX peer as soon as VDEV is UP */
        if (d->sta.vdevUp && !d->dpTxConfigured) {
            const HttPeerMap *peer = httPeerMapOf(d->htt, d->wlink.options.vdevId, d->sta.bssid);
            dpTxSetupPeer(d->dp, chipIo, d->wlink.options.vdevId, kDpPdevSingle, peer);
            d->dpTxConfigured = d->dp.txReady;
            logf(d, "L7/L8: VDEV UP (AID=%u, rsn=%u, akm=%u, pw=%u, grp=%u, txReady=%u, peerSearch=%u hwPeer=%u hash=%u)\r\n",
                 d->sta.aid, (unsigned)d->sta.rsn, d->sta.akm, d->sta.pairwise, d->sta.groupCipher,
                 (unsigned)d->dpTxConfigured, (unsigned)(peer && peer->hasSearch),
                 peer ? peer->hwPeerId : 0u, peer ? peer->astHash : 0u);
            if (d->sta.rsn && d->pendingHasPmk) {
                uint8_t ownRsn[64];
                uint32_t ownLen = netRsnElement(ownRsn, sizeof(ownRsn), d->sta.groupCipher, d->sta.pairwise,
                                                d->sta.akm, staOwnRsnCaps(d->sta));
                wpa2Start(d->wpa2, d->pendingPmk, d->sta.bssid, d->wlink.vdevMac,
                          d->sta.choice.net.rsnElement, d->sta.choice.net.rsnElementLength,
                          ownRsn, (uint8_t)ownLen, d->sta.akm, d->sta.pairwise, d->sta.groupCipher);
                if (d->earlyM1Len) {
                    uint32_t el = d->earlyM1Len;
                    d->earlyM1Len = 0;
                    processEapolPdu(d, d->earlyM1, el);
                }
            }
        }
        if (staFinished(d->sta) || d->sta.disconnect) {
            if (d->ndisLinkNotified) {
                d->ndisLinkNotified = false;
                if (d->os.net_link) d->os.net_link(d->os.ctx, 0, 0);
            }
            dpTxStop(d->dp);
            d->dpTxConfigured = false;
            if (staFinished(d->sta)) d->staRunning = false;
        }
    }

    /* 4. Poll hardware RX & buffer release rings + TX completions */
    if (d->dpPlanned && d->dp.programmed) {
        if (d->dp.txReady) (void)dpReapTx(d->dp, chipIo);
        uint32_t rxWork = dpPoll(d->dp, chipIo, [&](uint32_t kind, const uint8_t *frame, uint32_t len, uint32_t) {
            onRxFrame(d, kind, frame, len);
        });
        if (rxWork) busy = 1;
    }

    /* 5. Process PTK/GTK key installs & peer authorization */
    handleKeyPipeline(d, now);

    /* 6. Notify Windows NDIS link UP once authorized */
    if (d->staRunning && d->sta.authorized && d->dpTxConfigured && !d->ndisLinkNotified) {
        d->ndisLinkNotified = true;
        uint64_t bps = (d->sta.options.phy >= 2) ? 866700000ull : (d->sta.options.phy == 1) ? 144400000ull : 54000000ull;
        if (d->os.net_link) d->os.net_link(d->os.ctx, 1, bps);
    }

    /* 7. Drain outgoing NDIS TX frames through TCL1 ring */
    if (d->dp.txReady && d->sta.authorized && d->os.net_tx_pop) {
        if (d->dp.freeTx == kDpTxBuffers) dpReapTx(d->dp, chipIo);
        bool staged = false;
        for (unsigned n = 0; n < 64u && d->dp.freeTx < kDpTxBuffers; ++n) {
            uint32_t flen = 0;
            if (!d->os.net_tx_pop(d->os.ctx, d->txScratch, sizeof(d->txScratch), &flen)) break;
            if (dpStageTx(d->dp, d->txScratch, flen, 0)) { staged = true; busy = 1; }
            else break;
        }
        if (staged) dpFlushTx(d->dp, chipIo);
    }

    if (mhiHealth(mhiIo, d->boot.bhi).dead()) {
        d->chipDead = true;
        if (d->ndisLinkNotified) {
            d->ndisLinkNotified = false;
            if (d->os.net_link) d->os.net_link(d->os.ctx, 0, 0);
        }
    }
    return busy;
}

static void stopStaAssociation(WifiCore *d) {
    if (d->ndisLinkNotified) {
        d->ndisLinkNotified = false;
        if (d->os.net_link) d->os.net_link(d->os.ctx, 0, 0);
    }
    dpTxStop(d->dp);
    d->dpTxConfigured = false;
    d->keyInFlight = false; d->ptkPending.valid = false; d->gtkPending.valid = false;
    d->ptkInstalled = false; d->gtkInstalled = false; d->needAuthorize = false;
    d->wpa2.active = false;
    if (d->staRunning && !staFinished(d->sta)) {
        staStop(d->sta, getNowMs(d), 300u);
        uint64_t dl = getNowMs(d) + 1500u;
        while (!staFinished(d->sta) && getNowMs(d) < dl) {
            (void)linkRun(d->wlink, getNowMs(d));
            (void)staRun(d->sta, getNowMs(d));
            if (d->sta.outLength && linkSendWmi(d->wlink, d->sta.out, d->sta.outLength) == 1) staSent(d->sta, getNowMs(d));
            sleepMs(d, 5);
        }
    }
    d->staRunning = false;
}

static void staNoteCb(void *ctx, int step, const char *what) {
    logf(static_cast<WifiCore *>(ctx), "  [STA %d] %s\r\n", step, what);
}

static void runDown(WifiCore *d);
static int runJoin(WifiCore *d, Y7WifiResponse *r, const Y7WifiRequest *req) {
    if (runUp(d, r, 2, 0) != 0) return r->rc;
    if (runLevel4(d, r) != 0) return r->rc;
    if (runLevel5(d, r) != 0) return r->rc;
    if (runLevel6Scan(d, r) != 0) return r->rc;

    if (d->staRunning) stopStaAssociation(d);

    uint8_t security = req->pass_len ? Sm8750WifiSecWpa2Psk : Sm8750WifiSecOpen;
    d->pendingHasPmk = false;
    wpa2detail::wipe(d->pendingPmk, sizeof(d->pendingPmk));
    if (security == Sm8750WifiSecWpa2Psk) {
        if (!wpa2DerivePmk(req->pass, req->pass_len, reinterpret_cast<const uint8_t *>(req->ssid), req->ssid_len, d->pendingPmk)) {
            logf(d, "JOIN: invalid WPA2 passphrase\r\n");
            r->rc = -22; return -22;
        }
        d->pendingHasPmk = true;
    }

    logf(d, "=== LEVEL 7+8 JOIN: \"%s\" (%s, phy=%u) ===\r\n",
         req->ssid, security ? "WPA2-PSK" : "Open", req->arg0);

    StaOptions o;
    o.flags = kStaFlagsDefault;
    o.vdevId = d->wlink.options.vdevId;
    o.chains = linkdetail::chainCountOf(d->wlink.caps.rfChains);
    o.profileWaitMs = 5000u;
    o.stepMs = 3000u;
    o.frameWaitMs = kAssocFrameWaitMs;
    o.frameTries = kAssocFrameTries;
    o.holdMs = 0; /* stay connected indefinitely! */
    o.rescans = 2;
    o.scanWaitMs = kScanWaitMsDefault;
    o.maxCandidates = 4;
    o.phy = req->arg0 <= 2u ? req->arg0 : 0u;

    StaEnv env;
    env.ownMac = d->wlink.vdevMac;
    env.scan = &d->wlink.scan;
    env.reg = &d->wlink.reg;
    env.heRadio = &d->wlink.caps.heRadio;
    env.svc11ax = d->wlink.caps.he;
    env.fwVhtCaps = d->wlink.caps.heRadio.vht5 ? d->wlink.caps.heRadio.vht5 : d->wlink.caps.vhtCaps;
    env.chanList = &d->wlink.chanList;
    env.htt = &d->htt;
    for (unsigned i = 0; i < kAssocFrameBuffers; ++i) env.frame[i] = d->staFrames[i];
    env.reoq = d->staReoq[(d->joinCount++) & 1u];

    d->sta.note = staNoteCb;
    d->sta.report = nullptr;
    d->sta.ctx = d;
    d->dpTxConfigured = false;
    d->keyInFlight = false; d->ptkPending.valid = false; d->gtkPending.valid = false;
    d->ptkInstalled = false; d->gtkInstalled = false; d->needAuthorize = false;
    d->handshakeFailed = false;
    d->wpa2.active = false;
    d->earlyM1Len = 0;

    uint64_t started = getNowMs(d);
    staBegin(d->sta, o, env, started);
    (void)staSetProfile(d->sta, reinterpret_cast<const uint8_t *>(req->ssid), req->ssid_len, security, nullptr);
    d->staRunning = true;

    uint64_t deadline = started + 25000u;
    while (getNowMs(d) < deadline && !d->chipDead) {
        int busy = wifiCoreTickInternal(d);
        if (d->sta.authorized && d->ndisLinkNotified) {
            logf(d, "JOIN SUCCESS in %llu ms! Connected to %02X:%02X:%02X:%02X:%02X:%02X (ch=%u, %uMHz, %ddBm)\r\n",
                 (unsigned long long)(getNowMs(d) - started),
                 d->sta.bssid[0], d->sta.bssid[1], d->sta.bssid[2], d->sta.bssid[3], d->sta.bssid[4], d->sta.bssid[5],
                 d->sta.choice.channel, d->sta.choice.freq, (int)d->sta.choice.rssi);
            r->rc = 0; r->step = 714;
            return 0;
        }
        if (d->handshakeFailed) {
            stopStaAssociation(d);
            r->rc = -7; r->step = -713;
            return -7;
        }
        if (!d->staRunning || staFinished(d->sta)) {
            logf(d, "JOIN FAILED at step %d (%s) err=%d\r\n", d->sta.failedStep, staStepName(d->sta.failedStep), d->sta.error);
            r->rc = -7; r->step = -d->sta.failedStep;
            return -7;
        }
        if (!busy) sleepMs(d, 2);
    }

    if (d->chipDead) {
        dumpRddmOnCrash(d);
        runDown(d);
        r->rc = -9; r->step = -799;
        return -9;
    }
    logf(d, "JOIN TIMEOUT at step %d (%s) | DP rx=%u tx=%u comp=%u ack=%u nack=%u fwRel=%u src=%u rsn=%u\r\n",
         d->sta.step, staStepName(d->sta.step), d->dp.st.rxFrames, d->dp.st.txFrames, d->dp.st.txCompletions,
         d->dp.st.txAcked, d->dp.st.txNotAcked, d->dp.st.txFwReleased, d->dp.st.lastTxSource, d->dp.st.lastTxReason);
    stopStaAssociation(d);
    r->rc = -8; r->step = -d->sta.step;
    return -8;
}

static void runDown(WifiCore *d) {
    stopStaAssociation(d);
    Hw hw = makeHw(d); Options opt; opt.release = 0;
    if (d->level6Up) {
        uint64_t dl = getNowMs(d) + 1000u;
        while (!linkStopRequest(d->wlink, getNowMs(d)) && getNowMs(d) < dl) sleepMs(d, 5);
        linkDisable(d->wlink);
        d->level6Up = false;
    }
    if (d->mhiUp && d->linkUp) {
        ChipIo chipIo = makeChipIo(d); ChipReset cr;
        chipSwReset(chipIo, [d](unsigned ms) { sleepMs(d, ms); }, cr);
    }
    (void)pcieEnterL2(hw);
    safeOff(hw, d->power, opt);
    (void)pciePowerDown(hw);
    d->os.unmap_bar0(d->os.ctx);
    freeDmaWindow(d);
    d->mhiUp = false; d->fwReady = false; d->ipcrPlanned = false;
    d->dpPlanned = false; d->httPlanned = false; d->staPlanned = false;
    d->linkUp = false; d->powered = false; d->chipDead = false;
}

extern "C" {

WifiCore *wifi_core_create(const WifiOsOps *ops, const uint8_t station_mac[6]) {
    if (!ops || !ops->alloc_np) return nullptr;
    void *mem = ops->alloc_np(ops->ctx, sizeof(WifiCore));
    if (!mem) return nullptr;
    uint8_t *p = static_cast<uint8_t *>(mem);
    for (size_t i = 0; i < sizeof(WifiCore); ++i) p[i] = 0;
    WifiCore *c = ::new (mem) WifiCore();
    c->os = *ops;
    for (unsigned i = 0; i < 6; ++i) c->stationMac[i] = station_mac[i];
    c->targetGen = kDefaultGen;
    c->smmuSlot = 0xffffffffu;
    c->smmuBank = 0xffffffffu;
    return c;
}

void wifi_core_destroy(WifiCore *core) {
    if (!core) return;
    if (core->powered || core->linkUp || core->dmaRaw) { core->resp = nullptr; runDown(core); }
    WifiOsOps os = core->os;
    core->~WifiCore();
    os.free_np(os.ctx, core);
}

void wifi_core_shutdown(WifiCore *core) {
    if (!core) return;
    if (core->powered || core->linkUp || core->dmaRaw) { core->resp = nullptr; runDown(core); }
}

int wifi_core_is_running(WifiCore *core) {
    return (core && core->level6Up && !core->chipDead) ? 1 : 0;
}

int wifi_core_tick(WifiCore *core) {
    if (!core || !core->level6Up || core->chipDead) return 0;
    core->resp = nullptr;
    return wifiCoreTickInternal(core);
}

void wifi_core_ioctl(WifiCore *core, const Y7WifiRequest *req, Y7WifiResponse *resp) {
    if (!core || !req || !resp) return;
    core->resp = resp;
    switch (req->command) {
    case Y7WIFI_CMD_SURVEY:
        runSurvey(core, true);
        break;
    case Y7WIFI_CMD_UP:
        (void)runUp(core, resp, req->arg0, req->arg1);
        break;
    case Y7WIFI_CMD_BOOT:
        if (runUp(core, resp, req->arg0, 0) == 0 && runLevel4(core, resp) == 0 && runLevel5(core, resp) == 0) {
            resp->rc = 0; resp->step = 518;
        }
        break;
    case Y7WIFI_CMD_SCAN:
        if (runUp(core, resp, req->arg0, 0) == 0 && runLevel4(core, resp) == 0 &&
            runLevel5(core, resp) == 0 && runLevel6Scan(core, resp) == 0) {
            logScanResults(core, resp);
            resp->rc = 0; resp->step = 629;
        }
        break;
    case Y7WIFI_CMD_JOIN:
        (void)runJoin(core, resp, req);
        break;
    case Y7WIFI_CMD_LEAVE:
        stopStaAssociation(core);
        logf(core, "Disconnected.\r\n");
        break;
    case Y7WIFI_CMD_DOWN:
        runDown(core);
        logf(core, "Radio powered down.\r\n");
        break;
    case Y7WIFI_CMD_STATUS:
        logf(core, "Status: pwr=%u link=%u fw=%u l6=%u sta=%u auth=%u ndisLink=%u | rx=%u tx=%u txAck=%u eapol=%u rel=%u\r\n",
             (unsigned)core->powered, (unsigned)core->linkUp, (unsigned)core->fwReady,
             (unsigned)core->level6Up, (unsigned)core->staRunning, (unsigned)core->sta.authorized,
             (unsigned)core->ndisLinkNotified, core->dp.st.rxFrames, core->dp.st.txFrames,
             core->dp.st.txAcked, core->dp.st.rxEapol, core->dp.st.relEntries);
        if (core->level6Up) logScanResults(core, resp);
        break;
    default:
        resp->rc = kErrArgument;
        break;
    }
    resp->powered     = core->powered ? 1u : 0u;
    resp->link_up     = core->linkUp ? 1u : 0u;
    resp->fw_ready    = core->fwReady ? 1u : 0u;
    resp->associated  = (core->staRunning && core->sta.vdevUp) ? 1u : 0u;
    resp->authorized  = (core->staRunning && core->sta.authorized) ? 1u : 0u;
    resp->scan_count  = core->wlink.scan.count;
    resp->endpoint_id = core->link.endpointId;
    resp->link_status = core->link.linkStatus;
    resp->bar0_addr   = core->link.barAddress;
    resp->bar0_bytes  = core->link.barBytes;
    resp->smmu_slot   = core->smmuSlot;
    resp->smmu_bank   = core->smmuBank;
    resp->chip_id     = core->wlfw.chipId;
    resp->fw_version  = core->wlfw.fwVersion;
    resp->rx_frames   = core->dp.st.rxFrames;
    resp->tx_frames   = core->dp.st.txFrames;
    resp->rx_eapol    = core->dp.st.rxEapol;
    for (unsigned i = 0; i < 6; ++i) {
        resp->mac[i]   = core->stationMac[i];
        resp->bssid[i] = core->sta.bssid[i];
    }
    if (core->linkUp) probeBar0Mhi(core, resp);
    core->resp = nullptr;
}

} /* extern "C" */
